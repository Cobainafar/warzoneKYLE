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
 *  The tech tree screen: search for a research topic, make it a goal, and see everything that leads to it.
 */

#pragma once

#include "lib/ivis_opengl/pietypes.h"

/// Opens the tech tree on top of the game, or closes it if it is already open.
void toggleTechTreeScreen();
void closeTechTreeScreen();
bool techTreeScreenIsOpen();

/// Each goal has its own colour. Negative numbers are for extra upgrades.
PIELIGHT researchGoalColour(int goal);
PIELIGHT researchGoalFill(int goal);
