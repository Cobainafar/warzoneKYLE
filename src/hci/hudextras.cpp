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
 *  Small additions to the in-game display. See hudextras.h.
 */

#include "hudextras.h"
#include "orderbox.h"

#include "lib/framework/frame.h"
#include "lib/framework/i18n.h"
#include "lib/framework/input.h"
#include "lib/framework/wzapp.h"
#include "lib/ivis_opengl/pieblitfunc.h"
#include "lib/ivis_opengl/piepalette.h"
#include "lib/ivis_opengl/screen.h"
#include "lib/netplay/netplay.h"
#include "lib/widget/button.h"
#include "lib/widget/paragraph.h"
#include "../autoresearch.h"
#include "../defenceorders.h"
#include "../display3d.h"
#include "../hci.h"
#include "../intfac.h"
#include "../intorder.h"
#include "../multiplay.h"
#include "../power.h"
#include "../radar.h"
#include "../screens/techtreescreen.h"
#include "../sensorline.h"
#include "../structuredef.h"

#include <algorithm>
#include <array>
#include <optional>
#include <vector>

namespace
{

bool isPlaying()
{
	return selectedPlayer < MAX_PLAYERS && !NETisReplay() && !(bMultiPlayer && NetPlay.players[selectedPlayer].isSpectator);
}

WzString shortened(WzString name, int available)
{
	if (static_cast<int>(iV_GetTextWidth(name, font_small)) <= available)
	{
		return name;
	}
	while (!name.isEmpty() && static_cast<int>(iV_GetTextWidth(name + "...", font_small)) > available)
	{
		name.truncate(name.length() - 1);
	}
	return name + "...";
}

/// Next to the power bar: what gets power first. All choices are visible, and a marker slides to the one that is active.
class PowerPrioritySelector: public W_BUTTON
{
	static constexpr int OPTION_WIDTH = 68;
	static constexpr int OPTION_HEIGHT = 18;
	static constexpr int GAP = 12;         ///< To the power bar and the minimap
	static constexpr unsigned SLIDE_MS = 160;

public:
	PowerPrioritySelector(const std::shared_ptr<WIDGET> &_powerBar): powerBar(_powerBar) {}

	std::string getTip() override
	{
		const auto option = optionAt(mouseX() - screenPosX(), mouseY() - screenPosY());
		const char *tip = "";
		switch (option.value_or(shown()))
		{
		case PowerPriority::Balanced: tip = _("Power goes to whatever asked first."); break;
		case PowerPriority::Research: tip = _("Research gets power first. Production and building wait while it saves up."); break;
		case PowerPriority::Production: tip = _("Production gets power first. Research and building wait while it saves up."); break;
		case PowerPriority::Building: tip = _("Building gets power first. Research and production wait while it saves up."); break;
		}
		return tip;
	}

	bool hitTest(int x, int y) const override
	{
		return isShown() && W_BUTTON::hitTest(x, y);
	}

	void released(W_CONTEXT *context, WIDGET_KEY key) override
	{
		const bool wasDown = (getState() & WBUT_DOWN) != 0;
		W_BUTTON::released(context, key);
		const auto option = optionAt(context->mx - x(), context->my - y());
		if (wasDown && isPlaying() && option.has_value() && *option != shown() && sendPowerPriority(selectedPlayer, *option))
		{
			wanted = *option;
		}
	}

protected:
	void run(W_CONTEXT *context) override
	{
		W_BUTTON::run(context);
		for (auto &text : texts)
		{
			text.tick();
		}
		if (isPlaying() && wanted == getPowerPriority(selectedPlayer))
		{
			wanted.reset();
		}
		// Beside the power bar, or in a column if the minimap is too close
		const int left = POW_X + POW_BARWIDTH + GAP;
		const int right = radarVisible() ? radarLeft() : pie_GetVideoBufferWidth();
		upright = left + OPTION_WIDTH * static_cast<int>(POWER_PRIORITY_COUNT) + GAP > right;
		const int columns = upright ? 1 : POWER_PRIORITY_COUNT, rows = upright ? POWER_PRIORITY_COUNT : 1;
		const int bottom = POW_Y + 14;
		setGeometry(left, bottom - rows * OPTION_HEIGHT, columns * OPTION_WIDTH, rows * OPTION_HEIGHT);

		const float target = static_cast<float>(shown());
		const float step = static_cast<float>(realTime - lastRun) / SLIDE_MS;
		marker = marker < target ? std::min(marker + step * std::max(target - markerFrom, 1.f), target) : std::max(marker - step * std::max(markerFrom - target, 1.f), target);
		if (marker == target)
		{
			markerFrom = target;
		}
		lastRun = realTime;
	}

	void display(int xOffset, int yOffset) override
	{
		if (!isShown())
		{
			return;
		}
		static const std::array<PIELIGHT, POWER_PRIORITY_COUNT> COLOURS = {{
			pal_RGBA(195, 200, 236, 255), pal_RGBA(125, 255, 138, 255), pal_RGBA(120, 190, 255, 255), pal_RGBA(255, 176, 72, 255)
		}};
		const std::array<const char *, POWER_PRIORITY_COUNT> labels = {{_("Balanced"), _("Research"), _("Production"), _("Building")}};
		const int x0 = x() + xOffset, y0 = y() + yOffset;
		const size_t active = static_cast<size_t>(shown());
		pie_UniTransBoxFill(x0, y0, x0 + width(), y0 + height(), pal_RGBA(20, 17, 62, 230));
		const auto hovered = (getState() & WBUT_HIGHLIGHT) != 0 ? optionAt(mouseX() - x0, mouseY() - y0) : std::nullopt;
		if (hovered.has_value() && *hovered != shown())
		{
			const int hoverX = x0 + offsetX(static_cast<float>(*hovered)), hoverY = y0 + offsetY(static_cast<float>(*hovered));
			pie_UniTransBoxFill(hoverX, hoverY, hoverX + OPTION_WIDTH, hoverY + OPTION_HEIGHT, pal_RGBA(255, 255, 255, 40));
		}
		iV_Box(x0, y0, x0 + width(), y0 + height(), pal_RGBA(109, 114, 180, 255));
		const int markerX = x0 + offsetX(marker), markerY = y0 + offsetY(marker);
		pie_UniTransBoxFill(markerX + 1, markerY + 1, markerX + OPTION_WIDTH - 1, markerY + OPTION_HEIGHT - 1, COLOURS[active]);
		for (size_t i = 0; i < labels.size(); ++i)
		{
			WzCachedText &text = texts[i];
			text.setText(WzString::fromUtf8(labels[i]), font_small);
			const int textX = x0 + offsetX(static_cast<float>(i)) + (OPTION_WIDTH - text->width()) / 2;
			const int textY = y0 + offsetY(static_cast<float>(i)) + (OPTION_HEIGHT - text->lineSize()) / 2 - text->aboveBase();
			const bool marked = std::abs(marker - static_cast<float>(i)) < 0.5f;
			text->render(textX, textY, marked ? pal_RGBA(12, 12, 36, 255) : pal_RGBA(195, 200, 236, 255));
		}
	}

private:
	int offsetX(float option) const { return upright ? 0 : static_cast<int>(option * OPTION_WIDTH); }
	int offsetY(float option) const { return upright ? static_cast<int>(option * OPTION_HEIGHT) : 0; }

	std::optional<PowerPriority> optionAt(int localX, int localY) const
	{
		if (localX < 0 || localY < 0 || localX >= width() || localY >= height())
		{
			return std::nullopt;
		}
		return static_cast<PowerPriority>(upright ? localY / OPTION_HEIGHT : localX / OPTION_WIDTH);
	}

	bool isShown() const
	{
		const auto bar = powerBar.lock();
		return bar != nullptr && bar->visible() && isPlaying();
	}

	PowerPriority shown() const
	{
		return wanted.value_or(isPlaying() ? getPowerPriority(selectedPlayer) : PowerPriority::Balanced);
	}

	std::weak_ptr<WIDGET> powerBar;
	std::optional<PowerPriority> wanted;  ///< Until the change has reached the game
	std::array<WzCachedText, POWER_PRIORITY_COUNT> texts;
	bool upright = false;
	float marker = 0, markerFrom = 0;     ///< Where the marker is, and where it started
	unsigned lastRun = 0;
};

struct LineKind
{
	const char *name, *showTip, *hideTip;  ///< Not translated yet
	PIELIGHT colour;
	const bool &shown;
	void (*toggle)();
};

const LineKind SENSOR_LINE = {
	N_("Sensor line"),
	N_("Show a line around everything that your units and buildings can see, on the ground and on the minimap"),
	N_("Hide the line around everything that your units and buildings can see"),
	pal_RGBA(70, 225, 255, 255), showSensorLine, toggleSensorLine
};
const LineKind RANGE_LINE = {
	N_("Range line"),
	N_("Show a line around everything that your defences can shoot at, or only the selected defences or units"),
	N_("Hide the line around what your defences and units can shoot at"),
	pal_RGBA(255, 165, 61, 255), showRangeLine, toggleRangeLine
};

/// Above the power priority: switches one of the lines on the ground
class LineSwitch: public W_BUTTON
{
	static constexpr int HEIGHT = 18;
	static constexpr int GAP = 4;

public:
	LineSwitch(const LineKind &_line, const std::shared_ptr<WIDGET> &_powerBar, const std::shared_ptr<WIDGET> &_below): line(_line), powerBar(_powerBar), below(_below) {}

	std::string getTip() override
	{
		return gettext(line.shown ? line.hideTip : line.showTip);
	}

	bool hitTest(int x, int y) const override
	{
		return isShown() && W_BUTTON::hitTest(x, y);
	}

	void released(W_CONTEXT *context, WIDGET_KEY key) override
	{
		const bool wasDown = (getState() & WBUT_DOWN) != 0;
		W_BUTTON::released(context, key);
		if (wasDown && isShown())
		{
			line.toggle();
		}
	}

protected:
	void run(W_CONTEXT *context) override
	{
		W_BUTTON::run(context);
		text.tick();
		text.setText(WzString::fromUtf8(gettext(line.name)), font_small);
		if (const auto widget = below.lock())
		{
			const int textWidth = std::max<int>(iV_GetTextWidth(gettext(SENSOR_LINE.name), font_small), iV_GetTextWidth(gettext(RANGE_LINE.name), font_small));
			setGeometry(widget->x(), widget->y() - GAP - HEIGHT, textWidth + 28, HEIGHT);
		}
	}

	void display(int xOffset, int yOffset) override
	{
		if (!isShown())
		{
			return;
		}
		const int x0 = x() + xOffset, y0 = y() + yOffset;
		pie_UniTransBoxFill(x0, y0, x0 + width(), y0 + height(), pal_RGBA(20, 17, 62, 230));
		if ((getState() & WBUT_HIGHLIGHT) != 0)
		{
			pie_UniTransBoxFill(x0, y0, x0 + width(), y0 + height(), pal_RGBA(255, 255, 255, 40));
		}
		iV_Box(x0, y0, x0 + width(), y0 + height(), pal_RGBA(109, 114, 180, 255));
		if (line.shown)
		{
			pie_UniTransBoxFill(x0 + 6, y0 + 5, x0 + 14, y0 + 13, line.colour);
		}
		iV_Box(x0 + 6, y0 + 5, x0 + 14, y0 + 13, pal_RGBA(195, 200, 236, 255));
		text->render(x0 + 20, y0 + (height() - text->lineSize()) / 2 - text->aboveBase(), line.shown ? WZCOL_TEXT_BRIGHT : pal_RGBA(195, 200, 236, 255));
	}

private:
	bool isShown() const
	{
		const auto bar = powerBar.lock();
		return bar != nullptr && bar->visible() && isPlaying();
	}

	const LineKind &line;
	std::weak_ptr<WIDGET> powerBar, below;
	WzCachedText text;
};

/// Above the minimap: how far the research goals are
class ResearchGoalsPanel: public W_BUTTON
{
	static constexpr int WIDTH = 177;
	static constexpr int LINE_HEIGHT = 17;
	static constexpr int PADDING = 2;
	static constexpr int GAP = 8;        ///< To the edges of the screen
	static constexpr int RADAR_GAP = 3;
	static constexpr int TEXT_LEFT = 11;
	static constexpr int TEXT_RIGHT = 5;
	static constexpr int BAR_HEIGHT = 4;
	static constexpr unsigned REFRESH_MS = 1000;

public:
	ResearchGoalsPanel()
	{
		addOnClickHandler([](W_BUTTON &) { widgScheduleTask([]() { toggleTechTreeScreen(); }); });
	}

	std::string getTip() override
	{
		std::string tip = _("Your research goals. Click to open the tech tree.");
		for (const Line &line : lines)
		{
			tip += "\n" + astringf(_("%s: %u%% of its research done"), researchTopicName(line.progress.topic).toUtf8().c_str(), line.progress.percent);
		}
		return tip;
	}

	bool hitTest(int x, int y) const override
	{
		return !lines.empty() && W_BUTTON::hitTest(x, y);
	}

protected:
	void run(W_CONTEXT *context) override
	{
		W_BUTTON::run(context);
		if (!isPlaying())
		{
			lines.clear();
			return;
		}
		if (realTime - lastRefresh >= REFRESH_MS || shownGoals != AutoResearch::goals())
		{
			refresh();
		}
		for (Line &line : lines)
		{
			line.name.tick();
			line.time.tick();
		}
		const int panelHeight = static_cast<int>(lines.size()) * LINE_HEIGHT + PADDING * 2;
		const int screenWidth = pie_GetVideoBufferWidth();
		const int left = std::min(radarMiddle() - WIDTH / 2, screenWidth - WIDTH - GAP);
		const int bottom = radarVisible() ? radarTop() - RADAR_GAP : pie_GetVideoBufferHeight() - GAP * 3;
		setGeometry(std::max(left, 0), std::max(bottom - panelHeight, 0), WIDTH, panelHeight);
	}

	void display(int xOffset, int yOffset) override
	{
		if (lines.empty())
		{
			return;
		}
		const int x0 = x() + xOffset, y0 = y() + yOffset;
		const bool highlighted = (getState() & (WBUT_HIGHLIGHT | WBUT_DOWN)) != 0;
		pie_UniTransBoxFill(x0, y0, x0 + width(), y0 + height(), highlighted ? pal_RGBA(38, 34, 98, 230) : pal_RGBA(20, 17, 62, 209));
		iV_Box(x0, y0, x0 + width(), y0 + height(), pal_RGBA(124, 132, 214, 255));
		for (size_t i = 0; i < lines.size(); ++i)
		{
			Line &line = lines[i];
			const PIELIGHT colour = researchGoalColour(static_cast<int>(i));
			const int top = y0 + PADDING + static_cast<int>(i) * LINE_HEIGHT;
			const int textLeft = x0 + TEXT_LEFT, right = x0 + width() - TEXT_RIGHT;
			pie_UniTransBoxFill(x0 + 4, top + 1, x0 + 7, top + LINE_HEIGHT - 1, colour);
			line.name->render(textLeft, top - line.name->aboveBase(), WZCOL_TEXT_BRIGHT);
			line.time->render(right - line.time->width(), top - line.time->aboveBase(), line.timeColour);
			const int barTop = top + LINE_HEIGHT - BAR_HEIGHT - 1;
			pie_UniTransBoxFill(textLeft, barTop, right, barTop + BAR_HEIGHT, pal_RGBA(10, 9, 32, 255));
			iV_Box(textLeft, barTop, right, barTop + BAR_HEIGHT, pal_RGBA(74, 77, 120, 255));
			const int filled = (right - textLeft - 2) * static_cast<int>(line.progress.percent) / 100;
			if (filled > 0)
			{
				pie_UniTransBoxFill(textLeft + 1, barTop + 1, textLeft + 1 + filled, barTop + BAR_HEIGHT - 1, colour);
			}
		}
	}

private:
	struct Line
	{
		AutoResearch::GoalProgress progress;
		WzCachedText name, time;
		PIELIGHT timeColour;
	};

	void refresh()
	{
		lastRefresh = realTime;
		shownGoals = AutoResearch::goals();
		const auto progress = AutoResearch::goalProgress();
		const bool anyAuto = AutoResearch::autoCount() > 0;
		lines.resize(progress.size());
		for (size_t i = 0; i < progress.size(); ++i)
		{
			Line &line = lines[i];
			line.progress = progress[i];
			line.timeColour = pal_RGBA(255, 212, 92, 255);
			WzString time;
			if (progress[i].needsPower)
			{
				time = WzString::fromUtf8(_("No power"));
				line.timeColour = pal_RGBA(255, 176, 32, 255);
			}
			else if (!anyAuto)
			{
				time = WzString::fromUtf8(_("Auto is off"));
				line.timeColour = pal_RGBA(185, 187, 223, 255);
			}
			else
			{
				time = progress[i].leftMs.has_value() ? formatResearchTime(*progress[i].leftMs) : WzString::fromUtf8(_("Blocked"));
			}
			line.time.setText(time, font_small);
			const int available = WIDTH - TEXT_LEFT - TEXT_RIGHT - 6 - line.time->width();
			line.name.setText(shortened(researchTopicName(progress[i].topic), available), font_small);
		}
	}

	std::vector<Line> lines;
	std::vector<size_t> shownGoals;
	unsigned lastRefresh = 0;
};

/// For the order box, if units are selected
OrderBoxRows unitOrderRows()
{
	return isPlaying() ? intOrderBoxRows() : OrderBoxRows();
}

/// For the order box, if defences are selected
OrderBoxRows defenceOrderRows()
{
	if (!isPlaying())
	{
		return {};
	}
	const auto defences = selectedDefences();
	if (defences.empty())
	{
		return {};
	}
	const auto makeButton = [&defences](OrderBoxGroup &group, DefenceChoice choice, uint8_t DEFENCE_ORDERS::*order, uint8_t value, uint16_t imageUp, uint16_t imageDown, const char *tip) {
		bool possible = false, lit = true;  // It is only lit if it applies to all that can have it.
		for (const STRUCTURE *psStruct : defences)
		{
			if (defenceHasChoice(psStruct, choice, value))
			{
				possible = true;
				lit = lit && psStruct->defenceOrders.*order == value;
			}
		}
		if (possible)
		{
			group.push_back({imageUp, imageDown, tip, lit, [choice, value, lit]() { sendDefenceChoice(selectedDefences(), choice, lit ? 0 : value); }});
		}
	};
	OrderBoxGroup unit, range, health;
	makeButton(unit, DefenceChoice::Unit, &DEFENCE_ORDERS::unit, DEFENCE_TANKS, IMAGE_ORD_DEF_TANK_UP, IMAGE_ORD_DEF_TANK_DOWN, _("Tanks First"));
	makeButton(unit, DefenceChoice::Unit, &DEFENCE_ORDERS::unit, DEFENCE_CYBORGS, IMAGE_ORD_DEF_CYBORG_UP, IMAGE_ORD_DEF_CYBORG_DOWN, _("Cyborgs First"));
	makeButton(unit, DefenceChoice::Unit, &DEFENCE_ORDERS::unit, DEFENCE_AIRCRAFT, IMAGE_ORD_DEF_AIRCRAFT_UP, IMAGE_ORD_DEF_AIRCRAFT_DOWN, _("Aircraft First"));
	makeButton(range, DefenceChoice::Range, &DEFENCE_ORDERS::range, DEFENCE_NEAREST, IMAGE_ORD_DEF_NEAREST_UP, IMAGE_ORD_DEF_NEAREST_DOWN, _("Nearest"));
	makeButton(range, DefenceChoice::Range, &DEFENCE_ORDERS::range, DEFENCE_FURTHEST, IMAGE_ORD_DEF_FURTHEST_UP, IMAGE_ORD_DEF_FURTHEST_DOWN, _("Furthest"));
	makeButton(health, DefenceChoice::Health, &DEFENCE_ORDERS::health, DEFENCE_MOST_DAMAGED, IMAGE_ORD_DEF_DAMAGED_UP, IMAGE_ORD_DEF_DAMAGED_DOWN, _("Most Damaged"));
	makeButton(health, DefenceChoice::Health, &DEFENCE_ORDERS::health, DEFENCE_STRONGEST, IMAGE_ORD_DEF_STRONGEST_UP, IMAGE_ORD_DEF_STRONGEST_DOWN, _("Strongest"));
	OrderBoxRows rows;
	for (auto &group : {unit, range, health})
	{
		if (!group.empty())
		{
			rows.push_back({group});
		}
	}
	return rows;
}

} // anonymous namespace

void addHudExtras(const std::shared_ptr<WIDGET> &parent, const std::shared_ptr<WIDGET> &powerBar)
{
	const auto priority = std::make_shared<PowerPrioritySelector>(powerBar);
	parent->attach(priority);
	const auto rangeSwitch = std::make_shared<LineSwitch>(RANGE_LINE, powerBar, priority);
	parent->attach(rangeSwitch);
	parent->attach(std::make_shared<LineSwitch>(SENSOR_LINE, powerBar, rangeSwitch));
	parent->attach(std::make_shared<ResearchGoalsPanel>());
	static bool added = false;
	if (!added)
	{
		addOrderBoxProvider(unitOrderRows);
		addOrderBoxProvider(defenceOrderRows);
		added = true;
	}
	parent->attach(makeOrderBox(powerBar));
}
