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
 *  Orders for defences: which enemies they pick by themselves, and which one the player told them to attack.
 *
 *  The three choices are followed in the order kind of unit, range, health. Everything here that changes the game is
 *  sent as GAME_DEFENCE_ORDERS first, so that it happens at the same time for all players.
 */

#pragma once

#include "lib/framework/frame.h"
#include "lib/netplay/nettypes.h"

#include <vector>

struct QUAD;
struct BASE_OBJECT;
struct STRUCTURE;
class WzConfig;

enum class DefenceChoice : uint8_t { Unit, Range, Health, Target };
constexpr uint8_t DEFENCE_TANKS = 1, DEFENCE_CYBORGS = 2, DEFENCE_AIRCRAFT = 3;
constexpr uint8_t DEFENCE_NEAREST = 1, DEFENCE_FURTHEST = 2;
constexpr uint8_t DEFENCE_MOST_DAMAGED = 1, DEFENCE_STRONGEST = 2;

/// Can it be told what to attack? That is any finished defence with a weapon or a sensor that picks targets, but not the laser satellite.
bool canOrderDefence(const STRUCTURE *psStruct);
/// Does the choice make sense for it? Aircraft only if it can shoot both those and what is on the ground.
bool defenceHasChoice(const STRUCTURE *psStruct, DefenceChoice choice, uint8_t value);
/// Can it hit anything that isn't flying? Also true for sensor towers, which find targets for artillery.
bool defenceShootsGround(const STRUCTURE *psStruct);
/// Does it have a weapon that fires over obstacles, at what sensors see?
bool defenceIsArtillery(const STRUCTURE *psStruct);

/// @name Selecting, only for the local player
/// @{
/// The selected defences, or none if units are selected too, because then the orders are for the units.
std::vector<STRUCTURE *> selectedDefences();
void selectDefence(STRUCTURE *psStruct, bool add);
/// All of the same type that are on the screen
void selectDefencesLike(const STRUCTURE *psStruct);
/// Adds those in the drag box, unless there are units in it.
void selectDefencesIn(const QUAD &box);
/// @}

/// Value 0 means no choice. Defences for which the choice makes no sense ignore it. Returns false if nothing was sent.
bool sendDefenceChoice(const std::vector<STRUCTURE *> &defences, DefenceChoice choice, uint8_t value);
/// Tells the selected defences to attack, or not to if all of them already have that order. Returns false if none are selected.
bool orderSelectedDefences(const BASE_OBJECT *psTarget);
void recvDefenceOrders(NETQUEUE queue);

/// The object that the structure was told to attack, if it still exists and is an enemy
BASE_OBJECT *defenceOrderedTarget(const STRUCTURE *psStruct);
/// Forgets a target that is gone. Has to be called each tick.
void updateDefenceOrders(STRUCTURE *psStruct);
/// Picks one of the candidates by the three choices. Returns nullptr if nothing was chosen, or if range and health leave it open;
/// then candidates are what is left to pick from in the usual way. The current target is kept if another one is hardly better.
BASE_OBJECT *pickByDefenceOrders(const STRUCTURE *psStruct, std::vector<BASE_OBJECT *> &candidates, const BASE_OBJECT *psCurrent, bool direct);

void saveDefenceOrders(WzConfig &ini, const STRUCTURE *psStruct);
void loadDefenceOrders(WzConfig &ini, STRUCTURE *psStruct);
