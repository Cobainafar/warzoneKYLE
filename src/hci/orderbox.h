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
 *  A box with order buttons between the reticule and the middle console, for what is selected.
 *
 *  Anything that wants to show orders adds a provider. The first one that has something to show fills the box.
 */

#pragma once

#include "lib/widget/widget.h"

#include <functional>
#include <memory>
#include <vector>

struct OrderBoxButton
{
	uint16_t imageUp, imageDown;    ///< Of IntImages, the second one is for when it is lit
	const char *tip;
	bool lit;
	std::function<void ()> onClick; ///< Empty for a picture, or for a button that can't be used now
};
/// An empty group leaves its place in the row blank.
using OrderBoxGroup = std::vector<OrderBoxButton>;
using OrderBoxRow = std::vector<OrderBoxGroup>;
using OrderBoxRows = std::vector<OrderBoxRow>;

/// The function is called each frame. It returns no rows if it has nothing to show.
void addOrderBoxProvider(std::function<OrderBoxRows ()> provider);

/// The box is only shown while powerBar is.
std::shared_ptr<WIDGET> makeOrderBox(const std::shared_ptr<WIDGET> &powerBar);

/// The height on the screen where other things have to end to stay clear of the box, or bottom if it isn't in the way.
int aboveOrderBox(int bottom);
