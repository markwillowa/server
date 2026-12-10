// Copyright (c) rAthena Dev Teams - Licensed under GNU GPL
// For more information, see LICENCE in the main folder

// Player auto-play AI (@aistart / @aistop / @aiskill / @aistopall).
// The AI runs on the map the player is on when it starts and keeps
// running after the client disconnects (like @autotrade) until @aistop,
// a GM @aistopall, death, overweight, leaving the map, or a relogin.

#ifndef AUTOAI_HPP
#define AUTOAI_HPP

#include <common/cbasetypes.hpp>

class map_session_data;

enum e_autoai_mode : uint8 {
	AIMODE_NONE = 0,
	AIMODE_ROAM,
	AIMODE_HUNT,
	AIMODE_GATHER,
	AIMODE_PVP,
};

// Most skills a player can give the AI with @aiskill
#define AUTOAI_MAX_SKILLS 10

e_autoai_mode autoai_mode_from_name(const char* name);
const char* autoai_mode_name(e_autoai_mode mode);

/// Starts the AI on the player's current map. On failure, writes the reason to `error` and returns false.
bool autoai_start(map_session_data& sd, e_autoai_mode mode, char* error, size_t error_len);
/// Stops the AI. An offline (disconnected) player is logged out and saved.
bool autoai_stop(map_session_data& sd, const char* reason);
/// Stops every running AI, returns how many were stopped.
int32 autoai_stop_all(const char* reason);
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
void autoai_skill_list(map_session_data& sd, int32 fd);

void do_init_autoai();
void do_final_autoai();

#endif /* AUTOAI_HPP */
