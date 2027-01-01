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
 *  Orders for defences. See defenceorders.h.
 */

#include "defenceorders.h"

#include "lib/framework/wzconfig.h"
#include "lib/netplay/netplay.h"
#include "lib/sound/audio.h"
#include "lib/sound/audio_id.h"

#include "ai.h"
#include "display.h"
#include "display3d.h"
#include "geometry.h"
#include "hci.h"
#include "multiplay.h"
#include "objmem.h"
#include "objects.h"
#include "projectile.h"
#include "qtscript.h"
#include "structure.h"

#include <algorithm>
#include <tuple>

namespace
{

constexpr int SAME_RANGE = 2 * TILE_UNITS;  ///< Enemies that differ less than this from the nearest or furthest count as level, so that health can decide.
constexpr uint32_t MAX_DEFENCES = 2000;     ///< In one message

uint8_t maxValue(DefenceChoice choice)
{
	return choice == DefenceChoice::Unit ? DEFENCE_AIRCRAFT : 2;
}

uint8_t allWeaponsReach(const STRUCTURE *psStruct)
{
	uint8_t reach = 0;
	for (unsigned i = 0; i < psStruct->numWeaps; ++i)
	{
		if (psStruct->asWeaps[i].nStat > 0)
		{
			reach |= psStruct->getWeaponStats(i)->surfaceToAir;
		}
	}
	return reach;
}

bool isKind(const BASE_OBJECT *psObj, uint8_t kind)
{
	if (psObj->type != OBJ_DROID)
	{
		return false;
	}
	const DROID *psDroid = static_cast<const DROID *>(psObj);
	const bool aircraft = psDroid->isVtol() || psDroid->isTransporter();
	const bool cyborg = psDroid->isCyborg() || psDroid->droidType == DROID_PERSON;
	switch (kind)
	{
	case DEFENCE_AIRCRAFT: return aircraft;
	case DEFENCE_CYBORGS: return cyborg && !aircraft;
	case DEFENCE_TANKS: return !cyborg && !aircraft && (psDroid->droidType == DROID_WEAPON || psDroid->droidType == DROID_COMMAND);
	default: return false;
	}
}

/// Keeps only those for which the function is true, unless that would be none of them.
template <typename Function>
void prefer(std::vector<BASE_OBJECT *> &objects, Function function)
{
	if (std::any_of(objects.begin(), objects.end(), function))
	{
		objects.erase(std::remove_if(objects.begin(), objects.end(), [&function](const BASE_OBJECT *psObj) { return !function(psObj); }), objects.end());
	}
}

int64_t fullHealth(const BASE_OBJECT *psObj)
{
	return psObj->type == OBJ_DROID ? static_cast<const DROID *>(psObj)->originalBody : static_cast<const STRUCTURE *>(psObj)->structureBody();
}

/// 65536 means undamaged
int64_t healthPart(const BASE_OBJECT *psObj)
{
	return static_cast<int64_t>(psObj->body) * 65536 / std::max<int64_t>(fullHealth(psObj), 1);
}

bool anyUnitSelected()
{
	const auto &droids = apsDroidLists[selectedPlayer];
	return std::any_of(droids.begin(), droids.end(), [](const DROID *psDroid) { return psDroid->selected; });
}

void finishSelecting()
{
	intObjectSelected(nullptr);  // Closes any open menu.
	triggerEventSelected();
	audio_PlayTrack(ID_SOUND_SELECT);
}

} // anonymous namespace

bool canOrderDefence(const STRUCTURE *psStruct)
{
	if (psStruct == nullptr || psStruct->status != SS_BUILT || psStruct->flags.test(OBJECT_FLAG_UNSELECTABLE) || isLasSat(psStruct->pStructureType))
	{
		return false;
	}
	// The same conditions as in aiUpdateStructure. Counter battery towers only follow what fires at them.
	return psStruct->numWeaps > 0 ? allWeaponsReach(psStruct) != 0 : structStandardSensor(psStruct) || structVTOLSensor(psStruct);
}

bool defenceShootsGround(const STRUCTURE *psStruct)
{
	return psStruct->numWeaps == 0 || (allWeaponsReach(psStruct) & SHOOT_ON_GROUND) != 0;
}

bool defenceHasChoice(const STRUCTURE *psStruct, DefenceChoice choice, uint8_t value)
{
	if (choice != DefenceChoice::Unit || value == 0)
	{
		return true;
	}
	return defenceShootsGround(psStruct) && (value != DEFENCE_AIRCRAFT || (allWeaponsReach(psStruct) & SHOOT_IN_AIR) != 0);
}

bool defenceIsArtillery(const STRUCTURE *psStruct)
{
	return psStruct->numWeaps > 0 && psStruct->asWeaps[0].nStat > 0 && !proj_Direct(psStruct->getWeaponStats(0));
}

std::vector<STRUCTURE *> selectedDefences()
{
	std::vector<STRUCTURE *> result;
	if (selectedPlayer >= MAX_PLAYERS)
	{
		return result;
	}
	for (STRUCTURE *psStruct : apsStructLists[selectedPlayer])
	{
		if (psStruct->selected && canOrderDefence(psStruct))
		{
			result.push_back(psStruct);
		}
	}
	if (!result.empty() && anyUnitSelected())
	{
		result.clear();
	}
	return result;
}

void selectDefence(STRUCTURE *psStruct, bool add)
{
	const bool wasSelected = psStruct->selected;
	if (!add || selectedDefences().empty())
	{
		clearSelection();
	}
	psStruct->selected = !add || !wasSelected;
	finishSelecting();
	jsDebugSelected(psStruct);
}

void selectDefencesLike(const STRUCTURE *psStruct)
{
	clearSelection();
	for (STRUCTURE *psOther : apsStructLists[psStruct->player])
	{
		if (psOther->pStructureType == psStruct->pStructureType && canOrderDefence(psOther) && objectOnScreen(psOther, 0))
		{
			psOther->selected = true;
		}
	}
	finishSelecting();
}

void selectDefencesIn(const QUAD &box)
{
	if (selectedPlayer >= MAX_PLAYERS || anyUnitSelected() || (bMultiPlayer && NetPlay.players[selectedPlayer].isSpectator))
	{
		return;
	}
	bool found = false;
	for (STRUCTURE *psStruct : apsStructLists[selectedPlayer])
	{
		const Vector2i pos(psStruct->sDisplay.screenX, psStruct->sDisplay.screenY);
		if (canOrderDefence(psStruct) && DrawnInLastFrame(psStruct->sDisplay.frameNumber) && inQuad(&pos, &box))
		{
			psStruct->selected = true;
			found = true;
		}
	}
	if (found)
	{
		finishSelecting();
	}
}

static bool sendDefenceOrders(const std::vector<STRUCTURE *> &defences, DefenceChoice choice, uint8_t value, const BASE_OBJECT *psTarget)
{
	if (defences.empty() || !myResponsibility(defences.front()->player))
	{
		return false;
	}
	uint8_t player = defences.front()->player, messageChoice = static_cast<uint8_t>(choice);
	uint8_t targetPlayer = psTarget != nullptr ? psTarget->player : 0, targetType = psTarget != nullptr ? psTarget->type : 0;
	uint32_t targetId = psTarget != nullptr ? psTarget->id : 0;
	uint32_t count = std::min<uint32_t>(static_cast<uint32_t>(defences.size()), MAX_DEFENCES);
	auto w = NETbeginEncode(NETgameQueue(selectedPlayer), GAME_DEFENCE_ORDERS);
	NETuint8_t(w, player);
	NETuint8_t(w, messageChoice);
	NETuint8_t(w, value);
	NETuint32_t(w, targetId);
	NETuint8_t(w, targetPlayer);
	NETuint8_t(w, targetType);
	NETuint32_t(w, count);
	for (uint32_t i = 0; i < count; ++i)
	{
		uint32_t id = defences[i]->id;
		NETuint32_t(w, id);
	}
	return NETend(w);
}

bool sendDefenceChoice(const std::vector<STRUCTURE *> &defences, DefenceChoice choice, uint8_t value)
{
	return sendDefenceOrders(defences, choice, value, nullptr);
}

bool orderSelectedDefences(const BASE_OBJECT *psTarget)
{
	const auto defences = selectedDefences();
	if (defences.empty())
	{
		return false;
	}
	const bool alreadyOrdered = std::all_of(defences.begin(), defences.end(), [psTarget](const STRUCTURE *psStruct) {
		return defenceOrderedTarget(psStruct) == psTarget;
	});
	return sendDefenceOrders(defences, DefenceChoice::Target, 0, alreadyOrdered ? nullptr : psTarget);
}

void recvDefenceOrders(NETQUEUE queue)
{
	uint8_t player = 0, choice = 0, value = 0, targetPlayer = 0, targetType = 0;
	uint32_t targetId = 0, count = 0;
	auto r = NETbeginDecode(queue, GAME_DEFENCE_ORDERS);
	NETuint8_t(r, player);
	NETuint8_t(r, choice);
	NETuint8_t(r, value);
	NETuint32_t(r, targetId);
	NETuint8_t(r, targetPlayer);
	NETuint8_t(r, targetType);
	NETuint32_t(r, count);
	std::vector<uint32_t> ids(std::min(count, MAX_DEFENCES));
	for (uint32_t &id : ids)
	{
		NETuint32_t(r, id);
	}
	NETend(r);

	syncDebug("player%d defence orders: choice%d value%d target%u count%u", player, choice, value, targetId, count);
	if (player >= MAX_PLAYERS || !canGiveOrdersFor(queue.index, player))
	{
		syncDebug("Wrong player.");
		return;
	}
	const bool isTarget = choice == static_cast<uint8_t>(DefenceChoice::Target);
	if (count > MAX_DEFENCES || choice > static_cast<uint8_t>(DefenceChoice::Target)
	    || (!isTarget && value > maxValue(static_cast<DefenceChoice>(choice)))
	    || (isTarget && targetId != 0 && (targetPlayer >= MAX_PLAYERS || (targetType != OBJ_DROID && targetType != OBJ_STRUCTURE))))
	{
		debug(LOG_WARNING, "Invalid defence orders from player %d", queue.index);
		syncDebug("Invalid defence orders.");
		return;
	}
	std::sort(ids.begin(), ids.end());
	for (STRUCTURE *psStruct : apsStructLists[player])
	{
		if (!std::binary_search(ids.begin(), ids.end(), psStruct->id) || !canOrderDefence(psStruct) || !defenceHasChoice(psStruct, static_cast<DefenceChoice>(choice), value))
		{
			continue;
		}
		DEFENCE_ORDERS &orders = psStruct->defenceOrders;
		switch (static_cast<DefenceChoice>(choice))
		{
		case DefenceChoice::Unit: orders.unit = value; break;
		case DefenceChoice::Range: orders.range = value; break;
		case DefenceChoice::Health: orders.health = value; break;
		case DefenceChoice::Target:
			orders.targetId = targetId;
			orders.targetPlayer = targetPlayer;
			orders.targetType = targetType;
			break;
		}
	}
}

BASE_OBJECT *defenceOrderedTarget(const STRUCTURE *psStruct)
{
	const DEFENCE_ORDERS &orders = psStruct->defenceOrders;
	if (orders.targetId == 0 || orders.targetPlayer >= MAX_PLAYERS || aiCheckAlliances(orders.targetPlayer, psStruct->player))
	{
		return nullptr;
	}
	BASE_OBJECT *psTarget = orders.targetType == OBJ_DROID ? getBaseObjFromId(apsDroidLists[orders.targetPlayer], orders.targetId)
	                                                       : getBaseObjFromId(apsStructLists[orders.targetPlayer], orders.targetId);
	return psTarget != nullptr && !psTarget->died ? psTarget : nullptr;
}

void updateDefenceOrders(STRUCTURE *psStruct)
{
	if (psStruct->defenceOrders.targetId != 0 && defenceOrderedTarget(psStruct) == nullptr)
	{
		psStruct->defenceOrders.targetId = 0;
	}
}

BASE_OBJECT *pickByDefenceOrders(const STRUCTURE *psStruct, std::vector<BASE_OBJECT *> &candidates, const BASE_OBJECT *psCurrent, bool direct)
{
	const DEFENCE_ORDERS &orders = psStruct->defenceOrders;
	if (!orders.hasChoice() || candidates.empty())
	{
		return nullptr;
	}
	// What is about to be destroyed anyway isn't worth a shot, and a wall or a building site would keep them from firing at what attacks.
	prefer(candidates, [direct](const BASE_OBJECT *psObj) { return !aiObjectIsProbablyDoomed(psObj, direct); });
	prefer(candidates, [](const BASE_OBJECT *psObj) {
		return !aiObjIsWall(psObj) && (psObj->type != OBJ_STRUCTURE || static_cast<const STRUCTURE *>(psObj)->status == SS_BUILT);
	});
	// Otherwise the strongest or nearest would often be a building that does no harm.
	prefer(candidates, [](const BASE_OBJECT *psObj) { return psObj->type != OBJ_STRUCTURE || psObj->numWeaps > 0; });
	if (orders.unit != 0)
	{
		prefer(candidates, [&orders](const BASE_OBJECT *psObj) { return isKind(psObj, orders.unit); });
	}
	const auto distance = [psStruct](const BASE_OBJECT *psObj) { return iHypot((psObj->pos - psStruct->pos).xy()); };
	if (orders.range != 0 && orders.health != 0)
	{
		const bool nearest = orders.range == DEFENCE_NEAREST;
		int best = distance(candidates.front());
		for (const BASE_OBJECT *psObj : candidates)
		{
			best = nearest ? std::min(best, distance(psObj)) : std::max(best, distance(psObj));
		}
		prefer(candidates, [&](const BASE_OBJECT *psObj) { return std::abs(distance(psObj) - best) <= SAME_RANGE; });
	}
	if (orders.range == 0 && orders.health == 0)
	{
		return nullptr;
	}
	// Smaller is better. The id makes it the same for all players, whatever order the objects are in.
	const auto rank = [&](const BASE_OBJECT *psObj) {
		int64_t byHealth = 0;
		if (orders.health == DEFENCE_MOST_DAMAGED)
		{
			byHealth = healthPart(psObj);
		}
		else if (orders.health == DEFENCE_STRONGEST)
		{
			// Without the bonus, each hit would make it turn to another one that is just as strong.
			byHealth = -static_cast<int64_t>(psObj->body) - (psObj == psCurrent ? fullHealth(psObj) / 4 : 0);
		}
		const int byRange = (orders.range == DEFENCE_FURTHEST ? -distance(psObj) : distance(psObj)) - (psObj == psCurrent ? SAME_RANGE / 4 : 0);
		return std::make_tuple(byHealth, byRange, psObj->id);
	};
	return *std::min_element(candidates.begin(), candidates.end(), [&rank](const BASE_OBJECT *a, const BASE_OBJECT *b) { return rank(a) < rank(b); });
}

void saveDefenceOrders(WzConfig &ini, const STRUCTURE *psStruct)
{
	const DEFENCE_ORDERS &orders = psStruct->defenceOrders;
	if (orders.hasChoice())
	{
		ini.setValue("defenceOrders/unit", orders.unit);
		ini.setValue("defenceOrders/range", orders.range);
		ini.setValue("defenceOrders/health", orders.health);
	}
	if (orders.targetId != 0)
	{
		ini.setValue("defenceOrders/target/id", orders.targetId);
		ini.setValue("defenceOrders/target/player", orders.targetPlayer);
		ini.setValue("defenceOrders/target/type", orders.targetType);
	}
}

void loadDefenceOrders(WzConfig &ini, STRUCTURE *psStruct)
{
	const auto load = [&ini](const char *key, int highest) {
		const int value = ini.value(key, 0).toInt();
		return static_cast<uint8_t>(value >= 0 && value <= highest ? value : 0);
	};
	DEFENCE_ORDERS &orders = psStruct->defenceOrders;
	orders.unit = load("defenceOrders/unit", maxValue(DefenceChoice::Unit));
	orders.range = load("defenceOrders/range", maxValue(DefenceChoice::Range));
	orders.health = load("defenceOrders/health", maxValue(DefenceChoice::Health));
	orders.targetId = ini.value("defenceOrders/target/id", 0).toUInt();
	orders.targetPlayer = load("defenceOrders/target/player", MAX_PLAYERS - 1);
	orders.targetType = load("defenceOrders/target/type", OBJ_STRUCTURE);
}
