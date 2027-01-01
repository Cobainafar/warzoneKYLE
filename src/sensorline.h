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
 *  but the satellite uplink doesn't. Only for display, nothing here changes the game.
 */

#pragma once

#include "lib/framework/frame.h"
#include "lib/framework/vector.h"

#include <glm/mat4x4.hpp>

extern bool showSensorLine;  ///< Switched by the player, and remembered between games

void toggleSensorLine();

/// Has to be called each frame before the others, works out the line again a few times each second.
void updateSensorLine();

void drawSensorLine(const glm::mat4 &viewMatrix);

/// Is the tile on the line, on the inside of it?
bool sensorLineOnTile(int x, int y);
