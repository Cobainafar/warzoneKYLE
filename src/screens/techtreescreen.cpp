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
 *  The tech tree screen. The route to a topic is worked out in researchpath.cpp; this is only the display.
 */

#include "techtreescreen.h"
#include "../researchpath.h"

#include "lib/framework/frame.h"
#include "lib/framework/input.h"
#include "lib/framework/math_ext.h"
#include "lib/gamelib/gtime.h"
#include "lib/ivis_opengl/bitimage.h"
#include "lib/ivis_opengl/pieblitfunc.h"
#include "lib/ivis_opengl/piepalette.h"
#include "lib/ivis_opengl/screen.h"
#include "lib/widget/button.h"
#include "lib/widget/checkbox.h"
#include "lib/widget/editbox.h"
#include "lib/widget/form.h"
#include "lib/widget/label.h"
#include "lib/widget/paragraph.h"
#include "lib/widget/scrollablelist.h"
#include "lib/widget/widget.h"

#include "../console.h"
#include "../hci.h"
#include "../keybind.h"
#include "../hci/objects_stats.h"
#include "../intdisplay.h"
#include "../intimage.h"
#include "../loop.h"
#include "../messagedef.h"
#include "../mission.h"
#include "../multiplay.h"
#include "../objmem.h"
#include "../research.h"
#include "../stats.h"
#include "../structure.h"

#include <algorithm>
#include <array>
#include <limits>

struct TechTreeScreen;
static std::shared_ptr<TechTreeScreen> psCurrentTechTreeScreen;

// Remembered while the game is running, so that reopening the screen carries on where it was.
// The ID is used because indexes change if another game is loaded.
static WzString lastTargetId;
static bool lastShowResearched = false;

// MARK: - Reading the game state

enum class TechState
{
	Researched,
	InProgress,
	Ready,          ///< Can be researched right now
	NeedsStructure, ///< Everything is researched, but a building is missing
	Locked,         ///< Something else has to be researched first
	Unavailable     ///< Can't be researched in this game
};

struct TechTreeData
{
	std::vector<ResearchPath::Topic> topics;
	std::vector<TechState> states;
	std::vector<uint32_t> facilityRates;

	uint32_t bestRate() const
	{
		return facilityRates.empty() ? 0 : *std::max_element(facilityRates.begin(), facilityRates.end());
	}
};

static std::vector<UWORD> missingStructures(const RESEARCH &research)
{
	std::vector<UWORD> missing;
	if (selectedPlayer < MAX_PLAYERS)
	{
		std::copy_if(research.pStructList.begin(), research.pStructList.end(), std::back_inserter(missing), [](UWORD structure) {
			return !checkSpecificStructExists(structure, selectedPlayer);
		});
	}
	return missing;
}

static TechTreeData readTechTreeData()
{
	TechTreeData data;
	data.topics.resize(asResearch.size());
	data.states.resize(asResearch.size(), TechState::Locked);
	const bool havePlayer = selectedPlayer < MAX_PLAYERS && asPlayerResList[selectedPlayer].size() == asResearch.size();

	for (size_t i = 0; i < asResearch.size(); ++i)
	{
		const RESEARCH &research = asResearch[i];
		ResearchPath::Topic &topic = data.topics[i];
		topic.prerequisites.assign(research.pPRList.begin(), research.pPRList.end());
		topic.remainingPoints = research.researchPoints;
		topic.power = research.researchPower;
		if (!havePlayer)
		{
			topic.unlocked = topic.prerequisites.empty();
			continue;
		}

		const PLAYER_RESEARCH &playerResearch = asPlayerResList[selectedPlayer][i];
		topic.completed = IsResearchCompleted(&playerResearch);
		topic.started = !topic.completed && IsResearchStartedPending(&playerResearch);
		topic.remainingPoints -= std::min<uint32_t>(topic.remainingPoints, playerResearch.currentPoints);
		if (playerResearch.currentPoints > 0)
		{
			topic.power = 0;  // Paid when the research started.
		}
		const bool disabled = IsResearchDisabled(&playerResearch);
		topic.unlocked = !disabled && (IsResearchPossible(&playerResearch) || topic.started || IsResearchCancelledPending(&playerResearch));
		topic.blocked = disabled || (!topic.unlocked && (topic.prerequisites.empty() || (!bMultiPlayer && research.keyTopic)));

		TechState &state = data.states[i];
		if (topic.completed)
		{
			state = TechState::Researched;
		}
		else if (topic.started)
		{
			state = TechState::InProgress;
		}
		else if (topic.blocked)
		{
			state = TechState::Unavailable;
		}
		else if (researchAvailable(static_cast<int>(i), selectedPlayer, ModeQueue))
		{
			state = TechState::Ready;
		}
		else if (std::all_of(research.pPRList.begin(), research.pPRList.end(), [](UWORD prerequisite) {
			return IsResearchCompleted(&asPlayerResList[selectedPlayer][prerequisite]);
		}))
		{
			state = TechState::NeedsStructure;
		}
	}

	if (havePlayer)
	{
		for (const STRUCTURE *psStruct : apsStructLists[selectedPlayer])
		{
			if (psStruct->pStructureType->type == REF_RESEARCH && psStruct->status == SS_BUILT && !psStruct->died)
			{
				data.facilityRates.push_back(std::max(getBuildingResearchPoints(psStruct), 0));
			}
		}
	}
	return data;
}

static optional<size_t> findTopicById(const WzString &id)
{
	for (size_t i = 0; i < asResearch.size(); ++i)
	{
		if (asResearch[i].id == id)
		{
			return i;
		}
	}
	return nullopt;
}

static WzString topicName(size_t topic)
{
	return WzString::fromUtf8(getLocalizedStatsName(&asResearch[topic]));
}

static void appendToList(WzString &list, const WzString &item)
{
	if (!list.isEmpty())
	{
		list += ", ";
	}
	list += item;
}

/// Names of the parts and buildings which the research makes available
static WzString unlockedItems(const RESEARCH &research)
{
	WzString items;
	for (COMPONENT_STATS *psComponent : research.componentResults)
	{
		appendToList(items, WzString::fromUtf8(getLocalizedStatsName(psComponent)));
	}
	for (UWORD structure : research.pStructureResults)
	{
		appendToList(items, WzString::fromUtf8(getLocalizedStatsName(&asStructureStats[structure])));
	}
	return items;
}

static WzString describeTopic(const RESEARCH &research)
{
	WzString items = unlockedItems(research);
	if (!items.isEmpty())
	{
		return WzString::format(_("Unlocks: %s"), items.toUtf8().c_str());
	}
	WzString description;
	if (research.pViewData != nullptr)
	{
		for (const WzString &line : research.pViewData->textMsg)
		{
			if (!description.isEmpty())
			{
				description += " ";
			}
			description += line;
		}
	}
	return description;
}

static WzString missingStructureText(const RESEARCH &research)
{
	WzString names;
	for (UWORD structure : missingStructures(research))
	{
		appendToList(names, WzString::fromUtf8(getLocalizedStatsName(&asStructureStats[structure])));
	}
	return names.isEmpty() ? names : WzString::format(_("Needs building: %s"), names.toUtf8().c_str());
}

// MARK: - Display helpers

struct TechColours
{
	PIELIGHT fill;
	PIELIGHT border;
};

static TechColours techColours(TechState state)
{
	switch (state)
	{
	case TechState::Researched:     return {pal_RGBA(16, 62, 30, 255), pal_RGBA(80, 190, 100, 255)};
	case TechState::InProgress:     return {pal_RGBA(18, 48, 96, 255), pal_RGBA(100, 170, 255, 255)};
	case TechState::Ready:          return {pal_RGBA(92, 70, 8, 255), pal_RGBA(255, 205, 60, 255)};
	case TechState::NeedsStructure: return {pal_RGBA(88, 42, 8, 255), pal_RGBA(255, 140, 50, 255)};
	case TechState::Locked:         return {pal_RGBA(34, 34, 50, 255), pal_RGBA(125, 125, 150, 255)};
	case TechState::Unavailable:    return {pal_RGBA(66, 14, 14, 255), pal_RGBA(215, 70, 70, 255)};
	}
	return {WZCOL_BLACK, WZCOL_WHITE};
}

static const char *techStateName(TechState state)
{
	switch (state)
	{
	case TechState::Researched:     return _("Researched");
	case TechState::InProgress:     return _("In progress");
	case TechState::Ready:          return _("Ready now");
	case TechState::NeedsStructure: return _("Needs building");
	case TechState::Locked:         return _("Locked");
	case TechState::Unavailable:    return _("Not available");
	}
	return "";
}

static WzString formatResearchTime(uint64_t ms)
{
	const unsigned seconds = static_cast<unsigned>((ms + 999) / 1000);
	if (seconds < 3600)
	{
		return WzString::format("%u:%02u", seconds / 60, seconds % 60);
	}
	return WzString::format("%u:%02u:%02u", seconds / 3600, (seconds / 60) % 60, seconds % 60);
}

static void fillClipped(int x0, int y0, int x1, int y1, const WzRect &clipRect, PIELIGHT colour)
{
	x0 = std::max(x0, clipRect.left());
	y0 = std::max(y0, clipRect.top());
	x1 = std::min(x1, clipRect.right());
	y1 = std::min(y1, clipRect.bottom());
	if (x0 < x1 && y0 < y1)
	{
		pie_UniTransBoxFill(x0, y0, x1, y1, colour);
	}
}

static void frameClipped(int x0, int y0, int x1, int y1, int thickness, const WzRect &clipRect, PIELIGHT colour)
{
	fillClipped(x0, y0, x1, y0 + thickness, clipRect, colour);
	fillClipped(x0, y1 - thickness, x1, y1, clipRect, colour);
	fillClipped(x0, y0 + thickness, x0 + thickness, y1 - thickness, clipRect, colour);
	fillClipped(x1 - thickness, y0 + thickness, x1, y1 - thickness, clipRect, colour);
}

/// Adds the part of the line that is inside the rectangle (Liang-Barsky)
static void addClippedLine(std::vector<glm::ivec4> &lines, Vector2f from, Vector2f to, const WzRect &clipRect)
{
	const Vector2f delta = to - from;
	const std::array<std::pair<float, float>, 4> edges = {{
		{-delta.x, from.x - clipRect.left()},
		{delta.x, clipRect.right() - 1 - from.x},
		{-delta.y, from.y - clipRect.top()},
		{delta.y, clipRect.bottom() - 1 - from.y},
	}};
	float start = 0.f, end = 1.f;
	for (const auto &edge : edges)
	{
		if (edge.first == 0.f)
		{
			if (edge.second < 0.f)
			{
				return;
			}
			continue;
		}
		const float t = edge.second / edge.first;
		if (edge.first < 0.f)
		{
			start = std::max(start, t);
		}
		else
		{
			end = std::min(end, t);
		}
	}
	if (start < end)
	{
		lines.emplace_back(from.x + delta.x * start, from.y + delta.y * start, from.x + delta.x * end, from.y + delta.y * end);
	}
}

/// Splits the text over at most maxLines lines, shortening the last one if it doesn't fit
static std::vector<WzString> wrapText(const WzString &text, iV_fonts font, int maxWidth, size_t maxLines)
{
	std::vector<WzString> lines;
	WzString line;
	const auto words = text.split(" ");
	size_t next = 0;
	for (; next < words.size(); ++next)
	{
		const WzString longer = line.isEmpty() ? words[next] : line + " " + words[next];
		if (line.isEmpty() || static_cast<int>(iV_GetTextWidth(longer, font)) <= maxWidth)
		{
			line = longer;
			continue;
		}
		if (lines.size() + 1 == maxLines)
		{
			break;
		}
		lines.push_back(line);
		line = words[next];
	}
	bool shortened = next < words.size();
	while (!line.isEmpty() && static_cast<int>(iV_GetTextWidth(shortened ? line + "..." : line, font)) > maxWidth)
	{
		line.truncate(static_cast<int>(line.length()) - 1);
		shortened = true;
	}
	lines.push_back(shortened ? line + "..." : line);
	return lines;
}

static std::shared_ptr<W_BUTTON> makeTextButton(const char *text, const char *tip)
{
	auto button = std::make_shared<W_BUTTON>();
	button->FontID = font_regular;
	button->setString(WzString::fromUtf8(text));
	button->setTip(std::string(tip));
	button->displayFunction = [](WIDGET *psWidget, UDWORD xOffset, UDWORD yOffset) {
		auto psButton = static_cast<W_BUTTON *>(psWidget);
		const int x0 = psButton->x() + xOffset;
		const int y0 = psButton->y() + yOffset;
		const bool disabled = (psButton->getState() & WBUT_DISABLE) != 0;
		const bool highlight = !disabled && (psButton->getState() & (WBUT_HIGHLIGHT | WBUT_DOWN)) != 0;
		pie_UniTransBoxFill(x0, y0, x0 + psButton->width(), y0 + psButton->height(), highlight ? pal_RGBA(70, 80, 150, 255) : pal_RGBA(35, 40, 85, 255));
		iV_Box(x0, y0, x0 + psButton->width(), y0 + psButton->height(), pal_RGBA(160, 170, 220, disabled ? 60 : 200));
		static WzText text;  // Few of these buttons exist, and the texture is only remade when the text changes.
		text.setText(psButton->pText, psButton->FontID);
		text.render(x0 + (psButton->width() - text.width()) / 2, y0 + (psButton->height() - text.lineSize()) / 2 - text.aboveBase(),
		            disabled ? pal_RGBA(150, 150, 150, 255) : WZCOL_TEXT_BRIGHT);
	};
	return button;
}

/// The picture that is used for the topic in the research menu
class TechIcon : public DynamicIntFancyButton
{
public:
	void draw(RESEARCH &research, int drawX, int drawY, bool _highlighted)
	{
		highlighted = _highlighted;
		initDisplay();
		displayIMD(research.iconID != NO_RESEARCH_ICON ? AtlasImage(IntImages, research.iconID) : AtlasImage(), getResearchObjectImage(&research), drawX, drawY);
		if (research.subGroup != NO_RESEARCH_ICON)
		{
			iV_DrawImage(IntImages, research.subGroup, drawX + STAT_BUTWIDTH - 16, drawY + 3);
		}
	}
protected:
	bool isHighlighted() const override
	{
		return highlighted;
	}
private:
	bool highlighted = false;
};

// MARK: - The tree itself

/// Draws the route to one topic from left to right. Drag or use the mouse wheel to move around.
class TechTreeCanvas : public WIDGET
{
public:
	std::function<void (size_t topic)> onTopicClicked;

	void setPath(const ResearchPath::Path &path, const TechTreeData &data, size_t target, bool resetScroll);
	void clearPath();
	void updateTimes(const TechTreeData &data);

	std::string getTip() override;
	bool capturesMouseDrag(WIDGET_KEY key) override
	{
		return key == WKEY_PRIMARY;
	}
	std::shared_ptr<WIDGET> findMouseTargetRecursive(W_CONTEXT *psContext, WIDGET_KEY key, bool wasPressed) override;

protected:
	void clicked(W_CONTEXT *psContext, WIDGET_KEY key) override;
	void released(W_CONTEXT *psContext, WIDGET_KEY key) override;
	void mouseDragged(WIDGET_KEY key, W_CONTEXT *psStart, W_CONTEXT *psCurrent) override;
	void display(int xOffset, int yOffset) override;
	void geometryChanged() override
	{
		clampScroll();
	}

private:
	struct Node
	{
		size_t topic = 0;
		size_t stage = 0;
		TechState state = TechState::Locked;
		Vector2i position = {0, 0};
		std::vector<WzText> name;
		WzText status;
		TechIcon icon;
	};
	struct Link
	{
		size_t from = 0;                 ///< Index into nodes
		size_t to = 0;
		std::vector<Vector2f> points;
	};

	void layoutNodes(const TechTreeData &data);
	optional<size_t> nodeAtMouse() const;
	void drawNode(Node &node, const Vector2i &origin, const WzRect &clipRect, bool highlighted);
	void drawScrollBars(const WzRect &clipRect);
	void clampScroll();

	static constexpr int NODE_WIDTH = 204;
	static constexpr int NODE_HEIGHT = 56;
	static constexpr int COLUMN_GAP = 44;
	static constexpr int ROW_GAP = 12;
	static constexpr int LINK_ROW_HEIGHT = 10;
	static constexpr int MARGIN = 14;
	static constexpr int DRAG_THRESHOLD = 5;

	std::vector<std::unique_ptr<Node>> nodes;
	std::vector<Link> links;
	size_t targetTopic = 0;
	Vector2i contentSize = {0, 0};
	Vector2i scroll = {0, 0};
	Vector2i scrollAtDragStart = {0, 0};
	bool dragged = false;
	WzText hint;
};

void TechTreeCanvas::clearPath()
{
	nodes.clear();
	links.clear();
	contentSize = {0, 0};
	scroll = {0, 0};
}

void TechTreeCanvas::setPath(const ResearchPath::Path &path, const TechTreeData &data, size_t target, bool resetScroll)
{
	nodes.clear();
	links.clear();
	targetTopic = target;
	for (const auto &step : path.steps)
	{
		auto node = std::make_unique<Node>();
		node->topic = step.topic;
		node->stage = step.stage;
		node->state = data.states[step.topic];
		for (const auto &line : wrapText(topicName(step.topic), font_regular, NODE_WIDTH - STAT_BUTWIDTH - 16, 2))
		{
			node->name.emplace_back(line, font_regular);
		}
		nodes.push_back(std::move(node));
	}
	layoutNodes(data);
	updateTimes(data);

	if (resetScroll)
	{
		// Start at the first thing that can be done about it, which is what the player needs to know.
		int firstX = std::numeric_limits<int>::max();
		for (const auto &node : nodes)
		{
			if (node->state == TechState::Ready || node->state == TechState::InProgress || node->state == TechState::NeedsStructure)
			{
				firstX = std::min(firstX, node->position.x);
			}
		}
		if (firstX == std::numeric_limits<int>::max())
		{
			firstX = contentSize.x;  // Nothing left to do, so show the target.
		}
		scroll = {firstX - MARGIN, (contentSize.y - height()) / 2};
	}
	clampScroll();
}

void TechTreeCanvas::updateTimes(const TechTreeData &data)
{
	const uint64_t rate = data.bestRate();
	for (auto &node : nodes)
	{
		WzString text = WzString::fromUtf8(techStateName(node->state));
		if (rate > 0 && node->state != TechState::Researched && node->state != TechState::Unavailable)
		{
			const WzString time = formatResearchTime(data.topics[node->topic].remainingPoints * uint64_t(1000) / rate);
			text = node->state == TechState::Locked ? time : text + "  " + time;
		}
		if (node->status.getText() != text)
		{
			node->status.setText(text, font_small);
		}
	}
}

/// Places the topics in columns by stage, with each topic close to the ones it is linked to.
void TechTreeCanvas::layoutNodes(const TechTreeData &data)
{
	std::vector<size_t> nodeOfTopic(data.topics.size(), nodes.size());
	size_t columnCount = 0;
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		nodeOfTopic[nodes[i]->topic] = i;
		columnCount = std::max(columnCount, nodes[i]->stage + 1);
	}

	// Nodes are in stage order, so the ancestors of prerequisites are always known already.
	std::vector<std::vector<size_t>> prerequisites(nodes.size());
	std::vector<std::vector<bool>> ancestors(nodes.size(), std::vector<bool>(nodes.size(), false));
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		for (size_t topic : data.topics[nodes[i]->topic].prerequisites)
		{
			const size_t prerequisite = nodeOfTopic[topic];
			if (prerequisite == nodes.size())
			{
				continue;
			}
			prerequisites[i].push_back(prerequisite);
			ancestors[i][prerequisite] = true;
			for (size_t j = 0; j < nodes.size(); ++j)
			{
				if (ancestors[prerequisite][j])
				{
					ancestors[i][j] = true;
				}
			}
		}
	}

	// Each cell is a topic, or a place for a longer link to pass through a column.
	struct Cell
	{
		int height = 0;
		float y = 0.f;
		std::vector<size_t> before, after;
	};
	std::vector<Cell> cells(nodes.size());
	std::vector<std::vector<size_t>> columns(columnCount);
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		cells[i].height = NODE_HEIGHT;
		columns[nodes[i]->stage].push_back(i);
	}
	std::vector<std::vector<size_t>> linkCells;
	for (size_t to = 0; to < nodes.size(); ++to)
	{
		for (size_t from : prerequisites[to])
		{
			// Leave out links that already follow from the others, such as A to C when there is A to B to C.
			const bool redundant = std::any_of(prerequisites[to].begin(), prerequisites[to].end(), [&](size_t other) {
				return ancestors[other][from];
			});
			if (redundant)
			{
				continue;
			}
			std::vector<size_t> through = {from};
			for (size_t column = nodes[from]->stage + 1; column < nodes[to]->stage; ++column)
			{
				Cell cell;
				cell.height = LINK_ROW_HEIGHT;
				columns[column].push_back(cells.size());
				through.push_back(cells.size());
				cells.push_back(cell);
			}
			through.push_back(to);
			for (size_t i = 1; i < through.size(); ++i)
			{
				cells[through[i - 1]].after.push_back(through[i]);
				cells[through[i]].before.push_back(through[i - 1]);
			}
			Link link;
			link.from = from;
			link.to = to;
			links.push_back(link);
			linkCells.push_back(through);
		}
	}

	// Order each column by the average position of its neighbours, sweeping back and forth to untangle the links.
	std::vector<float> order(cells.size(), 0.f);
	auto updateOrder = [&](const std::vector<size_t> &column) {
		for (size_t i = 0; i < column.size(); ++i)
		{
			order[column[i]] = (i + 0.5f) / column.size();
		}
	};
	for (const auto &column : columns)
	{
		updateOrder(column);
	}
	auto average = [&](const std::vector<size_t> &neighbours, float fallback, const std::function<float (size_t)> &value) {
		if (neighbours.empty())
		{
			return fallback;
		}
		float sum = 0.f;
		for (size_t neighbour : neighbours)
		{
			sum += value(neighbour);
		}
		return sum / neighbours.size();
	};
	for (int sweep = 0; sweep < 12; ++sweep)
	{
		const bool forwards = sweep % 2 == 0;
		for (size_t i = 0; i < columns.size(); ++i)
		{
			auto &column = columns[forwards ? i : columns.size() - 1 - i];
			std::vector<std::pair<float, size_t>> wanted;
			for (size_t cell : column)
			{
				wanted.emplace_back(average(forwards ? cells[cell].before : cells[cell].after, order[cell], [&](size_t c) { return order[c]; }), cell);
			}
			std::stable_sort(wanted.begin(), wanted.end(), [](const std::pair<float, size_t> &a, const std::pair<float, size_t> &b) {
				return a.first < b.first;
			});
			for (size_t j = 0; j < column.size(); ++j)
			{
				column[j] = wanted[j].second;
			}
			updateOrder(column);
		}
	}

	// Move cells level with their neighbours, as far as the space between them allows. cell.y is the centre.
	auto spacing = [&](size_t above, size_t below) {
		return (cells[above].height + cells[below].height) / 2.f + ROW_GAP;
	};
	for (const auto &column : columns)
	{
		for (size_t j = 1; j < column.size(); ++j)
		{
			cells[column[j]].y = cells[column[j - 1]].y + spacing(column[j - 1], column[j]);
		}
	}
	for (int sweep = 0; sweep < 24; ++sweep)
	{
		for (size_t i = 0; i < columns.size(); ++i)
		{
			const auto &column = columns[sweep % 2 == 0 ? i : columns.size() - 1 - i];
			std::vector<float> down(column.size()), up(column.size());
			for (size_t j = 0; j < column.size(); ++j)
			{
				std::vector<size_t> neighbours = cells[column[j]].before;
				neighbours.insert(neighbours.end(), cells[column[j]].after.begin(), cells[column[j]].after.end());
				down[j] = up[j] = average(neighbours, cells[column[j]].y, [&](size_t c) { return cells[c].y; });
			}
			for (size_t j = 1; j < column.size(); ++j)
			{
				down[j] = std::max(down[j], down[j - 1] + spacing(column[j - 1], column[j]));
				const size_t k = column.size() - 1 - j;
				up[k] = std::min(up[k], up[k + 1] - spacing(column[k], column[k + 1]));
			}
			for (size_t j = 0; j < column.size(); ++j)
			{
				cells[column[j]].y = (down[j] + up[j]) / 2.f;
			}
		}
	}

	float top = std::numeric_limits<float>::max(), bottom = std::numeric_limits<float>::lowest();
	for (const auto &cell : cells)
	{
		top = std::min(top, cell.y - cell.height / 2.f);
		bottom = std::max(bottom, cell.y + cell.height / 2.f);
	}
	for (auto &cell : cells)
	{
		cell.y += MARGIN - top;
	}
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		nodes[i]->position = {MARGIN + static_cast<int>(nodes[i]->stage) * (NODE_WIDTH + COLUMN_GAP), static_cast<int>(cells[i].y) - NODE_HEIGHT / 2};
	}
	contentSize = {static_cast<int>(columnCount) * (NODE_WIDTH + COLUMN_GAP) - COLUMN_GAP + 2 * MARGIN, static_cast<int>(bottom - top) + 2 * MARGIN};
	for (size_t i = 0; i < links.size(); ++i)
	{
		for (size_t j = 0; j < linkCells[i].size(); ++j)
		{
			const float left = nodes[links[i].from]->position.x + static_cast<float>(j) * (NODE_WIDTH + COLUMN_GAP);
			if (j > 0)
			{
				links[i].points.emplace_back(left, cells[linkCells[i][j]].y);
			}
			if (j + 1 < linkCells[i].size())
			{
				links[i].points.emplace_back(left + NODE_WIDTH, cells[linkCells[i][j]].y);
			}
		}
	}
}

void TechTreeCanvas::clampScroll()
{
	// Content that is smaller than the view is centred vertically, but starts at the left.
	scroll.x = clip(scroll.x, 0, std::max(contentSize.x - width(), 0));
	scroll.y = contentSize.y <= height() ? (contentSize.y - height()) / 2 : clip(scroll.y, 0, contentSize.y - height());
}

optional<size_t> TechTreeCanvas::nodeAtMouse() const
{
	const int mx = mouseX() - screenPosX();
	const int my = mouseY() - screenPosY();
	if (mx < 0 || my < 0 || mx >= width() || my >= height())
	{
		return nullopt;
	}
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		const Vector2i position = nodes[i]->position - scroll;
		if (mx >= position.x && mx < position.x + NODE_WIDTH && my >= position.y && my < position.y + NODE_HEIGHT)
		{
			return i;
		}
	}
	return nullopt;
}

std::string TechTreeCanvas::getTip()
{
	const auto index = nodeAtMouse();
	if (!index.has_value() || dragged || nodes[*index]->topic >= asResearch.size())
	{
		return "";
	}
	const RESEARCH &research = asResearch[nodes[*index]->topic];
	WzString tip = topicName(nodes[*index]->topic) + "\n" + WzString::format(_("Cost: %u"), research.researchPower);
	const WzString items = unlockedItems(research);
	if (!items.isEmpty())
	{
		tip += "\n" + WzString::format(_("Unlocks: %s"), items.toUtf8().c_str());
	}
	const WzString missing = missingStructureText(research);
	if (!missing.isEmpty() && nodes[*index]->state != TechState::Researched)
	{
		tip += "\n" + missing;
	}
	return tip.toUtf8();
}

std::shared_ptr<WIDGET> TechTreeCanvas::findMouseTargetRecursive(W_CONTEXT *psContext, WIDGET_KEY key, bool wasPressed)
{
	if (key == WKEY_NONE)
	{
		// The route runs from left to right, so that is the way the wheel goes.
		scroll.x -= getMouseWheelSpeed().y * 60;
		scroll.x += getMouseWheelSpeed().x * 60;
		clampScroll();
	}
	return WIDGET::findMouseTargetRecursive(psContext, key, wasPressed);
}

void TechTreeCanvas::clicked(W_CONTEXT *, WIDGET_KEY)
{
	scrollAtDragStart = scroll;
	dragged = false;
}

void TechTreeCanvas::mouseDragged(WIDGET_KEY, W_CONTEXT *psStart, W_CONTEXT *psCurrent)
{
	const Vector2i moved(psCurrent->mx - psStart->mx, psCurrent->my - psStart->my);
	if (!dragged && std::max(std::abs(moved.x), std::abs(moved.y)) < DRAG_THRESHOLD)
	{
		return;
	}
	dragged = true;
	scroll = scrollAtDragStart - moved;
	clampScroll();
}

void TechTreeCanvas::released(W_CONTEXT *, WIDGET_KEY key)
{
	const bool wasDragged = dragged;
	dragged = false;
	const auto index = nodeAtMouse();
	if (key == WKEY_PRIMARY && !wasDragged && index.has_value() && onTopicClicked)
	{
		onTopicClicked(nodes[*index]->topic);
	}
}

void TechTreeCanvas::drawNode(Node &node, const Vector2i &origin, const WzRect &clipRect, bool highlighted)
{
	const int x0 = origin.x + node.position.x;
	const int y0 = origin.y + node.position.y;
	const int x1 = x0 + NODE_WIDTH;
	const int y1 = y0 + NODE_HEIGHT;
	if (x1 <= clipRect.left() || x0 >= clipRect.right() || y1 <= clipRect.top() || y0 >= clipRect.bottom())
	{
		return;
	}
	const TechColours colours = techColours(node.state);
	const bool isTarget = node.topic == targetTopic;
	fillClipped(x0, y0, x1, y1, clipRect, colours.fill);
	if (highlighted)
	{
		fillClipped(x0, y0, x1, y1, clipRect, pal_RGBA(255, 255, 255, 30));
	}
	frameClipped(x0, y0, x1, y1, isTarget ? 3 : 1, clipRect, isTarget ? WZCOL_WHITE : colours.border);

	const int iconX = x0 + 5;
	const int iconY = y0 + (NODE_HEIGHT - STAT_BUTHEIGHT) / 2;
	// Models can't be cut off at the edge, so they are only shown once there is room for all of it.
	if (iconX >= clipRect.left() && iconX + STAT_BUTWIDTH <= clipRect.right() && iconY >= clipRect.top() && iconY + STAT_BUTHEIGHT <= clipRect.bottom())
	{
		node.icon.draw(asResearch[node.topic], iconX, iconY, highlighted);
	}

	const int textX = iconX + STAT_BUTWIDTH + 6;
	int textHeight = node.status.lineSize();
	for (auto &line : node.name)
	{
		textHeight += line.lineSize();
	}
	int textY = y0 + (NODE_HEIGHT - textHeight) / 2;
	for (auto &line : node.name)
	{
		line.renderClipped(Vector2f(textX, textY - line.aboveBase()), WZCOL_TEXT_BRIGHT, clipRect);
		textY += line.lineSize();
	}
	node.status.renderClipped(Vector2f(textX, textY - node.status.aboveBase()), colours.border, clipRect);
}

void TechTreeCanvas::drawScrollBars(const WzRect &clipRect)
{
	const PIELIGHT colour = pal_RGBA(170, 180, 230, 160);
	if (contentSize.x > width())
	{
		const int size = std::max(width() * width() / contentSize.x, 20);
		const int start = clipRect.left() + (width() - size) * scroll.x / (contentSize.x - width());
		pie_UniTransBoxFill(start, clipRect.bottom() - 5, start + size, clipRect.bottom() - 1, colour);
	}
	if (contentSize.y > height())
	{
		const int size = std::max(height() * height() / contentSize.y, 20);
		const int start = clipRect.top() + (height() - size) * scroll.y / (contentSize.y - height());
		pie_UniTransBoxFill(clipRect.right() - 5, start, clipRect.right() - 1, start + size, colour);
	}
}

void TechTreeCanvas::display(int xOffset, int yOffset)
{
	const WzRect clipRect(x() + xOffset, y() + yOffset, width(), height());
	pie_UniTransBoxFill(clipRect.left(), clipRect.top(), clipRect.right(), clipRect.bottom(), pal_RGBA(0, 0, 0, 130));

	if (nodes.empty())
	{
		hint.setText(WzString::fromUtf8(_("Search on the left, then pick a tech to see how to get there.")), font_regular);
		hint.render(clipRect.left() + std::max((width() - hint.width()) / 2, 0), clipRect.top() + height() / 2, WZCOL_TEXT_MEDIUM);
		return;
	}

	const Vector2i origin = Vector2i(clipRect.left(), clipRect.top()) - scroll;
	const size_t noNode = std::numeric_limits<size_t>::max();
	const size_t hovered = isMouseOverWidget() && !dragged ? nodeAtMouse().value_or(noNode) : noNode;
	std::vector<glm::ivec4> normalLines, brightLines;
	for (const auto &link : links)
	{
		const bool bright = hovered != noNode && (link.from == hovered || link.to == hovered);
		for (size_t i = 1; i < link.points.size(); ++i)
		{
			for (int thickness = 0; thickness < 2; ++thickness)
			{
				const Vector2f offset(origin.x, origin.y + thickness);
				addClippedLine(bright ? brightLines : normalLines, link.points[i - 1] + offset, link.points[i] + offset, clipRect);
			}
		}
	}
	if (!normalLines.empty())
	{
		iV_Lines(normalLines, pal_RGBA(140, 145, 175, hovered != noNode ? 110 : 200));
	}
	if (!brightLines.empty())
	{
		iV_Lines(brightLines, WZCOL_WHITE);
	}
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		drawNode(*nodes[i], origin, clipRect, hovered == i);
	}
	drawScrollBars(clipRect);
}

// MARK: - Search results

class TechListButton : public W_BUTTON
{
public:
	TechListButton(size_t _topic, const std::shared_ptr<const TechTreeData> &_data)
		: topic(_topic)
		, data(_data)
	{
		FontID = font_regular;
		setString(topicName(topic));
		setGeometry(0, 0, 100, iV_GetTextLineSize(FontID) + 8);
	}

	std::string getTip() override
	{
		return (pText + "\n" + WzString::fromUtf8(techStateName(data->states[topic]))).toUtf8();
	}

	const size_t topic;
	bool selected = false;

protected:
	void run(W_CONTEXT *) override
	{
		text.tick();
	}

	void display(int xOffset, int yOffset) override
	{
		const int x0 = x() + xOffset;
		const int y0 = y() + yOffset;
		if (selected || (getState() & WBUT_HIGHLIGHT) != 0)
		{
			pie_UniTransBoxFill(x0, y0, x0 + width(), y0 + height(), selected ? pal_RGBA(60, 75, 160, 255) : pal_RGBA(255, 255, 255, 45));
		}
		const int markSize = 8;
		const int markY = y0 + (height() - markSize) / 2;
		pie_UniTransBoxFill(x0 + 6, markY, x0 + 6 + markSize, markY + markSize, techColours(data->states[topic]).border);

		text.setText(pText, FontID);
		const int textX = x0 + 6 + markSize + 7;
		const int available = width() - (textX - x0) - 4;
		const bool truncated = text->width() > available;
		const int shown = truncated ? available - iV_GetEllipsisWidth(FontID) - 2 : -1;
		const int textY = y0 + (height() - text->lineSize()) / 2 - text->aboveBase();
		const PIELIGHT colour = data->states[topic] == TechState::Unavailable ? pal_RGBA(160, 160, 160, 255) : WZCOL_TEXT_BRIGHT;
		text->render(textX, textY, colour, 0.f, shown);
		if (truncated)
		{
			iV_DrawEllipsis(FontID, Vector2f(textX + shown + 2, textY), colour);
		}
	}

private:
	std::shared_ptr<const TechTreeData> data;
	WzCachedText text;
};

// MARK: - The window

class TechTreeForm : public W_FORM
{
public:
	static std::shared_ptr<TechTreeForm> make(const std::function<void ()> &onClose);
	void focusSearch();

protected:
	void display(int xOffset, int yOffset) override;
	void run(W_CONTEXT *psContext) override;
	void geometryChanged() override;

private:
	void initialize(const std::function<void ()> &onClose);
	void updateResults();
	void selectTopic(size_t topic, bool addToHistory);
	void goBack();
	void refreshPath(bool resetScroll);
	void refreshSummary(const ResearchPath::Path &path);
	void refreshGameState();
	std::vector<size_t> searchTopics(const WzString &search) const;

	static constexpr int PADDING = 10;
	static constexpr int LIST_WIDTH = 230;
	static constexpr int TITLE_HEIGHT = 26;
	static constexpr int ROW_HEIGHT = 22;
	static constexpr uint32_t REFRESH_INTERVAL_MS = 500;

	std::shared_ptr<TechTreeData> data = std::make_shared<TechTreeData>();
	optional<size_t> target;
	std::vector<size_t> history;
	WzString shownSearch;
	uint32_t lastRefresh = 0;

	std::shared_ptr<W_LABEL> title;
	std::shared_ptr<W_BUTTON> closeButton;
	std::shared_ptr<W_EDITBOX> searchBox;
	std::shared_ptr<ScrollableListWidget> results;
	std::vector<std::shared_ptr<TechListButton>> resultButtons;
	std::shared_ptr<W_BUTTON> backButton;
	std::shared_ptr<W_LABEL> targetName;
	std::shared_ptr<W_LABEL> summary;
	std::shared_ptr<W_LABEL> description;
	std::shared_ptr<TechTreeCanvas> canvas;
	std::shared_ptr<WzCheckboxButton> showResearched;
	std::array<WzText, 6> legend;
};

std::shared_ptr<TechTreeForm> TechTreeForm::make(const std::function<void ()> &onClose)
{
	auto widget = std::make_shared<TechTreeForm>();
	widget->initialize(onClose);
	return widget;
}

void TechTreeForm::initialize(const std::function<void ()> &onClose)
{
	const std::weak_ptr<TechTreeForm> weakSelf = std::static_pointer_cast<TechTreeForm>(shared_from_this());
	*data = readTechTreeData();

	auto makeLabel = [this](iV_fonts font, PIELIGHT colour) {
		auto label = std::make_shared<W_LABEL>();
		label->setFont(font, colour);
		label->setCanTruncate(true);
		attach(label);
		return label;
	};
	title = makeLabel(font_medium_bold, WZCOL_YELLOW);
	title->setString(WzString::fromUtf8(_("Tech Tree")));

	attach(closeButton = makeTextButton("X", _("Close")));
	closeButton->addOnClickHandler([onClose](W_BUTTON &) {
		widgScheduleTask(onClose);
	});

	attach(searchBox = std::make_shared<W_EDITBOX>());
	searchBox->setBoxColours(WZCOL_MENU_BORDER, WZCOL_MENU_BORDER, WZCOL_MENU_BACKGROUND);
	searchBox->setMaxStringSize(60);
	searchBox->setPlaceholder(WzString::fromUtf8(_("Search, e.g. Scourge")));
	searchBox->setOnReturnHandler([weakSelf](W_EDITBOX &) {
		widgScheduleTask([weakSelf]() {
			auto self = weakSelf.lock();
			if (!self)
			{
				return;
			}
			self->updateResults();
			if (!self->resultButtons.empty())
			{
				self->selectTopic(self->resultButtons.front()->topic, true);
			}
		});
	});
	searchBox->setOnEscapeHandler([onClose](W_EDITBOX &) {
		widgScheduleTask(onClose);
	});

	attach(results = ScrollableListWidget::make());
	results->setBackgroundColor(pal_RGBA(0, 0, 0, 130));
	results->setPadding({2, 2, 2, 2});

	attach(backButton = makeTextButton(_("Back"), _("Go back to the tech you looked at before")));
	backButton->addOnClickHandler([weakSelf](W_BUTTON &) {
		widgScheduleTask([weakSelf]() {
			if (auto self = weakSelf.lock())
			{
				self->goBack();
			}
		});
	});

	targetName = makeLabel(font_medium_bold, WZCOL_TEXT_BRIGHT);
	summary = makeLabel(font_regular, WZCOL_YELLOW);
	description = makeLabel(font_regular, WZCOL_TEXT_MEDIUM);

	attach(canvas = std::make_shared<TechTreeCanvas>());
	canvas->onTopicClicked = [weakSelf](size_t topic) {
		widgScheduleTask([weakSelf, topic]() {
			if (auto self = weakSelf.lock())
			{
				self->selectTopic(topic, true);
			}
		});
	};

	attach(showResearched = std::make_shared<WzCheckboxButton>());
	showResearched->FontID = font_regular;
	showResearched->pText = WzString::fromUtf8(_("Show what I've already researched"));
	showResearched->setIsChecked(lastShowResearched);
	showResearched->addOnClickHandler([weakSelf](W_BUTTON &button) {
		lastShowResearched = !lastShowResearched;
		static_cast<WzCheckboxButton &>(button).setIsChecked(lastShowResearched);
		widgScheduleTask([weakSelf]() {
			if (auto self = weakSelf.lock())
			{
				self->refreshPath(true);
			}
		});
	});

	for (size_t i = 0; i < legend.size(); ++i)
	{
		legend[i].setText(WzString::fromUtf8(techStateName(static_cast<TechState>(i))), font_small);
	}

	updateResults();
	if (auto lastTarget = findTopicById(lastTargetId))
	{
		selectTopic(*lastTarget, false);
	}
	else
	{
		refreshPath(true);
	}
}

void TechTreeForm::focusSearch()
{
	W_CONTEXT context = W_CONTEXT::ZeroContext();
	context.mx = searchBox->screenPosX();
	context.my = searchBox->screenPosY();
	searchBox->simulateClick(&context, true);
}

void TechTreeForm::geometryChanged()
{
	if (!showResearched)
	{
		return;  // Not set up yet
	}
	const int rightX = PADDING + LIST_WIDTH + PADDING;
	const int rightWidth = std::max(width() - rightX - PADDING, 0);
	const int top = PADDING + TITLE_HEIGHT;
	const int backWidth = 60;

	title->setGeometry(PADDING, PADDING, LIST_WIDTH, TITLE_HEIGHT - 4);
	closeButton->setGeometry(width() - PADDING - 20, PADDING, 20, 20);
	searchBox->setGeometry(PADDING, top, LIST_WIDTH, ROW_HEIGHT);
	results->setGeometry(PADDING, top + ROW_HEIGHT + 4, LIST_WIDTH, std::max(height() - top - ROW_HEIGHT - 4 - PADDING, 0));

	targetName->setGeometry(rightX, PADDING, std::max(rightWidth - backWidth - 20 - 2 * PADDING, 0), TITLE_HEIGHT - 4);
	backButton->setGeometry(width() - PADDING - 20 - PADDING - backWidth, PADDING, backWidth, 20);
	summary->setGeometry(rightX, top, rightWidth, 18);
	description->setGeometry(rightX, top + 18, rightWidth, 18);
	const int canvasTop = top + 42;
	const int footerHeight = ROW_HEIGHT * 2;
	canvas->setGeometry(rightX, canvasTop, rightWidth, std::max(height() - canvasTop - footerHeight - PADDING, 0));
	const Vector2i checkboxSize = showResearched->calculateDesiredDimensions();
	showResearched->setGeometry(rightX, height() - PADDING - ROW_HEIGHT + 4, std::min(checkboxSize.x, rightWidth), checkboxSize.y);
}

void TechTreeForm::display(int xOffset, int yOffset)
{
	const int x0 = x() + xOffset;
	const int y0 = y() + yOffset;
	pie_UniTransBoxFill(x0 - 5, y0 - 5, x0 + width() + 5, y0 + height() + 5, pal_RGBA(0, 0, 0, 60));
	pie_UniTransBoxFill(x0, y0, x0 + width(), y0 + height(), pal_RGBA(10, 8, 30, 235));
	iV_Box(x0, y0, x0 + width(), y0 + height(), pal_RGBA(255, 255, 255, 150));

	// What the colours mean, below the tree
	int legendX = x0 + canvas->x();
	const int legendY = y0 + canvas->y() + canvas->height() + 6;
	for (size_t i = 0; i < legend.size(); ++i)
	{
		const TechColours colours = techColours(static_cast<TechState>(i));
		pie_UniTransBoxFill(legendX, legendY, legendX + 10, legendY + 10, colours.border);
		legend[i].render(legendX + 14, legendY + (10 - legend[i].lineSize()) / 2 - legend[i].aboveBase(), WZCOL_TEXT_MEDIUM);
		legendX += 14 + legend[i].width() + 14;
	}
}

void TechTreeForm::run(W_CONTEXT *)
{
	if (searchBox->getString() != shownSearch)
	{
		updateResults();
	}
	if (realTime - lastRefresh >= REFRESH_INTERVAL_MS)
	{
		lastRefresh = realTime;
		refreshGameState();
	}
}

/// Best matches first: the start of the name, then anywhere in the name, then what the topic unlocks.
std::vector<size_t> TechTreeForm::searchTopics(const WzString &search) const
{
	std::vector<WzString> words;
	for (const auto &word : search.toLower().split(" "))
	{
		if (!word.isEmpty())
		{
			words.push_back(word);
		}
	}
	const WzString wholeSearch = search.toLower().trimmed();
	auto containsAll = [&words](const WzString &text) {
		return std::all_of(words.begin(), words.end(), [&text](const WzString &word) { return text.contains(word); });
	};

	struct Match
	{
		int rank;
		std::string name;
		size_t topic;
	};
	std::vector<Match> matches;
	for (size_t i = 0; i < asResearch.size(); ++i)
	{
		const WzString name = topicName(i).toLower();
		int rank = 0;
		if (!words.empty())
		{
			if (name.startsWith(wholeSearch))
			{
				rank = 0;
			}
			else if (containsAll(name))
			{
				rank = 1;
			}
			else if (containsAll(name + " " + unlockedItems(asResearch[i]).toLower() + " " + asResearch[i].category.toLower()))
			{
				rank = 2;
			}
			else
			{
				continue;
			}
		}
		matches.push_back({rank, name.toUtf8(), i});
	}
	std::sort(matches.begin(), matches.end(), [](const Match &a, const Match &b) {
		return std::tie(a.rank, a.name, a.topic) < std::tie(b.rank, b.name, b.topic);
	});
	std::vector<size_t> topics;
	for (const auto &match : matches)
	{
		topics.push_back(match.topic);
	}
	return topics;
}

void TechTreeForm::updateResults()
{
	const std::weak_ptr<TechTreeForm> weakSelf = std::static_pointer_cast<TechTreeForm>(shared_from_this());
	shownSearch = searchBox->getString();
	results->clear();
	resultButtons.clear();
	for (size_t topic : searchTopics(shownSearch))
	{
		auto button = std::make_shared<TechListButton>(topic, data);
		button->selected = target == optional<size_t>(topic);
		button->addOnClickHandler([weakSelf, topic](W_BUTTON &) {
			widgScheduleTask([weakSelf, topic]() {
				if (auto self = weakSelf.lock())
				{
					self->selectTopic(topic, true);
				}
			});
		});
		results->addItem(button);
		resultButtons.push_back(button);
	}
	results->setScrollPosition(0);
}

void TechTreeForm::selectTopic(size_t topic, bool addToHistory)
{
	if (target == optional<size_t>(topic) || topic >= asResearch.size())
	{
		return;
	}
	if (addToHistory && target.has_value())
	{
		history.push_back(*target);
	}
	target = topic;
	lastTargetId = asResearch[topic].id;
	for (auto &button : resultButtons)
	{
		button->selected = button->topic == topic;
	}
	refreshPath(true);
}

void TechTreeForm::goBack()
{
	if (!history.empty())
	{
		const size_t previous = history.back();
		history.pop_back();
		selectTopic(previous, false);
	}
}

void TechTreeForm::refreshPath(bool resetScroll)
{
	backButton->setState(history.empty() ? WBUT_DISABLE : 0);
	if (!target.has_value())
	{
		canvas->clearPath();
		targetName->setString("");
		summary->setString("");
		description->setString("");
		return;
	}
	const RESEARCH &research = asResearch[*target];
	targetName->setString(topicName(*target));
	const WzString text = describeTopic(research);
	description->setString(text);
	description->setTip(text.toUtf8());

	const bool includeResearched = lastShowResearched || data->topics[*target].completed;
	const auto path = ResearchPath::findPath(data->topics, *target, includeResearched);
	canvas->setPath(path, *data, *target, resetScroll);
	refreshSummary(path);
}

void TechTreeForm::refreshSummary(const ResearchPath::Path &path)
{
	WzString text;
	if (data->topics[*target].completed)
	{
		text = WzString::fromUtf8(_("You have already researched this."));
	}
	else if (!path.reachable())
	{
		WzString names;
		for (size_t topic : path.blockedTopics)
		{
			appendToList(names, topicName(topic));
		}
		text = WzString::format(_("Out of reach: %s can't be researched in this game."), names.toUtf8().c_str());
	}
	else
	{
		text = WzString::format(ngettext("%u tech to go", "%u techs to go", static_cast<unsigned long>(path.neededCount)), static_cast<unsigned>(path.neededCount));
		text += ", " + WzString::format(_("%u power"), static_cast<unsigned>(path.neededPower));
		const auto schedule = ResearchPath::schedulePath(data->topics, path, data->facilityRates);
		text += ". ";
		if (schedule.valid)
		{
			const unsigned facilities = static_cast<unsigned>(data->facilityRates.size());
			text += WzString::format(ngettext("About %s with your %u research facility.", "About %s with your %u research facilities.", facilities),
			                         formatResearchTime(schedule.totalMs).toUtf8().c_str(), facilities);
		}
		else
		{
			text += WzString::fromUtf8(_("Build a research facility to start."));
		}
	}
	if (summary->getString() != text)
	{
		summary->setString(text);
	}
}

void TechTreeForm::refreshGameState()
{
	TechTreeData latest = readTechTreeData();
	const bool sizeChanged = latest.topics.size() != data->topics.size();
	const bool statesChanged = latest.states != data->states;
	*data = std::move(latest);  // The result buttons share this
	if (sizeChanged)
	{
		// Different research was loaded, so nothing that was shown is valid any more.
		history.clear();
		target.reset();
		updateResults();
		refreshPath(true);
	}
	else if (statesChanged)
	{
		refreshPath(false);
	}
	else if (target.has_value())
	{
		canvas->updateTimes(*data);
		refreshSummary(ResearchPath::findPath(data->topics, *target, false));
	}
}

// MARK: - Screen

/// Covers the whole screen. Hidden in multiplayer, where the game carries on and can still be controlled around the window.
class TechTreeRootForm : public W_CLICKFORM
{
public:
	TechTreeRootForm(W_FORMINIT const *init) : W_CLICKFORM(init) {}

	static std::shared_ptr<TechTreeRootForm> make(const std::function<void ()> &onClose)
	{
		W_FORMINIT init;
		init.id = 0;
		init.style = WFORM_PLAIN | WFORM_CLICKABLE;
		init.width = screenWidth - 1;
		init.height = screenHeight - 1;
		init.calcLayout = LAMBDA_CALCLAYOUT_SIMPLE({
			psWidget->setGeometry(0, 0, screenWidth, screenHeight);
		});
		auto widget = std::make_shared<TechTreeRootForm>(&init);
		widget->onClose = onClose;
		widget->attach(widget->form = TechTreeForm::make(onClose));
		widget->geometryChanged();
		return widget;
	}

	std::shared_ptr<TechTreeForm> form;

protected:
	void geometryChanged() override
	{
		if (form)
		{
			const int formWidth = std::min(width() - 20, 1200);
			const int formHeight = std::min(height() - 20, 760);
			form->setGeometry((width() - formWidth) / 2, (height() - formHeight) / 2, formWidth, formHeight);
		}
	}

	void clicked(W_CONTEXT *, WIDGET_KEY) override
	{
		widgScheduleTask(onClose);
	}

	void display(int, int) override
	{
		pie_UniTransBoxFill(0, 0, width(), height(), pal_RGBA(0, 0, 0, 80));
	}

	void run(W_CONTEXT *) override
	{
		if (keyPressed(KEY_ESC))
		{
			inputLoseFocus();
			widgScheduleTask(onClose);
		}
		else if (visible())
		{
			inputLoseFocus();  // Nothing behind this screen should get the input
		}
	}

private:
	std::function<void ()> onClose;
};

struct TechTreeScreen : public W_SCREEN
{
	static std::shared_ptr<TechTreeScreen> make()
	{
		auto screen = std::make_shared<TechTreeScreen>();
		screen->rootForm = TechTreeRootForm::make([]() { closeTechTreeScreen(); });
		screen->initialize(screen->rootForm);
		return screen;
	}

	~TechTreeScreen()
	{
		setFocus(nullptr);
	}

	void pauseGameIfPossible();
	void unpauseGame();

	std::shared_ptr<TechTreeRootForm> rootForm;

private:
	bool didStopGameTime = false;
	bool didSetPauseStates = false;
};

// Pausing works the same way as for the game guide.
void TechTreeScreen::pauseGameIfPossible()
{
	if (runningMultiplayer() || gameTimeIsStopped())
	{
		rootForm->hide();  // Doesn't hide the window in it, but lets clicks around it through
		return;
	}
	gameTimeStop();
	addConsoleMessage(_("PAUSED"), CENTRE_JUSTIFY, SYSTEM_MESSAGE, false, MAX_CONSOLE_MESSAGE_DURATION);
	didStopGameTime = true;
	if (!gamePaused())
	{
		setGamePauseStatus(true);
		setConsolePause(true);
		setScriptPause(true);
		setAudioPause(true);
		setScrollPause(true);
		didSetPauseStates = true;
	}
}

void TechTreeScreen::unpauseGame()
{
	if (didStopGameTime && !runningMultiplayer() && gameTimeIsStopped())
	{
		clearActiveConsole();
		gameTimeStart();
		resetMissionWidgets();
	}
	didStopGameTime = false;
	if (didSetPauseStates)
	{
		setGamePauseStatus(false);
		setConsolePause(false);
		setScriptPause(false);
		setAudioPause(false);
		setScrollPause(false);
		didSetPauseStates = false;
	}
}

void toggleTechTreeScreen()
{
	if (psCurrentTechTreeScreen)
	{
		closeTechTreeScreen();
		return;
	}
	if (asResearch.empty())
	{
		return;
	}
	psCurrentTechTreeScreen = TechTreeScreen::make();
	widgRegisterOverlayScreenOnTopOfScreen(psCurrentTechTreeScreen, psWScreen);
	psCurrentTechTreeScreen->pauseGameIfPossible();
	psCurrentTechTreeScreen->rootForm->form->focusSearch();
}

void closeTechTreeScreen()
{
	if (!psCurrentTechTreeScreen)
	{
		return;
	}
	auto screen = std::move(psCurrentTechTreeScreen);
	psCurrentTechTreeScreen.reset();
	screen->setFocus(nullptr);
	widgRemoveOverlayScreen(screen);
	screen->unpauseGame();
}
