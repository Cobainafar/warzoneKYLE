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
#include <iterator>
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

namespace
{

/// The state of one station while simulating.
struct Station
{
	size_t topic = 0;
	size_t rank = 0;
	uint64_t startMs = 0;
	bool busy = false;
};

struct Simulation
{
	std::vector<StationJob> jobs;
	std::vector<std::optional<uint64_t>> endMs;  // By topic
	uint64_t totalMs = 0;
};

constexpr uint64_t MILLI = 1000;
/// Rounding to whole milliseconds separates topics that really finish at the same time, which could change what is started next.
constexpr uint64_t SIMULTANEOUS_MS = 20;

/// Runs the research. Each rank is a list of topics, the most urgent first, and lower ranks give way to higher ones.
/// Stops once everything in `required` that can be researched is done.
Simulation simulate(const std::vector<Topic> &topics, const GoalRequest &request, const std::vector<std::vector<size_t>> &ranks, const std::vector<size_t> &required)
{
	Simulation result;
	result.endMs.resize(topics.size());
	std::vector<uint64_t> left(topics.size(), 0);  // In thousandths of a point, so that points per second are the same as these per ms.
	std::vector<bool> listed(topics.size(), false);
	std::vector<bool> running(topics.size(), false);
	std::vector<bool> isUpgrade(topics.size(), false);
	for (const auto &rank : ranks)
	{
		for (size_t topic : rank)
		{
			listed[topic] = true;
			left[topic] = topics[topic].remainingPoints * MILLI;
		}
	}
	for (size_t topic : request.rateUpgrades)
	{
		isUpgrade[topic] = true;
	}

	std::vector<Station> stations(request.stations);
	uint64_t now = 0;
	uint64_t rate = request.pointsPerSecond;

	auto canStart = [&](size_t topic) {
		if (running[topic] || result.endMs[topic].has_value() || topics[topic].blocked)
		{
			return false;
		}
		return topics[topic].unlocked || std::all_of(topics[topic].prerequisites.begin(), topics[topic].prerequisites.end(), [&](size_t prerequisite) {
			return prerequisite >= topics.size() || topics[prerequisite].completed || result.endMs[prerequisite].has_value();
		});
	};
	auto release = [&](size_t index) {
		Station &station = stations[index];
		running[station.topic] = false;
		station.busy = false;
		if (now > station.startMs || left[station.topic] == 0)
		{
			StationJob job;
			job.topic = station.topic;
			job.station = index;
			job.startMs = station.startMs;
			job.endMs = now;
			job.finished = left[station.topic] == 0;
			result.jobs.push_back(job);
		}
	};

	while (std::any_of(required.begin(), required.end(), [&](size_t topic) { return !result.endMs[topic].has_value(); }))
	{
		for (size_t rank = 0; rank < ranks.size(); ++rank)
		{
			for (size_t topic : ranks[rank])
			{
				if (!canStart(topic))
				{
					continue;
				}
				// The first idle station, or else the one doing the least important work.
				size_t chosen = stations.size();
				for (size_t i = 0; i < stations.size() && (chosen == stations.size() || stations[chosen].busy); ++i)
				{
					if (!stations[i].busy || (stations[i].rank > rank && (chosen == stations.size() || stations[i].rank >= stations[chosen].rank)))
					{
						chosen = i;
					}
				}
				if (chosen == stations.size())
				{
					break;  // Nothing else in this rank can get a station either.
				}
				if (stations[chosen].busy)
				{
					release(chosen);
				}
				stations[chosen].topic = topic;
				stations[chosen].rank = rank;
				stations[chosen].startMs = now;
				stations[chosen].busy = true;
				running[topic] = true;
			}
		}

		uint64_t step = UINT64_MAX;
		for (const Station &station : stations)
		{
			if (station.busy)
			{
				step = std::min(step, (left[station.topic] + rate - 1) / rate);
			}
		}
		if (step == UINT64_MAX)
		{
			break;  // Everything left is behind a blocked topic.
		}
		now += step;
		const uint64_t done = step * rate;
		for (size_t i = 0; i < stations.size(); ++i)
		{
			if (!stations[i].busy)
			{
				continue;
			}
			const size_t topic = stations[i].topic;
			left[topic] = left[topic] > done + rate * SIMULTANEOUS_MS ? left[topic] - done : 0;
			if (left[topic] == 0)
			{
				result.endMs[topic] = now;
				release(i);
				if (isUpgrade[topic])
				{
					rate += request.pointsPerUpgrade;
				}
			}
		}
	}
	for (size_t i = 0; i < stations.size(); ++i)
	{
		if (stations[i].busy)
		{
			release(i);
		}
	}
	// A topic that wasn't finished by the end was of no use.
	result.jobs.erase(std::remove_if(result.jobs.begin(), result.jobs.end(), [&](const StationJob &job) { return !result.endMs[job.topic].has_value(); }), result.jobs.end());
	std::sort(result.jobs.begin(), result.jobs.end(), [](const StationJob &a, const StationJob &b) {
		return a.startMs != b.startMs ? a.startMs < b.startMs : a.station < b.station;
	});
	result.totalMs = now;
	return result;
}

/// Adds everything that is still needed for the topic, including itself.
void addMissing(const std::vector<Topic> &topics, size_t topic, std::vector<bool> &missing)
{
	std::vector<size_t> pending = {topic};
	while (!pending.empty())
	{
		const size_t current = pending.back();
		pending.pop_back();
		if (current >= topics.size() || topics[current].completed || missing[current])
		{
			continue;
		}
		missing[current] = true;
		if (!topics[current].unlocked)
		{
			pending.insert(pending.end(), topics[current].prerequisites.begin(), topics[current].prerequisites.end());
		}
	}
}

std::vector<size_t> toList(const std::vector<bool> &set)
{
	std::vector<size_t> list;
	for (size_t i = 0; i < set.size(); ++i)
	{
		if (set[i])
		{
			list.push_back(i);
		}
	}
	return list;
}

/// Sorts topics by the longest chain of research that waits for them. Topics in `hurried` count for `weight` quarters.
void sortByUrgency(const std::vector<Topic> &topics, std::vector<size_t> &list, const std::vector<bool> &hurried, uint64_t weight)
{
	std::vector<bool> member(topics.size(), false);
	std::vector<std::vector<size_t>> followers(topics.size());
	std::vector<size_t> waitingFollowers(topics.size(), 0);
	std::vector<uint64_t> urgency(topics.size(), 0);
	for (size_t topic : list)
	{
		member[topic] = true;
	}
	auto forEachPrerequisite = [&](size_t topic, auto &&function) {
		if (!topics[topic].unlocked)
		{
			for (size_t prerequisite : topics[topic].prerequisites)
			{
				if (prerequisite < topics.size() && member[prerequisite])
				{
					function(prerequisite);
				}
			}
		}
	};
	for (size_t topic : list)
	{
		forEachPrerequisite(topic, [&](size_t prerequisite) { ++waitingFollowers[prerequisite]; });
	}
	std::vector<size_t> pending;
	for (size_t topic : list)
	{
		if (waitingFollowers[topic] == 0)
		{
			pending.push_back(topic);
		}
	}
	while (!pending.empty())
	{
		const size_t topic = pending.back();
		pending.pop_back();
		urgency[topic] += topics[topic].remainingPoints;  // Was the longest chain of its followers.
		forEachPrerequisite(topic, [&](size_t prerequisite) {
			urgency[prerequisite] = std::max(urgency[prerequisite], urgency[topic]);
			if (--waitingFollowers[prerequisite] == 0)
			{
				pending.push_back(prerequisite);
			}
		});
	}
	std::sort(list.begin(), list.end(), [&](size_t a, size_t b) {
		const uint64_t urgencyA = urgency[a] * (hurried[a] ? weight : 4);
		const uint64_t urgencyB = urgency[b] * (hurried[b] ? weight : 4);
		return urgencyA != urgencyB ? urgencyA > urgencyB : a < b;
	});
}

constexpr uint64_t WORTHWHILE_MS = 1000;

} // anonymous namespace

GoalPlan planGoals(const std::vector<Topic> &topics, const GoalRequest &request)
{
	GoalPlan plan;
	plan.goalMs.resize(request.goals.size());
	if (request.goals.empty() || request.stations == 0 || request.pointsPerSecond == 0
	    || std::any_of(request.goals.begin(), request.goals.end(), [&](size_t goal) { return goal >= topics.size(); })
	    || std::any_of(request.rateUpgrades.begin(), request.rateUpgrades.end(), [&](size_t upgrade) { return upgrade >= topics.size(); }))
	{
		return plan;
	}

	// The first goal on its own: try several degrees of hurry for the rate upgrades, with and without extra ones.
	std::vector<bool> firstNeeds(topics.size(), false);
	addMissing(topics, request.goals.front(), firstNeeds);
	const std::vector<size_t> firstNeedsList = toList(firstNeeds);
	std::vector<size_t> firstOrder;
	uint64_t firstBasicMs = 0;
	if (!firstNeedsList.empty())
	{
		std::optional<Simulation> best;
		auto tryTopics = [&](const std::vector<bool> &wanted, uint64_t margin) {
			std::vector<bool> hurried(topics.size(), false);
			for (size_t upgrade : request.rateUpgrades)
			{
				if (wanted[upgrade])
				{
					addMissing(topics, upgrade, hurried);
				}
			}
			std::optional<Simulation> bestHere;
			for (uint64_t weight : {4, 5, 6, 8, 12, 20, 44, 4000000})  // In quarters
			{
				std::vector<size_t> order = toList(wanted);
				sortByUrgency(topics, order, hurried, weight);
				Simulation simulation = simulate(topics, request, {order}, firstNeedsList);
				if (!bestHere || simulation.totalMs < bestHere->totalMs)
				{
					bestHere = std::move(simulation);
				}
			}
			if (!best || bestHere->totalMs + margin < best->totalMs)
			{
				best = std::move(bestHere);
			}
		};
		tryTopics(firstNeeds, 0);
		firstBasicMs = best->totalMs;
		const bool reachable = std::none_of(firstNeedsList.begin(), firstNeedsList.end(), [&](size_t topic) { return !best->endMs[topic].has_value(); });
		if (request.fastest && reachable)
		{
			std::vector<bool> wanted = firstNeeds;
			for (size_t upgrade : request.rateUpgrades)
			{
				if (!topics[upgrade].completed && !wanted[upgrade])
				{
					addMissing(topics, upgrade, wanted);
					tryTopics(wanted, WORTHWHILE_MS);
				}
			}
		}
		for (const StationJob &job : best->jobs)
		{
			firstOrder.push_back(job.topic);
		}
		plan.savedFirstGoalMs = firstBasicMs - best->totalMs;
		// Whatever is behind a blocked topic still belongs to the goal.
		for (size_t topic : firstNeedsList)
		{
			if (!best->endMs[topic].has_value())
			{
				firstOrder.push_back(topic);
			}
		}
	}

	// Every topic belongs to the most important goal that needs it.
	constexpr int UNUSED = -2;
	std::vector<int> owner(topics.size(), UNUSED);
	for (size_t topic : firstOrder)
	{
		owner[topic] = firstNeeds[topic] ? 0 : NOT_A_GOAL;
	}
	std::vector<std::vector<size_t>> ranks = {firstOrder};
	std::vector<size_t> required = firstNeedsList;
	const std::vector<bool> nobodyHurried(topics.size(), false);
	for (size_t goal = 1; goal < request.goals.size(); ++goal)
	{
		std::vector<bool> needs(topics.size(), false);
		addMissing(topics, request.goals[goal], needs);
		std::vector<size_t> own;
		for (size_t topic : toList(needs))
		{
			if (owner[topic] == UNUSED)
			{
				own.push_back(topic);
			}
			if (owner[topic] < 0)
			{
				owner[topic] = static_cast<int>(goal);
				required.push_back(topic);
			}
		}
		sortByUrgency(topics, own, nobodyHurried, 4);
		ranks.push_back(own);
	}

	auto sumOfGoals = [&](const Simulation &simulation) {
		uint64_t sum = 0;
		for (size_t goal : request.goals)
		{
			sum += simulation.endMs[goal].value_or(0);
		}
		return sum;
	};
	const Simulation basic = simulate(topics, request, ranks, required);
	Simulation best = basic;
	const bool allReachable = std::all_of(required.begin(), required.end(), [&](size_t topic) { return basic.endMs[topic].has_value(); });
	if (request.fastest && allReachable && request.goals.size() > 1)
	{
		// Extra upgrades for the sake of the later goals, as long as the first one and the last one don't suffer.
		const uint64_t basicFirstMs = basic.endMs[request.goals.front()].value_or(0);
		std::vector<bool> extra(topics.size(), false);
		for (size_t upgrade : request.rateUpgrades)
		{
			addMissing(topics, upgrade, extra);
			const std::vector<size_t> extraList = toList(extra);
			if (std::none_of(extraList.begin(), extraList.end(), [&](size_t topic) { return owner[topic] == UNUSED; }))
			{
				continue;
			}
			for (bool early : {true, false})
			{
				std::vector<std::vector<size_t>> withExtra = {ranks.front()};
				std::vector<size_t> added;
				for (size_t topic : extraList)
				{
					if (owner[topic] == UNUSED || (early && owner[topic] > 0 && std::find(firstOrder.begin(), firstOrder.end(), topic) == firstOrder.end()))
					{
						added.push_back(topic);
					}
				}
				if (early)
				{
					withExtra.push_back(added);
				}
				for (size_t i = 1; i < ranks.size(); ++i)
				{
					std::vector<size_t> rest;
					std::copy_if(ranks[i].begin(), ranks[i].end(), std::back_inserter(rest), [&](size_t topic) {
						return std::find(added.begin(), added.end(), topic) == added.end();
					});
					withExtra.push_back(rest);
				}
				if (!early)
				{
					withExtra.push_back(added);
				}
				Simulation simulation = simulate(topics, request, withExtra, required);
				if (simulation.endMs[request.goals.front()].value_or(0) <= basicFirstMs && simulation.totalMs <= basic.totalMs
				    && sumOfGoals(simulation) + WORTHWHILE_MS < sumOfGoals(best))
				{
					best = std::move(simulation);
				}
			}
		}
	}

	plan.totalMs = best.totalMs;
	plan.savedTotalMs = basic.totalMs - best.totalMs;
	plan.downtimeMs = best.totalMs * request.stations;
	std::vector<bool> extraTopics(topics.size(), false);
	for (StationJob &job : best.jobs)
	{
		job.goal = owner[job.topic] == UNUSED ? NOT_A_GOAL : owner[job.topic];
		extraTopics[job.topic] = extraTopics[job.topic] || job.goal == NOT_A_GOAL;
		plan.downtimeMs -= job.endMs - job.startMs;
	}
	plan.extraTopics = toList(extraTopics);
	for (size_t i = 0; i < request.goals.size(); ++i)
	{
		plan.goalMs[i] = topics[request.goals[i]].completed ? std::optional<uint64_t>(0) : best.endMs[request.goals[i]];
	}
	plan.jobs = std::move(best.jobs);
	return plan;
}

} // namespace ResearchPath
