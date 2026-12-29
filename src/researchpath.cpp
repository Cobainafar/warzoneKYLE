/*
	This file is part of Warzone 2100.
	Copyright (C) 2026  Warzone 2100 Project

	Warzone 2100 is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 2 of the License, or
	(at your option) any later version.

	Warzone 2100 is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with Warzone 2100; if not, write to the Free Software
	Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301 USA
*/
/** @file
 *  Works out the route to a research topic. See researchpath.h.
 */

#include "researchpath.h"

#include <algorithm>
#include <unordered_map>

namespace ResearchPath
{

Path findPath(const std::vector<Topic> &topics, size_t target, bool includeCompleted)
{
	Path path;
	if (target >= topics.size())
	{
		return path;
	}

	// What is still needed: walk back from the target, stopping at anything that is complete or can be started anyway.
	std::vector<bool> needed(topics.size(), false);
	std::vector<bool> included(topics.size(), false);
	std::vector<size_t> pending;
	if (!topics[target].completed)
	{
		needed[target] = true;
		pending.push_back(target);
	}
	included[target] = true;
	while (!pending.empty())
	{
		const Topic &topic = topics[pending.back()];
		pending.pop_back();
		if (topic.unlocked)
		{
			continue;
		}
		for (size_t prerequisite : topic.prerequisites)
		{
			if (prerequisite < topics.size() && !topics[prerequisite].completed && !needed[prerequisite])
			{
				needed[prerequisite] = true;
				included[prerequisite] = true;
				pending.push_back(prerequisite);
			}
		}
	}

	if (includeCompleted)
	{
		std::vector<bool> visited(topics.size(), false);
		visited[target] = true;
		pending.push_back(target);
		while (!pending.empty())
		{
			size_t current = pending.back();
			pending.pop_back();
			included[current] = true;
			for (size_t prerequisite : topics[current].prerequisites)
			{
				if (prerequisite < topics.size() && !visited[prerequisite])
				{
					visited[prerequisite] = true;
					pending.push_back(prerequisite);
				}
			}
		}
	}

	// Stage = longest chain of included prerequisites. (Depth-first, with an explicit stack.)
	enum class Visit : uint8_t { No, Open, Done };
	std::vector<Visit> visit(topics.size(), Visit::No);
	std::vector<size_t> stage(topics.size(), 0);
	pending.push_back(target);
	while (!pending.empty())
	{
		size_t current = pending.back();
		if (visit[current] == Visit::Done)
		{
			pending.pop_back();
			continue;
		}
		bool firstVisit = visit[current] == Visit::No;
		visit[current] = Visit::Open;
		bool ready = true;
		size_t currentStage = 0;
		for (size_t prerequisite : topics[current].prerequisites)
		{
			if (prerequisite >= topics.size() || !included[prerequisite])
			{
				continue;
			}
			if (visit[prerequisite] == Visit::Done)
			{
				currentStage = std::max(currentStage, stage[prerequisite] + 1);
			}
			else if (firstVisit && visit[prerequisite] == Visit::No)  // Open here would be a cycle, which loading rejects.
			{
				pending.push_back(prerequisite);
				ready = false;
			}
		}
		if (ready)
		{
			stage[current] = currentStage;
			visit[current] = Visit::Done;
			pending.pop_back();
		}
	}

	for (size_t i = 0; i < topics.size(); ++i)
	{
		if (visit[i] != Visit::Done)
		{
			continue;
		}
		Step step;
		step.topic = i;
		step.stage = stage[i];
		step.needed = needed[i];
		path.steps.push_back(step);
		if (needed[i])
		{
			++path.neededCount;
			path.neededPoints += topics[i].remainingPoints;
			path.neededPower += topics[i].power;
			if (topics[i].blocked)
			{
				path.blockedTopics.push_back(i);
			}
		}
	}
	std::stable_sort(path.steps.begin(), path.steps.end(), [](const Step &a, const Step &b) {
		return a.stage < b.stage;
	});
	return path;
}

Schedule schedulePath(const std::vector<Topic> &topics, const Path &path, const std::vector<uint32_t> &facilityRates)
{
	Schedule schedule;
	const bool canResearch = std::any_of(facilityRates.begin(), facilityRates.end(), [](uint32_t rate) { return rate > 0; });
	if (!path.reachable() || (!canResearch && path.neededCount > 0))
	{
		return schedule;
	}

	struct Job
	{
		size_t topic = 0;
		std::vector<size_t> followers;
		size_t waitingFor = 0;
		uint64_t chainPoints = 0;  // This topic, plus the longest chain of topics that depends on it.
		uint64_t readyMs = 0;
		bool assigned = false;
	};
	std::vector<Job> jobs;
	std::unordered_map<size_t, size_t> jobOfTopic;
	for (const Step &step : path.steps)
	{
		if (step.needed)
		{
			jobOfTopic[step.topic] = jobs.size();
			Job job;
			job.topic = step.topic;
			jobs.push_back(job);
		}
	}
	for (size_t i = 0; i < jobs.size(); ++i)
	{
		const Topic &topic = topics[jobs[i].topic];
		if (topic.unlocked)
		{
			continue;
		}
		for (size_t prerequisite : topic.prerequisites)
		{
			auto found = jobOfTopic.find(prerequisite);
			if (found != jobOfTopic.end())
			{
				jobs[found->second].followers.push_back(i);
				++jobs[i].waitingFor;
			}
		}
	}
	// Jobs are in stage order, so followers always come later in the list.
	for (size_t i = jobs.size(); i-- > 0;)
	{
		uint64_t longest = 0;
		for (size_t follower : jobs[i].followers)
		{
			longest = std::max(longest, jobs[follower].chainPoints);
		}
		jobs[i].chainPoints = longest + topics[jobs[i].topic].remainingPoints;
	}

	std::vector<uint64_t> freeAtMs(facilityRates.size(), 0);
	uint64_t now = 0;
	for (size_t remaining = jobs.size(); remaining > 0;)
	{
		// Most urgent topic that can start now. Topics already in progress keep their facility.
		size_t best = jobs.size();
		for (size_t i = 0; i < jobs.size(); ++i)
		{
			const Job &job = jobs[i];
			if (job.assigned || job.waitingFor > 0 || job.readyMs > now)
			{
				continue;
			}
			if (best == jobs.size())
			{
				best = i;
				continue;
			}
			bool started = topics[job.topic].started;
			bool bestStarted = topics[jobs[best].topic].started;
			if (started != bestStarted ? started : job.chainPoints > jobs[best].chainPoints)
			{
				best = i;
			}
		}
		// Fastest facility that is free now.
		size_t facility = facilityRates.size();
		for (size_t i = 0; i < facilityRates.size(); ++i)
		{
			if (facilityRates[i] > 0 && freeAtMs[i] <= now && (facility == facilityRates.size() || facilityRates[i] > facilityRates[facility]))
			{
				facility = i;
			}
		}

		if (best < jobs.size() && facility < facilityRates.size())
		{
			Job &job = jobs[best];
			const uint64_t rate = facilityRates[facility];
			ScheduledTopic scheduled;
			scheduled.topic = job.topic;
			scheduled.facility = facility;
			scheduled.startMs = now;
			scheduled.endMs = now + (static_cast<uint64_t>(topics[job.topic].remainingPoints) * 1000 + rate - 1) / rate;
			freeAtMs[facility] = scheduled.endMs;
			job.assigned = true;
			for (size_t follower : job.followers)
			{
				--jobs[follower].waitingFor;
				jobs[follower].readyMs = std::max(jobs[follower].readyMs, scheduled.endMs);
			}
			schedule.totalMs = std::max(schedule.totalMs, scheduled.endMs);
			schedule.topics.push_back(scheduled);
			--remaining;
			continue;
		}

		// Nothing can start: move on to the next time that something changes.
		uint64_t next = UINT64_MAX;
		for (size_t i = 0; i < facilityRates.size(); ++i)
		{
			if (facilityRates[i] > 0 && freeAtMs[i] > now)
			{
				next = std::min(next, freeAtMs[i]);
			}
		}
		for (const Job &job : jobs)
		{
			if (!job.assigned && job.waitingFor == 0 && job.readyMs > now)
			{
				next = std::min(next, job.readyMs);
			}
		}
		if (next == UINT64_MAX)
		{
			return Schedule();  // Only possible if the prerequisites contain a cycle.
		}
		now = next;
	}
	schedule.valid = true;
	return schedule;
}

} // namespace ResearchPath
