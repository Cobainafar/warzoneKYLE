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
 *  The player's research goals, and the research facilities that work toward them automatically.
 *
 *  All of this belongs to the local player only. Research is started with the same queued orders as
 *  a click in the research menu, so it needs no synchronised state and can't put a game out of sync.
 *  Teammates are only told what the goals are, so that they can choose to help.
 */

#pragma once

#include "lib/framework/frame.h"
#include "lib/framework/wzstring.h"
#include "lib/netplay/nettypes.h"
#include "researchpath.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct RESEARCH;
struct STRUCTURE;

enum class TechState
{
	Researched,
	InProgress,
	Ready,          ///< Can be researched right now
	NeedsStructure, ///< Everything is researched, but a building is missing
	Locked,         ///< Something else has to be researched first
	Unavailable     ///< Can't be researched in this game
};

/// What the selected player has researched, and how fast.
struct ResearchSnapshot
{
	std::vector<ResearchPath::Topic> topics;
	std::vector<TechState> states;
	uint32_t pointsPerSecond = 0;      ///< Of the fastest facility, or of a new one with a module if there is none yet
	uint32_t pointsPerUpgrade = 0;
	std::vector<size_t> rateUpgrades;

	ResearchPath::GoalPlan plan(const std::vector<size_t> &goals, size_t stations, bool fastest) const;
};

ResearchSnapshot readResearch();
std::vector<uint16_t> missingResearchStructures(const RESEARCH &research);  ///< Buildings needed before the topic can be started
WzString missingResearchStructuresText(const RESEARCH &research);
WzString researchTopicName(size_t topic);
WzString formatResearchTime(uint64_t ms);
std::optional<size_t> findResearchTopic(const std::string &id);

namespace AutoResearch
{

constexpr size_t MAX_GOALS = 5;

void reset();
void update();  ///< Called with each game state update

const std::vector<size_t> &goals();  ///< The most important first
void setGoals(const std::vector<size_t> &goals);
bool fastestRoute();
void setFastestRoute(bool fastest);
void applyNow();  ///< Changes are otherwise acted on after a few seconds, so that looking around in the tree doesn't disturb research.

bool isAuto(const STRUCTURE *facility);
void setAuto(const STRUCTURE *facility, bool enable);
void pickByHand(const STRUCTURE *facility, size_t topic);  ///< A facility on auto finishes this topic first, then goes back to the goals.
void cancelledByHand(const STRUCTURE *facility);  ///< Goes back to the goals if it was picked by hand, or else turns auto off.
bool findsOwnResearch(const STRUCTURE *facility);  ///< On auto, and there are goals. The player doesn't need to give it anything to do.
size_t autoCount();  ///< Working facilities on auto

struct StationStatus
{
	int goal = ResearchPath::NOT_A_GOAL;  ///< Index of the goal it works for
	bool waiting = false;
	bool needsPower = false;
	std::optional<uint64_t> waitMs;       ///< How long until it has something to do, if known
	WzString text;
};
StationStatus status(const STRUCTURE *facility);

struct StationInfo
{
	size_t number = 0;            ///< From the left in the research menu, starting at 1
	std::optional<size_t> topic;  ///< What it is researching
	bool needsPower = false;
	bool handPicked = false;      ///< The topic was picked by the player
	bool slower = false;          ///< Than the fastest one, mostly because it has no research module
};
std::vector<StationInfo> autoStations();

struct GoalProgress
{
	size_t topic = 0;
	unsigned percent = 0;            ///< Of all research on the way to it, including what is finished
	std::optional<uint64_t> leftMs;  ///< Unknown if no station is on auto, or it is out of reach
	bool needsPower = false;
};
std::vector<GoalProgress> goalProgress();

struct TeammateGoals
{
	uint32_t player = 0;
	std::vector<size_t> goals;
};
std::vector<TeammateGoals> teammateGoals();
bool receiveTeamGoals(NETQUEUE queue);

bool save(const char *fileName);
bool load(const char *fileName);

} // namespace AutoResearch
