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
 *  A box with order buttons. See orderbox.h.
 */

#include "orderbox.h"

#include "lib/framework/frame.h"
#include "lib/framework/input.h"
#include "lib/ivis_opengl/bitimage.h"
#include "lib/ivis_opengl/pieblitfunc.h"
#include "lib/ivis_opengl/piepalette.h"
#include "lib/ivis_opengl/screen.h"
#include "lib/widget/button.h"
#include "../hci.h"
#include "../intfac.h"
#include "../intimage.h"

#include <algorithm>

namespace
{

constexpr int BUTTON_WIDTH = 36, BUTTON_HEIGHT = 24;
constexpr int BUTTON_GAP = 2, ROW_GAP = 4, GROUP_GAP = 12, PADDING = 8;
constexpr int GAP = 6;  ///< To the reticule and the middle console

std::vector<std::function<OrderBoxRows ()>> &providers()
{
	static std::vector<std::function<OrderBoxRows ()>> list;
	return list;
}

int groupWidth(const OrderBoxGroup &group)
{
	return static_cast<int>(group.size()) * (BUTTON_WIDTH + BUTTON_GAP) - BUTTON_GAP;
}

int rowWidth(const OrderBoxRow &row)
{
	int total = -GROUP_GAP;
	for (const auto &group : row)
	{
		total += groupWidth(group) + GROUP_GAP;
	}
	return total;
}

class OrderBox: public W_BUTTON
{
public:
	OrderBox(const std::shared_ptr<WIDGET> &_powerBar): powerBar(_powerBar) {}

	std::string getTip() override
	{
		const OrderBoxButton *button = buttonAt(mouseX() - screenPosX(), mouseY() - screenPosY());
		return button != nullptr ? button->tip : "";
	}

	bool hitTest(int x, int y) const override
	{
		return isShown() && W_BUTTON::hitTest(x, y);
	}

	void clicked(W_CONTEXT *context, WIDGET_KEY key) override
	{
		W_BUTTON::clicked(context, key);
		const OrderBoxButton *button = buttonAt(context->mx - x(), context->my - y());
		pressedTip = button != nullptr ? button->tip : nullptr;
	}

	void released(W_CONTEXT *context, WIDGET_KEY key) override
	{
		const bool wasDown = (getState() & WBUT_DOWN) != 0;
		W_BUTTON::released(context, key);
		const OrderBoxButton *button = buttonAt(context->mx - x(), context->my - y());
		if (wasDown && key == WKEY_PRIMARY && isShown() && button != nullptr && button->tip == pressedTip)
		{
			const auto onClick = button->onClick;  // The button may be gone once it has done something.
			onClick();
		}
	}

	bool isShown() const
	{
		const auto bar = powerBar.lock();
		return !rows.empty() && bar != nullptr && bar->visible();
	}

protected:
	void run(W_CONTEXT *context) override
	{
		W_BUTTON::run(context);
		rows.clear();
		for (const auto &provider : providers())
		{
			rows = provider();
			if (!rows.empty())
			{
				break;
			}
		}
		if (rows.empty())
		{
			return;
		}
		int boxWidth = 0;
		for (const auto &row : rows)
		{
			boxWidth = std::max(boxWidth, rowWidth(row));
		}
		boxWidth += PADDING * 2;
		const int boxHeight = static_cast<int>(rows.size()) * (BUTTON_HEIGHT + ROW_GAP) - ROW_GAP + PADDING * 2;
		const int left = RET_X + RET_FORMWIDTH + GAP;
		const bool fits = left + boxWidth + GAP <= static_cast<int>(OBJ_BACKX);
		const int bottom = fits ? RET_Y + RET_FORMHEIGHT : OBJ_BACKY - GAP;  // On small screens it goes above the middle console.
		setGeometry(left, bottom - boxHeight, boxWidth, boxHeight);
	}

	void display(int xOffset, int yOffset) override
	{
		if (!isShown())
		{
			return;
		}
		const int x0 = x() + xOffset, y0 = y() + yOffset;
		pie_UniTransBoxFill(x0, y0, x0 + width(), y0 + height(), pal_RGBA(20, 17, 62, 230));
		iV_Box(x0, y0, x0 + width(), y0 + height(), pal_RGBA(124, 132, 214, 255));
		const OrderBoxButton *hovered = (getState() & WBUT_HIGHLIGHT) != 0 ? buttonAt(mouseX() - x0, mouseY() - y0) : nullptr;
		forEachButton([&](const OrderBoxButton &button, int left, int top) {
			if (&button == hovered)
			{
				iV_DrawImage(IntImages, IMAGE_DES_HILIGHT, x0 + left - 1, y0 + top - 1);
			}
			iV_DrawImage(IntImages, button.lit ? button.imageDown : button.imageUp, x0 + left, y0 + top);
			return false;
		});
	}

private:
	/// Calls function(button, left, top) for each until it returns true.
	template <typename Function>
	void forEachButton(Function function) const
	{
		int top = PADDING;
		for (const auto &row : rows)
		{
			int left = PADDING;
			for (const auto &group : row)
			{
				for (const auto &button : group)
				{
					if (function(button, left, top))
					{
						return;
					}
					left += BUTTON_WIDTH + BUTTON_GAP;
				}
				left += GROUP_GAP - BUTTON_GAP;
			}
			top += BUTTON_HEIGHT + ROW_GAP;
		}
	}

	const OrderBoxButton *buttonAt(int localX, int localY) const
	{
		const OrderBoxButton *found = nullptr;
		forEachButton([&](const OrderBoxButton &button, int left, int top) {
			if (localX >= left && localY >= top && localX < left + BUTTON_WIDTH && localY < top + BUTTON_HEIGHT)
			{
				found = &button;
			}
			return found != nullptr;
		});
		return found;
	}

	std::weak_ptr<WIDGET> powerBar;
	OrderBoxRows rows;
	const char *pressedTip = nullptr;  ///< Tells which button the mouse went down on
};

std::weak_ptr<OrderBox> currentBox;

} // anonymous namespace

void addOrderBoxProvider(std::function<OrderBoxRows ()> provider)
{
	providers().push_back(std::move(provider));
}

std::shared_ptr<WIDGET> makeOrderBox(const std::shared_ptr<WIDGET> &powerBar)
{
	const auto box = std::make_shared<OrderBox>(powerBar);
	currentBox = box;
	return box;
}

int aboveOrderBox(int bottom)
{
	const auto box = currentBox.lock();
	return box != nullptr && box->isShown() ? std::min(bottom, box->y() - GAP) : bottom;
}
