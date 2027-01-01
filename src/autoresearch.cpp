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
 *  Research goals and automatic research. See autoresearch.h.
 */

#include "autoresearch.h"

#include "lib/framework/frame.h"
#include "lib/framework/wzapp.h"
#include "lib/framework/i18n.h"
#include "lib/gamelib/gtime.h"
#include "lib/netplay/netplay.h"
#include "lib/framework/physfs_ext.h"

#include "ai.h"
#include "console.h"
#include "game.h"
#include "hci.h"
#include "intdisplay.h"
#include "multiplay.h"
#include "objmem.h"
#include "power.h"
#include "research.h"
#include "stats.h"
#include "structure.h"

#include <algorithm>
#include <map>
#include <set>

// MARK: - Reading the research state

std::vector<uint16_t> missingResearchStructures(const RESEARCH &research)
{
	std::vector<uint16_t> missing;
	if (selectedPlayer < MAX_PLAYERS)
	{
		std::copy_if(research.pStructList.begin(), research.pStructList.end(), std::back_inserter(missing), [](UWORD structure) {
			return !checkSpecificStructExists(structure, selectedPlayer);
		});
	}
	return missing;
}

WzString missingResearchStructuresText(const RESEARCH &research)
{
	WzString names;
	for (uint16_t structure : missingResearchStructures(research))
	{
		if (!names.isEmpty())
		{
			names += ", ";
		}
		names += WzString::fromUtf8(getLocalizedStatsName(&asStructureStats[structure]));
	}
	return names;
}

WzString researchTopicName(size_t topic)
{
	return topic < asResearch.size() ? WzString::fromUtf8(getLocalizedStatsName(&asResearch[topic])) : WzString();
}

WzString formatResearchTime(uint64_t ms)
{
	const unsigned seconds = static_cast<unsigned>((ms + 999) / 1000);
	if (seconds < 3600)
	{
		return WzString::format("%u:%02u", seconds / 60, seconds % 60);
	}
	return WzString::format("%u:%02u:%02u", seconds / 3600, (seconds / 60) % 60, seconds % 60);
}

std::optional<size_t> findResearchTopic(const std::string &id)
{
	const WzString wanted = WzString::fromUtf8(id);
	for (size_t i = 0; i < asResearch.size(); ++i)
	{
		if (asResearch[i].id == wanted)
		{
			return i;
		}
	}
	return std::nullopt;
}

namespace
{

/// The topic a facility works on, including orders that are still on their way.
RESEARCH *currentTopic(const STRUCTURE *facility)
{
	const RESEARCH_FACILITY &research = facility->pFunctionality->researchFacility;
	RESEARCH *topic = research.statusPending == FACTORY_NOTHING_PENDING ? research.psSubject : research.psSubjectPending;
	if (topic != nullptr && IsResearchCompleted(&asPlayerResList[facility->player][topic->index]))
	{
		return nullptr;
	}
	return topic;
}

std::vector<STRUCTURE *> ownFacilities()
{
	std::vector<STRUCTURE *> facilities;
	if (auto *structures = interfaceStructList())
	{
		for (STRUCTURE *structure : *structures)
		{
			if (structure->pStructureType->type == REF_RESEARCH && structure->status == SS_BUILT && !structure->died && structure->pFunctionality != nullptr)
			{
				facilities.push_back(structure);
			}
		}
	}
	std::sort(facilities.begin(), facilities.end(), [](const STRUCTURE *a, const STRUCTURE *b) { return a->id < b->id; });
	return facilities;
}

uint32_t facilityRate(const STRUCTURE *facility)
{
	return static_cast<uint32_t>(std::max(getBuildingResearchPoints(facility), 0));
}

/// Percentage that a topic adds to the speed of research facilities
uint32_t researchSpeedBonus(const RESEARCH &research)
{
	uint32_t bonus = 0;
	if (research.results.is_array())
	{
		for (const auto &result : research.results)
		{
			if (result.is_object() && result.value("class", std::string()) == "Building" && result.value("parameter", std::string()) == "ResearchPoints"
			    && !result.contains("filterParameter"))
			{
				bonus += static_cast<uint32_t>(std::max(result.value("value", 0), 0));
			}
		}
	}
	return bonus;
}

struct SpeedUpgrades
{
	std::vector<size_t> topics;  // In the order they have to be researched
	uint32_t percent = 0;
};
std::optional<SpeedUpgrades> speedUpgrades;  // These never change during a game, and finding them means reading JSON.

const SpeedUpgrades &findSpeedUpgrades()
{
	if (!speedUpgrades.has_value())
	{
		speedUpgrades = SpeedUpgrades();
		for (size_t i = 0; i < asResearch.size(); ++i)
		{
			if (const uint32_t bonus = researchSpeedBonus(asResearch[i]))
			{
				speedUpgrades->topics.push_back(i);
				speedUpgrades->percent = std::max(speedUpgrades->percent, bonus);
			}
		}
		std::sort(speedUpgrades->topics.begin(), speedUpgrades->topics.end(), [](size_t a, size_t b) { return asResearch[a].id < asResearch[b].id; });
	}
	return *speedUpgrades;
}

/// Leaves topics to teammates who are already on them, unless we would be a good deal faster.
/// Everybody comes to the same answer about who should stop: the slower station, or else the higher player number.
void leaveToTeammates(ResearchSnapshot &snapshot)
{
	if (!bMultiPlayer || !alliancesSharedResearch(game.alliance))
	{
		return;
	}
	std::map<size_t, uint32_t> ownRates;
	for (const STRUCTURE *facility : ownFacilities())
	{
		if (const RESEARCH *topic = currentTopic(facility))
		{
			ownRates[topic->index] = facilityRate(facility);
		}
	}
	for (uint32_t player = 0; player < MAX_PLAYERS; ++player)
	{
		if (player == selectedPlayer || !aiCheckAlliances(selectedPlayer, player))
		{
			continue;
		}
		for (const STRUCTURE *facility : apsStructLists[player])
		{
			if (facility->pStructureType->type != REF_RESEARCH || facility->status != SS_BUILT || facility->pFunctionality == nullptr)
			{
				continue;
			}
			const RESEARCH_FACILITY &research = facility->pFunctionality->researchFacility;
			const uint32_t rate = facilityRate(facility);
			if (research.psSubject == nullptr || research.timeStartHold != 0 || rate == 0 || checkPowerRequest(facility) != -1)
			{
				continue;
			}
			const size_t index = research.psSubject->index;
			ResearchPath::Topic &topic = snapshot.topics[index];
			if (topic.completed)
			{
				continue;
			}
			const uint64_t theirMs = topic.remainingPoints * uint64_t(1000) / rate;
			const auto own = ownRates.find(index);
			bool theirs;
			if (own != ownRates.end())
			{
				theirs = rate != own->second ? rate > own->second : player < selectedPlayer;
			}
			else
			{
				const uint64_t ourMs = topic.remainingPoints * uint64_t(1000) / std::max(snapshot.pointsPerSecond, 1u);
				theirs = snapshot.pointsPerSecond * 3 < rate * 4 || theirMs < ourMs + 10000;
			}
			if (theirs)
			{
				topic.elsewhereMs = std::min(topic.elsewhereMs.value_or(theirMs), theirMs);
				snapshot.states[index] = TechState::InProgress;
			}
		}
	}
}

} // anonymous namespace

ResearchSnapshot readResearch()
{
	ResearchSnapshot snapshot;
	snapshot.topics.resize(asResearch.size());
	snapshot.states.resize(asResearch.size(), TechState::Locked);
	const bool havePlayer = selectedPlayer < MAX_PLAYERS && asPlayerResList[selectedPlayer].size() == asResearch.size();

	for (size_t i = 0; i < asResearch.size(); ++i)
	{
		const RESEARCH &research = asResearch[i];
		ResearchPath::Topic &topic = snapshot.topics[i];
		topic.prerequisites.assign(research.pPRList.begin(), research.pPRList.end());
		topic.remainingPoints = research.researchPoints;
		topic.power = research.researchPower;
		if (!havePlayer)
		{
			topic.unlocked = topic.prerequisites.empty();
			continue;
		}

		const PLAYER_RESEARCH &playerResearch = asPlayerResList[selectedPlayer][i];
		topic.completed = IsResearchCompleted(&playerResearch);
		topic.started = !topic.completed && IsResearchStartedPending(&playerResearch);
		topic.remainingPoints -= std::min<uint32_t>(topic.remainingPoints, playerResearch.currentPoints);
		if (playerResearch.currentPoints > 0)
		{
			topic.power = 0;  // Paid when the research started.
		}
		const bool disabled = IsResearchDisabled(&playerResearch);
		topic.unlocked = !disabled && (IsResearchPossible(&playerResearch) || topic.started || IsResearchCancelledPending(&playerResearch));
		topic.blocked = disabled || (!topic.unlocked && (topic.prerequisites.empty() || (!bMultiPlayer && research.keyTopic)));

		TechState &state = snapshot.states[i];
		if (topic.completed)
		{
			state = TechState::Researched;
		}
		else if (topic.started)
		{
			state = TechState::InProgress;
		}
		else if (topic.blocked)
		{
			state = TechState::Unavailable;
		}
		else if (researchAvailable(static_cast<int>(i), selectedPlayer, ModeQueue))
		{
			state = TechState::Ready;
		}
		else if (std::all_of(research.pPRList.begin(), research.pPRList.end(), [](UWORD prerequisite) {
			return IsResearchCompleted(&asPlayerResList[selectedPlayer][prerequisite]);
		}))
		{
			state = TechState::NeedsStructure;
		}
	}

	const SpeedUpgrades &upgrades = findSpeedUpgrades();
	snapshot.rateUpgrades = upgrades.topics;
	if (havePlayer)
	{
		const STRUCTURE_STATS *facilityStats = nullptr;
		for (const STRUCTURE *facility : ownFacilities())
		{
			snapshot.pointsPerSecond = std::max(snapshot.pointsPerSecond, facilityRate(facility));
			facilityStats = facility->pStructureType;
		}
		for (size_t i = 0; i < numStructureStats && facilityStats == nullptr; ++i)
		{
			if (asStructureStats[i].type == REF_RESEARCH)
			{
				facilityStats = &asStructureStats[i];
				snapshot.pointsPerSecond = facilityStats->upgrade[selectedPlayer].research + facilityStats->upgrade[selectedPlayer].moduleResearch;
			}
		}
		if (facilityStats != nullptr)
		{
			snapshot.pointsPerUpgrade = (facilityStats->base.research * upgrades.percent + 99) / 100;
		}
		leaveToTeammates(snapshot);
	}
	return snapshot;
}

ResearchPath::GoalPlan ResearchSnapshot::plan(const std::vector<size_t> &goals, size_t stations, bool fastest) const
{
	ResearchPath::GoalRequest request;
	request.goals = goals;
	request.stations = stations;
	request.pointsPerSecond = pointsPerSecond;
	request.pointsPerUpgrade = pointsPerUpgrade;
	request.rateUpgrades = rateUpgrades;
	request.fastest = fastest;
	return ResearchPath::planGoals(topics, request);
}

// MARK: - Automatic research

namespace AutoResearch
{

namespace
{

constexpr uint32_t UPDATE_INTERVAL_MS = 500;    // Game time
constexpr uint32_t CONTESTED_WAIT_MS = 1000;    // Game time
constexpr uint32_t RESERVE_POWER_MS = 60000;    // Game time
constexpr uint32_t SETTLE_MS = 3000;            // Real time
constexpr uint32_t RESEND_INTERVAL_MS = 30000;  // Real time

struct State
{
	std::vector<size_t> goals;         // As shown to the player
	bool fastest = true;
	std::vector<size_t> actingGoals;   // As used by the stations
	bool actingFastest = true;
	uint32_t changedAt = 0;
	std::set<uint32_t> stations;       // Structure ids
	std::map<uint32_t, size_t> picks;  // Topics that the player picked for stations, by structure id
	std::map<uint32_t, StationStatus> statuses;
	std::set<size_t> reportedMissing;  // Topics for which the player has been told that a building is missing
	uint32_t lastUpdate = 0;
	uint32_t lastSent = 0;
	bool sendNeeded = false;
	std::map<uint32_t, std::vector<size_t>> teammates;
	std::map<size_t, uint32_t> contested;  ///< Since when we wanted topics that a teammate may be about to start
	std::map<size_t, uint32_t> contestedCheap;  ///< The same for topics that are only picked because they are cheap
};
State state;

void tell(const WzString &text)
{
	addConsoleMessage(text.toUtf8().c_str(), DEFAULT_JUSTIFY, SYSTEM_MESSAGE);
}

void apply()
{
	if (state.goals != state.actingGoals)
	{
		state.sendNeeded = true;
	}
	state.actingGoals = state.goals;
	state.actingFastest = state.fastest;
}

void removeFinishedGoals()
{
	auto removeFrom = [](std::vector<size_t> &goals, bool report) {
		goals.erase(std::remove_if(goals.begin(), goals.end(), [report](size_t goal) {
			if (!IsResearchCompleted(&asPlayerResList[selectedPlayer][goal]))
			{
				return false;
			}
			if (report)
			{
				tell(WzString::format(_("Research goal reached: %s"), researchTopicName(goal).toUtf8().c_str()));
			}
			return true;
		}), goals.end());
	};
	const size_t before = state.actingGoals.size();
	removeFrom(state.actingGoals, true);
	removeFrom(state.goals, false);
	if (state.actingGoals.size() != before)
	{
		state.sendNeeded = true;
		if (state.actingGoals.empty() && autoCount() > 0)
		{
			tell(WzString::fromUtf8(_("All research goals are reached. Stations on auto now pick the cheapest research.")));
		}
	}
}

void start(STRUCTURE *facility, size_t topic)
{
	RESEARCH_FACILITY &research = facility->pFunctionality->researchFacility;
	debug(LOG_GUI, "%u: auto station %u starts %s", gameTime, facility->id, asResearch[topic].id.toUtf8().c_str());
	sendResearchStatus(facility, static_cast<uint32_t>(topic), selectedPlayer, true);  // Also cancels what it was doing.
	if (RESEARCH *previous = currentTopic(facility))
	{
		MakeResearchCancelledPending(&asPlayerResList[selectedPlayer][previous->index]);
	}
	MakeResearchStartedPending(&asPlayerResList[selectedPlayer][topic]);
	setStatusPendingStart(research, &asResearch[topic]);
}

const char *goalName(size_t goal)
{
	switch (goal)
	{
	case 0: return _("primary goal");
	case 1: return _("secondary goal");
	case 2: return _("third goal");
	case 3: return _("fourth goal");
	default: return _("fifth goal");
	}
}

/// Topics that teammates with a lower player number are after as well.
/// When a prerequisite finishes, both of us would start the next topic at once, and one would pay for nothing.
std::set<size_t> contestedTopics(const ResearchSnapshot &snapshot)
{
	std::set<size_t> contested;
	if (!bMultiPlayer || !alliancesSharedResearch(game.alliance))
	{
		return contested;
	}
	for (const auto &teammate : state.teammates)
	{
		if (teammate.first >= selectedPlayer || teammate.second.empty() || !aiCheckAlliances(selectedPlayer, teammate.first))
		{
			continue;
		}
		for (const auto &step : ResearchPath::findPath(snapshot.topics, teammate.second, false).steps)
		{
			contested.insert(step.topic);
		}
	}
	return contested;
}

/// Whether the station is still on the topic that the player picked for it. Forgets the pick otherwise.
bool hasPick(const STRUCTURE *facility)
{
	const auto pick = state.picks.find(facility->id);
	if (pick == state.picks.end())
	{
		return false;
	}
	const RESEARCH *topic = currentTopic(facility);
	if (topic == nullptr || topic->index != pick->second)
	{
		state.picks.erase(pick);
		return false;
	}
	return true;
}

/// Everything that could be started now and that nobody is on, the cheapest first.
std::vector<size_t> cheapestTopics(const ResearchSnapshot &snapshot)
{
	std::vector<size_t> ready;
	for (size_t i = 0; i < snapshot.topics.size(); ++i)
	{
		if (snapshot.states[i] == TechState::Ready && !snapshot.topics[i].elsewhereMs.has_value())
		{
			ready.push_back(i);
		}
	}
	std::stable_sort(ready.begin(), ready.end(), [&snapshot](size_t a, size_t b) {
		const auto &first = snapshot.topics[a], &second = snapshot.topics[b];
		return first.power != second.power ? first.power < second.power : first.remainingPoints < second.remainingPoints;
	});
	return ready;
}

/// Teammates would pick the same cheap topics at the same moment. The one with the lower number goes first.
bool letTeammatesStartFirst()
{
	for (uint32_t player = 0; bMultiPlayer && alliancesSharedResearch(game.alliance) && player < selectedPlayer; ++player)
	{
		if (isHumanPlayer(player) && aiCheckAlliances(selectedPlayer, player))
		{
			return true;
		}
	}
	return false;
}

/// Starts a cheap topic, or returns false if teammates still get the chance to start it first.
/// waitingSince collects the topics that are still waited for, to replace state.contestedCheap.
bool startCheapTopic(STRUCTURE *facility, size_t topic, bool letOthersStart, std::map<size_t, uint32_t> &waitingSince)
{
	if (letOthersStart)
	{
		const auto since = state.contestedCheap.find(topic);
		const uint32_t begin = since != state.contestedCheap.end() && since->second <= gameTime ? since->second : gameTime;
		if (gameTime - begin < CONTESTED_WAIT_MS)
		{
			waitingSince[topic] = begin;
			return false;
		}
	}
	start(facility, topic);
	return true;
}

/// Without goals, each station that has nothing to do starts the cheapest topic.
void updateWithoutGoals(const std::vector<STRUCTURE *> &stations, const std::vector<STRUCTURE *> &picked, const ResearchSnapshot &snapshot)
{
	const std::vector<size_t> ready = cheapestTopics(snapshot);
	const bool letOthersStart = letTeammatesStartFirst();

	// One at a time saves up, so that the cheapest one isn't held up by the others.
	int64_t power = getPowerForNewRequest(selectedPlayer, PowerPriority::Research);
	bool saving = std::any_of(picked.begin(), picked.end(), [](const STRUCTURE *facility) { return checkPowerRequest(facility) != -1; });
	for (const STRUCTURE *facility : stations)
	{
		if (const RESEARCH *topic = currentTopic(facility))
		{
			if (checkPowerRequest(facility) != -1)
			{
				saving = true;
			}
			else
			{
				power -= snapshot.topics[topic->index].power;  // About to be paid
			}
		}
	}

	std::map<size_t, uint32_t> contested;
	auto next = ready.begin();
	for (STRUCTURE *facility : stations)
	{
		StationStatus &status = state.statuses[facility->id];
		if (const RESEARCH *topic = currentTopic(facility))
		{
			if (snapshot.topics[topic->index].elsewhereMs.has_value())
			{
				cancelResearch(facility, ModeQueue);  // A teammate is on it
				continue;
			}
			status.text = WzString::format(_("%s. You have no research goals, so it picks the cheapest."), researchTopicName(topic->index).toUtf8().c_str());
			status.needsPower = checkPowerRequest(facility) != -1;
			continue;
		}
		status.waiting = true;
		if (next == ready.end())
		{
			status.text = WzString::fromUtf8(_("Nothing can be researched right now."));
			continue;
		}
		const size_t topic = *next;
		const int64_t cost = snapshot.topics[topic].power;
		if (saving && cost > 0)
		{
			status.needsPower = true;
			status.text = WzString::fromUtf8(_("Waiting for power. Another station is saving up first."));
			continue;
		}
		++next;
		if (!startCheapTopic(facility, topic, letOthersStart, contested))
		{
			continue;
		}
		saving = cost > power;
		power -= cost;
	}
	state.contestedCheap = contested;
}

/// Stations that have nothing to do for the goals start the cheapest topics, as long as there is power to spare.
/// That never holds up a goal: as soon as it needs them, they pause this work, which keeps its progress and isn't paid again.
/// Returns the stations that are still without work because of the power.
std::set<uint32_t> fillIdleStations(const std::vector<STRUCTURE *> &idle, const ResearchSnapshot &snapshot, const std::set<size_t> &keepAway, int64_t sparePower)
{
	std::set<uint32_t> needPower;
	std::map<size_t, uint32_t> contested;
	const bool letOthersStart = letTeammatesStartFirst();
	std::vector<size_t> ready = cheapestTopics(snapshot);
	ready.erase(std::remove_if(ready.begin(), ready.end(), [&keepAway](size_t topic) { return keepAway.count(topic) != 0; }), ready.end());
	auto next = ready.begin();
	for (STRUCTURE *facility : idle)
	{
		if (next == ready.end())
		{
			break;
		}
		const int64_t cost = snapshot.topics[*next].power;
		if (cost > 0 && cost > sparePower)
		{
			needPower.insert(facility->id);
			continue;
		}
		if (startCheapTopic(facility, *next, letOthersStart, contested))
		{
			sparePower -= cost;
		}
		++next;
	}
	state.contestedCheap = contested;
	return needPower;
}

void updateStations()
{
	std::vector<STRUCTURE *> stations, picked;
	ResearchSnapshot snapshot = readResearch();
	for (STRUCTURE *facility : ownFacilities())
	{
		const bool handPicked = hasPick(facility);
		if (handPicked)
		{
			picked.push_back(facility);
		}
		if (!handPicked && state.stations.count(facility->id) != 0)
		{
			stations.push_back(facility);
		}
		else if (const RESEARCH *topic = currentTopic(facility))
		{
			const uint64_t ms = snapshot.topics[topic->index].remainingPoints * uint64_t(1000) / std::max(facilityRate(facility), 1u);
			auto &elsewhere = snapshot.topics[topic->index].elsewhereMs;
			elsewhere = std::min(elsewhere.value_or(ms), ms);
		}
	}
	state.statuses.clear();
	for (STRUCTURE *facility : picked)
	{
		StationStatus &status = state.statuses[facility->id];
		status.text = WzString::format(_("%s, picked by you. Then it goes back to your goals."), researchTopicName(currentTopic(facility)->index).toUtf8().c_str());
		status.needsPower = checkPowerRequest(facility) != -1;
	}
	if (stations.empty())
	{
		return;
	}
	if (state.actingGoals.empty())
	{
		updateWithoutGoals(stations, picked, snapshot);
		return;
	}

	for (size_t i = 0; i < snapshot.topics.size(); ++i)
	{
		if (snapshot.states[i] == TechState::NeedsStructure)
		{
			snapshot.topics[i].blocked = true;
		}
	}
	const std::vector<size_t> &goals = state.actingGoals;
	const ResearchPath::GoalPlan plan = snapshot.plan(goals, stations.size(), state.actingFastest);

	// Work for a goal outranks extra upgrades and later goals.
	auto rankOf = [goalCount = goals.size()](int goal) { return goal == ResearchPath::NOT_A_GOAL ? goalCount : static_cast<size_t>(goal); };
	std::map<size_t, int> goalOf;
	std::vector<ResearchPath::StationJob> wanted, later;
	for (const auto &job : plan.jobs)
	{
		goalOf.emplace(job.topic, job.goal);
		(job.startMs == 0 ? wanted : later).push_back(job);
	}
	std::stable_sort(wanted.begin(), wanted.end(), [&rankOf](const ResearchPath::StationJob &a, const ResearchPath::StationJob &b) {
		return rankOf(a.goal) < rankOf(b.goal);
	});
	auto isWanted = [&wanted](size_t topic) {
		return std::find_if(wanted.begin(), wanted.end(), [topic](const ResearchPath::StationJob &job) { return job.topic == topic; });
	};

	struct Candidate
	{
		STRUCTURE *facility;
		size_t rank;  // Of its current work. The highest value gives way first.
		bool duplicate;
	};
	const std::set<size_t> contested = contestedTopics(snapshot);
	for (auto i = state.contested.begin(); i != state.contested.end();)
	{
		i = isWanted(i->first) == wanted.end() || i->second > gameTime ? state.contested.erase(i) : std::next(i);
	}

	constexpr size_t IDLE = SIZE_MAX, NOT_NEEDED = SIZE_MAX - 1;
	std::vector<Candidate> candidates;
	for (STRUCTURE *facility : stations)
	{
		const RESEARCH *topic = currentTopic(facility);
		if (topic == nullptr)
		{
			candidates.push_back({facility, IDLE, false});
			continue;
		}
		const auto found = isWanted(topic->index);
		if (found != wanted.end())
		{
			wanted.erase(found);
			continue;
		}
		const bool duplicate = snapshot.topics[topic->index].elsewhereMs.has_value();
		const auto goal = goalOf.find(topic->index);
		candidates.push_back({facility, duplicate || goal == goalOf.end() ? NOT_NEEDED : rankOf(goal->second), duplicate});
	}
	std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) {
		return a.rank != b.rank ? a.rank > b.rank : facilityRate(a.facility) > facilityRate(b.facility);  // The most important work goes to the fastest
	});

	// Only one station at a time saves up for a tech, in order of importance.
	// So the power is not spread over many techs, or spent on something cheap that matters less.
	int64_t power = getPowerForNewRequest(selectedPlayer, PowerPriority::Research);
	STRUCTURE *saving = nullptr;
	size_t savingRank = 0;
	for (STRUCTURE *facility : picked)
	{
		if (checkPowerRequest(facility) != -1)
		{
			saving = facility;  // What the player picked comes first.
		}
	}
	for (STRUCTURE *facility : stations)
	{
		const RESEARCH *topic = currentTopic(facility);
		const int64_t cost = topic != nullptr ? snapshot.topics[topic->index].power : 0;
		if (cost == 0)
		{
			continue;  // Paid already
		}
		if (checkPowerRequest(facility) == -1)
		{
			power -= cost;  // About to be paid
			continue;
		}
		const auto goal = goalOf.find(topic->index);
		const size_t rank = goal == goalOf.end() ? NOT_NEEDED : rankOf(goal->second);
		if (saving == nullptr || rank < savingRank)
		{
			saving = facility;
			savingRank = rank;
		}
	}
	bool shortOfPower = false;
	std::set<size_t> keepAway;            // Topics that aren't for filling idle time
	std::set<uint32_t> keptFree;          // Stations that are about to start work for a goal
	auto candidate = candidates.begin();
	for (const auto &job : wanted)
	{
		if (candidate == candidates.end() || candidate->rank <= rankOf(job.goal))
		{
			break;
		}
		const int64_t cost = snapshot.topics[job.topic].power;
		const size_t rank = rankOf(job.goal);
		keepAway.insert(job.topic);
		if (cost > 0 && saving != nullptr && savingRank <= rank)
		{
			shortOfPower = true;
			continue;
		}
		const bool isContested = contested.count(job.topic) != 0 || (!contested.empty() && job.goal == ResearchPath::NOT_A_GOAL);
		if (isContested && gameTime - state.contested.emplace(job.topic, gameTime).first->second < CONTESTED_WAIT_MS)
		{
			keptFree.insert(candidate->facility->id);
			++candidate;  // Keeps this station free for it
			continue;
		}
		if (saving != nullptr && cost > power && saving != candidate->facility)
		{
			// Nothing was paid yet, and it is first in the queue for power.
			const RESEARCH *topic = currentTopic(saving);
			power += topic != nullptr ? snapshot.topics[topic->index].power : 0;
			cancelResearch(saving, ModeQueue);
			saving = nullptr;
		}
		start(candidate->facility, job.topic);
		if (cost > power)
		{
			saving = candidate->facility;
			savingRank = rank;
		}
		power -= cost;
		++candidate;
	}
	for (; candidate != candidates.end(); ++candidate)
	{
		if (candidate->duplicate)
		{
			cancelResearch(candidate->facility, ModeQueue);
		}
	}

	// No station has to be idle while there is enough power for something else.
	std::vector<STRUCTURE *> idle;
	for (STRUCTURE *facility : stations)
	{
		if (currentTopic(facility) == nullptr && keptFree.count(facility->id) == 0)
		{
			idle.push_back(facility);
		}
	}
	for (const auto &job : later)
	{
		if (job.startMs < RESERVE_POWER_MS && keepAway.insert(job.topic).second)
		{
			power -= snapshot.topics[job.topic].power;  // The goals need it soon
		}
	}
	keepAway.insert(contested.begin(), contested.end());
	const std::set<uint32_t> needPower = fillIdleStations(idle, snapshot, keepAway, saving != nullptr ? 0 : power);

	// Tell the player about buildings that are needed to go on.
	WzString missing;
	std::vector<ResearchPath::Topic> &topics = snapshot.topics;
	for (size_t goal : goals)
	{
		for (size_t topic : ResearchPath::findPath(topics, {goal}, false).blockedTopics)
		{
			const WzString buildings = missingResearchStructuresText(asResearch[topic]);
			const WzString text = buildings.isEmpty() ? WzString::format(_("%s can't be researched in this game."), researchTopicName(topic).toUtf8().c_str())
			                                          : WzString::format(_("%s needs a building first: %s"), researchTopicName(topic).toUtf8().c_str(), buildings.toUtf8().c_str());
			missing = missing.isEmpty() ? text : missing;
			if (state.reportedMissing.insert(topic).second)
			{
				tell(WzString::format(_("Auto research: %s"), text.toUtf8().c_str()));
			}
		}
	}

	size_t next = 0;
	for (STRUCTURE *facility : stations)
	{
		StationStatus &status = state.statuses[facility->id];
		if (const RESEARCH *topic = currentTopic(facility))
		{
			const auto goal = goalOf.find(topic->index);
			status.goal = goal == goalOf.end() ? ResearchPath::NOT_A_GOAL : goal->second;
			const std::string name = researchTopicName(topic->index).toUtf8();
			status.text = status.goal != ResearchPath::NOT_A_GOAL
				? WzString::format(_("%s, for your %s: %s"), name.c_str(), goalName(status.goal), researchTopicName(goals[status.goal]).toUtf8().c_str())
				: goal != goalOf.end() ? WzString::format(_("%s, to speed up research"), name.c_str())
				: WzString::format(_("%s. There is nothing to do for your goals right now, so it picks cheap research."), name.c_str());
			if (checkPowerRequest(facility) != -1)
			{
				status.needsPower = true;
				status.text += "\n" + WzString::format(_("Saving up for it. It costs %u power."), snapshot.topics[topic->index].power);
			}
			continue;
		}
		status.waiting = true;
		if (shortOfPower)
		{
			status.needsPower = true;
			status.text = WzString::fromUtf8(_("Waiting for power. Another station is saving up first."));
		}
		else if (next < later.size())
		{
			const auto &job = later[next++];
			status.goal = job.goal;
			status.waitMs = job.startMs;
			status.text = WzString::format(_("Waiting. Next is %s, once the techs before it are finished."), researchTopicName(job.topic).toUtf8().c_str());
			if (needPower.count(facility->id) != 0)
			{
				status.text += " " + WzString::fromUtf8(_("There isn't enough power to spare for cheap research until then."));
			}
		}
		else if (!missing.isEmpty())
		{
			status.text = WzString::fromUtf8(_("Waiting.")) + " " + missing;
		}
		else if (needPower.count(facility->id) != 0)
		{
			status.needsPower = true;
			status.text = WzString::fromUtf8(_("Not needed for your goals, and there isn't enough power for cheap research."));
		}
		else
		{
			status.text = WzString::fromUtf8(_("Nothing can be researched right now."));
		}
	}
}

bool anyNeedsPlayer()
{
	const auto facilities = ownFacilities();
	return std::any_of(facilities.begin(), facilities.end(), [](const STRUCTURE *facility) { return currentTopic(facility) == nullptr && !findsOwnResearch(facility); });
}

bool canShareGoals()
{
	return bMultiPlayer && NetPlay.bComms && !NETisReplay();
}

void sendGoals()
{
	state.sendNeeded = false;
	state.lastSent = realTime;
	if (!canShareGoals())
	{
		return;
	}
	std::vector<uint8_t> bytes;  // Two for each goal
	for (size_t goal : state.actingGoals)
	{
		bytes.push_back(static_cast<uint8_t>(goal >> 8));
		bytes.push_back(static_cast<uint8_t>(goal & 0xff));
	}
	for (uint32_t player = 0; player < MAX_PLAYERS; ++player)
	{
		if (player == selectedPlayer || !isHumanPlayer(player) || !aiCheckAlliances(selectedPlayer, player))
		{
			continue;
		}
		if (auto w = NETbeginEncodeSecured(NETnetQueue(player), NET_RESEARCH_GOALS))
		{
			uint32_t sender = selectedPlayer;
			NETuint32_t(*w, sender);
			NETbytes(*w, bytes);
			NETend(*w);
		}
	}
}

} // anonymous namespace

void reset()
{
	state = State();
	speedUpgrades.reset();
}

const std::vector<size_t> &goals()
{
	return state.goals;
}

void setGoals(const std::vector<size_t> &goals)
{
	state.goals.clear();
	for (size_t goal : goals)
	{
		if (goal < asResearch.size() && state.goals.size() < MAX_GOALS && std::find(state.goals.begin(), state.goals.end(), goal) == state.goals.end())
		{
			state.goals.push_back(goal);
		}
	}
	state.changedAt = realTime;
}

bool fastestRoute()
{
	return state.fastest;
}

void setFastestRoute(bool fastest)
{
	state.fastest = fastest;
	state.changedAt = realTime;
}

void applyNow()
{
	apply();
	state.lastUpdate = 0;
}

bool isAuto(const STRUCTURE *facility)
{
	return facility != nullptr && facility->player == selectedPlayer && state.stations.count(facility->id) != 0;
}

void setAuto(const STRUCTURE *facility, bool enable)
{
	if (facility == nullptr || facility->player != selectedPlayer || selectedPlayer >= MAX_PLAYERS)
	{
		return;
	}
	const int prevState = intGetResearchState();
	state.picks.erase(facility->id);
	if (enable)
	{
		state.stations.insert(facility->id);
		applyNow();
	}
	else
	{
		state.stations.erase(facility->id);
		state.statuses.erase(facility->id);
	}
	intNotifyResearchButton(prevState);
}

void pickByHand(const STRUCTURE *facility, size_t topic)
{
	if (isAuto(facility))
	{
		state.picks[facility->id] = topic;
		state.lastUpdate = 0;
	}
}

void cancelledByHand(const STRUCTURE *facility)
{
	if (!isAuto(facility))
	{
		return;
	}
	if (hasPick(facility))
	{
		state.picks.erase(facility->id);
	}
	else
	{
		setAuto(facility, false);
	}
}

bool findsOwnResearch(const STRUCTURE *facility)
{
	return isAuto(facility);
}

size_t autoCount()
{
	const auto facilities = ownFacilities();
	return std::count_if(facilities.begin(), facilities.end(), [](const STRUCTURE *facility) { return isAuto(facility); });
}

std::vector<StationInfo> autoStations()
{
	std::vector<StationInfo> result;
	auto *structures = interfaceStructList();
	if (structures == nullptr || selectedPlayer >= MAX_PLAYERS)
	{
		return result;
	}
	const auto working = ownFacilities();
	uint32_t fastest = 0;
	for (const STRUCTURE *facility : working)
	{
		fastest = std::max(fastest, facilityRate(facility));
	}
	std::vector<const STRUCTURE *> facilities(structures->begin(), structures->end());
	facilities.erase(std::remove_if(facilities.begin(), facilities.end(), [&working](const STRUCTURE *structure) {
		return std::find(working.begin(), working.end(), structure) == working.end();
	}), facilities.end());
	std::reverse(facilities.begin(), facilities.end());  // As in the research menu
	for (size_t i = 0; i < facilities.size(); ++i)
	{
		if (!isAuto(facilities[i]))
		{
			continue;
		}
		StationInfo info;
		info.number = i + 1;
		if (const RESEARCH *topic = currentTopic(facilities[i]))
		{
			info.topic = topic->index;
		}
		info.needsPower = status(facilities[i]).needsPower;
		info.handPicked = state.picks.count(facilities[i]->id) != 0;
		info.slower = facilityRate(facilities[i]) < fastest;
		result.push_back(info);
	}
	return result;
}

StationStatus status(const STRUCTURE *facility)
{
	const auto found = facility != nullptr ? state.statuses.find(facility->id) : state.statuses.end();
	return found != state.statuses.end() ? found->second : StationStatus();
}

void update()
{
	if (selectedPlayer >= MAX_PLAYERS || NETisReplay() || (bMultiPlayer && NetPlay.players[selectedPlayer].isSpectator)
	    || asPlayerResList[selectedPlayer].size() != asResearch.size() || asResearch.empty())
	{
		return;
	}
	if (gameTime >= state.lastUpdate && gameTime - state.lastUpdate < UPDATE_INTERVAL_MS)
	{
		return;
	}
	state.lastUpdate = gameTime;
	const bool hadGoals = !state.goals.empty();
	removeFinishedGoals();
	if (hadGoals && state.goals.empty() && anyNeedsPlayer())
	{
		intNotifyResearchButton(0);
	}
	if ((state.goals != state.actingGoals || state.fastest != state.actingFastest) && realTime - state.changedAt >= SETTLE_MS)
	{
		apply();
	}
	if (state.sendNeeded || (!state.actingGoals.empty() && realTime - state.lastSent >= RESEND_INTERVAL_MS))
	{
		sendGoals();  // Again now and then, for teammates who became allies or rejoined later.
	}
	updateStations();
}

std::vector<GoalProgress> goalProgress()
{
	std::vector<GoalProgress> result;
	if (state.goals.empty() || selectedPlayer >= MAX_PLAYERS)
	{
		return result;
	}
	const ResearchSnapshot snapshot = readResearch();
	const size_t stations = std::min(autoCount(), MAX_GOALS);
	ResearchPath::GoalPlan plan;
	if (stations > 0)
	{
		plan = snapshot.plan(state.goals, stations, state.fastest);
	}
	for (size_t i = 0; i < state.goals.size(); ++i)
	{
		GoalProgress progress;
		progress.topic = state.goals[i];
		if (i < plan.goalMs.size())
		{
			progress.leftMs = plan.goalMs[i];
		}
		std::vector<bool> seen(asResearch.size(), false);
		std::vector<size_t> open = {progress.topic};
		seen[progress.topic] = true;
		uint64_t total = 0, left = 0;
		while (!open.empty())
		{
			const size_t topic = open.back();
			open.pop_back();
			total += asResearch[topic].researchPoints;
			left += snapshot.topics[topic].completed ? 0 : snapshot.topics[topic].remainingPoints;
			for (size_t prerequisite : snapshot.topics[topic].prerequisites)
			{
				if (!seen[prerequisite])
				{
					seen[prerequisite] = true;
					open.push_back(prerequisite);
				}
			}
		}
		progress.percent = total > 0 ? static_cast<unsigned>((total - std::min(left, total)) * 100 / total) : 0;
		for (const auto &status : state.statuses)
		{
			const int goal = status.second.goal;
			if (status.second.needsPower && goal >= 0 && static_cast<size_t>(goal) < state.actingGoals.size() && state.actingGoals[goal] == progress.topic)
			{
				progress.needsPower = true;
			}
		}
		result.push_back(progress);
	}
	return result;
}

std::vector<TeammateGoals> teammateGoals()
{
	std::vector<TeammateGoals> result;
	if (selectedPlayer >= MAX_PLAYERS)
	{
		return result;
	}
	for (const auto &teammate : state.teammates)
	{
		if (!teammate.second.empty() && teammate.first != selectedPlayer && aiCheckAlliances(selectedPlayer, teammate.first))
		{
			TeammateGoals goals;
			goals.player = teammate.first;
			goals.goals = teammate.second;
			result.push_back(goals);
		}
	}
	return result;
}

bool receiveTeamGoals(NETQUEUE queue)
{
	uint32_t sender = MAX_CONNECTED_PLAYERS;
	std::vector<uint8_t> bytes;
	auto r = NETbeginDecodeSecured(queue, NET_RESEARCH_GOALS);
	if (!r)
	{
		return false;
	}
	NETuint32_t(*r, sender);
	NETbytes(*r, bytes, MAX_GOALS * 2);
	NETend(*r);
	if (sender >= MAX_PLAYERS || whosResponsible(sender) != queue.index || selectedPlayer >= MAX_PLAYERS || !aiCheckAlliances(selectedPlayer, sender))
	{
		return false;
	}
	std::vector<size_t> goals;
	for (size_t i = 0; i + 1 < bytes.size() && goals.size() < MAX_GOALS; i += 2)
	{
		const size_t goal = static_cast<size_t>(bytes[i]) << 8 | bytes[i + 1];
		if (goal < asResearch.size())
		{
			goals.push_back(goal);
		}
	}
	state.teammates[sender] = goals;
	return true;
}

bool save(const char *fileName)
{
	nlohmann::json root = nlohmann::json::object();
	auto goals = nlohmann::json::array();
	for (size_t goal : state.goals)
	{
		goals.push_back(asResearch[goal].id.toUtf8());
	}
	root["player"] = selectedPlayer;
	root["goals"] = goals;
	root["fastest"] = state.fastest;
	root["stations"] = state.stations;
	auto picks = nlohmann::json::object();
	for (const auto &pick : state.picks)
	{
		picks[std::to_string(pick.first)] = asResearch[pick.second].id.toUtf8();
	}
	root["picks"] = picks;
	return saveJSONToFile(root, fileName);
}

bool load(const char *fileName)
{
	reset();
	if (!PHYSFS_exists(fileName))
	{
		return true;  // Saved by a version without automatic research
	}
	const auto root = parseJsonFile(fileName);
	if (!root.has_value() || !root->is_object())
	{
		return false;
	}
	try
	{
		if (root->value("player", MAX_PLAYERS) != selectedPlayer)
		{
			return true;  // The goals were somebody else's
		}
		std::vector<size_t> goals;
		for (const auto &id : root->value("goals", std::vector<std::string>()))
		{
			if (const auto topic = findResearchTopic(id))
			{
				goals.push_back(*topic);
			}
		}
		setGoals(goals);
		state.fastest = root->value("fastest", true);
		state.stations = root->value("stations", std::set<uint32_t>());
		for (const auto &pick : root->value("picks", std::map<std::string, std::string>()))
		{
			if (const auto topic = findResearchTopic(pick.second))
			{
				state.picks[static_cast<uint32_t>(std::stoul(pick.first))] = *topic;
			}
		}
	}
	catch (const std::exception &e)
	{
		debug(LOG_ERROR, "%s is invalid: %s", fileName, e.what());
		reset();
		return false;
	}
	apply();
	return true;
}

} // namespace AutoResearch
