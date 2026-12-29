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
 *  Works out the route to a research topic: everything that has to be researched first,
 *  in what order, and how long it takes with a given number of research facilities.
 *
 *  This is deliberately free of any game state or UI, so that the tech tree screen and
 *  anything that acts on research automatically share exactly the same logic. It only uses
 *  integer maths and index order for tie-breaks, so equal input gives equal output on every
 *  machine (needed if a result is ever used to drive synchronised game state).
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ResearchPath
{

struct Topic
{
	std::vector<size_t> prerequisites;  ///< Indexes of the topics which must be complete before this one can start
	uint32_t remainingPoints = 0;       ///< Research points still needed
	uint32_t power = 0;                 ///< Power still to be paid
	bool completed = false;
	bool started = false;               ///< Being researched right now
	bool unlocked = false;              ///< Can be researched whether or not its prerequisites are complete
	bool blocked = false;               ///< Can't be researched, even once its prerequisites are complete
};

struct Step
{
	size_t topic = 0;
	size_t stage = 0;     ///< Column in the tree: 0 has no listed prerequisites, and each topic comes after all of its own
	bool needed = false;  ///< Still has to be researched to reach the target
};

struct Path
{
	std::vector<Step> steps;           ///< Ordered by stage, so every topic comes after its prerequisites. The target is included.
	size_t neededCount = 0;            ///< Topics still to research, including the target
	uint64_t neededPoints = 0;
	uint64_t neededPower = 0;
	std::vector<size_t> blockedTopics; ///< Needed topics which can't be researched. The target is out of reach if there are any.

	bool reachable() const { return blockedTopics.empty(); }
};

/// Finds everything leading to the target.
/// With includeCompleted, the history behind completed topics is listed too (with needed == false).
Path findPath(const std::vector<Topic> &topics, size_t target, bool includeCompleted);

struct ScheduledTopic
{
	size_t topic = 0;
	size_t facility = 0;   ///< Index into the facility rates
	uint64_t startMs = 0;
	uint64_t endMs = 0;
};

struct Schedule
{
	std::vector<ScheduledTopic> topics;  ///< In start order
	uint64_t totalMs = 0;
	bool valid = false;                  ///< False if the target can't be reached, or no facility can do research
};

/// Shares the needed topics between facilities, always starting the topic with the longest chain of research
/// still behind it. This is a very good estimate of the fastest order, though not proven to be the best possible.
/// Research rates are in points per second. Waiting for power is not included.
Schedule schedulePath(const std::vector<Topic> &topics, const Path &path, const std::vector<uint32_t> &facilityRates);

} // namespace ResearchPath
