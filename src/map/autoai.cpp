// Copyright (c) rAthena Dev Teams - Licensed under GNU GPL
// For more information, see LICENCE in the main folder

#include "autoai.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <common/cbasetypes.hpp>
#include <common/nullpo.hpp>
#include <common/random.hpp>
#include <common/showmsg.hpp>
#include <common/strlib.hpp>
#include <common/timer.hpp>
#include <common/utils.hpp>

#include "battle.hpp"
#include "clif.hpp"
#include "itemdb.hpp"
#include "map.hpp"
#include "mob.hpp"
#include "path.hpp"
#include "pc.hpp"
#include "script.hpp" // add_str
#include "skill.hpp"
#include "status.hpp"
#include "unit.hpp"

using namespace rathena;

// --- Tuning -----------------------------------------------------------------

static const t_tick AI_TICK_INTERVAL = 300;     // How often every AI thinks
static const int32 AI_SEARCH_RANGE = 14;         // Cells to look for targets and loot
static const int32 AI_ROAM_STEP = 12;            // Max cells per random roam walk
static const t_tick AI_TARGET_GIVEUP = 20000;    // Drop a target we could not kill in this time
static const t_tick AI_LOOT_GIVEUP = 6000;       // Drop an item we could not reach in this time
static const t_tick AI_IDLE_TELEPORT = 15000;    // Teleport after this long with nothing to fight
static const t_tick AI_IGNORE_RESET = 30000;     // Forget ignored targets/items after this
static const t_tick AI_POTION_DELAY = 600;
static const int32 AI_HP_POTION_PERCENT = 50;
static const int32 AI_SP_POTION_PERCENT = 20;
static const int32 AI_STOP_WEIGHT_PERCENT = 90;
static const t_tick AI_SAVE_REST = 30000;        // How long to sit at the save point before going back
static const int32 AI_RETURN_MIN = 5;            // Return-to-save-point limits, in minutes
static const int32 AI_RETURN_MAX = 1440;
static const int32 AI_BUFFITEM_MAX_MINUTES = 180; // Longest interval for a buff item
static const t_tick AI_BUFFITEM_RETRY = 3000;    // Item could not be used: try again after this
static const t_tick AI_BUFFITEM_MISSING = 10000; // Item not in the inventory: look again after this
static const t_tick AI_BUFFITEM_UNKNOWN = 60000; // Effect not recognised yet: reuse at most this often

// Used best first
static const t_itemid ai_hp_potions[] = { 547, 504, 546, 503, 545, 502, 501 }; // Condensed White, White, Condensed Yellow, Yellow, Condensed Red, Orange, Red
static const t_itemid ai_sp_potions[] = { 505 }; // Blue Potion

static const char* AI_SKILL_VAR = "AI_SKILLS$";
static const char* AI_BUFFITEM_VAR = "AI_BUFFITEMS$";
// Potion settings. Item 0 = use the default list. Percent 0 = default, -1 = never drink.
static const char* AI_HP_ITEM_VAR = "AI_HPPOT";
static const char* AI_HP_PCT_VAR = "AI_HPPCT";
static const char* AI_SP_ITEM_VAR = "AI_SPPOT";
static const char* AI_SP_PCT_VAR = "AI_SPPCT";
// Minutes between trips to the save point, 0 = never
static const char* AI_RETURN_VAR = "AI_RETURN";

// --- State --------------------------------------------------------------------

struct s_autoai_skill {
	uint16 id;
	uint16 lv;
};

struct s_autoai_buffitem {
	t_itemid id;
	int32 minutes;             // 0: use again when its effect ends
	t_tick next_use;
	std::vector<uint32> scs;   // Statuses the item gave last time, to see when they end
};

struct s_autoai {
	e_autoai_mode mode;
	int16 m;
	bool offline;
	bool keep_offline; // Keep playing after the client disconnects
	t_itemid hp_item, sp_item;
	int32 hp_pct, sp_pct; // -1: never drink
	// Return to save point
	t_tick return_interval; // 0: never
	t_tick next_return;
	bool at_save;           // Resting at the save point
	t_tick resume_at;
	int16 home_x, home_y;   // Where the AI started, to warp back to
	int32 target_id;
	t_tick target_since;
	int32 loot_id;
	t_tick loot_since;
	t_tick last_engage;
	t_tick next_potion;
	t_tick ignore_since;
	std::unordered_set<int32> ignored;
	std::unordered_map<uint16, t_tick> skill_retry;
	std::vector<s_autoai_skill> skills;
	std::vector<s_autoai_buffitem> buffitems;
};

// Keyed by account id (the player's block id)
static std::unordered_map<int32, s_autoai> autoai_db;
static int32 autoai_timer_id = INVALID_TIMER;

// --- Helpers ----------------------------------------------------------------

e_autoai_mode autoai_mode_from_name(const char* name) {
	if (name == nullptr)
		return AIMODE_NONE;
	if (!strcmpi(name, "roam"))
		return AIMODE_ROAM;
	if (!strcmpi(name, "hunt"))
		return AIMODE_HUNT;
	if (!strcmpi(name, "gather"))
		return AIMODE_GATHER;
	if (!strcmpi(name, "pvp"))
		return AIMODE_PVP;
	return AIMODE_NONE;
}

const char* autoai_mode_name(e_autoai_mode mode) {
	switch (mode) {
		case AIMODE_ROAM: return "roam";
		case AIMODE_HUNT: return "hunt";
		case AIMODE_GATHER: return "gather";
		case AIMODE_PVP: return "pvp";
		default: return "none";
	}
}

static void autoai_message(map_session_data& sd, const char* msg) {
	if (sd.fd > 0 && msg != nullptr && *msg)
		clif_displaymessage(sd.fd, msg);
}

/// Herbs, mushrooms and the like: plant race monsters that neither move nor attack.
static bool autoai_is_plant(const mob_data& md) {
	return md.status.race == RC_PLANT
		&& !status_has_mode(&md.status, MD_CANMOVE)
		&& !status_has_mode(&md.status, MD_CANATTACK);
}

static std::vector<s_autoai_skill> autoai_skill_load(map_session_data& sd) {
	std::vector<s_autoai_skill> list;
	const char* str = pc_readglobalreg_str(&sd, add_str(AI_SKILL_VAR));

	if (str == nullptr)
		return list;

	const char* p = str;
	while (*p && list.size() < AUTOAI_MAX_SKILLS) {
		int32 id = 0, lv = 0;
		if (sscanf(p, "%d:%d", &id, &lv) == 2 && id > 0 && lv > 0)
			list.push_back({ static_cast<uint16>(id), static_cast<uint16>(lv) });
		p = strchr(p, ',');
		if (p == nullptr)
			break;
		p++;
	}
	return list;
}

static void autoai_skill_save(map_session_data& sd, const std::vector<s_autoai_skill>& list) {
	std::string str;

	for (const auto& s : list) {
		if (!str.empty())
			str += ",";
		str += std::to_string(s.id) + ":" + std::to_string(s.lv);
	}
	pc_setglobalreg_str(&sd, add_str(AI_SKILL_VAR), str.c_str());

	auto it = autoai_db.find(sd.id);
	if (it != autoai_db.end())
		it->second.skills = list;
}

static std::vector<s_autoai_buffitem> autoai_buffitem_load(map_session_data& sd) {
	std::vector<s_autoai_buffitem> list;
	const char* str = pc_readglobalreg_str(&sd, add_str(AI_BUFFITEM_VAR));

	if (str == nullptr)
		return list;

	const char* p = str;
	while (*p && list.size() < AUTOAI_MAX_BUFFITEMS) {
		uint32 id = 0;
		int32 minutes = 0;
		if (sscanf(p, "%u:%d", &id, &minutes) == 2 && id > 0 && minutes >= 0)
			list.push_back({ static_cast<t_itemid>(id), minutes, 0, {} });
		p = strchr(p, ',');
		if (p == nullptr)
			break;
		p++;
	}
	return list;
}

static void autoai_buffitem_save(map_session_data& sd, const std::vector<s_autoai_buffitem>& list) {
	std::string str;

	for (const auto& b : list) {
		if (!str.empty())
			str += ",";
		str += std::to_string(b.id) + ":" + std::to_string(b.minutes);
	}
	pc_setglobalreg_str(&sd, add_str(AI_BUFFITEM_VAR), str.c_str());

	auto it = autoai_db.find(sd.id);
	if (it != autoai_db.end()) {
		// Keep what the running AI already learned about items that stay in the list
		std::vector<s_autoai_buffitem> fresh = list;
		for (auto& b : fresh) {
			for (const auto& old : it->second.buffitems) {
				if (old.id == b.id) {
					b.scs = old.scs;
					b.next_use = b.minutes == old.minutes ? old.next_use : 0;
					break;
				}
			}
		}
		it->second.buffitems = std::move(fresh);
	}
}

static void autoai_potion_load(map_session_data& sd, s_autoai& ai) {
	ai.hp_item = static_cast<t_itemid>(pc_readglobalreg(&sd, add_str(AI_HP_ITEM_VAR)));
	ai.sp_item = static_cast<t_itemid>(pc_readglobalreg(&sd, add_str(AI_SP_ITEM_VAR)));
	int32 hp = static_cast<int32>(pc_readglobalreg(&sd, add_str(AI_HP_PCT_VAR)));
	int32 sp = static_cast<int32>(pc_readglobalreg(&sd, add_str(AI_SP_PCT_VAR)));
	ai.hp_pct = hp == 0 ? AI_HP_POTION_PERCENT : (hp < 0 ? -1 : hp);
	ai.sp_pct = sp == 0 ? AI_SP_POTION_PERCENT : (sp < 0 ? -1 : sp);
}

// --- Start / stop -----------------------------------------------------------

bool autoai_start(map_session_data& sd, e_autoai_mode mode, bool keep_offline, char* error, size_t error_len) {
	auto fail = [&](const char* msg) { safestrncpy(error, msg, error_len); return false; };

	if (mode == AIMODE_NONE)
		return fail("Unknown AI mode. Use roam, hunt, gather or pvp.");
	if (autoai_db.find(sd.id) != autoai_db.end())
		return fail("AI is already running. Stop it first from the AI Control menu.");
	// sd.prev may still be null right after a script warp; the AI waits for the map to load.
	if (!sd.state.active)
		return fail("You cannot start the AI right now.");
	if (pc_isdead(&sd))
		return fail("You cannot start the AI while dead.");
	if (sd.state.vending || sd.state.buyingstore || sd.state.autotrade)
		return fail("You cannot start the AI while vending or in autotrade.");
	if (sd.chatID)
		return fail("Leave the chat room first.");
	if (mode == AIMODE_PVP && !map_flag_vs(sd.m))
		return fail("PvP mode only works on PvP, GvG or battleground maps.");

	s_autoai ai = {};
	ai.mode = mode;
	ai.m = sd.m;
	ai.offline = false;
	ai.keep_offline = keep_offline;
	ai.target_id = 0;
	ai.loot_id = 0;
	t_tick tick = gettick();
	ai.last_engage = tick;
	ai.ignore_since = tick;
	ai.next_potion = tick;
	ai.skills = autoai_skill_load(sd);
	ai.buffitems = autoai_buffitem_load(sd);
	for (auto& b : ai.buffitems)
		b.next_use = tick;
	autoai_potion_load(sd, ai);
	ai.return_interval = static_cast<t_tick>(cap_value(static_cast<int32>(pc_readglobalreg(&sd, add_str(AI_RETURN_VAR))), 0, AI_RETURN_MAX)) * 60000;
	ai.next_return = tick + ai.return_interval;
	ai.at_save = false;
	ai.home_x = sd.x;
	ai.home_y = sd.y;

	autoai_db.emplace(sd.id, std::move(ai));

	if (pc_issit(&sd))
		pc_setstand(&sd, true);

	return true;
}

bool autoai_stop(map_session_data& sd, const char* reason) {
	auto it = autoai_db.find(sd.id);

	if (it == autoai_db.end())
		return false;

	bool offline = it->second.offline;
	autoai_db.erase(it);

	unit_stop_attack(&sd);
	unit_stop_walking(&sd, USW_FIXPOS);

	if (offline) {
		ShowInfo("Auto AI: offline character '" CL_WHITE "%s" CL_RESET "' logged out (%s).\n", sd.status.name, reason ? reason : "stopped");
		// Same as the autotrade timer: drop the flag and let map_quit save the character.
		sd.state.autotrade = 0;
		map_quit(&sd);
		return true;
	}

	char msg[CHAT_SIZE_MAX];
	safesnprintf(msg, sizeof(msg), "AI stopped%s%s.", reason ? ": " : "", reason ? reason : "");
	autoai_message(sd, msg);
	return true;
}

e_autoai_mode autoai_get_mode(const map_session_data& sd) {
	auto it = autoai_db.find(sd.id);
	return it == autoai_db.end() ? AIMODE_NONE : it->second.mode;
}

int32 autoai_count() {
	return static_cast<int32>(autoai_db.size());
}

bool autoai_on_disconnect(map_session_data& sd) {
	auto it = autoai_db.find(sd.id);

	if (it == autoai_db.end() || !sd.state.active)
		return false;

	if (!it->second.keep_offline) {
		// The player chose to stop at logout; map_quit forgets the AI.
		autoai_db.erase(it);
		return false;
	}

	it->second.offline = true;
	// The autotrade flag lets the character live without a socket and makes a relogin kick it (chrif.cpp).
	sd.state.autotrade = 1;
	return true;
}

void autoai_on_quit(map_session_data& sd) {
	autoai_db.erase(sd.id);
}

// --- Skills list ------------------------------------------------------------

bool autoai_skill_add(map_session_data& sd, uint16 skill_id, uint16 skill_lv, char* error, size_t error_len) {
	if (skill_db.find(skill_id) == nullptr) {
		safestrncpy(error, "Unknown skill.", error_len);
		return false;
	}
	if (pc_checkskill(&sd, skill_id) <= 0) {
		safestrncpy(error, "You have not learned that skill.", error_len);
		return false;
	}
	if (autoai_skill_usable_name(skill_id) == nullptr) {
		safestrncpy(error, "Passive skills cannot be used by the AI.", error_len);
		return false;
	}

	std::vector<s_autoai_skill> list = autoai_skill_load(sd);
	uint16 lv = static_cast<uint16>(cap_value(static_cast<int32>(skill_lv), 1, skill_get_max(skill_id)));

	for (auto& s : list) {
		if (s.id == skill_id) {
			s.lv = lv;
			autoai_skill_save(sd, list);
			return true;
		}
	}
	if (list.size() >= AUTOAI_MAX_SKILLS) {
		safesnprintf(error, error_len, "You can give the AI at most %d skills.", AUTOAI_MAX_SKILLS);
		return false;
	}
	list.push_back({ skill_id, lv });
	autoai_skill_save(sd, list);
	return true;
}

bool autoai_skill_remove(map_session_data& sd, uint16 skill_id) {
	std::vector<s_autoai_skill> list = autoai_skill_load(sd);

	for (auto it = list.begin(); it != list.end(); ++it) {
		if (it->id == skill_id) {
			list.erase(it);
			autoai_skill_save(sd, list);
			return true;
		}
	}
	return false;
}

void autoai_skill_clear(map_session_data& sd) {
	autoai_skill_save(sd, {});
}

const char* autoai_skill_usable_name(uint16 skill_id) {
	if (skill_id == 0 || skill_db.find(skill_id) == nullptr)
		return nullptr;
	if (!(skill_get_inf(skill_id) & (INF_ATTACK_SKILL | INF_GROUND_SKILL | INF_SELF_SKILL | INF_SUPPORT_SKILL)))
		return nullptr;
	return skill_get_desc(skill_id);
}

// --- Buff items -------------------------------------------------------------

bool autoai_buffitem_add(map_session_data& sd, t_itemid item, int32 minutes, char* error, size_t error_len) {
	std::shared_ptr<item_data> id = item_db.find(item);

	if (id == nullptr) {
		safestrncpy(error, "Unknown item.", error_len);
		return false;
	}
	if (id->type != IT_USABLE && id->type != IT_CASH) {
		safestrncpy(error, "Only usable items can be buff items. Set healing items under Potions.", error_len);
		return false;
	}
	if (minutes < 0 || minutes > AI_BUFFITEM_MAX_MINUTES) {
		safesnprintf(error, error_len, "Minutes must be between 1 and %d, or 0 for 'when the effect ends'.", AI_BUFFITEM_MAX_MINUTES);
		return false;
	}

	std::vector<s_autoai_buffitem> list = autoai_buffitem_load(sd);
	for (auto& b : list) {
		if (b.id == item) {
			b.minutes = minutes;
			autoai_buffitem_save(sd, list);
			return true;
		}
	}
	if (list.size() >= AUTOAI_MAX_BUFFITEMS) {
		safesnprintf(error, error_len, "The AI can keep up at most %d buff items.", AUTOAI_MAX_BUFFITEMS);
		return false;
	}
	list.push_back({ item, minutes, 0, {} });
	autoai_buffitem_save(sd, list);
	return true;
}

bool autoai_buffitem_remove(map_session_data& sd, t_itemid item) {
	std::vector<s_autoai_buffitem> list = autoai_buffitem_load(sd);

	for (auto it = list.begin(); it != list.end(); ++it) {
		if (it->id == item) {
			list.erase(it);
			autoai_buffitem_save(sd, list);
			return true;
		}
	}
	return false;
}

void autoai_buffitem_clear(map_session_data& sd) {
	autoai_buffitem_save(sd, {});
}

// --- Potions ----------------------------------------------------------------

bool autoai_potion_set(map_session_data& sd, bool sp, t_itemid item, int32 percent, char* error, size_t error_len) {
	if (item != 0) {
		std::shared_ptr<item_data> id = item_db.find(item);
		if (id == nullptr) {
			safestrncpy(error, "Unknown item.", error_len);
			return false;
		}
		if (id->type != IT_HEALING) {
			safestrncpy(error, "That item is not a healing item.", error_len);
			return false;
		}
	}
	if (percent < -1 || percent > 99) {
		safestrncpy(error, "Percent must be between 1 and 99.", error_len);
		return false;
	}

	pc_setglobalreg(&sd, add_str(sp ? AI_SP_ITEM_VAR : AI_HP_ITEM_VAR), item);
	pc_setglobalreg(&sd, add_str(sp ? AI_SP_PCT_VAR : AI_HP_PCT_VAR), percent);

	auto it = autoai_db.find(sd.id);
	if (it != autoai_db.end())
		autoai_potion_load(sd, it->second);
	return true;
}

// --- Return to save point ---------------------------------------------------

bool autoai_return_set(map_session_data& sd, int32 minutes, char* error, size_t error_len) {
	if (minutes != 0 && (minutes < AI_RETURN_MIN || minutes > AI_RETURN_MAX)) {
		safesnprintf(error, error_len, "Minutes must be between %d and %d, or off.", AI_RETURN_MIN, AI_RETURN_MAX);
		return false;
	}
	pc_setglobalreg(&sd, add_str(AI_RETURN_VAR), minutes);

	auto it = autoai_db.find(sd.id);
	if (it != autoai_db.end()) {
		it->second.return_interval = static_cast<t_tick>(minutes) * 60000;
		it->second.next_return = gettick() + it->second.return_interval;
	}
	return true;
}

int32 autoai_return_get(map_session_data& sd) {
	return static_cast<int32>(pc_readglobalreg(&sd, add_str(AI_RETURN_VAR)));
}

/// Handles the trip to the save point and back. Returns true while it owns the turn.
static bool autoai_save_trip(map_session_data& sd, s_autoai& ai, t_tick tick) {
	if (ai.at_save) {
		if (DIFF_TICK(tick, ai.resume_at) < 0) {
			if (!pc_issit(&sd) && sd.ud.walktimer == INVALID_TIMER) {
				pc_setsit(&sd);
				skill_sit(&sd, true);
				clif_sitting(sd);
			}
			return true;
		}

		// Back to where the AI started
		if (pc_issit(&sd))
			pc_setstand(&sd, true);
		ai.at_save = false;
		ai.next_return = tick + ai.return_interval;
		ai.target_id = 0;
		ai.loot_id = 0;
		ai.last_engage = tick;
		ai.ignored.clear();
		pc_setpos(&sd, map_getmapdata(ai.m)->index, ai.home_x, ai.home_y, CLR_TELEPORT);
		return true;
	}

	if (ai.return_interval <= 0 || DIFF_TICK(tick, ai.next_return) < 0)
		return false;
	// Finish the current fight first
	if (ai.target_id != 0 && map_id2bl(ai.target_id) != nullptr && DIFF_TICK(tick, ai.next_return) < 60000)
		return false;

	unit_stop_attack(&sd);
	unit_stop_walking(&sd, USW_FIXPOS);
	if (pc_setpos_savepoint(sd, CLR_TELEPORT) != SETPOS_OK) {
		// Cannot go there; try again next interval
		ai.next_return = tick + ai.return_interval;
		return false;
	}
	ai.at_save = true;
	ai.resume_at = tick + AI_SAVE_REST;
	autoai_message(sd, "AI: returning to your save point for a short rest.");
	return true;
}

// --- Thinking ---------------------------------------------------------------

/// Drinks potions when low. Returns true if one was used.
static bool autoai_potions(map_session_data& sd, s_autoai& ai, t_tick tick) {
	if (DIFF_TICK(tick, ai.next_potion) < 0)
		return false;

	const status_data& st = sd.battle_status;
	auto use_first = [&](const t_itemid* list, size_t count) {
		for (size_t i = 0; i < count; i++) {
			int16 idx = pc_search_inventory(&sd, list[i]);
			if (idx >= 0 && pc_useitem(&sd, idx)) {
				ai.next_potion = tick + AI_POTION_DELAY;
				return true;
			}
		}
		return false;
	};

	if (ai.hp_pct > 0 && st.max_hp > 0 && static_cast<int64>(st.hp) * 100 / st.max_hp < ai.hp_pct
		&& (ai.hp_item ? use_first(&ai.hp_item, 1) : use_first(ai_hp_potions, ARRAYLENGTH(ai_hp_potions))))
		return true;
	if (ai.sp_pct > 0 && st.max_sp > 0 && static_cast<int64>(st.sp) * 100 / st.max_sp < ai.sp_pct
		&& (ai.sp_item ? use_first(&ai.sp_item, 1) : use_first(ai_sp_potions, ARRAYLENGTH(ai_sp_potions))))
		return true;
	return false;
}

static void autoai_active_statuses(map_session_data& sd, std::vector<uint32>& out) {
	out.clear();
	for (uint32 i = SC_NONE + 1; i < SC_MAX; i++) {
		if (sd.sc.getSCE(i) != nullptr)
			out.push_back(i);
	}
}

/// Uses a buff item from the list when it is due. Returns true if one was used.
static bool autoai_buff_items(map_session_data& sd, s_autoai& ai, t_tick tick) {
	if (ai.buffitems.empty() || DIFF_TICK(tick, ai.next_potion) < 0)
		return false;

	for (auto& b : ai.buffitems) {
		if (DIFF_TICK(tick, b.next_use) < 0)
			continue;

		// "When the effect ends": wait while any status the item gave is still on
		if (b.minutes == 0 && !b.scs.empty()) {
			bool active = false;
			for (uint32 sc : b.scs) {
				if (sd.sc.getSCE(sc) != nullptr) {
					active = true;
					break;
				}
			}
			if (active)
				continue;
		}

		int16 idx = pc_search_inventory(&sd, b.id);
		if (idx < 0) {
			b.next_use = tick + AI_BUFFITEM_MISSING;
			continue;
		}

		std::vector<uint32> before, after;
		autoai_active_statuses(sd, before);
		if (!pc_useitem(&sd, idx)) {
			b.next_use = tick + AI_BUFFITEM_RETRY;
			continue;
		}
		ai.next_potion = tick + AI_POTION_DELAY;

		if (b.minutes > 0) {
			b.next_use = tick + static_cast<t_tick>(b.minutes) * 60000;
			return true;
		}

		// Learn which statuses this item gives, to know when it has worn off
		autoai_active_statuses(sd, after);
		std::vector<uint32> gained;
		for (uint32 sc : after) {
			if (std::find(before.begin(), before.end(), sc) == before.end())
				gained.push_back(sc);
		}
		if (!gained.empty())
			b.scs = std::move(gained);
		// Effect still unknown (e.g. it was already on): do not drink it every tick
		b.next_use = tick + (b.scs.empty() ? AI_BUFFITEM_UNKNOWN : AI_BUFFITEM_RETRY);
		return true;
	}
	return false;
}

/// Casts a self buff from the skill list whose status is not active. Returns true if one was cast.
static bool autoai_buffs(map_session_data& sd, s_autoai& ai, t_tick tick) {
	for (const auto& s : ai.skills) {
		int32 inf = skill_get_inf(s.id);
		if (!(inf & (INF_SELF_SKILL | INF_SUPPORT_SKILL)) || (inf & INF_ATTACK_SKILL))
			continue;

		sc_type sc = skill_get_sc(s.id);
		if (sc == SC_NONE || sd.sc.getSCE(sc) != nullptr)
			continue;

		uint16 lv = static_cast<uint16>(min(s.lv, pc_checkskill(&sd, s.id)));
		if (lv == 0 || sd.scd.find(s.id) != sd.scd.end())
			continue;

		auto retry = ai.skill_retry.find(s.id);
		if (retry != ai.skill_retry.end() && DIFF_TICK(tick, retry->second) < 0)
			continue;
		if (sd.battle_status.sp < static_cast<uint32>(skill_get_sp(s.id, lv)))
			continue;

		ai.skill_retry[s.id] = tick + 3000;
		if (unit_skilluse_id(&sd, sd.id, s.id, lv))
			return true;
	}
	return false;
}

struct s_autoai_search {
	map_session_data* sd;
	s_autoai* ai;
	block_list* best;
	int32 best_score;
};

static bool autoai_valid_target(map_session_data& sd, s_autoai& ai, block_list* bl) {
	if (bl == nullptr || bl->m != sd.m || bl->prev == nullptr || bl->id == sd.id)
		return false;
	if (status_isdead(*bl))
		return false;
	if (battle_check_target(&sd, bl, BCT_ENEMY) <= 0)
		return false;

	if (bl->type == BL_MOB) {
		mob_data* md = reinterpret_cast<mob_data*>(bl);
		bool attacking_me = md->target_id == sd.id;

		switch (ai.mode) {
			case AIMODE_HUNT:
				return attacking_me || !autoai_is_plant(*md);
			case AIMODE_GATHER:
			case AIMODE_ROAM:
				// Gather plants; otherwise only fight back.
				return attacking_me || (ai.mode == AIMODE_GATHER && autoai_is_plant(*md));
			case AIMODE_PVP:
				return attacking_me;
			default:
				return false;
		}
	}

	if (bl->type == BL_PC) {
		map_session_data* tsd = reinterpret_cast<map_session_data*>(bl);
		return ai.mode == AIMODE_PVP && map_flag_vs(sd.m) && !pc_isinvisible(tsd);
	}
	return false;
}

static int32 autoai_search_sub(block_list* bl, va_list ap) {
	s_autoai_search* search = va_arg(ap, s_autoai_search*);
	map_session_data& sd = *search->sd;
	s_autoai& ai = *search->ai;

	if (ai.ignored.count(bl->id) || !autoai_valid_target(sd, ai, bl))
		return 0;

	int32 score = distance_bl(&sd, bl);
	if (bl->type == BL_MOB) {
		mob_data* md = reinterpret_cast<mob_data*>(bl);
		if (md->target_id == sd.id)
			score -= 100; // Deal with whoever is hitting us first
		else if (md->target_id != 0 && map_id2sd(md->target_id) != nullptr)
			score += 50; // Someone else is already fighting it
	}

	if (search->best == nullptr || score < search->best_score) {
		search->best = bl;
		search->best_score = score;
	}
	return 1;
}

static bool autoai_engage(map_session_data& sd, s_autoai& ai, block_list* target, t_tick tick) {
	// Skills first, in the order the player set them
	if (ai.mode != AIMODE_GATHER) { // Plants only take 1 damage per hit; keep the SP
		for (const auto& s : ai.skills) {
			int32 inf = skill_get_inf(s.id);
			if (!(inf & (INF_ATTACK_SKILL | INF_GROUND_SKILL)))
				continue;

			uint16 lv = static_cast<uint16>(min(s.lv, pc_checkskill(&sd, s.id)));
			if (lv == 0 || sd.scd.find(s.id) != sd.scd.end())
				continue;

			auto retry = ai.skill_retry.find(s.id);
			if (retry != ai.skill_retry.end() && DIFF_TICK(tick, retry->second) < 0)
				continue;
			if (sd.battle_status.sp < static_cast<uint32>(skill_get_sp(s.id, lv)))
				continue;

			int32 range = skill_get_range2(&sd, s.id, lv, true);
			if (!check_distance_bl(&sd, target, range)) {
				if (sd.ud.walktimer == INVALID_TIMER)
					unit_walktobl(&sd, target, range, 0);
				return true;
			}

			ai.skill_retry[s.id] = tick + 1000;
			int32 ok = (inf & INF_GROUND_SKILL)
				? unit_skilluse_pos(&sd, target->x, target->y, s.id, lv)
				: unit_skilluse_id(&sd, target->id, s.id, lv);
			if (ok)
				return true;
		}
	}

	// Normal attack
	if (sd.ud.target == target->id && sd.ud.attacktimer != INVALID_TIMER)
		return true;

	int32 range = status_get_range(&sd);
	if (check_distance_bl(&sd, target, range)) {
		unit_attack(&sd, target->id, 1);
		return true;
	}

	return unit_walktobl(&sd, target, range, 2) != 0;
}

static int32 autoai_loot_sub(block_list* bl, va_list ap) {
	s_autoai_search* search = va_arg(ap, s_autoai_search*);
	map_session_data& sd = *search->sd;
	flooritem_data* fitem = reinterpret_cast<flooritem_data*>(bl);

	if (search->ai->ignored.count(bl->id))
		return 0;

	t_tick tick = gettick();
	bool mine = fitem->first_get_charid == 0 || fitem->first_get_charid == sd.status.char_id
		|| DIFF_TICK(tick, fitem->first_get_tick) >= 0;
	if (!mine)
		return 0;

	int32 score = distance_bl(&sd, bl);
	if (search->best == nullptr || score < search->best_score) {
		search->best = bl;
		search->best_score = score;
	}
	return 1;
}

/// Walks to and picks up loot. Returns true while busy looting.
static bool autoai_loot(map_session_data& sd, s_autoai& ai, t_tick tick) {
	if (pc_getpercentweight(sd) >= AI_STOP_WEIGHT_PERCENT)
		return false;

	block_list* item = ai.loot_id ? map_id2bl(ai.loot_id) : nullptr;
	if (item == nullptr || item->type != BL_ITEM || item->m != sd.m) {
		s_autoai_search search = { &sd, &ai, nullptr, 0 };
		map_foreachinallrange(autoai_loot_sub, &sd, AI_SEARCH_RANGE, BL_ITEM, &search);
		item = search.best;
		if (item == nullptr) {
			ai.loot_id = 0;
			return false;
		}
		ai.loot_id = item->id;
		ai.loot_since = tick;
	}

	if (DIFF_TICK(tick, ai.loot_since) > AI_LOOT_GIVEUP) {
		ai.ignored.insert(item->id);
		ai.loot_id = 0;
		return false;
	}

	if (check_distance_bl(&sd, item, 1)) {
		if (!pc_takeitem(&sd, reinterpret_cast<flooritem_data*>(item)))
			ai.ignored.insert(item->id);
		ai.loot_id = 0;
		return true;
	}

	if (sd.ud.walktimer == INVALID_TIMER && !unit_walktoxy(&sd, item->x, item->y, 0)) {
		ai.ignored.insert(item->id);
		ai.loot_id = 0;
		return false;
	}
	return true;
}

static void autoai_roam(map_session_data& sd) {
	if (sd.ud.walktimer != INVALID_TIMER)
		return;

	for (int32 i = 0; i < 10; i++) {
		int16 x = sd.x + rnd_value(-AI_ROAM_STEP, AI_ROAM_STEP);
		int16 y = sd.y + rnd_value(-AI_ROAM_STEP, AI_ROAM_STEP);

		if (map_getcell(sd.m, x, y, CELL_CHKPASS) && unit_walktoxy(&sd, x, y, 0))
			return;
	}
}

static void autoai_think(map_session_data& sd, s_autoai& ai, t_tick tick) {
	// Still loading a map / warping
	if (!sd.state.active || sd.prev == nullptr || sd.state.warping || sd.state.changemap)
		return;

	if (pc_isdead(&sd)) {
		autoai_stop(sd, "you died");
		return;
	}
	if (ai.at_save) {
		autoai_save_trip(sd, ai, tick);
		return;
	}
	if (sd.m != ai.m) {
		autoai_stop(sd, "you left the map");
		return;
	}
	if (pc_getpercentweight(sd) >= AI_STOP_WEIGHT_PERCENT) {
		autoai_stop(sd, "you are overweight");
		return;
	}
	if (ai.mode == AIMODE_PVP && !map_flag_vs(sd.m)) {
		autoai_stop(sd, "PvP is off on this map");
		return;
	}

	// The player is busy with something else; wait.
	if (sd.npc_id || sd.state.trading || sd.state.storage_flag || sd.chatID || sd.state.vending)
		return;
	if (sd.ud.skilltimer != INVALID_TIMER)
		return;
	if (autoai_save_trip(sd, ai, tick))
		return;
	if (pc_issit(&sd))
		pc_setstand(&sd, true);

	if (DIFF_TICK(tick, ai.ignore_since) > AI_IGNORE_RESET) {
		ai.ignored.clear();
		ai.ignore_since = tick;
	}

	if (autoai_potions(sd, ai, tick))
		return;
	if (ai.mode != AIMODE_ROAM && autoai_buff_items(sd, ai, tick))
		return;
	if (ai.mode != AIMODE_ROAM && autoai_buffs(sd, ai, tick))
		return;

	// Keep the current target while it is valid
	block_list* target = ai.target_id ? map_id2bl(ai.target_id) : nullptr;
	if (target != nullptr && (!autoai_valid_target(sd, ai, target) || DIFF_TICK(tick, ai.target_since) > AI_TARGET_GIVEUP)) {
		if (DIFF_TICK(tick, ai.target_since) > AI_TARGET_GIVEUP)
			ai.ignored.insert(target->id);
		unit_stop_attack(&sd);
		target = nullptr;
	}
	if (target == nullptr)
		ai.target_id = 0;

	// Pick up loot between fights
	if (target == nullptr && (ai.mode == AIMODE_HUNT || ai.mode == AIMODE_GATHER) && autoai_loot(sd, ai, tick)) {
		ai.last_engage = tick;
		return;
	}

	if (target == nullptr) {
		s_autoai_search search = { &sd, &ai, nullptr, 0 };
		map_foreachinallrange(autoai_search_sub, &sd, AI_SEARCH_RANGE, (ai.mode == AIMODE_PVP ? BL_PC | BL_MOB : BL_MOB), &search);
		target = search.best;
		if (target != nullptr) {
			if (!unit_can_reach_bl(&sd, target, AI_SEARCH_RANGE * 2, 0, nullptr, nullptr)) {
				ai.ignored.insert(target->id);
				target = nullptr;
			} else {
				ai.target_id = target->id;
				ai.target_since = tick;
			}
		}
	}

	if (target != nullptr) {
		ai.last_engage = tick;
		if (!autoai_engage(sd, ai, target, tick)) {
			ai.ignored.insert(target->id);
			ai.target_id = 0;
		}
		return;
	}

	// Nothing to do here: teleport somewhere else on the map, or keep walking
	if (ai.mode != AIMODE_ROAM && DIFF_TICK(tick, ai.last_engage) > AI_IDLE_TELEPORT
		&& !map_getmapflag(sd.m, MF_NOTELEPORT)) {
		ai.last_engage = tick;
		ai.loot_id = 0;
		pc_randomwarp(&sd, CLR_TELEPORT);
		return;
	}

	autoai_roam(sd);
}

static TIMER_FUNC(autoai_timer) {
	std::vector<int32> ids;

	for (const auto& entry : autoai_db)
		ids.push_back(entry.first);

	// autoai_think may stop (and erase) entries, so look each one up again
	for (int32 aid : ids) {
		auto it = autoai_db.find(aid);
		if (it == autoai_db.end())
			continue;

		map_session_data* sd = map_id2sd(aid);
		if (sd == nullptr) {
			autoai_db.erase(it);
			continue;
		}
		autoai_think(*sd, it->second, tick);
	}
	return 0;
}

void do_init_autoai() {
	add_timer_func_list(autoai_timer, "autoai_timer");
	autoai_timer_id = add_timer_interval(gettick() + AI_TICK_INTERVAL, autoai_timer, 0, 0, AI_TICK_INTERVAL);
}

void do_final_autoai() {
	if (autoai_timer_id != INVALID_TIMER) {
		delete_timer(autoai_timer_id, autoai_timer);
		autoai_timer_id = INVALID_TIMER;
	}
	autoai_db.clear();
}
