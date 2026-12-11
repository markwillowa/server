// Copyright (c) rAthena Dev Teams - Licensed under GNU GPL
// For more information, see LICENCE in the main folder

// Player auto-play AI, set up and started from the AI Control item
// (npc/custom/ai_menu.txt) through the ai* script commands.
// The AI hunts on the map the player is on when it starts, or on the map picked in the
// AI window (it warps there with @warp, otherwise walks through the warp portals).
// Errands (rest at the save point, Kafra storage, buying potions, entering PvP) take
// it away and back. If the player chose so, it keeps running after the client
// disconnects (like @autotrade) until it is stopped from the menu or a relogin.

#ifndef AUTOAI_HPP
#define AUTOAI_HPP

#include <common/cbasetypes.hpp>
#include <vector>

#include <common/mmo.hpp> // t_itemid

class map_session_data;

enum e_autoai_mode : uint8 {
	AIMODE_NONE = 0,
	AIMODE_ROAM,
	AIMODE_HUNT,
	AIMODE_PVP,
};

// Most skills a player can give the AI
#define AUTOAI_MAX_SKILLS 10
// Most buff items the AI keeps up
#define AUTOAI_MAX_BUFFITEMS 8

e_autoai_mode autoai_mode_from_name(const char* name);
const char* autoai_mode_name(e_autoai_mode mode);

/// Starts the AI on the player's current map, or (travel) on the map / PvP arena picked in the
/// AI window. On failure, writes the reason to `error` and returns false.
bool autoai_start(map_session_data& sd, e_autoai_mode mode, bool keep_offline, char* error, size_t error_len, bool travel = false);
/// Stops the AI. An offline (disconnected) player is logged out and saved.
bool autoai_stop(map_session_data& sd, const char* reason);
e_autoai_mode autoai_get_mode(const map_session_data& sd);
int32 autoai_count();

/// Client socket closed: returns true if the AI keeps the character in game (offline mode).
bool autoai_on_disconnect(map_session_data& sd);
/// Character leaving the map server: forgets its AI without further action.
void autoai_on_quit(map_session_data& sd);

/// Saved skill list (char variable AI_SKILLS$), "id:lv,id:lv"
bool autoai_skill_add(map_session_data& sd, uint16 skill_id, uint16 skill_lv, char* error, size_t error_len);
bool autoai_skill_remove(map_session_data& sd, uint16 skill_id);
void autoai_skill_clear(map_session_data& sd);
/// Skill description if the AI can use the skill (not passive), otherwise nullptr
const char* autoai_skill_usable_name(uint16 skill_id);

/// Saved buff item list (char variable AI_BUFFITEMS$), "id:minutes,..."
/// minutes 0 = use again as soon as the item's effect ends
bool autoai_buffitem_add(map_session_data& sd, t_itemid item, int32 minutes, char* error, size_t error_len);
bool autoai_buffitem_remove(map_session_data& sd, t_itemid item);
void autoai_buffitem_clear(map_session_data& sd);

/// Potions, used first to last (empty = default list); percent 0 = default, -1 = off
bool autoai_potion_set(map_session_data& sd, bool sp, const std::vector<t_itemid>& items, int32 percent, char* error, size_t error_len);

/// Idle teleport after N seconds (0 = default), escape teleport below HP/SP % (0 = off)
bool autoai_safety_set(map_session_data& sd, int32 idle_seconds, int32 flee_hp, int32 flee_sp, char* error, size_t error_len);

/// AI window (roBrowser client, packets 0x0cf0 / 0x0cf1)
/// Opens the window if the player's client has one; false means use the NPC panel instead.
bool autoai_window_open(map_session_data& sd);
void autoai_window_send(map_session_data& sd, bool open);
void autoai_parse_window(int32 fd, map_session_data* sd);

/// Minutes between save point trips, 0 = never
bool autoai_return_set(map_session_data& sd, int32 minutes, char* error, size_t error_len);
int32 autoai_return_get(map_session_data& sd);

/// Re-reads the GM settings (conf/autoai_athena.conf): storage command, storage NPCs, how supplies are refilled
void autoai_reload_conf();

void do_init_autoai();
void do_final_autoai();

#endif /* AUTOAI_HPP */
