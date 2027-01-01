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
 *  A line around everything that the player's own units and structures can see, on the ground and on the minimap.
 *
 *  It follows what the game itself uses to decide what is seen, so hills, jammers and sensor upgrades count,
 *  but the satellite uplink doesn't.
 *
 *  The range line works the same way, and shows how far weapons reach: those of the selected units and defences, or
 *  if none are selected, those of all defences. Artillery and anti-aircraft sites only count when they are selected.
 *
 *  Only for display, nothing here changes the game.
 */

#pragma once

#include "lib/framework/frame.h"
#include "lib/framework/vector.h"

#include <glm/mat4x4.hpp>

extern bool showSensorLine, showRangeLine;  ///< Switched by the player, and remembered between games

void toggleSensorLine();
void toggleRangeLine();

/// For both lines. Has to be called each frame before the others, works out the line again a few times each second.
void updateSensorLine();

void drawSensorLine(const glm::mat4 &viewMatrix);

/// Is the tile on the line, on the inside of it?
bool sensorLineOnTile(int x, int y);
bool rangeLineOnTile(int x, int y);
