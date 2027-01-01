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
 *  A line around everything that the player's own units and structures can see. See sensorline.h.
 */

#include "sensorline.h"

#include "lib/framework/math_ext.h"
#include "lib/framework/wzapp.h"
#include "lib/ivis_opengl/piefunc.h"
#include "lib/ivis_opengl/piepalette.h"

#include "display3d.h"
#include "map.h"
#include "multiplay.h"

#include <algorithm>
#include <vector>

bool showSensorLine = false;

namespace
{

constexpr unsigned UPDATE_INTERVAL_MS = 200;  // Real time
constexpr int PARTS = 4;                      // Each stretch of the line is split up, to follow the ground.
constexpr float LINE_WIDTH = 14.f, GLOW_WIDTHS[] = {30.f, 50.f, 75.f}, GLOW_ABOVE_GROUND = 14.f, LINE_ABOVE_GROUND = 26.f;
constexpr int SMOOTHING = 6;
constexpr size_t SMALL_HOLE = 40;             // Tiles
const PIELIGHT LINE_COLOUR = pal_RGBA(200, 255, 255, 230), GLOW_COLOUR = pal_RGBA(70, 225, 255, 26);

std::vector<uint8_t> coverage;  // For each tile, how many of the 3x3 tiles around it are seen.
std::vector<bool> edgeTiles;
std::vector<Vector3f> lineStrip, glowStrip;
int coverageWidth = 0, coverageHeight = 0;
unsigned lastUpdate = 0;

constexpr int THRESHOLD = 9;  // In halves, so that no tile is exactly on the line.

bool isInside(int count)
{
	return count * 2 > THRESHOLD;
}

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
void addLine(std::vector<glm::vec2> points, bool closed)
{
	const size_t size = points.size();
	if (size < 3)
	{
		return;
	}
	const auto neighbours = [size, closed](size_t i) {
		return std::make_pair(i > 0 ? i - 1 : closed ? size - 1 : 0, i + 1 < size ? i + 1 : closed ? 0 : size - 1);
	};
	for (int round = 0; round < SMOOTHING; ++round)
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
	addBand(lineStrip, finePoints, fineAside, LINE_WIDTH, LINE_ABOVE_GROUND);
	for (float width : GLOW_WIDTHS)
	{
		addBand(glowStrip, finePoints, fineAside, width, GLOW_ABOVE_GROUND);
	}
}

/// Small places that can't be seen, such as behind a rock, would only clutter the line.
void fillSmallHoles()
{
	std::vector<bool> visited(coverage.size(), false);
	std::vector<size_t> hole;
	for (int startY = scrollMinY; startY < scrollMaxY; ++startY)
		for (int startX = scrollMinX; startX < scrollMaxX; ++startX)
		{
			const size_t start = startX + startY * mapWidth;
			if (visited[start] || isInside(coverage[start]))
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
					if (nx >= scrollMinX && ny >= scrollMinY && nx < scrollMaxX && ny < scrollMaxY && !visited[neighbour] && !isInside(coverage[neighbour]))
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
					coverage[tile] = 9;
				}
			}
		}
}

void findCoverage()
{
	coverageWidth = mapWidth;
	coverageHeight = mapHeight;
	const auto seen = [](int x, int y) -> int {
		// The edge of the map is no edge of what is seen.
		x = clip(x, scrollMinX + 1, scrollMaxX - 2);
		y = clip(y, scrollMinY + 1, scrollMaxY - 2);
		return hasSensorOnTile(mapTile(x, y), selectedPlayer) ? 1 : 0;
	};
	coverage.assign(static_cast<size_t>(mapWidth) * mapHeight, 0);
	for (int y = scrollMinY; y < scrollMaxY; ++y)
		for (int x = scrollMinX; x < scrollMaxX; ++x)
		{
			int count = 0;
			for (int dy = -1; dy <= 1; ++dy)
				for (int dx = -1; dx <= 1; ++dx)
				{
					count += seen(x + dx, y + dy);
				}
			coverage[x + y * mapWidth] = static_cast<uint8_t>(count);
		}
	fillSmallHoles();
}

void findLine()
{
	lineStrip.clear();
	glowStrip.clear();
	edgeTiles.assign(coverage.size(), false);
	std::vector<Crossing> crossings(coverage.size() * 2);  // For each tile, towards the next one to the right, and the next one below.
	// Look at each square between the centres of four tiles, and find where the line enters and leaves it.
	for (int y = scrollMinY; y + 1 < scrollMaxY; ++y)
		for (int x = scrollMinX; x + 1 < scrollMaxX; ++x)
		{
			static const int dx[4] = {0, 1, 1, 0}, dy[4] = {0, 0, 1, 1};
			int count[4];
			int inside = 0;
			for (int i = 0; i < 4; ++i)
			{
				count[i] = coverage[x + dx[i] + (y + dy[i]) * mapWidth];
				inside += isInside(count[i]);
			}
			if (inside == 0 || inside == 4)
			{
				continue;
			}
			int entries[2] = {-1, -1}, exits[2] = {-1, -1};
			int numEntries = 0, numExits = 0;
			for (int i = 0; i < 4; ++i)
			{
				if (isInside(count[i]))
				{
					edgeTiles[x + dx[i] + (y + dy[i]) * mapWidth] = true;
				}
				const int j = (i + 1) % 4;
				if (isInside(count[i]) == isInside(count[j]))
				{
					continue;
				}
				const float part = (THRESHOLD / 2.f - count[i]) / (count[j] - count[i]);
				const glm::vec2 from(x + dx[i] + .5f, y + dy[i] + .5f), to(x + dx[j] + .5f, y + dy[j] + .5f);
				const int id = (x + std::min(dx[i], dx[j]) + (y + std::min(dy[i], dy[j])) * mapWidth) * 2 + (dx[i] == dx[j] ? 1 : 0);
				crossings[id].pos = (from + (to - from) * part) * static_cast<float>(TILE_UNITS);
				(isInside(count[i]) ? exits[numExits++] : entries[numEntries++]) = id;
			}
			const auto connect = [&crossings](int from, int to) {
				crossings[from].next = to;
				crossings[to].hasPrevious = true;
			};
			const bool crossed = numEntries == 2 && isInside(count[0]);  // Two opposite corners are cut off one by one.
			for (int i = 0; i < numEntries; ++i)
			{
				connect(entries[crossed ? 1 - i : i], exits[i]);
			}
		}

	const auto follow = [&crossings](int start, bool closed) {
		std::vector<glm::vec2> points;
		for (int i = start; i >= 0 && !crossings[i].done; i = crossings[i].next)
		{
			crossings[i].done = true;
			points.push_back(crossings[i].pos);
		}
		addLine(points, closed);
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

bool isShown()
{
	return showSensorLine && selectedPlayer < MAX_PLAYERS && mapWidth > 0;
}

} // anonymous namespace

void toggleSensorLine()
{
	showSensorLine = !showSensorLine;
	lastUpdate = 0;
}

void updateSensorLine()
{
	if (!isShown())
	{
		coverage.clear();
		edgeTiles.clear();
		lineStrip.clear();
		glowStrip.clear();
		return;
	}
	if (realTime - lastUpdate < UPDATE_INTERVAL_MS && coverageWidth == mapWidth && coverageHeight == mapHeight && !coverage.empty())
	{
		return;
	}
	lastUpdate = realTime;
	const std::vector<uint8_t> before = coverage;
	findCoverage();
	if (coverage != before || edgeTiles.empty())
	{
		findLine();
	}
}

void drawSensorLine(const glm::mat4 &viewMatrix)
{
	pie_TransColouredTriangleStrip(glowStrip, GLOW_COLOUR, viewMatrix);
	pie_TransColouredTriangleStrip(lineStrip, LINE_COLOUR, viewMatrix);
}

bool sensorLineOnTile(int x, int y)
{
	const size_t index = x + y * static_cast<size_t>(coverageWidth);
	return index < edgeTiles.size() && edgeTiles[index];
}
