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
 *  The tech tree screen. The route to a topic is worked out in researchpath.cpp, and the goals are
 *  kept in autoresearch.cpp; this is only the display.
 */

#include "techtreescreen.h"
#include "../autoresearch.h"
#include "../researchpath.h"

#include "lib/framework/frame.h"
#include "lib/framework/input.h"
#include "lib/framework/math_ext.h"
#include "lib/framework/physfs_ext.h"
#include "lib/gamelib/gtime.h"
#include "lib/ivis_opengl/bitimage.h"
#include "lib/ivis_opengl/pieblitfunc.h"
#include "lib/ivis_opengl/piepalette.h"
#include "lib/ivis_opengl/screen.h"
#include "lib/netplay/netplay.h"
#include "lib/widget/button.h"
#include "lib/widget/checkbox.h"
#include "lib/widget/editbox.h"
#include "lib/widget/form.h"
#include "lib/widget/label.h"
#include "lib/widget/scrollablelist.h"
#include "lib/widget/widget.h"

#include "../console.h"
#include "../game.h"
#include "../hci.h"
#include "../hci/objects_stats.h"
#include "../intdisplay.h"
#include "../intimage.h"
#include "../keybind.h"
#include "../loop.h"
#include "../messagedef.h"
#include "../mission.h"
#include "../multiplay.h"
#include "../research.h"
#include "../stats.h"
#include "../structure.h"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <set>

struct TechTreeScreen;
static std::shared_ptr<TechTreeScreen> psCurrentTechTreeScreen;

enum class TechTreeView
{
	Tree,
	Steps,
	Stations
};

// MARK: - Settings

/// What the screen remembers. Favourites and the view are also kept between games.
struct TechTreeSettings
{
	bool loaded = false;
	std::set<std::string> favourites;  // By ID, because these are for every game
	TechTreeView view = TechTreeView::Steps;
	size_t stations = 5;
	bool showResearched = false;
	bool favouritesTab = false;
};
static TechTreeSettings settings;
static const char *const SETTINGS_FILE = "techtree.json";

static void loadSettings()
{
	if (settings.loaded)
	{
		return;
	}
	settings.loaded = true;
	if (!PHYSFS_exists(SETTINGS_FILE))
	{
		return;
	}
	const auto root = parseJsonFile(SETTINGS_FILE);
	if (!root.has_value() || !root->is_object())
	{
		return;
	}
	try
	{
		settings.favourites = root->value("favourites", std::set<std::string>());
		settings.view = static_cast<TechTreeView>(clip(root->value("view", static_cast<int>(settings.view)), 0, 2));
	}
	catch (const std::exception &e)
	{
		debug(LOG_ERROR, "%s is invalid: %s", SETTINGS_FILE, e.what());
	}
}

static void saveSettings()
{
	nlohmann::json root = nlohmann::json::object();
	root["favourites"] = settings.favourites;
	root["view"] = static_cast<int>(settings.view);
	saveJSONToFile(root, SETTINGS_FILE);
}

static bool isFavourite(size_t topic)
{
	return settings.favourites.count(asResearch[topic].id.toUtf8()) != 0;
}

static void toggleFavourite(size_t topic)
{
	const std::string id = asResearch[topic].id.toUtf8();
	if (settings.favourites.erase(id) == 0)
	{
		settings.favourites.insert(id);
	}
	saveSettings();
}

// MARK: - Descriptions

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
	auto add = [&](const BASE_STATS *psStats) {
		const WzString name = WzString::fromUtf8(getLocalizedStatsName(psStats));
		if (!name.startsWith("*"))  // Internal parts which players never see by name, such as the weapon of a cyborg
		{
			appendToList(items, name);
		}
	};
	for (const COMPONENT_STATS *psComponent : research.componentResults)
	{
		add(psComponent);
	}
	for (UWORD structure : research.pStructureResults)
	{
		add(&asStructureStats[structure]);
	}
	return items;
}

static WzString describeTopic(const RESEARCH &research)
{
	const WzString items = unlockedItems(research);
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

/// Everything the views need, for the goals and settings of the moment.
struct TechTreeData
{
	ResearchSnapshot research;
	std::vector<size_t> goals;       ///< Or the one topic that is being looked at
	ResearchPath::GoalPlan plan;
	std::set<size_t> extras;         ///< Upgrades that are only there for speed
	std::vector<AutoResearch::StationInfo> autoStations;  ///< When the plan is what they are doing. Column i of the plan is station i.
	size_t stations = 1;
	bool whole = false;

	int goalIndex(size_t topic) const
	{
		const auto found = std::find(goals.begin(), goals.end(), topic);
		return found == goals.end() ? -1 : static_cast<int>(found - goals.begin());
	}

	uint64_t researchMs(size_t topic) const
	{
		return research.topics[topic].remainingPoints * uint64_t(1000) / std::max(research.pointsPerSecond, 1u);
	}
};

static std::string topicTip(size_t topic, const TechTreeData &data)
{
	const RESEARCH &research = asResearch[topic];
	WzString tip = researchTopicName(topic) + "\n" + WzString::format(_("Cost: %u"), research.researchPower);
	const WzString items = unlockedItems(research);
	if (!items.isEmpty())
	{
		tip += "\n" + WzString::format(_("Unlocks: %s"), items.toUtf8().c_str());
	}
	if (data.research.states[topic] == TechState::NeedsStructure)
	{
		tip += "\n" + WzString::format(_("Needs building: %s"), missingResearchStructuresText(research).toUtf8().c_str());
	}
	return tip.toUtf8();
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
	case TechState::Researched:     return {pal_RGBA(18, 63, 32, 255), pal_RGBA(111, 217, 135, 255)};
	case TechState::InProgress:     return {pal_RGBA(23, 55, 104, 255), pal_RGBA(125, 184, 255, 255)};
	case TechState::Ready:          return {pal_RGBA(89, 68, 8, 255), pal_RGBA(255, 212, 92, 255)};
	case TechState::NeedsStructure: return {pal_RGBA(88, 42, 8, 255), pal_RGBA(255, 140, 50, 255)};
	case TechState::Locked:         return {pal_RGBA(37, 37, 58, 255), pal_RGBA(163, 165, 196, 255)};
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

PIELIGHT researchGoalColour(int goal)
{
	switch (goal)
	{
	case 0: return pal_RGBA(140, 152, 221, 255);
	case 1: return pal_RGBA(255, 179, 122, 255);
	case 2: return pal_RGBA(127, 224, 200, 255);
	case 3: return pal_RGBA(255, 143, 163, 255);
	case 4: return pal_RGBA(211, 224, 122, 255);
	default: return pal_RGBA(231, 155, 255, 255);  // Extra upgrades
	}
}

PIELIGHT researchGoalFill(int goal)
{
	switch (goal)
	{
	case 0: return pal_RGBA(63, 77, 168, 255);
	case 1: return pal_RGBA(138, 75, 28, 255);
	case 2: return pal_RGBA(27, 106, 90, 255);
	case 3: return pal_RGBA(140, 51, 72, 255);
	case 4: return pal_RGBA(94, 102, 31, 255);
	default: return pal_RGBA(61, 35, 80, 255);
	}
}

static const char *goalTitle(size_t goal)
{
	switch (goal)
	{
	case 0: return _("Primary research goal");
	case 1: return _("Secondary research goal");
	case 2: return _("Third research goal");
	case 3: return _("Fourth research goal");
	default: return _("Fifth research goal");
	}
}

static const char *goalShortTitle(size_t goal)
{
	switch (goal)
	{
	case 0: return _("Primary");
	case 1: return _("Secondary");
	case 2: return _("Third");
	case 3: return _("Fourth");
	default: return _("Fifth");
	}
}

static PIELIGHT colourText() { return pal_RGBA(195, 200, 236, 255); }
static PIELIGHT colourPanel() { return pal_RGBA(8, 7, 24, 255); }
static PIELIGHT colourButton() { return pal_RGBA(35, 42, 102, 255); }
static PIELIGHT colourSelected() { return pal_RGBA(79, 94, 196, 255); }
static PIELIGHT colourEdge() { return pal_RGBA(140, 152, 221, 255); }
static PIELIGHT colourGold() { return pal_RGBA(255, 212, 92, 255); }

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


/// Rendered text is kept for as long as it stays on the screen.
class TextCache
{
public:
	/// Draws one line, with its top at y. Text that is too wide is shortened. Returns the width.
	int draw(const WzString &string, iV_fonts font, int x, int y, PIELIGHT colour, int maxWidth = -1, const WzRect *clipRect = nullptr)
	{
		if (string.isEmpty() || maxWidth == 0)
		{
			return 0;
		}
		WzText &text = get(string, font, maxWidth);
		const Vector2f position(x, y - text.aboveBase());
		if (clipRect == nullptr)
		{
			text.render(position, colour);
		}
		else if (y < clipRect->bottom() && y + text.lineSize() > clipRect->top() && x < clipRect->right() && x + text.width() > clipRect->left())
		{
			text.renderClipped(position, colour, *clipRect);
		}
		return text.width();
	}

	int width(const WzString &string, iV_fonts font, int maxWidth = -1)
	{
		return string.isEmpty() ? 0 : get(string, font, maxWidth).width();
	}

	const std::vector<WzString> &wrap(const WzString &string, iV_fonts font, int maxWidth, size_t maxLines)
	{
		const Key key(font, maxWidth, string.toUtf8());
		auto found = wrapped.find(key);
		if (found == wrapped.end())
		{
			found = wrapped.emplace(key, wrapText(string, font, maxWidth, maxLines)).first;
		}
		return found->second;
	}

	void dropUnused()
	{
		for (auto i = entries.begin(); i != entries.end();)
		{
			i = realTime - i->second.lastUsed > 3000 ? entries.erase(i) : std::next(i);
		}
	}

	void clear()
	{
		entries.clear();
		wrapped.clear();
	}

private:
	typedef std::tuple<int, int, std::string> Key;
	struct Entry
	{
		WzText text;
		uint32_t lastUsed = 0;
	};

	WzText &get(const WzString &string, iV_fonts font, int maxWidth)
	{
		Entry &entry = entries[Key(font, maxWidth, string.toUtf8())];
		if (entry.text.getText().isEmpty())
		{
			entry.text.setText(maxWidth < 0 ? string : wrapText(string, font, maxWidth, 1).front(), font);
		}
		entry.lastUsed = realTime;
		return entry.text;
	}

	std::map<Key, Entry> entries;
	std::map<Key, std::vector<WzString>> wrapped;
};
static TextCache texts;

static int lineHeight(iV_fonts font)
{
	return iV_GetTextLineSize(font);
}

static void drawStar(int x, int y, int size, bool filled, PIELIGHT colour)
{
	std::vector<glm::ivec4> lines;
	std::array<Vector2f, 10> points;
	for (size_t i = 0; i < points.size(); ++i)
	{
		const double angle = i * 3.14159265358979 / 5;
		const double radius = i % 2 == 0 ? size / 2. : size / 4.6;
		points[i] = Vector2f(x + size / 2. + radius * sin(angle), y + size / 2. - radius * cos(angle));
	}
	for (size_t i = 0; i < points.size(); ++i)
	{
		const Vector2f &a = points[i], &b = points[(i + 1) % points.size()];
		lines.emplace_back(a.x, a.y, b.x, b.y);
	}
	if (filled)
	{
		// One line for each row, between the outermost crossings on either side of every gap.
		for (int row = y; row <= y + size; ++row)
		{
			std::vector<float> crossings;
			for (size_t i = 0; i < points.size(); ++i)
			{
				const Vector2f &a = points[i], &b = points[(i + 1) % points.size()];
				if ((a.y <= row) != (b.y <= row))
				{
					crossings.push_back(a.x + (b.x - a.x) * (row - a.y) / (b.y - a.y));
				}
			}
			std::sort(crossings.begin(), crossings.end());
			for (size_t i = 0; i + 1 < crossings.size(); i += 2)
			{
				lines.emplace_back(crossings[i], row, crossings[i + 1] + 1, row);
			}
		}
	}
	iV_Lines(lines, colour);
}

/// A button with up to two texts, that can be shown as selected.
class TreeButton : public W_BUTTON
{
public:
	static std::shared_ptr<TreeButton> make(const std::shared_ptr<WIDGET> &parent, const WzString &text, const char *tip, const std::function<void ()> &onClick)
	{
		auto button = std::make_shared<TreeButton>();
		button->FontID = font_regular;
		button->pText = text;
		button->setTip(std::string(tip));
		button->addOnClickHandler([onClick](W_BUTTON &) { widgScheduleTask(onClick); });
		parent->attach(button);
		return button;
	}

	void setEnabled(bool enabled)
	{
		if (enabled != ((getState() & WBUT_DISABLE) == 0))
		{
			setState(enabled ? 0 : WBUT_DISABLE);
		}
	}

	WzString heading;       ///< Small text above
	WzString detail;        ///< On the right
	bool selected = false;
	bool left = false;      ///< Text on the left instead of in the middle
	PIELIGHT edge = colourEdge();
	PIELIGHT fill = colourButton();
	PIELIGHT selectedFill = colourSelected();
	PIELIGHT headingColour = colourText();
	PIELIGHT detailColour = colourGold();
	int star = -1;          ///< 0 and 1 draw a star instead of text
	int arrow = 0;          ///< -1 draws an arrow that points up instead of text, 1 one that points down

protected:
	void display(int xOffset, int yOffset) override
	{
		const int x0 = x() + xOffset, y0 = y() + yOffset, x1 = x0 + width(), y1 = y0 + height();
		const bool disabled = (getState() & WBUT_DISABLE) != 0;
		const bool highlight = !disabled && (getState() & (WBUT_HIGHLIGHT | WBUT_DOWN)) != 0;
		if (star >= 0)
		{
			const int size = std::min(width(), height()) - 4;
			drawStar(x0 + (width() - size) / 2, y0 + (height() - size) / 2, size, star == 1, star == 1 || highlight ? colourGold() : pal_RGBA(140, 147, 196, 255));
			return;
		}
		pie_UniTransBoxFill(x0, y0, x1, y1, selected ? selectedFill : fill);
		if (highlight)
		{
			pie_UniTransBoxFill(x0, y0, x1, y1, pal_RGBA(255, 255, 255, 40));
		}
		iV_Box(x0, y0, x1, y1, edge);
		if (arrow != 0)
		{
			constexpr int ROWS = 5;
			const int middle = x0 + width() / 2, top = y0 + (height() - ROWS) / 2;
			for (int row = 0; row < ROWS; ++row)
			{
				const int half = arrow < 0 ? row : ROWS - 1 - row;
				pie_UniTransBoxFill(middle - half, top + row, middle + half + 1, top + row + 1, disabled ? pal_RGBA(74, 77, 120, 255) : WZCOL_TEXT_BRIGHT);
			}
			return;
		}
		const PIELIGHT ink = disabled ? pal_RGBA(140, 143, 170, 255) : WZCOL_TEXT_BRIGHT;
		constexpr int PADDING = 7;
		const int available = std::max(width() - 2 * PADDING, 0);
		const int detailWidth = texts.width(detail, font_small);
		if (!heading.isEmpty())
		{
			const int top = y0 + (height() - lineHeight(font_small) - lineHeight(FontID)) / 2;
			texts.draw(heading, font_small, x0 + PADDING, top, headingColour, std::max(available - detailWidth - 4, 0));
			texts.draw(detail, font_small, x1 - PADDING - detailWidth, top, detailColour);
			texts.draw(pText, FontID, x0 + PADDING, top + lineHeight(font_small), ink, available);
			return;
		}
		const int textY = y0 + (height() - lineHeight(FontID)) / 2;
		if (!detail.isEmpty())
		{
			texts.draw(detail, font_small, x1 - PADDING - detailWidth, y0 + (height() - lineHeight(font_small)) / 2, detailColour);
		}
		if (left || !detail.isEmpty())
		{
			texts.draw(pText, FontID, x0 + PADDING, textY, ink, std::max(available - detailWidth - 4, 0));
		}
		else
		{
			const int textWidth = texts.width(pText, FontID, width() - 4);
			texts.draw(pText, FontID, x0 + (width() - textWidth) / 2, textY, ink, width() - 4);
		}
	}
};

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

// MARK: - Views

/// Something that can be larger than its place on the screen. Drag or use the mouse wheel to move around.
class ScrollingView : public WIDGET
{
public:
	std::function<void (size_t topic)> onTopicClicked;

	void setData(const std::shared_ptr<const TechTreeData> &_data, bool resetScroll)
	{
		data = _data;
		contentSize = arrange(resetScroll);
		if (resetScroll)
		{
			atStart = true;
			scroll = startPosition();
		}
		clampScroll();
	}

	std::string getTip() override
	{
		if (dragged || !data)
		{
			return "";
		}
		const optional<Vector2i> mouse = mousePosition();
		return mouse.has_value() ? tipAt(*mouse) : "";
	}

	bool capturesMouseDrag(WIDGET_KEY key) override
	{
		return key == WKEY_PRIMARY;
	}

	std::shared_ptr<WIDGET> findMouseTargetRecursive(W_CONTEXT *psContext, WIDGET_KEY key, bool wasPressed) override
	{
		if (key == WKEY_NONE)
		{
			const Vector2i wheel = getMouseWheelSpeed();
			atStart = atStart && wheel == Vector2i(0, 0);
			// The tree runs from left to right, so that is the way the wheel goes there.
			scroll += wheelMovesSideways() ? Vector2i((wheel.x - wheel.y) * 60, 0) : Vector2i(wheel.x * 60, -wheel.y * 60);
			clampScroll();
		}
		return WIDGET::findMouseTargetRecursive(psContext, key, wasPressed);
	}

protected:
	virtual Vector2i arrange(bool reset) = 0;  ///< Prepares for the latest data, and returns the size of the content
	virtual Vector2i startPosition() const { return {0, 0}; }
	virtual void drawContent(const Vector2i &origin, const WzRect &clipRect, const optional<Vector2i> &mouse) = 0;
	virtual optional<size_t> topicAt(const Vector2i &position) const = 0;
	virtual std::string tipAt(const Vector2i &position) const
	{
		const auto topic = topicAt(position);
		return topic.has_value() ? topicTip(*topic, *data) : "";
	}
	virtual bool wheelMovesSideways() const { return false; }

	/// Relative to the content
	optional<Vector2i> mousePosition() const
	{
		const Vector2i mouse(mouseX() - screenPosX(), mouseY() - screenPosY());
		if (mouse.x < 0 || mouse.y < 0 || mouse.x >= width() || mouse.y >= height())
		{
			return nullopt;
		}
		return mouse + scroll;
	}

	void clampScroll()
	{
		// Content that is smaller than the view is centred vertically in the tree, but starts at the left.
		scroll.x = clip(scroll.x, 0, std::max(contentSize.x - width(), 0));
		scroll.y = contentSize.y > height() ? clip(scroll.y, 0, contentSize.y - height()) : wheelMovesSideways() ? (contentSize.y - height()) / 2 : 0;
	}

	void geometryChanged() override
	{
		if (data)
		{
			contentSize = arrange(false);
			if (atStart)
			{
				scroll = startPosition();  // Depends on the size of the view
			}
		}
		clampScroll();
	}

	void clicked(W_CONTEXT *, WIDGET_KEY) override
	{
		scrollAtDragStart = scroll;
		dragged = false;
	}

	void mouseDragged(WIDGET_KEY, W_CONTEXT *psStart, W_CONTEXT *psCurrent) override
	{
		constexpr int DRAG_THRESHOLD = 5;
		const Vector2i moved(psCurrent->mx - psStart->mx, psCurrent->my - psStart->my);
		if (dragged || std::max(std::abs(moved.x), std::abs(moved.y)) >= DRAG_THRESHOLD)
		{
			dragged = true;
			atStart = false;
			scroll = scrollAtDragStart - moved;
			clampScroll();
		}
	}

	void released(W_CONTEXT *, WIDGET_KEY key) override
	{
		const bool wasDragged = dragged;
		dragged = false;
		const auto mouse = mousePosition();
		if (key == WKEY_PRIMARY && !wasDragged && data && mouse.has_value() && onTopicClicked)
		{
			if (const auto topic = topicAt(*mouse))
			{
				onTopicClicked(*topic);
			}
		}
	}

	void display(int xOffset, int yOffset) override
	{
		const WzRect clipRect(x() + xOffset, y() + yOffset, width(), height());
		pie_UniTransBoxFill(clipRect.left(), clipRect.top(), clipRect.right(), clipRect.bottom(), colourPanel());
		if (!data)
		{
			return;
		}
		drawContent(Vector2i(clipRect.left(), clipRect.top()) - scroll, clipRect, isMouseOverWidget() && !dragged ? mousePosition() : nullopt);

		const PIELIGHT colour = pal_RGBA(140, 152, 221, 200);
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

	std::shared_ptr<const TechTreeData> data;
	bool atStart = true;  ///< Not scrolled by the player since the last reset
	Vector2i contentSize = {0, 0};
	Vector2i scroll = {0, 0};

private:
	Vector2i scrollAtDragStart = {0, 0};
	bool dragged = false;
};

/// Draws the route to the goals, or everything, from left to right.
class TechTreeCanvas : public ScrollingView
{
public:
	static constexpr std::array<int, 5> ZOOM_LEVELS = {20, 35, 50, 70, 100};  // Percent

	int zoom() const { return ZOOM_LEVELS[zoomLevel]; }
	bool canZoom(int step) const { return step < 0 ? zoomLevel > 0 : zoomLevel + 1 < ZOOM_LEVELS.size(); }
	void setZoom(size_t level)
	{
		zoomLevel = std::min(level, ZOOM_LEVELS.size() - 1);
		contentSize = scaledSize();
	}
	void zoomBy(int step)
	{
		if (!canZoom(step))
		{
			return;
		}
		// Keep the middle where it is.
		const Vector2i middle = (scroll + Vector2i(width(), height()) / 2) * 100 / zoom();
		setZoom(zoomLevel + step);
		scroll = middle * zoom() / 100 - Vector2i(width(), height()) / 2;
		clampScroll();
	}
	void setHighlights(const optional<std::set<size_t>> &topics);

protected:
	Vector2i arrange(bool reset) override;
	Vector2i startPosition() const override;
	void drawContent(const Vector2i &origin, const WzRect &clipRect, const optional<Vector2i> &mouse) override;
	optional<size_t> topicAt(const Vector2i &position) const override
	{
		const auto node = nodeAt(position);
		return node.has_value() ? optional<size_t>(nodes[*node]->topic) : nullopt;
	}
	bool wheelMovesSideways() const override { return true; }

private:
	struct Node
	{
		size_t topic = 0;
		size_t stage = 0;
		Vector2i position = {0, 0};
		TechIcon icon;
	};
	struct Link
	{
		size_t from = 0;                 ///< Index into nodes
		size_t to = 0;
		std::vector<Vector2f> points;
	};

	void layoutNodes();
	Vector2i scaledSize() const { return fullSize * zoom() / 100; }
	optional<size_t> nodeAt(const Vector2i &position) const;
	void drawNode(Node &node, const Vector2i &origin, const WzRect &clipRect, bool highlighted);

	static constexpr int NODE_WIDTH = 204;
	static constexpr int NODE_HEIGHT = 60;
	static constexpr int COLUMN_GAP = 44;
	static constexpr int ROW_GAP = 12;
	static constexpr int LINK_ROW_HEIGHT = 10;
	static constexpr int MARGIN = 14;

	std::vector<std::unique_ptr<Node>> nodes;
	std::vector<Link> links;
	std::vector<ResearchPath::Step> shownSteps;
	Vector2i fullSize = {0, 0};
	size_t zoomLevel = ZOOM_LEVELS.size() - 1;
	optional<std::set<size_t>> highlights;
};

constexpr std::array<int, 5> TechTreeCanvas::ZOOM_LEVELS;

static ResearchPath::Path pathFor(const TechTreeData &data)
{
	std::vector<size_t> targets = data.goals;
	bool completedToo = settings.showResearched;
	if (data.whole)
	{
		targets.clear();
		for (size_t i = 0; i < data.research.topics.size(); ++i)
		{
			targets.push_back(i);
		}
	}
	else if (!targets.empty() && data.research.topics[targets.front()].completed)
	{
		completedToo = true;
	}
	return ResearchPath::findPath(data.research.topics, targets, completedToo, {data.extras.begin(), data.extras.end()});
}

Vector2i TechTreeCanvas::arrange(bool)
{
	const auto path = pathFor(*data);
	const bool same = path.steps.size() == shownSteps.size() && std::equal(path.steps.begin(), path.steps.end(), shownSteps.begin(), [](const ResearchPath::Step &a, const ResearchPath::Step &b) {
		return a.topic == b.topic && a.stage == b.stage;
	});
	if (!same)
	{
		shownSteps = path.steps;
		nodes.clear();
		links.clear();
		for (const auto &step : path.steps)
		{
			auto node = std::make_unique<Node>();
			node->topic = step.topic;
			node->stage = step.stage;
			nodes.push_back(std::move(node));
		}
		layoutNodes();
	}
	return scaledSize();
}

void TechTreeCanvas::setHighlights(const optional<std::set<size_t>> &topics)
{
	if (topics == highlights)
	{
		return;
	}
	highlights = topics;
	if (!topics.has_value() || !data || !data->whole)
	{
		return;
	}
	// Show the first of them, unless one is in view already.
	optional<Vector2i> first;
	for (const auto &node : nodes)
	{
		if (topics->count(node->topic) == 0)
		{
			continue;
		}
		const Vector2i centre = (node->position + Vector2i(NODE_WIDTH, NODE_HEIGHT) / 2) * zoom() / 100;
		const Vector2i shown = centre - scroll;
		if (shown.x >= 0 && shown.y >= 0 && shown.x < width() && shown.y < height())
		{
			return;
		}
		if (!first.has_value() || centre.x < first->x)
		{
			first = centre;
		}
	}
	if (first.has_value())
	{
		atStart = false;
		scroll = *first - Vector2i(width(), height()) / 2;
		clampScroll();
	}
}

Vector2i TechTreeCanvas::startPosition() const
{
	// Start at the first thing that can be done about it, which is what the player needs to know.
	int firstX = std::numeric_limits<int>::max();
	for (const auto &node : nodes)
	{
		const TechState state = data->research.states[node->topic];
		if (state == TechState::Ready || state == TechState::InProgress || state == TechState::NeedsStructure)
		{
			firstX = std::min(firstX, node->position.x);
		}
	}
	if (data->whole)
	{
		firstX = 0;
	}
	else if (firstX == std::numeric_limits<int>::max())
	{
		firstX = fullSize.x;  // Nothing left to do, so show the target.
	}
	int middle = fullSize.y / 2;
	if (data->whole)
	{
		// The first column spreads around the techs that everything else grows from.
		std::vector<int> rows;
		for (const auto &node : nodes)
		{
			if (node->stage <= 1)
			{
				rows.push_back(node->position.y + NODE_HEIGHT / 2);
			}
		}
		if (!rows.empty())
		{
			std::nth_element(rows.begin(), rows.begin() + rows.size() / 2, rows.end());
			middle = rows[rows.size() / 2];
		}
	}
	return {(firstX - MARGIN) * zoom() / 100, middle * zoom() / 100 - height() / 2};
}

/// Places the topics in columns by stage, with each topic close to the ones it is linked to.
void TechTreeCanvas::layoutNodes()
{
	std::vector<size_t> nodeOfTopic(data->research.topics.size(), nodes.size());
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
		for (size_t topic : data->research.topics[nodes[i]->topic].prerequisites)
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
	fullSize = {static_cast<int>(columnCount) * (NODE_WIDTH + COLUMN_GAP) - COLUMN_GAP + 2 * MARGIN, static_cast<int>(bottom - top) + 2 * MARGIN};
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

optional<size_t> TechTreeCanvas::nodeAt(const Vector2i &position) const
{
	const Vector2i unscaled = position * 100 / zoom();
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		const Vector2i corner = nodes[i]->position;
		if (unscaled.x >= corner.x && unscaled.x < corner.x + NODE_WIDTH && unscaled.y >= corner.y && unscaled.y < corner.y + NODE_HEIGHT)
		{
			return i;
		}
	}
	return nullopt;
}

void TechTreeCanvas::drawNode(Node &node, const Vector2i &origin, const WzRect &clipRect, bool highlighted)
{
	const int x0 = origin.x + node.position.x * zoom() / 100;
	const int y0 = origin.y + node.position.y * zoom() / 100;
	const int x1 = x0 + NODE_WIDTH * zoom() / 100;
	const int y1 = y0 + NODE_HEIGHT * zoom() / 100;
	if (x1 <= clipRect.left() || x0 >= clipRect.right() || y1 <= clipRect.top() || y0 >= clipRect.bottom())
	{
		return;
	}
	const TechState state = data->research.states[node.topic];
	const TechColours colours = techColours(state);
	const int goal = data->goalIndex(node.topic);
	const bool dimmed = highlights.has_value() && highlights->count(node.topic) == 0;
	PIELIGHT border = goal == 0 ? WZCOL_WHITE : goal > 0 ? researchGoalColour(goal) : data->extras.count(node.topic) != 0 ? researchGoalColour(-1) : colours.border;
	PIELIGHT fill = colours.fill, ink = WZCOL_TEXT_BRIGHT;
	if (dimmed)
	{
		border.byte.a = 60;
		fill.byte.a = 60;
		ink.byte.a = 60;
	}
	fillClipped(x0, y0, x1, y1, clipRect, fill);
	if (highlighted)
	{
		fillClipped(x0, y0, x1, y1, clipRect, pal_RGBA(255, 255, 255, 30));
	}
	const int thickness = goal >= 0 ? 3 : data->extras.count(node.topic) != 0 ? 2 : 1;
	frameClipped(x0, y0, x1, y1, thickness, clipRect, border);
	if (zoom() < 50)
	{
		return;  // Too small to read. The tooltip has the name.
	}

	int textX = x0 + 5;
	const iV_fonts nameFont = zoom() == 100 ? font_regular : font_small;
	if (zoom() == 100)
	{
		const int iconX = x0 + 5;
		const int iconY = y0 + (NODE_HEIGHT - STAT_BUTHEIGHT) / 2;
		// Models can't be cut off at the edge, so they are only shown once there is room for all of it.
		if (iconX >= clipRect.left() && iconX + STAT_BUTWIDTH <= clipRect.right() && iconY >= clipRect.top() && iconY + STAT_BUTHEIGHT <= clipRect.bottom())
		{
			node.icon.draw(asResearch[node.topic], iconX, iconY, highlighted);
		}
		textX = iconX + STAT_BUTWIDTH + 6;
	}

	WzString status = WzString::fromUtf8(techStateName(state));
	if (state != TechState::Researched && state != TechState::Unavailable)
	{
		const WzString time = formatResearchTime(data->researchMs(node.topic));
		status = state == TechState::Locked ? time : status + "  " + time;
	}
	const auto &lines = texts.wrap(researchTopicName(node.topic), nameFont, x1 - textX - 5, 2);
	const bool showStatus = zoom() >= 70;
	int textY = y0 + (y1 - y0 - static_cast<int>(lines.size()) * lineHeight(nameFont) - (showStatus ? lineHeight(font_small) : 0)) / 2;
	for (const auto &line : lines)
	{
		texts.draw(line, nameFont, textX, textY, ink, -1, &clipRect);
		textY += lineHeight(nameFont);
	}
	if (showStatus)
	{
		texts.draw(status, font_small, textX, textY, dimmed ? border : colours.border, x1 - textX - 5, &clipRect);
	}
}

void TechTreeCanvas::drawContent(const Vector2i &origin, const WzRect &clipRect, const optional<Vector2i> &mouse)
{
	const size_t noNode = std::numeric_limits<size_t>::max();
	const size_t hovered = mouse.has_value() ? nodeAt(*mouse).value_or(noNode) : noNode;
	const float scale = zoom() / 100.f;
	std::vector<glm::ivec4> normalLines, brightLines;
	for (const auto &link : links)
	{
		const bool bright = hovered != noNode && (link.from == hovered || link.to == hovered);
		for (size_t i = 1; i < link.points.size(); ++i)
		{
			for (int thickness = 0; thickness < (bright || !data->whole ? 2 : 1); ++thickness)
			{
				const Vector2f offset(origin.x, origin.y + thickness);
				addClippedLine(bright ? brightLines : normalLines, link.points[i - 1] * scale + offset, link.points[i] * scale + offset, clipRect);
			}
		}
	}
	if (!normalLines.empty())
	{
		iV_Lines(normalLines, data->whole ? pal_RGBA(69, 72, 122, 255) : pal_RGBA(127, 131, 173, 255));
	}
	if (!brightLines.empty())
	{
		iV_Lines(brightLines, WZCOL_WHITE);
	}
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		drawNode(*nodes[i], origin, clipRect, hovered == i);
	}
}

/// Lists the route in the order it is researched.
class TechStepsView : public ScrollingView
{
protected:
	Vector2i arrange(bool) override
	{
		const auto path = pathFor(*data);
		std::map<size_t, uint64_t> startMs;
		for (const auto &job : data->plan.jobs)
		{
			startMs.emplace(job.topic, job.startMs);  // Keeps the first
		}
		steps = path.steps;
		auto key = [&](const ResearchPath::Step &step) {
			const auto found = startMs.find(step.topic);
			return !step.needed ? 0 : found != startMs.end() ? found->second + 2 : data->research.topics[step.topic].elsewhereMs.has_value() ? 1 : std::numeric_limits<uint64_t>::max();
		};
		std::stable_sort(steps.begin(), steps.end(), [&](const ResearchPath::Step &a, const ResearchPath::Step &b) { return key(a) < key(b); });
		after.clear();
		std::set<size_t> needed;
		for (const auto &step : steps)
		{
			if (step.needed)
			{
				needed.insert(step.topic);
			}
		}
		for (const auto &step : steps)
		{
			WzString names;
			for (size_t prerequisite : data->research.topics[step.topic].prerequisites)
			{
				if (needed.count(prerequisite) != 0)
				{
					appendToList(names, researchTopicName(prerequisite));
				}
			}
			after.push_back(names.isEmpty() ? names : WzString::format(_("After %s"), names.toUtf8().c_str()));
		}
		return {0, static_cast<int>(steps.size()) * ROW + 2 * MARGIN};
	}

	optional<size_t> topicAt(const Vector2i &position) const override
	{
		const int row = (position.y - MARGIN) / ROW;
		return position.y >= MARGIN && (position.y - MARGIN) % ROW < ROW - GAP && row < static_cast<int>(steps.size()) ? optional<size_t>(steps[row].topic) : nullopt;
	}

	void drawContent(const Vector2i &origin, const WzRect &clipRect, const optional<Vector2i> &mouse) override
	{
		const auto hovered = mouse.has_value() ? topicAt(*mouse) : nullopt;
		const int x0 = clipRect.left() + MARGIN, x1 = clipRect.right() - MARGIN - 4;
		const int statusWidth = 150;
		const int nameWidth = (x1 - x0 - 90 - statusWidth) / 2;
		const int textTop = (ROW - GAP - lineHeight(font_regular)) / 2;
		for (size_t i = 0; i < steps.size(); ++i)
		{
			const int y0 = origin.y + MARGIN + static_cast<int>(i) * ROW, y1 = y0 + ROW - GAP;
			if (y1 <= clipRect.top() || y0 >= clipRect.bottom())
			{
				continue;
			}
			const size_t topic = steps[i].topic;
			const TechState state = data->research.states[topic];
			const TechColours colours = techColours(state);
			const int goal = data->goalIndex(topic);
			const bool extra = data->extras.count(topic) != 0;
			fillClipped(x0, y0, x1, y1, clipRect, colours.fill);
			if (hovered == optional<size_t>(topic))
			{
				fillClipped(x0, y0, x1, y1, clipRect, pal_RGBA(255, 255, 255, 30));
			}
			// The colour shows which goal it is for.
			int owner = goal;
			if (owner < 0)
			{
				const auto job = std::find_if(data->plan.jobs.begin(), data->plan.jobs.end(), [topic](const ResearchPath::StationJob &j) { return j.topic == topic; });
				owner = job != data->plan.jobs.end() ? job->goal : 0;
			}
			frameClipped(x0, y0, x1, y1, goal >= 0 ? 3 : owner > 0 || extra ? 2 : 1, clipRect,
			             goal == 0 ? WZCOL_WHITE : extra ? researchGoalColour(-1) : owner > 0 ? researchGoalColour(owner) : colours.border);

			const WzString number = WzString::number(static_cast<int>(i) + 1);
			texts.draw(number, font_regular, x0 + 34 - texts.width(number, font_regular), y0 + textTop, WZCOL_TEXT_BRIGHT, -1, &clipRect);
			const uint16_t icon = asResearch[topic].iconID;
			if (icon != NO_RESEARCH_ICON)
			{
				const int iconWidth = iV_GetImageWidth(IntImages, icon), iconHeight = iV_GetImageHeight(IntImages, icon);
				const int iconY = y0 + (ROW - GAP - iconHeight) / 2;
				if (iconY >= clipRect.top() && iconY + iconHeight <= clipRect.bottom())
				{
					iV_DrawImage(IntImages, icon, x0 + 60 - iconWidth / 2, iconY);
				}
			}
			texts.draw(researchTopicName(topic), font_regular, x0 + 82, y0 + textTop, WZCOL_TEXT_BRIGHT, nameWidth - 10, &clipRect);
			texts.draw(after[i], font_small, x0 + 82 + nameWidth, y0 + (ROW - GAP - lineHeight(font_small)) / 2, colourText(), nameWidth - 10, &clipRect);
			WzString status = WzString::fromUtf8(techStateName(state));
			if (state != TechState::Researched && state != TechState::Unavailable)
			{
				const WzString time = formatResearchTime(data->researchMs(topic));
				status = state == TechState::Locked ? time : status + "  " + time;
			}
			texts.draw(status, font_small, x1 - 10 - texts.width(status, font_small), y0 + (ROW - GAP - lineHeight(font_small)) / 2, colours.border, -1, &clipRect);
		}
	}

private:
	static constexpr int MARGIN = 8;
	static constexpr int ROW = 38;
	static constexpr int GAP = 5;
	std::vector<ResearchPath::Step> steps;
	std::vector<WzString> after;
};

/// A timeline for each station: what it researches, when, and how long it waits.
class TechStationsView : public ScrollingView
{
protected:
	Vector2i arrange(bool) override
	{
		blocks.assign(std::max<size_t>(data->stations, 1), {});
		waitingMs.assign(blocks.size(), 0);
		std::set<size_t> begun;
		std::vector<uint64_t> at(blocks.size(), 0);
		auto wait = [&](size_t station, uint64_t until) {
			if (until > at[station] + 1000)
			{
				waitingMs[station] += until - at[station];
				Block block;
				block.startMs = at[station];
				block.endMs = until;
				blocks[station].push_back(block);
			}
		};
		for (const auto &job : data->plan.jobs)
		{
			wait(job.station, job.startMs);
			Block block;
			block.topic = job.topic;
			block.goal = job.goal;
			block.startMs = job.startMs;
			block.endMs = job.endMs;
			block.paused = !job.finished;
			block.continued = !begun.insert(job.topic).second;
			block.needsPower = job.startMs == 0 && job.station < data->autoStations.size() && data->autoStations[job.station].needsPower;
			blocks[job.station].push_back(block);
			at[job.station] = job.endMs;
		}
		for (size_t station = 0; station < blocks.size(); ++station)
		{
			wait(station, data->plan.totalMs);
		}
		return {0, HEADER + toY(data->plan.totalMs) + 30};
	}

	optional<size_t> topicAt(const Vector2i &position) const override
	{
		const Block *block = blockAt(position);
		return block != nullptr ? block->topic : nullopt;
	}

	std::string tipAt(const Vector2i &position) const override
	{
		const Block *block = blockAt(position);
		if (block == nullptr)
		{
			return "";
		}
		if (!block->topic.has_value())
		{
			return WzString::format(_("Spare: %s. Stations on Auto pick cheap research meanwhile."), formatResearchTime(block->endMs - block->startMs).toUtf8().c_str()).toUtf8();
		}
		WzString tip = researchTopicName(*block->topic) + "\n" + WzString::format(_("%s to %s"), formatResearchTime(block->startMs).toUtf8().c_str(), formatResearchTime(block->endMs).toUtf8().c_str());
		if (block->paused)
		{
			tip += WzString::fromUtf8(_(", then paused"));
		}
		if (block->needsPower)
		{
			tip += "\n" + WzString::format(_("Starts once there is enough power. It costs %u."), data->research.topics[*block->topic].power);
		}
		return tip.toUtf8();
	}

	void drawContent(const Vector2i &origin, const WzRect &clipRect, const optional<Vector2i> &mouse) override
	{
		const WzRect body(clipRect.left(), clipRect.top() + HEADER, clipRect.width(), std::max(clipRect.height() - HEADER, 0));
		const Block *hovered = mouse.has_value() ? blockAt(*mouse) : nullptr;
		for (uint64_t ms = 0; ms <= data->plan.totalMs; ms += 120000)
		{
			const int y = origin.y + HEADER + toY(ms);
			fillClipped(body.left(), y, body.right(), y + 1, body, pal_RGBA(29, 28, 58, 255));
			texts.draw(formatResearchTime(ms), font_small, body.left() + 6, y + 1, pal_RGBA(163, 165, 196, 255), -1, &body);
		}
		for (size_t station = 0; station < blocks.size(); ++station)
		{
			const int x0 = clipRect.left() + columnX(station), x1 = x0 + columnWidth();
			for (const Block &block : blocks[station])
			{
				const int y0 = origin.y + HEADER + toY(block.startMs), y1 = std::max(origin.y + HEADER + toY(block.endMs) - 2, y0 + 2);
				if (y1 <= body.top() || y0 >= body.bottom())
				{
					continue;
				}
				const WzString time = formatResearchTime(block.endMs - block.startMs);
				const bool readable = y1 - y0 >= lineHeight(font_small);
				if (!block.topic.has_value())
				{
					frameClipped(x0, y0, x1, y1, 1, body, pal_RGBA(58, 60, 96, 255));
					if (readable)
					{
						texts.draw(WzString::fromUtf8(_("Spare")) + " " + time, font_small, x0 + 6, y0 + std::min((y1 - y0 - lineHeight(font_small)) / 2, 4), pal_RGBA(163, 165, 196, 255), x1 - x0 - 12, &body);
					}
					continue;
				}
				const int goal = data->goalIndex(*block.topic);
				fillClipped(x0, y0, x1, y1, body, researchGoalFill(block.goal));
				if (&block == hovered)
				{
					fillClipped(x0, y0, x1, y1, body, pal_RGBA(255, 255, 255, 40));
				}
				frameClipped(x0, y0, x1, y1, goal >= 0 ? 3 : 1, body, goal == 0 ? WZCOL_WHITE : researchGoalColour(block.goal));
				if (readable)
				{
					WzString name = researchTopicName(*block.topic);
					if (block.continued)
					{
						name += WzString::fromUtf8(_(" (continued)"));
					}
					if (block.needsPower)
					{
						name = WzString::fromUtf8(_("No power yet:")) + " " + name;
					}
					const int textY = y0 + std::min((y1 - y0 - lineHeight(font_small)) / 2, 5);
					const int timeWidth = texts.width(time, font_small);
					texts.draw(name, font_small, x0 + 6, textY, WZCOL_TEXT_BRIGHT, std::max(x1 - x0 - timeWidth - 18, 0), &body);
					texts.draw(time, font_small, x1 - 6 - timeWidth, textY, colourText(), -1, &body);
				}
			}
		}
		if (!data->plan.goalMs.empty() && data->plan.goalMs.front().has_value())
		{
			const uint64_t doneMs = *data->plan.goalMs.front();
			const int y = origin.y + HEADER + toY(doneMs);
			fillClipped(body.left() + 50, y, body.right() - 8, y + 2, body, colourGold());
			const WzString text = WzString::format(_("%s done, %s"), researchTopicName(data->goals.front()).toUtf8().c_str(), formatResearchTime(doneMs).toUtf8().c_str());
			const int textWidth = texts.width(text, font_small);
			fillClipped(body.right() - 18 - textWidth, y + 2, body.right() - 8, y + 5 + lineHeight(font_small), body, pal_RGBA(0, 0, 0, 190));
			texts.draw(text, font_small, body.right() - 13 - textWidth, y + 3, colourGold(), -1, &body);
		}
		for (size_t station = 0; station < blocks.size(); ++station)
		{
			const bool real = station < data->autoStations.size();
			WzString name = WzString::format(_("Station %u"), static_cast<unsigned>(real ? data->autoStations[station].number : station + 1));
			if (real && data->autoStations[station].handPicked)
			{
				name += WzString::fromUtf8(" ") + WzString::fromUtf8(_("(your pick first)"));
			}
			else if (real && data->autoStations[station].slower)
			{
				name += WzString::fromUtf8(_(" (slower)"));
			}
			const int nameWidth = texts.draw(name, font_regular_bold, clipRect.left() + columnX(station), clipRect.top() + 5, WZCOL_TEXT_BRIGHT);
			const WzString waiting = waitingMs[station] > 0 ? WzString::format(_("%s spare"), formatResearchTime(waitingMs[station]).toUtf8().c_str()) : WzString::fromUtf8(_("Always busy"));
			const int available = std::max(columnWidth() - nameWidth - 8, 0);
			const int waitingWidth = texts.width(waiting, font_small, available);
			texts.draw(waiting, font_small, clipRect.left() + columnX(station) + columnWidth() - waitingWidth, clipRect.top() + 7, colourText(), available);
		}
	}

private:
	struct Block
	{
		optional<size_t> topic;  // Otherwise the station waits
		int goal = 0;
		uint64_t startMs = 0;
		uint64_t endMs = 0;
		bool paused = false;
		bool continued = false;
		bool needsPower = false;
	};

	static constexpr int HEADER = 26;
	static constexpr int LEFT = 56;
	static constexpr int GAP = 8;

	static int toY(uint64_t ms) { return static_cast<int>(ms * 3 / 4000); }
	int columnWidth() const { return std::min((width() - LEFT - 12) / std::max(static_cast<int>(blocks.size()), 1) - GAP, 420); }
	int columnX(size_t station) const { return LEFT + static_cast<int>(station) * (columnWidth() + GAP); }

	const Block *blockAt(const Vector2i &position) const
	{
		if (position.y - scroll.y < HEADER)
		{
			return nullptr;
		}
		for (size_t station = 0; station < blocks.size(); ++station)
		{
			if (position.x < columnX(station) || position.x >= columnX(station) + columnWidth())
			{
				continue;
			}
			for (const Block &block : blocks[station])
			{
				if (position.y >= HEADER + toY(block.startMs) && position.y < std::max(HEADER + toY(block.endMs), HEADER + toY(block.startMs) + 2))
				{
					return &block;
				}
			}
		}
		return nullptr;
	}

	std::vector<std::vector<Block>> blocks;
	std::vector<uint64_t> waitingMs;
};

// MARK: - Search results

class TechListButton : public W_BUTTON
{
public:
	size_t topic = 0;
	std::shared_ptr<const std::shared_ptr<TechTreeData>> data;  // The form replaces the data now and then

	std::string getTip() override
	{
		return topicTip(topic, **data) + "\n" + techStateName((*data)->research.states[topic]);
	}

protected:
	void display(int xOffset, int yOffset) override
	{
		const int x0 = x() + xOffset, y0 = y() + yOffset;
		const int goal = (*data)->goalIndex(topic);
		if (goal >= 0)
		{
			pie_UniTransBoxFill(x0, y0, x0 + width(), y0 + height(), researchGoalFill(goal));
		}
		if ((getState() & WBUT_HIGHLIGHT) != 0)
		{
			pie_UniTransBoxFill(x0, y0, x0 + width(), y0 + height(), pal_RGBA(255, 255, 255, 45));
		}
		constexpr int MARK = 8;
		const int markY = y0 + (height() - MARK) / 2;
		pie_UniTransBoxFill(x0 + 6, markY, x0 + 6 + MARK, markY + MARK, techColours((*data)->research.states[topic]).border);
		texts.draw(researchTopicName(topic), font_regular, x0 + 21, y0 + (height() - lineHeight(font_regular)) / 2, WZCOL_TEXT_BRIGHT, width() - 23);
	}
};

class TechListRow : public WIDGET
{
public:
	std::shared_ptr<TechListButton> name;
	std::shared_ptr<TreeButton> star;

protected:
	void geometryChanged() override
	{
		if (name && star)
		{
			name->setGeometry(0, 0, std::max(width() - 22, 0), height());
			star->setGeometry(std::max(width() - 22, 0), 0, 22, height());
		}
	}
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
	struct TeammateRow
	{
		uint32_t player = 0;
		size_t goal = 0;
		std::shared_ptr<TreeButton> help;
		int y = 0;
	};
	struct Place
	{
		std::vector<size_t> goals;
		optional<size_t> viewed;
		bool whole = false;
	};

	void initialize(const std::function<void ()> &onClose);
	std::function<void ()> action(void (TechTreeForm::*method)());
	template <typename Function>
	std::function<void ()> action(const Function &function);
	void updateResults();
	void selectTopic(size_t topic);
	void changeGoals(const std::vector<size_t> &goals);
	void pickSlot(size_t slot);
	void clearSlot(size_t slot);
	void moveGoal(size_t slot, int step);
	void helpTeammate(size_t goal);
	void setView(TechTreeView view);
	void setStations(size_t stations);
	void remember() { history.push_back({AutoResearch::goals(), viewed, showWhole}); }
	void goBack();
	void showEverything();
	void toggleWhole();
	void refresh(bool resetScroll);
	void updateTeammates();
	void updateTexts();
	std::vector<size_t> searchTopics(const WzString &search) const;
	std::shared_ptr<ScrollingView> currentView() const;

	static constexpr int PADDING = 12;
	static constexpr int LIST_WIDTH = 240;
	static constexpr int BUTTON_HEIGHT = 26;
	static constexpr int GOAL_HEIGHT = 36;
	static constexpr int LINE = 18;
	static constexpr uint32_t REFRESH_INTERVAL_MS = 1000;

	std::shared_ptr<std::shared_ptr<TechTreeData>> data = std::make_shared<std::shared_ptr<TechTreeData>>(std::make_shared<TechTreeData>());
	optional<size_t> viewed;       ///< A topic that is only being looked at, because it is researched already
	bool showWhole = false;        ///< Everything, although there are goals
	size_t slot = 0;               ///< The goal that is chosen next
	std::vector<Place> history;
	WzString shownSearch;
	std::vector<size_t> shownGoals;
	bool searching = false;
	uint32_t lastRefresh = 0;

	WzString heading, summary, allGoals, unlocks, note, downtime, resultCount;
	PIELIGHT noteColour = WZCOL_WHITE;
	unsigned downtimePercent = 0;
	int goalsBottom = 0, linesTop = 0, footerY = 0, downtimeRight = 0;
	bool showStationPicker = false;

	std::array<std::shared_ptr<TreeButton>, AutoResearch::MAX_GOALS> goalButtons, goalClearButtons, goalUpButtons, goalDownButtons;
	std::vector<TeammateRow> teammates;
	std::shared_ptr<W_EDITBOX> searchBox;
	std::shared_ptr<TreeButton> clearButton, allTab, favouritesTab;
	std::shared_ptr<ScrollableListWidget> results;
	std::shared_ptr<TreeButton> star, wholeButton, treeButton, stepsButton, stationsButton, backButton, closeButton;
	std::array<std::shared_ptr<TreeButton>, AutoResearch::MAX_GOALS> stationButtons;
	std::shared_ptr<TechTreeCanvas> tree;
	std::shared_ptr<TechStepsView> steps;
	std::shared_ptr<TechStationsView> stationsView;
	std::shared_ptr<TreeButton> zoomOutButton, zoomInButton;
	std::shared_ptr<WzCheckboxButton> fastest, showResearched;
};

std::shared_ptr<TechTreeForm> TechTreeForm::make(const std::function<void ()> &onClose)
{
	auto widget = std::make_shared<TechTreeForm>();
	widget->initialize(onClose);
	return widget;
}

template <typename Function>
std::function<void ()> TechTreeForm::action(const Function &function)
{
	const std::weak_ptr<TechTreeForm> weakSelf = std::static_pointer_cast<TechTreeForm>(shared_from_this());
	return [weakSelf, function]() {
		if (auto self = weakSelf.lock())
		{
			function(*self);
		}
	};
}

std::function<void ()> TechTreeForm::action(void (TechTreeForm::*method)())
{
	return action([method](TechTreeForm &self) { (self.*method)(); });
}

void TechTreeForm::initialize(const std::function<void ()> &onClose)
{
	const auto self = shared_from_this();
	for (size_t i = 0; i < goalButtons.size(); ++i)
	{
		goalButtons[i] = TreeButton::make(self, "", "", action([i](TechTreeForm &form) { form.pickSlot(i); }));
		goalButtons[i]->heading = WzString::fromUtf8(goalTitle(i));
		goalButtons[i]->headingColour = i == 0 ? colourText() : researchGoalColour(i);
		goalButtons[i]->fill = pal_RGBA(23, 26, 64, 255);
		goalButtons[i]->selectedFill = researchGoalFill(i);
		goalClearButtons[i] = TreeButton::make(self, "X", _("Remove this goal"), action([i](TechTreeForm &form) { form.clearSlot(i); }));
		goalClearButtons[i]->fill = pal_RGBA(23, 26, 64, 255);
		goalUpButtons[i] = TreeButton::make(self, "", _("Make this goal more important"), action([i](TechTreeForm &form) { form.moveGoal(i, -1); }));
		goalUpButtons[i]->arrow = -1;
		goalUpButtons[i]->fill = pal_RGBA(23, 26, 64, 255);
		goalDownButtons[i] = TreeButton::make(self, "", _("Make this goal less important"), action([i](TechTreeForm &form) { form.moveGoal(i, 1); }));
		goalDownButtons[i]->arrow = 1;
		goalDownButtons[i]->fill = pal_RGBA(23, 26, 64, 255);
		stationButtons[i] = TreeButton::make(self, WzString::number(static_cast<int>(i) + 1), _("See how long it takes, and what each station does"), action([i](TechTreeForm &form) { form.setStations(i + 1); }));
	}

	attach(searchBox = std::make_shared<W_EDITBOX>());
	searchBox->setBoxColours(colourEdge(), colourEdge(), pal_RGBA(20, 22, 60, 255));
	searchBox->setMaxStringSize(60);
	searchBox->setPlaceholder(WzString::fromUtf8(_("Search, e.g. Scourge")));
	const auto pickFirst = action([](TechTreeForm &form) {
		form.updateResults();
		if (form.results->numItems() > 0)
		{
			form.selectTopic(std::static_pointer_cast<TechListRow>(form.results->getItemAtIdx(0))->name->topic);
		}
	});
	searchBox->setOnReturnHandler([pickFirst](W_EDITBOX &) { widgScheduleTask(pickFirst); });
	searchBox->setOnEscapeHandler([onClose](W_EDITBOX &) { widgScheduleTask(onClose); });
	clearButton = TreeButton::make(self, "X", _("Clear the search and show the whole tree"), action(&TechTreeForm::showEverything));

	allTab = TreeButton::make(self, WzString::fromUtf8(_("All techs")), "", action([](TechTreeForm &form) {
		settings.favouritesTab = false;
		form.updateResults();
	}));
	favouritesTab = TreeButton::make(self, WzString::fromUtf8(_("Favourites")), _("Techs you marked with a star. They are kept for your next games."), action([](TechTreeForm &form) {
		settings.favouritesTab = true;
		form.updateResults();
	}));
	attach(results = ScrollableListWidget::make());
	results->setBackgroundColor(colourPanel());
	results->setPadding({2, 2, 2, 2});

	star = TreeButton::make(self, "", _("Favourite"), action([](TechTreeForm &form) {
		if (!form.data->get()->goals.empty())
		{
			toggleFavourite(form.data->get()->goals.front());
			form.updateResults();
			form.updateTexts();
		}
	}));
	wholeButton = TreeButton::make(self, WzString::fromUtf8(_("Full tech tree")), _("Show every tech. Your goals stay set."), action(&TechTreeForm::toggleWhole));
	treeButton = TreeButton::make(self, WzString::fromUtf8(_("Tree")), "", action([](TechTreeForm &form) { form.setView(TechTreeView::Tree); }));
	stepsButton = TreeButton::make(self, WzString::fromUtf8(_("Steps")), _("Everything to research, in order"), action([](TechTreeForm &form) { form.setView(TechTreeView::Steps); }));
	stationsButton = TreeButton::make(self, WzString::fromUtf8(_("Stations")), _("What each station researches, and when"), action([](TechTreeForm &form) { form.setView(TechTreeView::Stations); }));
	backButton = TreeButton::make(self, WzString::fromUtf8(_("Back")), _("Go back to the tech you looked at before"), action(&TechTreeForm::goBack));
	closeButton = TreeButton::make(self, "X", _("Close"), onClose);

	attach(tree = std::make_shared<TechTreeCanvas>());
	attach(steps = std::make_shared<TechStepsView>());
	attach(stationsView = std::make_shared<TechStationsView>());
	const std::weak_ptr<TechTreeForm> weakSelf = std::static_pointer_cast<TechTreeForm>(self);
	const auto onTopic = [weakSelf](size_t topic) {
		widgScheduleTask([weakSelf, topic]() {
			if (auto form = weakSelf.lock())
			{
				form->selectTopic(topic);
			}
		});
	};
	tree->onTopicClicked = onTopic;
	steps->onTopicClicked = onTopic;
	stationsView->onTopicClicked = onTopic;

	zoomOutButton = TreeButton::make(self, "-", _("Zoom out"), action([](TechTreeForm &form) { form.tree->zoomBy(-1); form.updateTexts(); }));
	zoomInButton = TreeButton::make(self, "+", _("Zoom in"), action([](TechTreeForm &form) { form.tree->zoomBy(1); form.updateTexts(); }));

	auto makeCheckbox = [&](const std::function<void ()> &onClick) {
		auto checkbox = std::make_shared<WzCheckboxButton>();
		checkbox->FontID = font_regular;
		checkbox->addOnClickHandler([onClick](W_BUTTON &) { widgScheduleTask(onClick); });
		attach(checkbox);
		return checkbox;
	};
	fastest = makeCheckbox(action([](TechTreeForm &form) {
		AutoResearch::setFastestRoute(!AutoResearch::fastestRoute());
		form.refresh(true);
	}));
	fastest->setTip(std::string(_("The fastest route adds upgrades that speed up research. The direct route has only the techs you need.")));
	showResearched = makeCheckbox(action([](TechTreeForm &form) {
		settings.showResearched = !settings.showResearched;
		form.refresh(true);
	}));
	showResearched->pText = WzString::fromUtf8(_("Show researched"));

	if (const size_t onAuto = std::min(AutoResearch::autoCount(), AutoResearch::MAX_GOALS))
	{
		settings.stations = onAuto;
	}
	refresh(true);
	updateResults();
}

void TechTreeForm::focusSearch()
{
	W_CONTEXT context = W_CONTEXT::ZeroContext();
	context.mx = searchBox->screenPosX();
	context.my = searchBox->screenPosY();
	searchBox->simulateClick(&context, true);
}

std::shared_ptr<ScrollingView> TechTreeForm::currentView() const
{
	if ((*data)->whole || settings.view == TechTreeView::Tree)
	{
		return tree;
	}
	return settings.view == TechTreeView::Steps ? std::static_pointer_cast<ScrollingView>(steps) : stationsView;
}

void TechTreeForm::geometryChanged()
{
	if (!showResearched)
	{
		return;  // Not set up yet
	}
	const bool compact = height() < 560;
	const int goalHeight = compact ? 30 : GOAL_HEIGHT;
	int y = PADDING + 28;
	const size_t slots = std::min(AutoResearch::goals().size() + 1, AutoResearch::MAX_GOALS);
	for (size_t i = 0; i < goalButtons.size(); ++i)
	{
		const bool set = i < AutoResearch::goals().size();
		goalButtons[i]->show(i < slots);
		goalClearButtons[i]->show(set);
		const bool movable = set && AutoResearch::goals().size() > 1;
		goalUpButtons[i]->show(movable);
		goalDownButtons[i]->show(movable);
		goalButtons[i]->setGeometry(PADDING, y, LIST_WIDTH - (movable ? 24 + 21 : set ? 24 : 0), goalHeight);
		goalUpButtons[i]->setGeometry(PADDING + LIST_WIDTH - 25 - 21, y, 22, goalHeight / 2 + 1);
		goalDownButtons[i]->setGeometry(PADDING + LIST_WIDTH - 25 - 21, y + goalHeight / 2, 22, goalHeight - goalHeight / 2);
		goalClearButtons[i]->setGeometry(PADDING + LIST_WIDTH - 25, y, 25, goalHeight);
		if (i < slots)
		{
			y += goalHeight + 3;
		}
	}
	goalsBottom = y;
	if (!teammates.empty())
	{
		y += LINE;
		for (auto &teammate : teammates)
		{
			teammate.y = y;
			teammate.help->setGeometry(PADDING + LIST_WIDTH - 50, y, 50, 21);
			y += 23;
		}
	}
	y += 4;
	searchBox->setGeometry(PADDING, y, LIST_WIDTH - 27, 24);
	clearButton->setGeometry(PADDING + LIST_WIDTH - 25, y, 25, 24);
	y += 29;
	allTab->setGeometry(PADDING, y, LIST_WIDTH / 2, 24);
	favouritesTab->setGeometry(PADDING + LIST_WIDTH / 2 - 1, y, LIST_WIDTH / 2 + 1, 24);
	y += 24 + LINE;
	results->setGeometry(PADDING, y, LIST_WIDTH, std::max(height() - y - PADDING, 0));

	const int x0 = 2 * PADDING + LIST_WIDTH;
	const int wide = std::max(width() - x0 - PADDING, 0);
	int right = width() - PADDING;
	auto placeRight = [&](const std::shared_ptr<WIDGET> &widget, int buttonWidth, int gap) {
		right -= buttonWidth;
		widget->setGeometry(right, PADDING, buttonWidth, BUTTON_HEIGHT);
		right -= gap;
	};
	placeRight(closeButton, BUTTON_HEIGHT, 6);
	placeRight(backButton, 58, 6);
	placeRight(stationsButton, 74, -1);
	placeRight(stepsButton, 58, -1);
	placeRight(treeButton, 54, 6);
	placeRight(wholeButton, texts.width(WzString::fromUtf8(_("Full tech tree")), font_regular) + 16, 10);
	const int headingWidth = texts.width(heading, font_medium_bold, std::max(right - x0 - 30, 0));
	star->show(!(*data)->whole);
	star->setGeometry(x0 + headingWidth + 6, PADDING, 24, BUTTON_HEIGHT);

	y = PADDING + BUTTON_HEIGHT + 6;
	linesTop = y;
	y += LINE;
	const int stationsLabel = texts.width(WzString::fromUtf8(_("Stations to assign")), font_regular) + 10;
	const int stationPitch = clip((wide - stationsLabel + 5) / static_cast<int>(stationButtons.size()), 45, 86);
	for (size_t i = 0; i < stationButtons.size(); ++i)
	{
		stationButtons[i]->show(showStationPicker);
		stationButtons[i]->setGeometry(x0 + stationsLabel + static_cast<int>(i) * stationPitch, y + 2, stationPitch - 5, 26);
	}
	downtimeRight = x0 + stationsLabel + static_cast<int>(stationButtons.size()) * stationPitch;
	y += showStationPicker ? 32 : 0;
	for (const WzString *line : {&allGoals, &unlocks, &note})
	{
		y += line->isEmpty() ? 0 : LINE;
	}
	footerY = height() - PADDING - 22;
	const int viewHeight = std::max(footerY - 6 - y - 4, 0);
	const auto current = currentView();
	for (const std::shared_ptr<WIDGET> &view : {std::static_pointer_cast<WIDGET>(tree), std::static_pointer_cast<WIDGET>(steps), std::static_pointer_cast<WIDGET>(stationsView)})
	{
		view->show(view == std::static_pointer_cast<WIDGET>(current));
		view->setGeometry(x0, y + 4, wide, viewHeight);
	}

	right = width() - PADDING;
	for (const auto &checkbox : {showResearched, fastest})
	{
		const Vector2i size = checkbox->calculateDesiredDimensions() - Vector2i(checkbox->x(), 0);  // It counts from the left of the form
		right -= size.x;
		checkbox->setGeometry(right, footerY + 2, size.x, size.y);
		right -= 14;
	}
	fastest->show(!(*data)->whole);
	showResearched->show(!(*data)->whole);
	if ((*data)->whole)
	{
		right = width() - PADDING;
	}
	const bool isTree = current == std::static_pointer_cast<ScrollingView>(tree);
	zoomInButton->show(isTree);
	zoomOutButton->show(isTree);
	zoomInButton->setGeometry(right - 24, footerY, 24, 22);
	zoomOutButton->setGeometry(right - 24 - 46 - 24, footerY, 24, 22);
}

void TechTreeForm::display(int xOffset, int yOffset)
{
	const int left = x() + xOffset, top = y() + yOffset;
	pie_UniTransBoxFill(left - 5, top - 5, left + width() + 5, top + height() + 5, pal_RGBA(0, 0, 0, 76));
	pie_UniTransBoxFill(left, top, left + width(), top + height(), pal_RGBA(16, 14, 43, 250));
	iV_Box(left, top, left + width(), top + height(), pal_RGBA(170, 179, 238, 255));

	texts.draw(WzString::fromUtf8(_("Tech Tree")), font_medium_bold, left + PADDING, top + PADDING, colourGold());
	if (!teammates.empty())
	{
		texts.draw(WzString::fromUtf8(_("Teammates' goals")), font_small, left + PADDING, top + goalsBottom + 2, colourText());
		for (const auto &teammate : teammates)
		{
			const int y0 = top + teammate.y;
			pie_UniTransBoxFill(left + PADDING, y0, left + PADDING + LIST_WIDTH - 50, y0 + 21, pal_RGBA(23, 26, 64, 255));
			pie_UniTransBoxFill(left + PADDING, y0, left + PADDING + 3, y0 + 21, pal_GetTeamColour(NetPlay.players[teammate.player].colour));
			const int textY = y0 + (21 - lineHeight(font_small)) / 2;
			const int nameWidth = texts.draw(WzString::fromUtf8(getPlayerName(teammate.player)), font_small, left + PADDING + 8, textY, pal_RGBA(169, 176, 220, 255), 70);
			texts.draw(researchTopicName(teammate.goal), font_small, left + PADDING + 14 + nameWidth, textY, WZCOL_TEXT_BRIGHT, LIST_WIDTH - 50 - 20 - nameWidth);
		}
	}
	texts.draw(resultCount, font_small, left + PADDING, top + results->y() - LINE + 3, colourText());

	const int x0 = left + 2 * PADDING + LIST_WIDTH;
	const int wide = width() - 3 * PADDING - LIST_WIDTH;
	texts.draw(heading, font_medium_bold, x0, top + PADDING + (BUTTON_HEIGHT - lineHeight(font_medium_bold)) / 2, WZCOL_TEXT_BRIGHT, std::max(wholeButton->x() - (2 * PADDING + LIST_WIDTH) - 40, 0));
	int y0 = top + linesTop;
	texts.draw(summary, font_regular, x0, y0, colourGold(), wide);
	y0 += LINE;
	if (showStationPicker)
	{
		texts.draw(WzString::fromUtf8(_("Stations to assign")), font_regular, x0, y0 + 2 + (26 - lineHeight(font_regular)) / 2, WZCOL_TEXT_BRIGHT);
		const int available = left + width() - PADDING - (left + downtimeRight) - 10;
		const WzString percent = WzString::format("%u%%", downtimePercent);
		const PIELIGHT colour = downtimePercent >= 30 ? researchGoalColour(1) : downtimePercent >= 10 ? colourGold() : techColours(TechState::Researched).border;
		const int numberWidth = texts.width(downtime, font_regular_bold) + 6 + texts.width(percent, font_small);
		const int labelWidth = texts.width(WzString::fromUtf8(_("Spare station time")), font_regular) + 8;
		if (available >= numberWidth)
		{
			int x1 = left + width() - PADDING - numberWidth;
			const int textY = y0 + 2 + (26 - lineHeight(font_regular)) / 2;
			if (available >= numberWidth + labelWidth)
			{
				texts.draw(WzString::fromUtf8(_("Spare station time")), font_regular, x1 - labelWidth, textY, WZCOL_TEXT_BRIGHT);
			}
			x1 += texts.draw(downtime, font_regular_bold, x1, textY, colour) + 6;
			texts.draw(percent, font_small, x1, textY + 2, colour);
		}
		y0 += 32;
	}
	for (const auto &line : {std::make_pair(&allGoals, researchGoalColour(1)), std::make_pair(&unlocks, colourText()), std::make_pair(&note, noteColour)})
	{
		if (!line.first->isEmpty())
		{
			texts.draw(*line.first, font_regular, x0, y0, line.second, wide);
			y0 += LINE;
		}
	}

	// What the colours mean
	int legendX = x0;
	const int legendY = top + footerY + 6;
	const int legendEnd = left + (zoomOutButton->visible() ? zoomOutButton->x() : (*data)->whole ? width() : fastest->x()) - 8;
	auto legend = [&](const char *name, PIELIGHT colour) {
		const WzString text = WzString::fromUtf8(name);
		const int needed = 14 + texts.width(text, font_small);
		if (legendX + needed > legendEnd)
		{
			return;
		}
		pie_UniTransBoxFill(legendX, legendY, legendX + 10, legendY + 10, colour);
		texts.draw(text, font_small, legendX + 14, legendY + (10 - lineHeight(font_small)) / 2, colourText());
		legendX += needed + 12;
	};
	if (stationsView->visible())
	{
		for (size_t i = 0; i < (*data)->goals.size(); ++i)
		{
			legend(goalShortTitle(i), researchGoalColour(i));
		}
	}
	else
	{
		const auto &states = (*data)->research.states;
		for (int i = 0; i <= static_cast<int>(TechState::Unavailable); ++i)
		{
			const TechState state = static_cast<TechState>(i);
			if ((state != TechState::NeedsStructure && state != TechState::Unavailable) || std::find(states.begin(), states.end(), state) != states.end())
			{
				legend(techStateName(state), techColours(state).border);
			}
		}
	}
	if (!(*data)->extras.empty())
	{
		legend(_("Extra, for speed"), researchGoalColour(-1));
	}
	if (zoomInButton->visible())
	{
		const WzString text = WzString::format("%d%%", tree->zoom());
		texts.draw(text, font_small, left + zoomInButton->x() - 23 - texts.width(text, font_small) / 2, top + footerY + (22 - lineHeight(font_small)) / 2, WZCOL_TEXT_BRIGHT);
	}
}

void TechTreeForm::run(W_CONTEXT *)
{
	texts.dropUnused();
	if (searchBox->getString() != shownSearch)
	{
		if (searchBox->getString().isEmpty() && searching && slot == 0)
		{
			showEverything();
		}
		updateResults();
	}
	if (realTime - lastRefresh >= REFRESH_INTERVAL_MS)
	{
		refresh(false);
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
		const WzString name = researchTopicName(i).toLower();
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
	shownSearch = searchBox->getString();
	searching = !shownSearch.isEmpty();
	auto found = searchTopics(shownSearch);
	if (searching)
	{
		tree->setHighlights((*data)->whole ? optional<std::set<size_t>>(std::set<size_t>(found.begin(), found.end())) : nullopt);
	}
	else
	{
		tree->setHighlights(nullopt);
	}
	if (settings.favouritesTab)
	{
		found.erase(std::remove_if(found.begin(), found.end(), [](size_t topic) { return !isFavourite(topic); }), found.end());
	}
	const uint16_t position = results->getScrollPosition();
	const bool sameLength = results->numItems() == found.size();
	results->clear();
	for (size_t topic : found)
	{
		auto row = std::make_shared<TechListRow>();
		row->attach(row->name = std::make_shared<TechListButton>());
		row->name->topic = topic;
		row->name->data = data;
		const auto select = action([topic](TechTreeForm &form) { form.selectTopic(topic); });
		row->name->addOnClickHandler([select](W_BUTTON &) { widgScheduleTask(select); });
		row->star = TreeButton::make(row, "", _("Favourite"), action([topic](TechTreeForm &form) {
			toggleFavourite(topic);
			form.updateResults();
			form.updateTexts();
		}));
		row->star->star = isFavourite(topic) ? 1 : 0;
		row->setGeometry(0, 0, LIST_WIDTH, iV_GetTextLineSize(font_regular) + 7);
		results->addItem(row);
	}
	results->setScrollPosition(sameLength ? position : 0);
	const unsigned count = static_cast<unsigned>(found.size());
	resultCount = settings.favouritesTab && found.empty() ? WzString::fromUtf8(_("Click the star beside a tech to keep it here"))
	                                                       : WzString::format(ngettext("%u tech", "%u techs", count), count);
	allTab->selected = !settings.favouritesTab;
	favouritesTab->selected = settings.favouritesTab;
}

void TechTreeForm::changeGoals(const std::vector<size_t> &goals)
{
	AutoResearch::setGoals(goals);
	viewed.reset();
	showWhole = false;
	refresh(true);
	updateResults();
}

void TechTreeForm::selectTopic(size_t topic)
{
	if (topic >= asResearch.size())
	{
		return;
	}
	std::vector<size_t> goals = AutoResearch::goals();
	if ((*data)->research.topics[topic].completed)
	{
		// Nothing to aim for, but the player may want to see where it came from.
		if (viewed != optional<size_t>(topic))
		{
			remember();
			viewed = topic;
			showWhole = false;
			refresh(true);
			updateResults();
		}
		return;
	}
	const auto found = std::find(goals.begin(), goals.end(), topic);
	if (slot > 0)
	{
		if (found != goals.end())
		{
			return;
		}
		remember();
		if (slot < goals.size())
		{
			goals[slot] = topic;
		}
		else
		{
			goals.push_back(topic);
		}
		changeGoals(goals);
		return;
	}
	if (found == goals.begin() && found != goals.end() && !viewed.has_value() && !(*data)->whole)
	{
		return;
	}
	remember();
	if (found != goals.end())
	{
		goals.erase(found);
	}
	else if (!goals.empty())
	{
		goals.erase(goals.begin());
	}
	goals.insert(goals.begin(), topic);
	changeGoals(goals);
}

void TechTreeForm::pickSlot(size_t newSlot)
{
	const bool set = newSlot < AutoResearch::goals().size();
	slot = newSlot == slot && !showWhole && !viewed.has_value() ? 0 : newSlot;
	viewed.reset();
	showWhole = false;
	if (!set && !searchBox->getString().isEmpty())
	{
		searchBox->setString("");
		searching = false;  // Only to start a new search, so the tree stays where it is.
	}
	refresh(true);
	updateResults();
}

void TechTreeForm::clearSlot(size_t cleared)
{
	std::vector<size_t> goals = AutoResearch::goals();
	if (cleared < goals.size())
	{
		remember();
		goals.erase(goals.begin() + cleared);
		slot = 0;
		changeGoals(goals);
	}
}

void TechTreeForm::moveGoal(size_t moved, int step)
{
	std::vector<size_t> goals = AutoResearch::goals();
	const size_t target = step < 0 ? moved - 1 : moved + 1;  // Before the first one this is a very high number.
	if (moved < goals.size() && target < goals.size())
	{
		remember();
		std::swap(goals[moved], goals[target]);
		slot = 0;
		changeGoals(goals);
	}
}

void TechTreeForm::helpTeammate(size_t goal)
{
	std::vector<size_t> goals = AutoResearch::goals();
	if (goals.size() < AutoResearch::MAX_GOALS && std::find(goals.begin(), goals.end(), goal) == goals.end())
	{
		remember();
		goals.push_back(goal);
		slot = 0;
		changeGoals(goals);
	}
}

void TechTreeForm::setView(TechTreeView view)
{
	settings.view = view;
	showWhole = false;  // These three show the way to the goals
	saveSettings();
	refresh(true);
}

void TechTreeForm::setStations(size_t stations)
{
	settings.stations = stations;
	setView(TechTreeView::Stations);
}

/// Shows the whole tree, without giving up the goals.
void TechTreeForm::showEverything()
{
	searchBox->setString("");
	searching = false;
	if (slot == 0 && !(*data)->whole)
	{
		remember();
		showWhole = true;
		viewed.reset();
	}
	refresh(true);
	updateResults();
	focusSearch();
}

/// The button for the whole tree: always shows it, whatever was searched for or picked. Again goes back to the goals.
void TechTreeForm::toggleWhole()
{
	if ((*data)->whole)
	{
		showWhole = false;
	}
	else
	{
		remember();
		showWhole = true;
		viewed.reset();
	}
	slot = 0;
	searchBox->setString("");
	searching = false;
	refresh(true);
	updateResults();
}

void TechTreeForm::goBack()
{
	if (history.empty())
	{
		return;
	}
	const Place place = history.back();
	history.pop_back();
	slot = 0;
	changeGoals(place.goals);
	viewed = place.viewed;
	showWhole = place.whole;
	refresh(true);
}

void TechTreeForm::updateTeammates()
{
	const auto latest = AutoResearch::teammateGoals();
	std::vector<std::pair<uint32_t, size_t>> wanted;
	for (const auto &teammate : latest)
	{
		wanted.emplace_back(teammate.player, teammate.goals.front());
	}
	if (wanted.size() > 4)
	{
		wanted.resize(4);  // The search needs room as well
	}
	const bool same = wanted.size() == teammates.size() && std::equal(wanted.begin(), wanted.end(), teammates.begin(), [](const std::pair<uint32_t, size_t> &a, const TeammateRow &b) {
		return a.first == b.player && a.second == b.goal;
	});
	if (!same)
	{
		for (const auto &teammate : teammates)
		{
			detach(teammate.help);
		}
		teammates.clear();
		for (const auto &teammate : wanted)
		{
			TeammateRow row;
			row.player = teammate.first;
			row.goal = teammate.second;
			const size_t goal = row.goal;
			row.help = TreeButton::make(shared_from_this(), "", _("Add this to your own goals"), action([goal](TechTreeForm &form) { form.helpTeammate(goal); }));
			row.help->FontID = font_small;
			teammates.push_back(row);
		}
	}
	const auto &goals = AutoResearch::goals();
	for (const auto &teammate : teammates)
	{
		const bool done = (*data)->research.topics[teammate.goal].completed;
		const bool added = std::find(goals.begin(), goals.end(), teammate.goal) != goals.end();
		teammate.help->pText = WzString::fromUtf8(done ? _("Done") : added ? _("Added") : _("Help"));
		teammate.help->setEnabled(!done && !added && goals.size() < AutoResearch::MAX_GOALS);
	}
}

/// Puts the columns of the plan in the order of the real stations. The plan itself doesn't care which one does what.
static void matchStations(TechTreeData &data)
{
	const auto stations = AutoResearch::autoStations();
	if (stations.empty() || stations.size() != data.stations)
	{
		return;
	}
	constexpr size_t NONE = SIZE_MAX;
	std::vector<size_t> columnOf(stations.size(), NONE);
	std::vector<bool> taken(stations.size(), false);
	for (const auto &job : data.plan.jobs)
	{
		for (size_t i = 0; i < stations.size() && job.startMs == 0; ++i)
		{
			if (!taken[i] && columnOf[job.station] == NONE && stations[i].topic == job.topic)
			{
				columnOf[job.station] = i;
				taken[i] = true;
			}
		}
	}
	for (auto &column : columnOf)
	{
		if (column == NONE)
		{
			column = std::find(taken.begin(), taken.end(), false) - taken.begin();
			taken[column] = true;
		}
	}
	for (auto &job : data.plan.jobs)
	{
		job.station = columnOf[job.station];
	}
	data.autoStations = stations;
}

void TechTreeForm::refresh(bool resetScroll)
{
	lastRefresh = realTime;
	const auto &goals = AutoResearch::goals();
	auto latest = std::make_shared<TechTreeData>();
	latest->research = readResearch();
	if (latest->research.topics.empty())
	{
		return;
	}
	if (goals != shownGoals)
	{
		resetScroll = true;
		shownGoals = goals;
	}
	if (slot > goals.size() || slot >= AutoResearch::MAX_GOALS)
	{
		slot = 0;
	}
	latest->whole = !viewed.has_value() && (showWhole || goals.empty());
	latest->stations = std::max<size_t>(settings.stations, 1);
	if (viewed.has_value())
	{
		latest->goals = {*viewed};
	}
	else
	{
		latest->goals = goals;
	}
	latest->plan = latest->research.plan(latest->goals, latest->stations, AutoResearch::fastestRoute());
	latest->extras.insert(latest->plan.extraTopics.begin(), latest->plan.extraTopics.end());
	if (!latest->whole && !viewed.has_value())
	{
		matchStations(*latest);
	}
	const bool wasWhole = (*data)->whole;
	*data = latest;
	if (resetScroll || wasWhole != latest->whole)
	{
		resetScroll = true;
		tree->setZoom(latest->whole ? 2 : TechTreeCanvas::ZOOM_LEVELS.size() - 1);
	}
	updateTeammates();
	updateTexts();
	tree->setData(latest, resetScroll);
	steps->setData(latest, resetScroll);
	stationsView->setData(latest, resetScroll);
}

static WzString formatNumber(uint64_t number)
{
	return WzString::format("%u", static_cast<unsigned>(number));
}

void TechTreeForm::updateTexts()
{
	const TechTreeData &now = **data;
	const auto &goals = AutoResearch::goals();
	const auto &topics = now.research.topics;
	summary = allGoals = unlocks = note = "";
	showStationPicker = false;

	// Finish times of the player's own goals, also while looking at something else.
	const auto ownPlan = now.goals == goals ? now.plan : now.research.plan(goals, now.stations, AutoResearch::fastestRoute());
	for (size_t i = 0; i < goalButtons.size(); ++i)
	{
		auto &button = *goalButtons[i];
		const bool set = i < goals.size();
		button.selected = i == slot && !showWhole && !viewed.has_value();
		button.edge = button.selected ? researchGoalColour(i) : pal_RGBA(74, 77, 120, 255);
		goalClearButtons[i]->edge = button.edge;
		goalUpButtons[i]->edge = button.edge;
		goalUpButtons[i]->setEnabled(i > 0);
		goalDownButtons[i]->edge = button.edge;
		goalDownButtons[i]->setEnabled(i + 1 < goals.size());
		button.pText = set ? researchTopicName(goals[i]) : WzString::fromUtf8(button.selected || i == 0 ? _("Click any tech") : _("Add a goal"));
		button.detail = set && ownPlan.goalMs[i].has_value() ? formatResearchTime(*ownPlan.goalMs[i]) : WzString();
	}

	if (now.whole)
	{
		heading = WzString::fromUtf8(_("Whole tech tree"));
		const unsigned researched = static_cast<unsigned>(std::count_if(topics.begin(), topics.end(), [](const ResearchPath::Topic &topic) { return topic.completed; }));
		summary = WzString::format(_("%u techs, %u researched"), static_cast<unsigned>(topics.size()), researched);
		unlocks = WzString::fromUtf8(_("Click any tech to make it your primary research goal."));
	}
	else
	{
		const size_t target = now.goals.front();
		heading = researchTopicName(target);
		star->star = isFavourite(target) ? 1 : 0;
		unlocks = describeTopic(asResearch[target]);
		const auto path = ResearchPath::findPath(topics, {target}, false);
		if (topics[target].completed)
		{
			summary = WzString::fromUtf8(_("You have already researched this."));
		}
		else if (!path.reachable())
		{
			WzString names;
			for (size_t topic : path.blockedTopics)
			{
				appendToList(names, researchTopicName(topic));
			}
			summary = WzString::format(_("Out of reach: %s can't be researched in this game."), names.toUtf8().c_str());
		}
		else
		{
			showStationPicker = true;
			const bool fast = AutoResearch::fastestRoute();
			for (size_t i = 0; i < stationButtons.size(); ++i)
			{
				const auto plan = now.research.plan({target}, i + 1, fast);
				stationButtons[i]->detail = plan.goalMs.front().has_value() ? formatResearchTime(*plan.goalMs.front()) : WzString();
				stationButtons[i]->selected = i + 1 == now.stations;
			}
			const auto quickest = now.research.plan({target}, now.stations, true);
			uint64_t extraPower = 0;
			for (size_t topic : quickest.extraTopics)
			{
				extraPower += topics[topic].power;
			}
			const uint64_t ms = fast ? quickest.goalMs.front().value_or(0) : now.plan.goalMs.front().value_or(0);
			const unsigned count = static_cast<unsigned>(path.neededCount + (fast ? quickest.extraTopics.size() : 0));
			summary = WzString::format(ngettext("%u tech to go", "%u techs to go", count), count)
				+ ", " + WzString::format(_("%u power"), static_cast<unsigned>(path.neededPower + (fast ? extraPower : 0))) + ". "
				+ WzString::format(ngettext("About %s with %u station, if you have enough power.", "About %s with %u stations, if you have enough power.", static_cast<unsigned long>(now.stations)),
				                   formatResearchTime(ms).toUtf8().c_str(), static_cast<unsigned>(now.stations));
			const unsigned withoutPower = static_cast<unsigned>(std::count_if(now.autoStations.begin(), now.autoStations.end(), [](const AutoResearch::StationInfo &station) { return station.needsPower; }));
			if (withoutPower > 0)
			{
				summary += " " + WzString::format(ngettext("%u station is waiting for power.", "%u stations are waiting for power.", withoutPower), withoutPower);
			}

			const unsigned extraCount = static_cast<unsigned>(quickest.extraTopics.size());
			const std::string saved = formatResearchTime(quickest.savedFirstGoalMs).toUtf8(), cost = formatNumber(extraPower).toUtf8();
			noteColour = researchGoalColour(-1);
			note = extraCount == 0 ? WzString::fromUtf8(_("The direct route is also the fastest."))
				: fast ? WzString::format(ngettext("Fastest route: %u extra tech to speed up research. Saves %s, costs %s more power.", "Fastest route: %u extra techs to speed up research. Saves %s, costs %s more power.", extraCount), extraCount, saved.c_str(), cost.c_str())
				: WzString::format(_("Direct route: only the techs you need. The fastest route saves %s for %s more power."), saved.c_str(), cost.c_str());

			for (const auto &step : path.steps)
			{
				if (step.needed && now.research.states[step.topic] == TechState::NeedsStructure)
				{
					noteColour = techColours(TechState::NeedsStructure).border;
					note = WzString::format(_("%s needs a building first: %s"), researchTopicName(step.topic).toUtf8().c_str(), missingResearchStructuresText(asResearch[step.topic]).toUtf8().c_str());
					break;
				}
			}
			if (now.goals.size() > 1)
			{
				const auto all = ResearchPath::findPath(topics, now.goals, false, now.plan.extraTopics);
				allGoals = WzString::format(_("All %u goals: %u techs, %u power, done in %s. Lower goals only use idle stations."), static_cast<unsigned>(now.goals.size()),
				                            static_cast<unsigned>(all.neededCount), static_cast<unsigned>(all.neededPower), formatResearchTime(now.plan.totalMs).toUtf8().c_str());
			}
			downtime = formatResearchTime(now.plan.downtimeMs);
			const uint64_t whole = now.plan.totalMs * now.stations;
			downtimePercent = whole > 0 ? static_cast<unsigned>((now.plan.downtimeMs * 100 + whole / 2) / whole) : 0;
		}
	}

	fastest->pText = WzString::fromUtf8(AutoResearch::fastestRoute() ? _("Fastest route") : _("Direct route"));
	fastest->setIsChecked(AutoResearch::fastestRoute());
	showResearched->setIsChecked(settings.showResearched);
	wholeButton->selected = now.whole;
	treeButton->selected = !now.whole && settings.view == TechTreeView::Tree;
	stepsButton->selected = !now.whole && settings.view == TechTreeView::Steps;
	stationsButton->selected = !now.whole && settings.view == TechTreeView::Stations;
	const bool hasRoute = !now.goals.empty();
	treeButton->setEnabled(hasRoute);
	stepsButton->setEnabled(hasRoute);
	stationsButton->setEnabled(hasRoute);
	backButton->setEnabled(!history.empty());
	zoomInButton->setEnabled(tree->canZoom(1));
	zoomOutButton->setEnabled(tree->canZoom(-1));
	geometryChanged();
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
			const int formWidth = std::min(width() - 20, 1220);
			const int formHeight = std::min(height() - 40, 780);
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

bool techTreeScreenIsOpen()
{
	return psCurrentTechTreeScreen != nullptr;
}

void toggleTechTreeScreen()
{
	if (psCurrentTechTreeScreen)
	{
		closeTechTreeScreen();
		return;
	}
	if (asResearch.empty() || selectedPlayer >= MAX_PLAYERS)
	{
		return;
	}
	loadSettings();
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
	texts.clear();
	AutoResearch::applyNow();
}
