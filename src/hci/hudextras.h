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
 *  Small additions to the in-game display: what gets power first, the switches for the sensor line and the range line, the orders of selected defences, and how far the research goals are.
 */

#pragma once

#include "lib/widget/widget.h"

#include <memory>

/// The power priority button is shown whenever powerBar is.
void addHudExtras(const std::shared_ptr<WIDGET> &parent, const std::shared_ptr<WIDGET> &powerBar);
