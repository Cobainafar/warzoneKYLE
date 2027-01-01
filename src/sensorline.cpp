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
 *  Lines around everything that the player's own units and structures can see, and can shoot at. See sensorline.h.
 */

#include "sensorline.h"

#include "lib/framework/math_ext.h"
#include "lib/framework/wzapp.h"
#include "lib/ivis_opengl/piefunc.h"
#include "lib/ivis_opengl/piepalette.h"

#include "display3d.h"
#include "map.h"
#include "multiplay.h"
#include "defenceorders.h"
#include "droid.h"
#include "objmem.h"
#include "projectile.h"
#include "structure.h"

#include <algorithm>
#include <vector>

bool showSensorLine = false;
bool showRangeLine = false;

namespace
{

constexpr int PARTS = 4;                      // Each stretch of a line is split up, to follow the ground.
constexpr float GLOW_ABOVE_GROUND = 14.f, LINE_ABOVE_GROUND = 26.f;
constexpr size_t SMALL_HOLE = 40;             // Tiles
constexpr float NO_RANGE = -100.f;            // Tiles

/// How a line looks
struct LineStyle
{
	unsigned updateMs;  ///< Real time
	int smoothing;
	float width;
	std::vector<float> glowWidths;
	PIELIGHT colour, glowColour;
};

struct Outline
{
	explicit Outline(LineStyle _style): style(std::move(_style)) {}

	LineStyle style;
	std::vector<float> field;  ///< For each tile, positive inside. The line is where it would be zero between the centres of the tiles.
	std::vector<bool> edgeTiles;
	std::vector<Vector3f> lineStrip, glowStrip;
	int fieldWidth = 0, fieldHeight = 0;
	unsigned lastUpdate = 0;
};

Outline sensorOutline({200, 6, 14.f, {30.f, 50.f, 75.f}, pal_RGBA(200, 255, 255, 230), pal_RGBA(70, 225, 255, 26)});
Outline rangeOutline({50, 1, 7.f, {}, pal_RGBA(255, 165, 61, 240), pal_RGBA(0, 0, 0, 0)});

Vector3f onGround(glm::vec2 pos, float above)
{
	const int x = clip<int>(static_cast<int>(pos.x), 0, world_coord(mapWidth) - 1), y = clip<int>(static_cast<int>(pos.y), 0, world_coord(mapHeight) - 1);
	const int height = std::max<int>(map_Height(x, y), map_WaterHeight(map_coord(x), map_coord(y)));
	return Vector3f(pos.x, height + above, -pos.y);
}

/// Where the line goes between the centres of two tiles next to each other
struct Crossing
{
	glm::vec2 pos = {0.f, 0.f};
	int next = -1;  ///< Another crossing. The seen side is on the left as you look from above, going there.
	bool hasPrevious = false;
	bool done = false;
};

/// Adds a band beside the points, towards the seen side.
void addBand(std::vector<Vector3f> &strip, const std::vector<glm::vec2> &points, const std::vector<glm::vec2> &aside, float width, float above)
{
	for (size_t i = 0; i < points.size(); ++i)
	{
		const Vector3f inner = onGround(points[i] + aside[i] * width, above), outer = onGround(points[i], above);
		if (i == 0)
		{
			strip.push_back(inner);  // The repeated points connect it to the previous band, without drawing anything between them.
		}
		strip.push_back(inner);
		strip.push_back(outer);
		if (i + 1 == points.size())
		{
			strip.push_back(outer);
		}
	}
}

/// Turns a chain of crossings into something smooth to draw.
void addLine(Outline &outline, std::vector<glm::vec2> points, bool closed)
{
	const size_t size = points.size();
	if (size < 3)
	{
		return;
	}
	const auto neighbours = [size, closed](size_t i) {
		return std::make_pair(i > 0 ? i - 1 : closed ? size - 1 : 0, i + 1 < size ? i + 1 : closed ? 0 : size - 1);
	};
	for (int round = 0; round < outline.style.smoothing; ++round)
	{
		const std::vector<glm::vec2> old = points;
		for (size_t i = 0; i < size; ++i)
		{
			const auto beside = neighbours(i);
			if (beside.first != i && beside.second != i)
			{
				points[i] = (old[beside.first] + old[i] * 2.f + old[beside.second]) / 4.f;
			}
		}
	}
	std::vector<glm::vec2> aside(size);
	for (size_t i = 0; i < size; ++i)
	{
		const auto beside = neighbours(i);
		const glm::vec2 along = points[beside.second] - points[beside.first];
		aside[i] = glm::vec2(along.y, -along.x) / std::max(glm::length(along), 1.f);
	}
	std::vector<glm::vec2> finePoints, fineAside;
	for (size_t i = 0; i < (closed ? size : size - 1); ++i)
	{
		const size_t j = (i + 1) % size;
		for (int part = 0; part < PARTS; ++part)
		{
			const float f = static_cast<float>(part) / PARTS;
			finePoints.push_back(points[i] + (points[j] - points[i]) * f);
			fineAside.push_back(aside[i] + (aside[j] - aside[i]) * f);
		}
	}
	finePoints.push_back(closed ? points.front() : points.back());
	fineAside.push_back(closed ? aside.front() : aside.back());
	addBand(outline.lineStrip, finePoints, fineAside, outline.style.width, LINE_ABOVE_GROUND);
	for (float width : outline.style.glowWidths)
	{
		addBand(outline.glowStrip, finePoints, fineAside, width, GLOW_ABOVE_GROUND);
	}
}

/// Small places that can't be seen, such as behind a rock, would only clutter the line.
void fillSmallHoles(std::vector<float> &coverage)
{
	std::vector<bool> visited(coverage.size(), false);
	std::vector<size_t> hole;
	for (int startY = scrollMinY; startY < scrollMaxY; ++startY)
		for (int startX = scrollMinX; startX < scrollMaxX; ++startX)
		{
			const size_t start = startX + startY * mapWidth;
			if (visited[start] || coverage[start] > 0)
			{
				continue;
			}
			hole.assign(1, start);
			visited[start] = true;
			for (size_t i = 0; i < hole.size(); ++i)
			{
				const int x = hole[i] % mapWidth, y = hole[i] / mapWidth;
				static const int dx[4] = {1, 0, -1, 0}, dy[4] = {0, 1, 0, -1};
				for (int d = 0; d < 4; ++d)
				{
					const int nx = x + dx[d], ny = y + dy[d];
					const size_t neighbour = nx + ny * mapWidth;
					if (nx >= scrollMinX && ny >= scrollMinY && nx < scrollMaxX && ny < scrollMaxY && !visited[neighbour] && coverage[neighbour] <= 0)
					{
						visited[neighbour] = true;
						hole.push_back(neighbour);
					}
				}
			}
			if (hole.size() <= SMALL_HOLE)
			{
				for (size_t tile : hole)
				{
					coverage[tile] = 4.5f;
				}
			}
		}
}

/// For each tile, how many of the 3x3 tiles around it are seen, less half of them
std::vector<float> findCoverage()
{
	const auto seen = [](int x, int y) -> int {
		// The edge of the map is no edge of what is seen.
		x = clip(x, scrollMinX + 1, scrollMaxX - 2);
		y = clip(y, scrollMinY + 1, scrollMaxY - 2);
		// Not hasSensorOnTile, which is also true for what allies see, and everywhere with a satellite uplink.
		return (mapTile(x, y)->sensorBits & (1 << selectedPlayer)) != 0 ? 1 : 0;
	};
	std::vector<float> coverage(static_cast<size_t>(mapWidth) * mapHeight, -4.5f);
	for (int y = scrollMinY; y < scrollMaxY; ++y)
		for (int x = scrollMinX; x < scrollMaxX; ++x)
		{
			int count = 0;
			for (int dy = -1; dy <= 1; ++dy)
				for (int dx = -1; dx <= 1; ++dx)
				{
					count += seen(x + dx, y + dy);
				}
			coverage[x + y * mapWidth] = count - 4.5f;
		}
	fillSmallHoles(coverage);
	return coverage;
}

int longestRange(const BASE_OBJECT *psObj)
{
	int longest = 0;
	for (unsigned i = 0; i < psObj->numWeaps; ++i)
	{
		if (psObj->asWeaps[i].nStat > 0)
		{
			const WEAPON_STATS *psStats = psObj->type == OBJ_DROID ? static_cast<const DROID *>(psObj)->getWeaponStats(i) : static_cast<const STRUCTURE *>(psObj)->getWeaponStats(i);
			longest = std::max<int>(longest, proj_GetLongRange(*psStats, psObj->player));
		}
	}
	return longest;
}

/// What the range line goes around: what is selected, or otherwise all defences except those that would hide the rest.
std::vector<const BASE_OBJECT *> findShooters()
{
	std::vector<const BASE_OBJECT *> shooters;
	for (const DROID *psDroid : apsDroidLists[selectedPlayer])
	{
		if (psDroid->selected && !psDroid->died && longestRange(psDroid) > 0)
		{
			shooters.push_back(psDroid);
		}
	}
	const auto addDefences = [&shooters](bool onlySelected) {
		for (const STRUCTURE *psStruct : apsStructLists[selectedPlayer])
		{
			if (canOrderDefence(psStruct) && longestRange(psStruct) > 0
			    && (onlySelected ? psStruct->selected : !defenceIsArtillery(psStruct) && defenceShootsGround(psStruct)))
			{
				shooters.push_back(psStruct);
			}
		}
	};
	addDefences(true);
	if (shooters.empty())
	{
		addDefences(false);
	}
	return shooters;
}

/// For each tile, how far it is inside the range of whatever reaches furthest beyond it, in tiles
std::vector<float> findRange()
{
	std::vector<float> field(static_cast<size_t>(mapWidth) * mapHeight, NO_RANGE);
	for (const BASE_OBJECT *psObj : findShooters())
	{
		const float range = static_cast<float>(longestRange(psObj)) / TILE_UNITS;
		const glm::vec2 pos = glm::vec2(psObj->pos.x, psObj->pos.y) / static_cast<float>(TILE_UNITS) - .5f;
		const int reach = static_cast<int>(range) + 3;  // The tiles just outside are needed as well, to find out where the line is.
		const int left = std::max<int>(static_cast<int>(pos.x) - reach, scrollMinX), right = std::min<int>(static_cast<int>(pos.x) + reach, scrollMaxX - 1);
		const int top = std::max<int>(static_cast<int>(pos.y) - reach, scrollMinY), bottom = std::min<int>(static_cast<int>(pos.y) + reach, scrollMaxY - 1);
		for (int y = top; y <= bottom; ++y)
			for (int x = left; x <= right; ++x)
			{
				float &value = field[x + y * mapWidth];
				value = std::max(value, range - glm::length(glm::vec2(x, y) - pos));
			}
	}
	return field;
}

void findLine(Outline &outline)
{
	const std::vector<float> &field = outline.field;
	std::vector<bool> &edgeTiles = outline.edgeTiles;
	outline.lineStrip.clear();
	outline.glowStrip.clear();
	edgeTiles.assign(field.size(), false);
	std::vector<Crossing> crossings(field.size() * 2);  // For each tile, towards the next one to the right, and the next one below.
	// Look at each square between the centres of four tiles, and find where the line enters and leaves it.
	for (int y = scrollMinY; y + 1 < scrollMaxY; ++y)
		for (int x = scrollMinX; x + 1 < scrollMaxX; ++x)
		{
			static const int dx[4] = {0, 1, 1, 0}, dy[4] = {0, 0, 1, 1};
			float value[4];
			int inside = 0;
			for (int i = 0; i < 4; ++i)
			{
				value[i] = field[x + dx[i] + (y + dy[i]) * mapWidth];
				inside += value[i] > 0;
			}
			if (inside == 0 || inside == 4)
			{
				continue;
			}
			int entries[2] = {-1, -1}, exits[2] = {-1, -1};
			int numEntries = 0, numExits = 0;
			for (int i = 0; i < 4; ++i)
			{
				if (value[i] > 0)
				{
					edgeTiles[x + dx[i] + (y + dy[i]) * mapWidth] = true;
				}
				const int j = (i + 1) % 4;
				if ((value[i] > 0) == (value[j] > 0))
				{
					continue;
				}
				const float part = value[i] / (value[i] - value[j]);
				const glm::vec2 from(x + dx[i] + .5f, y + dy[i] + .5f), to(x + dx[j] + .5f, y + dy[j] + .5f);
				const int id = (x + std::min(dx[i], dx[j]) + (y + std::min(dy[i], dy[j])) * mapWidth) * 2 + (dx[i] == dx[j] ? 1 : 0);
				crossings[id].pos = (from + (to - from) * part) * static_cast<float>(TILE_UNITS);
				(value[i] > 0 ? exits[numExits++] : entries[numEntries++]) = id;
			}
			const auto connect = [&crossings](int from, int to) {
				crossings[from].next = to;
				crossings[to].hasPrevious = true;
			};
			const bool crossed = numEntries == 2 && value[0] > 0;  // Two opposite corners are cut off one by one.
			for (int i = 0; i < numEntries; ++i)
			{
				connect(entries[crossed ? 1 - i : i], exits[i]);
			}
		}

	const auto follow = [&crossings, &outline](int start, bool closed) {
		std::vector<glm::vec2> points;
		for (int i = start; i >= 0 && !crossings[i].done; i = crossings[i].next)
		{
			crossings[i].done = true;
			points.push_back(crossings[i].pos);
		}
		addLine(outline, points, closed);
	};
	for (bool closed : {false, true})  // First those that start and end at the edge of the map, then all that go around something.
	{
		for (size_t i = 0; i < crossings.size(); ++i)
		{
			if (crossings[i].next >= 0 && !crossings[i].done && (closed || !crossings[i].hasPrevious))
			{
				follow(static_cast<int>(i), closed);
			}
		}
	}
}

void updateOutline(Outline &outline, bool shown, std::vector<float> (*findField)())
{
	if (!shown || selectedPlayer >= MAX_PLAYERS || mapWidth <= 0)
	{
		outline.field.clear();
		outline.edgeTiles.clear();
		outline.lineStrip.clear();
		outline.glowStrip.clear();
		return;
	}
	const bool sameMap = outline.fieldWidth == mapWidth && outline.fieldHeight == mapHeight && !outline.field.empty();
	if (sameMap && realTime - outline.lastUpdate < outline.style.updateMs)
	{
		return;
	}
	outline.lastUpdate = realTime;
	outline.fieldWidth = mapWidth;
	outline.fieldHeight = mapHeight;
	std::vector<float> field = findField();
	if (!sameMap || field != outline.field)
	{
		outline.field = std::move(field);
		findLine(outline);
	}
}

void drawOutline(const Outline &outline, const glm::mat4 &viewMatrix)
{
	pie_TransColouredTriangleStrip(outline.glowStrip, outline.style.glowColour, viewMatrix);
	pie_TransColouredTriangleStrip(outline.lineStrip, outline.style.colour, viewMatrix);
}

bool isOnTile(const Outline &outline, int x, int y)
{
	const size_t index = x + y * static_cast<size_t>(outline.fieldWidth);
	return index < outline.edgeTiles.size() && outline.edgeTiles[index];
}

} // anonymous namespace

void toggleSensorLine()
{
	showSensorLine = !showSensorLine;
}

void toggleRangeLine()
{
	showRangeLine = !showRangeLine;
}

void updateSensorLine()
{
	updateOutline(sensorOutline, showSensorLine, findCoverage);
	updateOutline(rangeOutline, showRangeLine, findRange);
}

void drawSensorLine(const glm::mat4 &viewMatrix)
{
	drawOutline(sensorOutline, viewMatrix);
	drawOutline(rangeOutline, viewMatrix);
}

bool sensorLineOnTile(int x, int y)
{
	return isOnTile(sensorOutline, x, y);
}

bool rangeLineOnTile(int x, int y)
{
	return isOnTile(rangeOutline, x, y);
}
