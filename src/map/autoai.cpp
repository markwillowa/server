// Copyright (c) rAthena Dev Teams - Licensed under GNU GPL
// For more information, see LICENCE in the main folder

#include "autoai.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <common/cbasetypes.hpp>
#include <common/nullpo.hpp>
#include <common/random.hpp>
#include <common/showmsg.hpp>
#include <common/socket.hpp>
#include <common/strlib.hpp>
#include <common/timer.hpp>
#include <common/utils.hpp>

#include "atcommand.hpp" // AtCommandType
#include "battle.hpp"
#include "clif.hpp"
#include "npc.hpp"
#include "itemdb.hpp"
#include "log.hpp"
#include "map.hpp"
#include "mob.hpp"
#include "path.hpp"
#include "pc.hpp"
#include "script.hpp" // add_str
#include "skill.hpp"
#include "status.hpp"
#include "storage.hpp"
#include "unit.hpp"

using namespace rathena;

// --- Tuning -----------------------------------------------------------------

static const t_tick AI_TICK_INTERVAL = 300;     // How often every AI thinks
static const int32 AI_SEARCH_RANGE = 14;         // Cells to look for targets and loot
static const int32 AI_ROAM_STEP = 12;            // Max cells per random roam walk
static const t_tick AI_TARGET_GIVEUP = 20000;    // Drop a target we could not kill in this time
static const t_tick AI_LOOT_GIVEUP = 6000;       // Drop an item we could not reach in this time
static const int32 AI_IDLE_TELEPORT = 15;        // Default seconds with nothing to fight before teleporting
static const int32 AI_IDLE_MIN = 5;              // Idle teleport limits, in seconds
static const int32 AI_IDLE_MAX = 120;
static const int32 AI_FLEE_MAX = 90;             // Highest HP/SP % that can trigger an escape teleport
static const t_tick AI_FLEE_DELAY = 3000;        // Least time between two escape teleports
static const size_t AI_MAX_POTIONS = 4;          // Potions per HP/SP list, used first to last
static const t_tick AI_IGNORE_RESET = 30000;     // Forget ignored targets/items after this
static const t_tick AI_POTION_DELAY = 600;
static const int32 AI_HP_POTION_PERCENT = 50;
static const int32 AI_SP_POTION_PERCENT = 20;
static const int32 AI_STOP_WEIGHT_PERCENT = 90;
static const t_tick AI_SAVE_REST = 30000;        // Least time to rest at the save point before going back
static const t_tick AI_SAVE_REST_MAX = 180000;   // Longest rest while waiting to heal up
static const int32 AI_RETURN_MIN = 5;            // Return-to-save-point limits, in minutes
static const int32 AI_RETURN_MAX = 1440;
static const int32 AI_BUFFITEM_MAX_MINUTES = 180; // Longest interval for a buff item
static const t_tick AI_BUFFITEM_RETRY = 3000;    // Item could not be used: try again after this
static const t_tick AI_BUFFITEM_MISSING = 10000; // Item not in the inventory: look again after this
static const t_tick AI_BUFFITEM_UNKNOWN = 60000; // Effect not recognised yet: reuse at most this often
static const int32 AI_WALK_CHUNK = 10;           // Cells per walk command along a long path
static const t_tick AI_STUCK_TIME = 6000;        // Not moved for this long while travelling: find a new path
static const int32 AI_STUCK_MAX = 5;             // Give the trip up after this many new paths
static const t_tick AI_ERRAND_RETRY = 600000;    // No shop / Kafra found: do not look again for this long
static const int32 AI_BUY_DEFAULT = 50;          // Potions to buy when the amount is not set
static const int32 AI_BUY_WEIGHT = 80;           // Never buy past this weight %
static const size_t AI_MAX_CHAT_LINES = 10;
static const size_t AI_CHAT_LINE_LEN = 60;

static const t_itemid AI_ITEM_FLYWING = 601;
static const t_itemid AI_ITEM_BUTTERFLYWING = 602;
static const t_itemid AI_ITEM_CONTROL = 7350;

// Used best first
static const t_itemid ai_hp_potions[] = { 547, 504, 546, 503, 545, 502, 501 }; // Condensed White, White, Condensed Yellow, Yellow, Condensed Red, Orange, Red
static const t_itemid ai_sp_potions[] = { 505, 11502 }; // Blue Potion, Light Blue Potion
// Bought when the list is empty and nothing better is set: cheapest that shops sell
static const t_itemid ai_hp_buy_default[] = { 501, 502, 503, 504 };
static const t_itemid ai_sp_buy_default[] = { 505, 11502 }; // Blue Potion, Light Blue Potion

static const char* AI_SKILL_VAR = "AI_SKILLS$";
static const char* AI_BUFFITEM_VAR = "AI_BUFFITEMS$";
// Potion settings. Empty list = the default list. Percent 0 = default, -1 = never drink.
// AI_HPPOT / AI_SPPOT hold a single item from before the lists; read once, then cleared.
static const char* AI_HP_LIST_VAR = "AI_HPPOTS$";
static const char* AI_SP_LIST_VAR = "AI_SPPOTS$";
static const char* AI_HP_ITEM_VAR = "AI_HPPOT";
static const char* AI_HP_PCT_VAR = "AI_HPPCT";
static const char* AI_SP_ITEM_VAR = "AI_SPPOT";
static const char* AI_SP_PCT_VAR = "AI_SPPCT";
// Safety: seconds without a target before teleporting (0 = default), escape teleport below HP/SP % (0 = off)
static const char* AI_IDLE_VAR = "AI_IDLE";
static const char* AI_FLEE_HP_VAR = "AI_FLEEHP";
static const char* AI_FLEE_SP_VAR = "AI_FLEESP";
// Last "keep playing after logout" choice, shown in the AI window (0 = keep, 1 = stop at logout)
static const char* AI_LOGOUT_STOP_VAR = "AI_LOGOUTSTOP";
// Where to hunt / roam (map name, empty = where the AI is started), PvP arena (empty = any)
static const char* AI_MAP_VAR = "AI_MAP$";
static const char* AI_PVPMAP_VAR = "AI_PVPMAP$";
// Roam chat lines, "line|line|..."
static const char* AI_ROAMCHAT_VAR = "AI_ROAMCHAT$";
static const char* AI_ROAMCHAT_DEFAULT = "brb|afk|back|lol|hmm|anyone party?|nice|zzz";

// AI window (roBrowser): client -> server text commands arrive as 0x0cf0 (registered in clif.cpp),
// the settings go back as 0x0cf1
static const uint16 AI_PACKET_STATE = 0x0cf1;
// Minutes between trips to the save point, 0 = never
static const char* AI_RETURN_VAR = "AI_RETURN";

// Window settings (char variables): options, monster rules
static const char* AI_OPTS_VAR = "AI_OPTS$";       // "key=value,..." (only values that differ from the default)
static const char* AI_MOBS_VAR = "AI_MOBS$";       // "mob id:rule,..." rule 1 = hunt, 2 = avoid
static const char* AI_LOOT_VAR = "AI_LOOT$";       // "item id,..." loot list, see AIOPT_LOOT
static const size_t AI_MAX_LOOT = 20;
static const size_t AI_MAX_MOB_RULES = 40;
static const t_tick AI_RESPAWN_DELAY = 3000;       // Lie dead this long before respawning
static const int32 AI_REST_UNTIL = 95;             // Sitting rest ends at this HP / SP %
static const int32 AI_REST_WEIGHT = 50;            // At this weight % HP / SP do not regenerate: no point sitting
static const t_tick AI_REST_STALL = 12000;         // Nothing recovered for this long: stop resting
static const t_tick AI_REST_MAX = 180000;          // Longest sitting rest
static const t_tick AI_REST_COOLDOWN = 30000;      // After a rest that could not finish, hunt this long before another

enum e_autoai_rule : uint8 {
	AIRULE_NONE = 0,
	AIRULE_HUNT = 1,
	AIRULE_AVOID = 2,
};

// Loot modes (AIOPT_LOOT)
enum e_autoai_loot : uint8 {
	AILOOT_NONE = 0,
	AILOOT_ALL,
	AILOOT_LIST,
	AILOOT_NOTLIST,
	AILOOT_CARDS,
};

// How to get back to the save point (AIOPT_HOME)
enum e_autoai_home : uint8 {
	AIHOME_AUTO = 0,   // @go / @warp, else Butterfly Wing, else Teleport Lv 2, else walk
	AIHOME_COMMAND,
	AIHOME_WING,
	AIHOME_TELEPORT,
	AIHOME_WALK,
};

// Options set from the window. Keep the table below in the same order.
enum e_autoai_opt : uint8 {
	AIOPT_LOOT = 0,     // loot: see e_autoai_loot
	AIOPT_LOOTCARDS,    // always pick up cards
	AIOPT_LOOTRANGE,    // walk at most this many cells for loot
	AIOPT_LOOTWEIGHT,   // stop picking up at this weight %
	AIOPT_ONDEATH,      // 0 stop, 1 respawn, heal up and go back
	AIOPT_MAXDEATH,     // stop after this many deaths (0 = no limit)
	AIOPT_SITHP,        // sit and rest below this HP % (0 = off)
	AIOPT_SITSP,        // sit and rest below this SP % (0 = off)
	AIOPT_NOPOTS,       // out of HP potions: 0 keep going, 1 go to the save point and stop, 2 buy more and come back
	AIOPT_OVERWEIGHT,   // weight: 0 stop here, 1 go to the save point and stop, 2 store at a Kafra and come back
	AIOPT_HOME,         // how to go to the save point, see e_autoai_home
	AIOPT_BUYHP,        // buy HP potions up to this many when out (0 = off)
	AIOPT_BUYSP,        // buy SP potions up to this many when out (0 = off)
	AIOPT_AVOIDBOSS,    // teleport away from bosses and MVPs
	AIOPT_AVOIDPC,      // teleport when another player comes this close (cells, 0 = off)
	AIOPT_PPARTY,       // PvP: leave party members alone
	AIOPT_PGUILD,       // PvP: leave guild members alone
	AIOPT_PMOBS,        // PvP: hunt monsters too
	AIOPT_PWEAK,        // PvP: go for the weakest player first
	AIOPT_PRUN,         // PvP: teleport when this many enemy players are near (0 = off)
	AIOPT_RFIGHT,       // roam: fight back
	AIOPT_RSIT,         // roam: sit down now and then
	AIOPT_RCHAT,        // roam: say a chat line now and then
	AIOPT_RCHATMIN,     // roam: minutes between chat lines
	AIOPT_REMOTE,       // roam: emotes
	AIOPT_RNPC,         // roam: walk up to NPCs and look at them
	AIOPT_RMAPS,        // roam: wander through warps to other maps
	// Supplies: where to get them when they run out, see e_autoai_get (the GM sets what each way may do)
	AIOPT_HPGET,
	AIOPT_SPGET,
	AIOPT_FLYGET,
	AIOPT_BWINGGET,
	AIOPT_AMMOGET,
	AIOPT_BUYFLY,       // keep this many Fly Wings (0 = off)
	AIOPT_BUYBWING,     // keep this many Butterfly Wings (0 = off)
	AIOPT_BUYAMMO,      // keep this many arrows / bullets of the kind last equipped (0 = off)
	AIOPT_MAX
};

// How the player wants a supply refilled (AIOPT_*GET)
enum e_autoai_get : uint8 {
	AIGET_AUTO = 0,     // as the GM set it in conf/autoai_athena.conf (storage first, then a shop, by default)
	AIGET_STORAGE,      // storage only
	AIGET_SHOP,         // shop only
	AIGET_OFF,
};

// Things the AI keeps a stock of
enum e_autoai_supply : uint8 {
	SUPPLY_HP = 0,
	SUPPLY_SP,
	SUPPLY_FLYWING,
	SUPPLY_BWING,
	SUPPLY_AMMO,
	SUPPLY_MAX
};
static const char* ai_supply_key[SUPPLY_MAX] = { "hp", "sp", "flywing", "butterflywing", "ammo" };
static const char* ai_supply_name[SUPPLY_MAX] = { "HP potions", "SP potions", "Fly Wings", "Butterfly Wings", "ammunition" };
static const e_autoai_opt ai_supply_get_opt[SUPPLY_MAX] = { AIOPT_HPGET, AIOPT_SPGET, AIOPT_FLYGET, AIOPT_BWINGGET, AIOPT_AMMOGET };

struct s_autoai_opt_info {
	const char* key;
	int32 def, min, max;
};

static const s_autoai_opt_info ai_opt_info[AIOPT_MAX] = {
	{ "loot", AILOOT_ALL, 0, AILOOT_CARDS },
	{ "lootcards", 0, 0, 1 },
	{ "lootrange", AI_SEARCH_RANGE, 1, AI_SEARCH_RANGE },
	{ "lootweight", AI_STOP_WEIGHT_PERCENT, 50, AI_STOP_WEIGHT_PERCENT },
	{ "ondeath", 0, 0, 1 },
	{ "maxdeath", 0, 0, 99 },
	{ "sithp", 0, 0, 90 },
	{ "sitsp", 0, 0, 90 },
	{ "nopots", 0, 0, 2 },
	{ "overweight", 0, 0, 2 },
	{ "home", AIHOME_AUTO, 0, AIHOME_WALK },
	{ "buyhp", 0, 0, 500 },
	{ "buysp", 0, 0, 500 },
	{ "avoidboss", 0, 0, 1 },
	{ "avoidpc", 0, 0, 15 },
	{ "pparty", 1, 0, 1 },
	{ "pguild", 1, 0, 1 },
	{ "pmobs", 0, 0, 1 },
	{ "pweak", 1, 0, 1 },
	{ "prun", 0, 0, 10 },
	{ "rfight", 1, 0, 1 },
	{ "rsit", 1, 0, 1 },
	{ "rchat", 0, 0, 1 },
	{ "rchatmin", 5, 1, 60 },
	{ "remote", 1, 0, 1 },
	{ "rnpc", 1, 0, 1 },
	{ "rmaps", 0, 0, 1 },
	{ "hpget", AIGET_AUTO, 0, AIGET_OFF },
	{ "spget", AIGET_AUTO, 0, AIGET_OFF },
	{ "flyget", AIGET_AUTO, 0, AIGET_OFF },
	{ "bwingget", AIGET_AUTO, 0, AIGET_OFF },
	{ "ammoget", AIGET_AUTO, 0, AIGET_OFF },
	{ "buyfly", 0, 0, 200 },
	{ "buybwing", 0, 0, 50 },
	{ "buyammo", 500, 0, 5000 },
};

// --- Game Master settings (conf/autoai_athena.conf) -----------------------------

enum e_autoai_source : uint8 {
	SOURCE_STORAGE = 0,
	SOURCE_SHOP,
};

struct s_autoai_supply_conf {
	std::vector<e_autoai_source> sources; // Tried in this order; empty: the AI never refills it
	std::vector<std::string> shops;       // "savepoint", "all", or NPC names ("name" or "name@map")
};

struct s_autoai_conf {
	std::string storage_command;          // Atcommand (without @) that opens the storage anywhere, "" = never
	std::vector<std::string> storage_npcs; // NPCs that open the storage, besides Kafras
	s_autoai_supply_conf supply[SUPPLY_MAX];
};
static s_autoai_conf autoai_conf;

// --- State --------------------------------------------------------------------

struct s_autoai_skill {
	uint16 id;   // 0: normal attack
	uint16 lv;
};

struct s_autoai_buffitem {
	t_itemid id;
	int32 minutes;             // 0: use again when its effect ends
	t_tick next_use;
	std::vector<uint32> scs;   // Statuses the item gave last time, to see when they end
};

/// A walk to a cell, possibly on another map (through warp portals)
struct s_autoai_travel {
	bool active;
	int16 m, x, y;
	int32 range;       // Arrived within this many cells; < 0: anywhere on the map
	int16 path_m;      // Map the path below was made on
	std::vector<std::pair<int16, int16>> path;
	size_t step;
	t_tick moved_at;
	int16 last_x, last_y;
	int32 fails;
	// A Warper or Kafra on the way: walk to it, then it sends us to (svc_m, svc_x, svc_y)
	int32 svc_npc;     // 0: walking all the way
	int16 svc_m, svc_x, svc_y;
	int32 svc_fee;     // Kafra fee, 0 for the Warper
	int32 svc_used;    // Services taken on this trip
};

// Teleport services. Warper (npc/custom/warper.txt, any "Warper" NPC): free, to every map
// below. Kafra (F_KafSet / F_KafTele in npc/kafras/functions_kafras.txt): from her town to a
// few others, for a fee or a Free Ticket for Kafra Transportation.
struct s_autoai_dest {
	const char* map;
	int16 x, y;
};
static const s_autoai_dest ai_warper_dests[] = {
#include "autoai_warper.inc"
};
struct s_autoai_kafra_dest {
	const char* from;
	const char* to;
	int16 x, y;
	int32 fee;
};
static const s_autoai_kafra_dest ai_kafra_dests[] = {
	{ "prontera", "izlude", 91, 105, 600 }, { "prontera", "geffen", 120, 39, 1200 },
	{ "prontera", "payon", 161, 58, 1200 }, { "prontera", "morocc", 156, 46, 1200 },
	{ "prontera", "gef_fild10", 52, 326, 1700 }, { "prontera", "alberta", 117, 56, 1800 },
	{ "alberta", "payon", 161, 58, 1200 }, { "alberta", "morocc", 156, 46, 1800 },
	{ "alberta", "prontera", 116, 72, 1800 },
	{ "aldebaran", "geffen", 120, 39, 1200 }, { "aldebaran", "yuno", 158, 125, 1200 },
	{ "aldebaran", "izlude", 91, 105, 1800 }, { "aldebaran", "mjolnir_02", 99, 351, 1700 },
	{ "comodo", "morocc", 156, 46, 1800 }, { "comodo", "cmd_fild07", 127, 134, 1200 },
	{ "comodo", "umbala", 100, 154, 1800 },
	{ "cmd_fild07", "comodo", 209, 143, 1200 }, { "cmd_fild07", "morocc", 156, 46, 1200 },
	{ "geffen", "prontera", 116, 72, 1200 }, { "geffen", "aldebaran", 168, 112, 1200 },
	{ "geffen", "gef_fild10", 52, 326, 1700 }, { "geffen", "mjolnir_02", 99, 351, 1700 },
	{ "izlude", "geffen", 120, 39, 1200 }, { "izlude", "payon", 161, 58, 1200 },
	{ "izlude", "morocc", 156, 46, 1200 }, { "izlude", "aldebaran", 168, 112, 1800 },
	{ "morocc", "prontera", 116, 72, 1200 }, { "morocc", "payon", 161, 58, 1200 },
	{ "morocc", "alberta", 117, 56, 1800 }, { "morocc", "comodo", 209, 143, 1800 },
	{ "morocc", "cmd_fild07", 127, 134, 1200 },
	{ "umbala", "comodo", 209, 143, 1800 },
	{ "payon", "prontera", 116, 72, 1200 }, { "payon", "alberta", 117, 56, 1200 },
	{ "payon", "morocc", 156, 46, 1200 },
	{ "yuno", "aldebaran", 168, 112, 1200 },
};
static const t_itemid AI_ITEM_KAFRA_TICKET = 7060; // Free Ticket for Kafra Transportation
static const int32 AI_SERVICE_MAX = 2;             // Services per trip (a Warper, then a Kafra...)

enum e_autoai_errand : uint8 {
	ERRAND_NONE = 0,
	ERRAND_GOTO,       // To the hunting / roaming map
	ERRAND_PVP,        // Into the PvP arena (@warp, or through a PvP NPC)
	ERRAND_HOME_STOP,  // To the save point, then stop
	ERRAND_REST,       // To the save point, heal up, then back
	ERRAND_STORAGE,    // To a Kafra, store the loot, then back
	ERRAND_BUY,        // To a shop, buy potions, then back
};

struct s_autoai_errand {
	e_autoai_errand type;
	bool there;        // Arrived; doing the job
	int32 npc_id;      // Kafra, shop or PvP NPC
	t_tick until;      // Resting: earliest end
	t_tick started;
	t_itemid item;     // Buying
	int32 amount;
	e_autoai_supply supply; // Buying / taking from the storage: what ran out
	bool store_loot;   // At the storage: put the loot away
	bool for_supply;   // At the storage: the trip is for `supply` (the loot is stored only on the way)
	std::string reason;
};

enum e_autoai_roam_act : uint8 {
	ROAM_IDLE = 0,
	ROAM_WALK,
	ROAM_SIT,
	ROAM_NPC,
	ROAM_MAP,
};

struct s_autoai {
	e_autoai_mode mode;
	int16 m;
	bool offline;
	bool keep_offline; // Keep playing after the client disconnects
	std::vector<t_itemid> hp_items, sp_items; // Empty: default list
	int32 hp_pct, sp_pct; // -1: never drink
	t_tick idle_teleport;
	int32 flee_hp, flee_sp; // 0: off
	t_tick next_flee;
	// Return to save point
	t_tick return_interval; // 0: never
	t_tick next_return;
	int16 home_x, home_y;   // Where the AI hunts on its map (-1: not there yet)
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
	size_t rotation;        // Next skill list entry when normal attack is on the list
	t_tick attack_until;    // Normal attack swing in progress
	std::vector<s_autoai_buffitem> buffitems;
	// Window settings
	int32 opt[AIOPT_MAX];
	std::unordered_map<int32, uint8> mob_rules; // mob id -> e_autoai_rule
	bool any_hunt_rule;                          // Some monster is marked "hunt": only those are hunted
	std::unordered_set<t_itemid> lootlist;       // Items for loot modes 2 and 3
	std::vector<std::string> chat;               // Roam chat lines
	// Death and rest
	int32 deaths;
	t_tick dead_since;  // 0: alive
	bool resting;       // Sitting to recover HP / SP
	uint32 rest_hp;     // HP when the rest started, to notice being hit
	uint32 rest_sp;     // SP last tick, to notice recovery
	t_tick rest_since;  // When the rest started
	t_tick rest_gain;   // Last time HP or SP went up while resting
	t_tick next_rest;   // No new rest before this (after one that could not finish)
	// Travel and errands
	s_autoai_travel travel;
	s_autoai_errand errand;
	t_tick no_kafra_until;
	t_tick no_supply_until[SUPPLY_MAX]; // Could not refill it: do not try again before this
	t_itemid ammo_id;                   // Ammunition last seen equipped (refilled when it runs out)
	// Roam
	e_autoai_roam_act roam_act;
	t_tick roam_until;
	int32 roam_npc;
	t_tick next_chat;
};

// Keyed by account id (the player's block id)
static std::unordered_map<int32, s_autoai> autoai_db;
// Players whose client has the AI window (it said hello); the rest get the NPC panel
static std::unordered_set<int32> autoai_window_clients;
static int32 autoai_timer_id = INVALID_TIMER;

// --- Helpers ----------------------------------------------------------------

e_autoai_mode autoai_mode_from_name(const char* name) {
	if (name == nullptr)
		return AIMODE_NONE;
	if (!strcmpi(name, "roam") || !strcmpi(name, "gather")) // gather was replaced by roam
		return AIMODE_ROAM;
	if (!strcmpi(name, "hunt"))
		return AIMODE_HUNT;
	if (!strcmpi(name, "pvp"))
		return AIMODE_PVP;
	return AIMODE_NONE;
}

const char* autoai_mode_name(e_autoai_mode mode) {
	switch (mode) {
		case AIMODE_ROAM: return "roam";
		case AIMODE_HUNT: return "hunt";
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

static int32 autoai_percent(uint32 value, uint32 max) {
	return max > 0 ? static_cast<int32>(static_cast<int64>(value) * 100 / max) : 100;
}

/// At the major overweight rate (90% by default) a player cannot attack or use skills. The official
/// client refuses to; the server does not check normal attacks, so the AI must not try.
static bool autoai_heavy(map_session_data& sd) {
	return sd.sc.getSCE(SC_WEIGHT90) != nullptr || pc_getpercentweight(sd) >= battle_config.major_overweight_rate;
}

static bool autoai_can_warp(const map_session_data& sd) {
	return pc_can_use_command(&sd, "warp", COMMAND_ATCOMMAND);
}

static bool autoai_can_go(const map_session_data& sd) {
	return pc_can_use_command(&sd, "go", COMMAND_ATCOMMAND) || autoai_can_warp(sd);
}

static int16 autoai_save_m(const map_session_data& sd) {
	return map_mapname2mapid(sd.status.save_point.map);
}

static int32 autoai_count_item(map_session_data& sd, t_itemid id) {
	int32 n = 0;
	for (int32 i = 0; i < MAX_INVENTORY; i++)
		if (sd.inventory.u.items_inventory[i].nameid == id)
			n += sd.inventory.u.items_inventory[i].amount;
	return n;
}

/// A visible NPC the player could walk up to
static bool autoai_npc_visible(const npc_data* nd) {
	return nd != nullptr && nd->m >= 0 && nd->class_ != JT_FAKENPC && !(nd->sc.option & OPTION_INVISIBLE)
		&& !(nd->sc.option & OPTION_HIDE) && !(nd->sc.option & OPTION_CLOAK);
}

static bool autoai_name_has(const char* name, const char* what) {
	if (name == nullptr)
		return false;
	std::string a(name), b(what);
	std::transform(a.begin(), a.end(), a.begin(), ::tolower);
	std::transform(b.begin(), b.end(), b.begin(), ::tolower);
	return a.find(b) != std::string::npos;
}

static std::vector<s_autoai_skill> autoai_skill_load(map_session_data& sd) {
	std::vector<s_autoai_skill> list;
	const char* str = pc_readglobalreg_str(&sd, add_str(AI_SKILL_VAR));

	if (str == nullptr)
		return list;

	const char* p = str;
	while (*p && list.size() < AUTOAI_MAX_SKILLS) {
		int32 id = 0, lv = 0;
		if (sscanf(p, "%d:%d", &id, &lv) == 2 && id >= 0 && (id == 0 || lv > 0))
			list.push_back({ static_cast<uint16>(id), static_cast<uint16>(id == 0 ? 1 : lv) });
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
	if (it != autoai_db.end()) {
		it->second.skills = list;
		it->second.rotation = 0;
	}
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

static std::vector<t_itemid> autoai_itemlist_parse(const char* str, size_t max) {
	std::vector<t_itemid> list;

	if (str == nullptr)
		return list;
	const char* p = str;
	while (*p && list.size() < max) {
		uint32 id = static_cast<uint32>(strtoul(p, nullptr, 10));
		if (id > 0 && std::find(list.begin(), list.end(), id) == list.end())
			list.push_back(static_cast<t_itemid>(id));
		p = strchr(p, ',');
		if (p == nullptr)
			break;
		p++;
	}
	return list;
}

static std::string autoai_itemlist_string(const std::vector<t_itemid>& list) {
	std::string str;

	for (t_itemid id : list) {
		if (!str.empty())
			str += ",";
		str += std::to_string(id);
	}
	return str;
}

static std::vector<t_itemid> autoai_potion_list(map_session_data& sd, bool sp) {
	std::vector<t_itemid> list = autoai_itemlist_parse(pc_readglobalreg_str(&sd, add_str(sp ? AI_SP_LIST_VAR : AI_HP_LIST_VAR)), AI_MAX_POTIONS);

	if (list.empty()) {
		// Single potion saved before the lists existed
		t_itemid old = static_cast<t_itemid>(pc_readglobalreg(&sd, add_str(sp ? AI_SP_ITEM_VAR : AI_HP_ITEM_VAR)));
		if (old != 0)
			list.push_back(old);
	}
	return list;
}

static void autoai_potion_load(map_session_data& sd, s_autoai& ai) {
	ai.hp_items = autoai_potion_list(sd, false);
	ai.sp_items = autoai_potion_list(sd, true);
	int32 hp = static_cast<int32>(pc_readglobalreg(&sd, add_str(AI_HP_PCT_VAR)));
	int32 sp = static_cast<int32>(pc_readglobalreg(&sd, add_str(AI_SP_PCT_VAR)));
	ai.hp_pct = hp == 0 ? AI_HP_POTION_PERCENT : (hp < 0 ? -1 : hp);
	ai.sp_pct = sp == 0 ? AI_SP_POTION_PERCENT : (sp < 0 ? -1 : sp);
}

static void autoai_safety_load(map_session_data& sd, s_autoai& ai) {
	int32 idle = static_cast<int32>(pc_readglobalreg(&sd, add_str(AI_IDLE_VAR)));
	ai.idle_teleport = static_cast<t_tick>(idle > 0 ? cap_value(idle, AI_IDLE_MIN, AI_IDLE_MAX) : AI_IDLE_TELEPORT) * 1000;
	ai.flee_hp = cap_value(static_cast<int32>(pc_readglobalreg(&sd, add_str(AI_FLEE_HP_VAR))), 0, AI_FLEE_MAX);
	ai.flee_sp = cap_value(static_cast<int32>(pc_readglobalreg(&sd, add_str(AI_FLEE_SP_VAR))), 0, AI_FLEE_MAX);
}

static int32 autoai_opt_index(const char* key) {
	for (int32 i = 0; i < AIOPT_MAX; i++)
		if (!strcmp(ai_opt_info[i].key, key))
			return i;
	return -1;
}

static void autoai_opts_load(map_session_data& sd, int32* out) {
	for (int32 i = 0; i < AIOPT_MAX; i++)
		out[i] = ai_opt_info[i].def;

	const char* str = pc_readglobalreg_str(&sd, add_str(AI_OPTS_VAR));
	if (str == nullptr)
		return;
	const char* p = str;
	while (*p) {
		char key[16] = "";
		int32 value = 0;
		if (sscanf(p, "%15[^=]=%d", key, &value) == 2) {
			int32 i = autoai_opt_index(key);
			if (i >= 0)
				out[i] = cap_value(value, ai_opt_info[i].min, ai_opt_info[i].max);
		}
		p = strchr(p, ',');
		if (p == nullptr)
			break;
		p++;
	}
}

static void autoai_opts_save(map_session_data& sd, const int32* opts) {
	std::string str;
	for (int32 i = 0; i < AIOPT_MAX; i++) {
		if (opts[i] == ai_opt_info[i].def)
			continue;
		if (!str.empty())
			str += ",";
		str += std::string(ai_opt_info[i].key) + "=" + std::to_string(opts[i]);
	}
	pc_setglobalreg_str(&sd, add_str(AI_OPTS_VAR), str.c_str());
}

static std::vector<std::string> autoai_chat_load(map_session_data& sd) {
	const char* str = pc_readglobalreg_str(&sd, add_str(AI_ROAMCHAT_VAR));
	std::string all = (str != nullptr && *str) ? str : AI_ROAMCHAT_DEFAULT;
	if (all == "-")
		all.clear(); // Every line removed
	std::vector<std::string> lines;
	size_t pos = 0;
	while (pos <= all.size() && lines.size() < AI_MAX_CHAT_LINES) {
		size_t end = all.find('|', pos);
		std::string line = all.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
		if (!line.empty())
			lines.push_back(line.substr(0, AI_CHAT_LINE_LEN));
		if (end == std::string::npos)
			break;
		pos = end + 1;
	}
	return lines;
}

static void autoai_rules_load(map_session_data& sd, s_autoai& ai) {
	ai.mob_rules.clear();
	ai.any_hunt_rule = false;
	const char* str = pc_readglobalreg_str(&sd, add_str(AI_MOBS_VAR));
	if (str != nullptr) {
		const char* p = str;
		while (*p && ai.mob_rules.size() < AI_MAX_MOB_RULES) {
			int32 id = 0, rule = 0;
			if (sscanf(p, "%d:%d", &id, &rule) == 2 && id > 0 && (rule == AIRULE_HUNT || rule == AIRULE_AVOID)) {
				ai.mob_rules[id] = static_cast<uint8>(rule);
				ai.any_hunt_rule |= rule == AIRULE_HUNT;
			}
			p = strchr(p, ',');
			if (p == nullptr)
				break;
			p++;
		}
	}

	ai.lootlist.clear();
	for (t_itemid id : autoai_itemlist_parse(pc_readglobalreg_str(&sd, add_str(AI_LOOT_VAR)), AI_MAX_LOOT))
		ai.lootlist.insert(id);
	ai.chat = autoai_chat_load(sd);
}

/// Loads every window setting into a (running or temporary) AI
static void autoai_settings_load(map_session_data& sd, s_autoai& ai) {
	autoai_opts_load(sd, ai.opt);
	autoai_rules_load(sd, ai);
}

// --- Maps, warps and walking --------------------------------------------------

struct s_autoai_warp {
	int16 x, y, xs, ys;   // Touch area
	int16 to_m;
};

// Warp portals by map id, rebuilt now and then (warps can be enabled / disabled)
static std::vector<std::vector<s_autoai_warp>> autoai_warps;
static t_tick autoai_warps_built = 0;

static void autoai_graph_build() {
	t_tick tick = gettick();
	if (!autoai_warps.empty() && DIFF_TICK(tick, autoai_warps_built) < 300000)
		return;
	autoai_warps_built = tick;
	autoai_warps.assign(map_num, {});
	for (int32 m = 0; m < map_num; m++) {
		map_data* mapdata = map_getmapdata(m);
		if (mapdata == nullptr)
			continue;
		for (int32 i = 0; i < mapdata->npc_num; i++) {
			npc_data* nd = mapdata->npc[i];
			if (nd == nullptr || nd->subtype != NPCTYPE_WARP || (nd->sc.option & OPTION_INVISIBLE))
				continue;
			int16 to = map_mapindex2mapid(nd->u.warp.mapindex);
			if (to < 0 || to == m)
				continue;
			autoai_warps[m].push_back({ nd->x, nd->y, nd->u.warp.xs, nd->u.warp.ys, to });
		}
	}
}

/// Warp hops from `from` to every map (-1: no way); `via` gets the first warp to take from `from`
static std::vector<int32> autoai_map_hops(int16 from, std::vector<int32>* via = nullptr) {
	autoai_graph_build();
	std::vector<int32> dist(map_num, -1);
	if (via != nullptr)
		via->assign(map_num, -1);
	if (from < 0 || from >= map_num)
		return dist;
	std::deque<int16> queue;
	dist[from] = 0;
	queue.push_back(from);
	while (!queue.empty()) {
		int16 m = queue.front();
		queue.pop_front();
		for (size_t i = 0; i < autoai_warps[m].size(); i++) {
			int16 to = autoai_warps[m][i].to_m;
			if (dist[to] >= 0)
				continue;
			dist[to] = dist[m] + 1;
			if (via != nullptr)
				(*via)[to] = m == from ? static_cast<int32>(i) : (*via)[m];
			queue.push_back(to);
		}
	}
	return dist;
}

static bool autoai_in_box(int16 x, int16 y, int16 bx, int16 by, int16 rx, int16 ry) {
	return abs(x - bx) <= rx && abs(y - by) <= ry;
}

/// Shortest walk on a map (8 directions) from (sx, sy) to a cell within the goal box
/// (gx +- rx, gy +- ry). Steps around warp portals except `allow_warp` (index, -1 = none).
static bool autoai_grid_path(int16 m, int16 sx, int16 sy, int16 gx, int16 gy, int16 rx, int16 ry, int32 allow_warp,
	std::vector<std::pair<int16, int16>>& out) {
	out.clear();
	map_data* mapdata = map_getmapdata(m);
	if (mapdata == nullptr)
		return false;
	const int32 w = mapdata->xs, h = mapdata->ys;
	const std::vector<s_autoai_warp>& warps = autoai_warps[m];

	auto blocked = [&](int16 x, int16 y) {
		if (x < 0 || y < 0 || x >= w || y >= h || !map_getcell(m, x, y, CELL_CHKPASS))
			return true;
		for (size_t i = 0; i < warps.size(); i++) {
			if (static_cast<int32>(i) != allow_warp && autoai_in_box(x, y, warps[i].x, warps[i].y, warps[i].xs, warps[i].ys))
				return true;
		}
		return false;
	};

	std::vector<int32> parent(static_cast<size_t>(w) * h, -2);
	std::deque<int32> queue;
	int32 start = sy * w + sx;
	parent[start] = -1;
	queue.push_back(start);
	int32 found = -1;
	static const int16 dx[8] = { 1, -1, 0, 0, 1, 1, -1, -1 };
	static const int16 dy[8] = { 0, 0, 1, -1, 1, -1, 1, -1 };

	while (!queue.empty()) {
		int32 cur = queue.front();
		queue.pop_front();
		int16 cx = static_cast<int16>(cur % w), cy = static_cast<int16>(cur / w);
		if (autoai_in_box(cx, cy, gx, gy, rx, ry)) {
			found = cur;
			break;
		}
		for (int32 d = 0; d < 8; d++) {
			int16 nx = cx + dx[d], ny = cy + dy[d];
			if (nx < 0 || ny < 0 || nx >= w || ny >= h)
				continue;
			int32 next = ny * w + nx;
			if (parent[next] != -2 || blocked(nx, ny))
				continue;
			// No cutting corners
			if (d >= 4 && (blocked(cx + dx[d], cy) || blocked(cx, cy + dy[d])))
				continue;
			parent[next] = cur;
			queue.push_back(next);
		}
	}
	if (found < 0)
		return false;
	for (int32 cur = found; cur != -1; cur = parent[cur])
		out.emplace_back(static_cast<int16>(cur % w), static_cast<int16>(cur / w));
	std::reverse(out.begin(), out.end());
	return true;
}

/// A free cell within `r` of (x, y), or (0, 0) (= random on the map)
static void autoai_free_cell(int16 m, int16& x, int16& y, int32 r) {
	for (int32 i = 0; i < 40; i++) {
		int16 nx = x + static_cast<int16>(rnd_value(-r, r)), ny = y + static_cast<int16>(rnd_value(-r, r));
		if (map_getcell(m, nx, ny, CELL_CHKPASS) && !npc_check_areanpc(1, m, nx, ny, 0)) {
			x = nx;
			y = ny;
			return;
		}
	}
	x = y = 0;
}

static void autoai_halt(map_session_data& sd, s_autoai& ai) {
	unit_stop_attack(&sd);
	unit_stop_walking(&sd, USW_FIXPOS);
	ai.target_id = 0;
	ai.loot_id = 0;
}

/// Instant move (commands, wings, NPC services)
static void autoai_setpos(map_session_data& sd, s_autoai& ai, int16 m, int16 x, int16 y) {
	map_data* mapdata = map_getmapdata(m);
	if (mapdata == nullptr)
		return;
	autoai_halt(sd, ai);
	if (pc_issit(&sd))
		pc_setstand(&sd, true);
	ai.travel.path.clear();
	ai.last_engage = gettick();
	pc_setpos(&sd, mapdata->index, x, y, CLR_TELEPORT);
}

/// Starts a trip to (m, x, y). With warp_ok and @warp it jumps there at once;
/// to the save map with @go it jumps to the save point and walks the rest.
static void autoai_goto(map_session_data& sd, s_autoai& ai, int16 m, int16 x, int16 y, int32 range, bool warp_ok) {
	s_autoai_travel& t = ai.travel;
	t = {};
	t.active = true;
	t.m = m;
	t.x = x;
	t.y = y;
	t.range = range;
	t.moved_at = gettick();
	t.last_x = sd.x;
	t.last_y = sd.y;
	if (sd.m == m)
		return;
	if (warp_ok && autoai_can_warp(sd)) {
		int16 wx = x, wy = y;
		if (range >= 0)
			autoai_free_cell(m, wx, wy, std::max(1, std::min(range, 3)));
		else
			wx = wy = 0;
		autoai_setpos(sd, ai, m, wx, wy);
		return;
	}
	if (warp_ok && m == autoai_save_m(sd) && autoai_can_go(sd))
		autoai_setpos(sd, ai, m, sd.status.save_point.x, sd.status.save_point.y);
}

/// Warp hops from every map to `to` (-1: no way), through the portals
static std::vector<int32> autoai_hops_to(int16 to) {
	autoai_graph_build();
	std::vector<int32> dist(map_num, -1);
	if (to < 0 || to >= map_num)
		return dist;
	std::vector<std::vector<int16>> back(map_num);
	for (int32 m = 0; m < map_num; m++)
		for (const auto& w : autoai_warps[m])
			back[w.to_m].push_back(static_cast<int16>(m));
	std::deque<int16> queue;
	dist[to] = 0;
	queue.push_back(to);
	while (!queue.empty()) {
		int16 m = queue.front();
		queue.pop_front();
		for (int16 from : back[m]) {
			if (dist[from] >= 0)
				continue;
			dist[from] = dist[m] + 1;
			queue.push_back(from);
		}
	}
	return dist;
}

static bool autoai_is_kafra(const npc_data* nd);

static bool autoai_is_warper(const npc_data* nd) {
	return nd->subtype == NPCTYPE_SCRIPT && strncasecmp(nd->name, "warper", 6) == 0;
}

/// Picks a Warper or Kafra on the way when it saves map changes on the trip to ai.travel's map
/// (to the hunting map itself if the Warper lists it, else the town or field nearest to it).
/// Returns true when one was picked.
static bool autoai_plan_service(map_session_data& sd, s_autoai& ai) {
	s_autoai_travel& t = ai.travel;
	if (t.svc_used >= AI_SERVICE_MAX || sd.m == t.m || t.m < 0)
		return false;
	std::vector<int32> here = autoai_map_hops(sd.m);
	std::vector<int32> to = autoai_hops_to(t.m);
	const int64 INF = INT64_MAX / 4;
	// Costs in tenths of a map change; using a service counts a little more than a portal
	int64 walk = to[sd.m] >= 0 ? static_cast<int64>(to[sd.m]) * 10 : INF;
	int64 best = walk;
	npc_data* best_nd = nullptr;
	const s_autoai_dest* best_dest = nullptr;
	const s_autoai_kafra_dest* best_kafra = nullptr;

	// The Warper's best destination is the same at every Warper
	const s_autoai_dest* warp_dest = nullptr;
	int32 warp_left = -1;
	for (const auto& d : ai_warper_dests) {
		int16 dm = map_mapname2mapid(d.map);
		if (dm < 0 || to[dm] < 0)
			continue;
		if (warp_left < 0 || to[dm] < warp_left) {
			warp_left = to[dm];
			warp_dest = &d;
		}
	}
	bool ticket = pc_search_inventory(&sd, AI_ITEM_KAFRA_TICKET) >= 0;

	for (int32 m = 0; m < map_num; m++) {
		if (here[m] < 0)
			continue;
		map_data* mapdata = map_getmapdata(m);
		if (mapdata == nullptr || mapdata->npc_num == 0)
			continue;
		int64 reach = static_cast<int64>(here[m]) * 10;
		if (reach >= best)
			continue;
		for (int32 i = 0; i < mapdata->npc_num; i++) {
			npc_data* nd = mapdata->npc[i];
			if (!autoai_npc_visible(nd))
				continue;
			if (warp_dest != nullptr && autoai_is_warper(nd)) {
				int64 cost = reach + 2 + static_cast<int64>(warp_left) * 10;
				if (cost < best || (cost == best && best_nd != nullptr && distance_bl(&sd, nd) < distance_bl(&sd, best_nd))) {
					best = cost;
					best_nd = nd;
					best_dest = warp_dest;
					best_kafra = nullptr;
				}
			} else if (autoai_is_kafra(nd)) {
				for (const auto& k : ai_kafra_dests) {
					if (strcmp(k.from, mapdata->name) != 0)
						continue;
					int16 dm = map_mapname2mapid(k.to);
					if (dm < 0 || to[dm] < 0 || (!ticket && sd.status.zeny < k.fee))
						continue;
					int64 cost = reach + 4 + static_cast<int64>(to[dm]) * 10;
					if (cost < best) {
						best = cost;
						best_nd = nd;
						best_dest = nullptr;
						best_kafra = &k;
					}
				}
			}
		}
	}
	// Only when it saves at least one map change (or walking cannot get there)
	if (best_nd == nullptr || (walk < INF && best > walk - 6))
		return false;

	t.svc_npc = best_nd->id;
	if (best_kafra != nullptr) {
		t.svc_m = map_mapname2mapid(best_kafra->to);
		t.svc_x = best_kafra->x;
		t.svc_y = best_kafra->y;
		t.svc_fee = best_kafra->fee;
	} else {
		t.svc_m = map_mapname2mapid(best_dest->map);
		t.svc_x = best_dest->x;
		t.svc_y = best_dest->y;
		t.svc_fee = 0;
	}
	char msg[CHAT_SIZE_MAX];
	safesnprintf(msg, sizeof(msg), "AI: taking the %s in %s to %s.", best_kafra != nullptr ? "Kafra" : "Warper",
		map_getmapdata(best_nd->m)->name, map_getmapdata(t.svc_m)->name);
	autoai_message(sd, msg);
	return true;
}

/// At the Warper / Kafra: pays (Kafra) and is sent on. False if it could not pay.
static bool autoai_use_service(map_session_data& sd, s_autoai& ai) {
	s_autoai_travel& t = ai.travel;
	npc_data* nd = map_id2nd(t.svc_npc);
	t.svc_npc = 0;
	t.svc_used++;
	if (t.svc_fee > 0) {
		int16 idx = pc_search_inventory(&sd, AI_ITEM_KAFRA_TICKET);
		if (idx >= 0)
			pc_delitem(&sd, idx, 1, 0, 0, LOG_TYPE_NPC);
		else if (sd.status.zeny < t.svc_fee || pc_payzeny(&sd, t.svc_fee, LOG_TYPE_NPC) != 0)
			return false;
	}
	if (nd != nullptr)
		unit_setdir(&sd, map_calc_dir(&sd, nd->x, nd->y));
	clif_emotion(sd, ET_GO);
	autoai_setpos(sd, ai, t.svc_m, t.svc_x, t.svc_y);
	return true;
}

enum e_autoai_travel { TRAVEL_MOVING, TRAVEL_ARRIVED, TRAVEL_FAILED };

static e_autoai_travel autoai_travel_tick(map_session_data& sd, s_autoai& ai, t_tick tick) {
	s_autoai_travel& t = ai.travel;
	if (!t.active)
		return TRAVEL_ARRIVED;
	if (sd.m == t.m && (t.range < 0 || (abs(sd.x - t.x) <= t.range && abs(sd.y - t.y) <= t.range))) {
		t.active = false;
		if (sd.ud.walktimer != INVALID_TIMER)
			unit_stop_walking(&sd, USW_FIXPOS);
		return TRAVEL_ARRIVED;
	}

	// On the way to a Warper / Kafra
	npc_data* svc = t.svc_npc ? map_id2nd(t.svc_npc) : nullptr;
	if (t.svc_npc && (svc == nullptr || !autoai_npc_visible(svc))) {
		t.svc_npc = 0; // Gone (script reloaded, hidden): plan again
		t.path.clear();
	} else if (svc != nullptr && sd.m == svc->m && distance_xy(sd.x, sd.y, svc->x, svc->y) <= 3
		&& sd.ud.walktimer == INVALID_TIMER) {
		if (!autoai_use_service(sd, ai)) {
			autoai_message(sd, "AI: not enough zeny for the Kafra, walking instead.");
			t.svc_used = AI_SERVICE_MAX;
		}
		t.path.clear();
		t.fails = 0;
		return TRAVEL_MOVING;
	}

	// Stuck: find a new path (without the service), then give up
	if (sd.x != t.last_x || sd.y != t.last_y || sd.m != t.path_m) {
		t.last_x = sd.x;
		t.last_y = sd.y;
		t.moved_at = tick;
	} else if (DIFF_TICK(tick, t.moved_at) > AI_STUCK_TIME) {
		t.moved_at = tick;
		t.path.clear();
		if (t.svc_npc && t.fails >= 2) {
			t.svc_npc = 0; // Cannot get to it: walk
			t.svc_used = AI_SERVICE_MAX;
		}
		if (++t.fails > AI_STUCK_MAX) {
			t.active = false;
			return TRAVEL_FAILED;
		}
	}
	if (sd.ud.walktimer != INVALID_TIMER)
		return TRAVEL_MOVING;
	if (pc_issit(&sd))
		pc_setstand(&sd, true);

	if (t.path.empty() || t.path_m != sd.m) {
		autoai_graph_build();
		// A new map (or a new plan): is a Warper or Kafra quicker than the portals?
		if (!t.svc_npc && sd.m != t.m)
			autoai_plan_service(sd, ai);
		svc = t.svc_npc ? map_id2nd(t.svc_npc) : nullptr;
		int16 gm = svc != nullptr ? svc->m : t.m;
		bool ok;
		if (sd.m == gm) {
			int16 gx = svc != nullptr ? svc->x : t.x, gy = svc != nullptr ? svc->y : t.y;
			int16 r = static_cast<int16>(svc != nullptr ? 2 : (t.range < 0 ? 9999 : std::max(t.range, 0)));
			ok = autoai_grid_path(sd.m, sd.x, sd.y, gx, gy, r, r, -1, t.path);
		} else {
			std::vector<int32> via;
			std::vector<int32> hops = autoai_map_hops(sd.m, &via);
			ok = hops[gm] > 0 && via[gm] >= 0;
			if (ok) {
				const s_autoai_warp& w = autoai_warps[sd.m][via[gm]];
				ok = autoai_grid_path(sd.m, sd.x, sd.y, w.x, w.y, std::max<int16>(w.xs, 0), std::max<int16>(w.ys, 0), via[gm], t.path);
			}
		}
		if (!ok && svc != nullptr) {
			// No way to the service: walk the portals instead
			t.svc_npc = 0;
			t.svc_used = AI_SERVICE_MAX;
			return TRAVEL_MOVING;
		}
		if (!ok) {
			t.active = false;
			return TRAVEL_FAILED;
		}
		t.path_m = sd.m;
		t.step = 0;
	}

	// Where on the path are we? (a walk may have stopped short)
	size_t n = t.path.size();
	size_t lo = t.step > 15 ? t.step - 15 : 0, hi = std::min(n, t.step + 16), best = t.step;
	int32 best_d = INT32_MAX;
	for (size_t i = lo; i < hi; i++) {
		int32 d = std::max(abs(t.path[i].first - sd.x), abs(t.path[i].second - sd.y));
		if (d < best_d) {
			best_d = d;
			best = i;
		}
	}
	if (best_d > 3) {
		t.path.clear(); // Pushed off the path (knockback, teleport): plan again
		return TRAVEL_MOVING;
	}
	for (size_t chunk = AI_WALK_CHUNK; chunk >= 2; chunk /= 2) {
		size_t next = std::min(n - 1, best + chunk);
		if (next == best && best + 1 < n)
			next = best + 1;
		if (unit_walktoxy(&sd, t.path[next].first, t.path[next].second, 0)) {
			t.step = next;
			return TRAVEL_MOVING;
		}
	}
	t.path.clear();
	return TRAVEL_MOVING;
}

// --- Finding NPCs ---------------------------------------------------------------

/// Nearest NPC matching `match`: on this map, in the home town, or fewest warps away.
/// Only NPCs the AI can reach (walking, or with @warp).
template <typename F>
static npc_data* autoai_find_npc(map_session_data& sd, F match) {
	bool warp = autoai_can_warp(sd);
	int16 save_m = autoai_save_m(sd);
	std::vector<int32> hops = autoai_map_hops(sd.m);
	npc_data* best = nullptr;
	int64 best_score = 0;

	for (int32 m = 0; m < map_num; m++) {
		map_data* mapdata = map_getmapdata(m);
		if (mapdata == nullptr || mapdata->npc_num == 0)
			continue;
		bool reach = hops[m] >= 0 || warp || (m == save_m && autoai_can_go(sd));
		if (!reach)
			continue;
		for (int32 i = 0; i < mapdata->npc_num; i++) {
			npc_data* nd = mapdata->npc[i];
			if (!autoai_npc_visible(nd) || !match(nd))
				continue;
			int64 score;
			if (m == sd.m)
				score = distance_bl(&sd, nd);
			else if (m == save_m)
				score = 500;
			else
				score = 1000 + static_cast<int64>(warp ? 1 : std::max(hops[m], 0)) * 1000;
			if (best == nullptr || score < best_score) {
				best = nd;
				best_score = score;
			}
		}
	}
	return best;
}

static bool autoai_is_kafra(const npc_data* nd) {
	return nd->subtype == NPCTYPE_SCRIPT && autoai_name_has(nd->name, "kafra");
}

static bool autoai_is_pvp_npc(const npc_data* nd) {
	return nd->subtype == NPCTYPE_SCRIPT && autoai_name_has(nd->name, "pvp");
}

/// NPC named in the GM settings: "name" (shown name or unique name) or "name@map"
static bool autoai_npc_named(const npc_data* nd, const std::string& entry) {
	std::string name = entry, map;
	size_t at = entry.find('@');
	if (at != std::string::npos) {
		name = entry.substr(0, at);
		map = entry.substr(at + 1);
	}
	if (!map.empty()) {
		map_data* mapdata = map_getmapdata(nd->m);
		if (mapdata == nullptr || strcmpi(mapdata->name, map.c_str()) != 0)
			return false;
	}
	std::string shown(nd->name);
	shown = shown.substr(0, shown.find('#'));
	return !strcmpi(shown.c_str(), name.c_str()) || !strcmpi(nd->name, name.c_str()) || !strcmpi(nd->exname, name.c_str());
}

/// Kafras, and the storage NPCs the GM named
static bool autoai_is_storage_npc(const npc_data* nd) {
	if (autoai_is_kafra(nd))
		return true;
	for (const auto& entry : autoai_conf.storage_npcs)
		if (autoai_npc_named(nd, entry))
			return true;
	return false;
}

/// Shop price for an item, 0 if the shop does not sell it
static int32 autoai_shop_price(map_session_data& sd, const npc_data* nd, t_itemid item) {
	if (nd->subtype != NPCTYPE_SHOP)
		return 0;
	for (uint16 i = 0; i < nd->u.shop.count; i++) {
		if (nd->u.shop.shop_item[i].nameid != item)
			continue;
		int32 price = static_cast<int32>(nd->u.shop.shop_item[i].value);
		if (nd->u.shop.discount)
			price = pc_modifybuyvalue(&sd, price);
		return std::max(price, 1);
	}
	return 0;
}

// --- PvP arenas -------------------------------------------------------------------

static bool autoai_is_arena(int16 m) {
	return m >= 0 && map_getmapflag(m, MF_PVP) && !map_getmapflag(m, MF_GVG_CASTLE);
}

static std::vector<int16> autoai_arenas() {
	std::vector<int16> list;
	for (int16 m = 0; m < map_num; m++)
		if (autoai_is_arena(m))
			list.push_back(m);
	return list;
}

/// Arena the player picked, or the first one
static int16 autoai_arena(map_session_data& sd) {
	const char* name = pc_readglobalreg_str(&sd, add_str(AI_PVPMAP_VAR));
	int16 m = (name != nullptr && *name) ? map_mapname2mapid(name) : -1;
	if (autoai_is_arena(m))
		return m;
	std::vector<int16> list = autoai_arenas();
	return list.empty() ? -1 : list.front();
}

// --- Start / stop -----------------------------------------------------------

static void autoai_errand(map_session_data& sd, s_autoai& ai, e_autoai_errand type, const char* reason = nullptr);

bool autoai_start(map_session_data& sd, e_autoai_mode mode, bool keep_offline, char* error, size_t error_len, bool travel) {
	auto fail = [&](const char* msg) { safestrncpy(error, msg, error_len); return false; };

	if (mode == AIMODE_NONE)
		return fail("Unknown AI mode. Use roam, hunt or pvp.");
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

	// Where it plays
	int16 m = sd.m;
	bool go = false;
	if (mode == AIMODE_PVP) {
		bool here = map_flag_vs(sd.m) != 0;
		const char* picked = pc_readglobalreg_str(&sd, add_str(AI_PVPMAP_VAR));
		int16 picked_m = (picked != nullptr && *picked) ? map_mapname2mapid(picked) : -1;
		if (travel && (!here || (picked_m >= 0 && picked_m != sd.m))) {
			m = autoai_arena(sd);
			if (m < 0 || (!autoai_can_warp(sd) && autoai_find_npc(sd, autoai_is_pvp_npc) == nullptr)) {
				if (!here)
					return fail(m < 0 ? "No PvP arena found on this server." : "No @warp and no PvP NPC found to enter the arena.");
				m = sd.m;
			}
			go = m != sd.m;
		} else if (!here) {
			return fail("PvP mode only works on PvP, GvG or battleground maps.");
		}
	} else if (travel) {
		const char* where = pc_readglobalreg_str(&sd, add_str(AI_MAP_VAR));
		if (where != nullptr && *where) {
			int16 wm = map_mapname2mapid(where);
			if (wm < 0)
				return fail("The map picked in the AI window is not on this server.");
			if (wm != sd.m) {
				if (!autoai_can_warp(sd) && autoai_map_hops(sd.m)[wm] < 0)
					return fail("There is no way to walk to the picked map from here. Go closer first.");
				m = wm;
				go = true;
			}
		}
	}

	s_autoai ai = {};
	ai.mode = mode;
	ai.m = m;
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
	autoai_safety_load(sd, ai);
	autoai_settings_load(sd, ai);
	ai.next_flee = tick;
	ai.return_interval = static_cast<t_tick>(cap_value(static_cast<int32>(pc_readglobalreg(&sd, add_str(AI_RETURN_VAR))), 0, AI_RETURN_MAX)) * 60000;
	ai.next_return = tick + ai.return_interval;
	ai.home_x = go ? -1 : sd.x;
	ai.home_y = go ? -1 : sd.y;
	ai.roam_until = tick;
	ai.next_chat = tick + rnd_value(30000, 90000);
	if (sd.equip_index[EQI_AMMO] >= 0)
		ai.ammo_id = sd.inventory.u.items_inventory[sd.equip_index[EQI_AMMO]].nameid;

	auto& entry = autoai_db.emplace(sd.id, std::move(ai)).first->second;
	pc_setglobalreg(&sd, add_str(AI_LOGOUT_STOP_VAR), keep_offline ? 0 : 1);

	if (pc_issit(&sd))
		pc_setstand(&sd, true);
	if (go)
		autoai_errand(sd, entry, mode == AIMODE_PVP ? ERRAND_PVP : ERRAND_GOTO);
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
	if (autoai_window_clients.count(sd.id))
		autoai_window_send(sd, false);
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
	autoai_window_clients.erase(sd.id);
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

bool autoai_potion_set(map_session_data& sd, bool sp, const std::vector<t_itemid>& items, int32 percent, char* error, size_t error_len) {
	if (items.size() > AI_MAX_POTIONS) {
		safesnprintf(error, error_len, "At most %d potions per list.", static_cast<int32>(AI_MAX_POTIONS));
		return false;
	}
	for (t_itemid item : items) {
		std::shared_ptr<item_data> id = item_db.find(item);
		if (id == nullptr) {
			safestrncpy(error, "Unknown item.", error_len);
			return false;
		}
		if (id->type != IT_HEALING) {
			safesnprintf(error, error_len, "%s is not a healing item.", id->ename.c_str());
			return false;
		}
	}
	if (percent < -1 || percent > 99) {
		safestrncpy(error, "Percent must be between 1 and 99.", error_len);
		return false;
	}

	std::vector<t_itemid> list;
	for (t_itemid item : items)
		if (std::find(list.begin(), list.end(), item) == list.end())
			list.push_back(item);

	pc_setglobalreg_str(&sd, add_str(sp ? AI_SP_LIST_VAR : AI_HP_LIST_VAR), autoai_itemlist_string(list).c_str());
	pc_setglobalreg(&sd, add_str(sp ? AI_SP_ITEM_VAR : AI_HP_ITEM_VAR), 0);
	pc_setglobalreg(&sd, add_str(sp ? AI_SP_PCT_VAR : AI_HP_PCT_VAR), percent);

	auto it = autoai_db.find(sd.id);
	if (it != autoai_db.end()) {
		autoai_potion_load(sd, it->second);
		// New potions may be on sale somewhere
		std::fill(std::begin(it->second.no_supply_until), std::end(it->second.no_supply_until), 0);
	}
	return true;
}

// --- Safety (idle teleport, escape teleport) --------------------------------

bool autoai_safety_set(map_session_data& sd, int32 idle_seconds, int32 flee_hp, int32 flee_sp, char* error, size_t error_len) {
	if (idle_seconds != 0 && (idle_seconds < AI_IDLE_MIN || idle_seconds > AI_IDLE_MAX)) {
		safesnprintf(error, error_len, "Idle seconds must be between %d and %d.", AI_IDLE_MIN, AI_IDLE_MAX);
		return false;
	}
	if (flee_hp < 0 || flee_hp > AI_FLEE_MAX || flee_sp < 0 || flee_sp > AI_FLEE_MAX) {
		safesnprintf(error, error_len, "Escape percent must be between 0 (off) and %d.", AI_FLEE_MAX);
		return false;
	}
	pc_setglobalreg(&sd, add_str(AI_IDLE_VAR), idle_seconds);
	pc_setglobalreg(&sd, add_str(AI_FLEE_HP_VAR), flee_hp);
	pc_setglobalreg(&sd, add_str(AI_FLEE_SP_VAR), flee_sp);

	auto it = autoai_db.find(sd.id);
	if (it != autoai_db.end())
		autoai_safety_load(sd, it->second);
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

// --- Teleporting --------------------------------------------------------------

/// Random teleport needs the Teleport skill (with the SP) or a Fly Wing
static bool autoai_can_teleport(map_session_data& sd) {
	if (map_getmapflag(sd.m, MF_NOTELEPORT))
		return false;
	if (pc_checkskill(&sd, AL_TELEPORT) > 0 && sd.battle_status.sp >= static_cast<uint32>(skill_get_sp(AL_TELEPORT, 1)))
		return true;
	return pc_search_inventory(&sd, AI_ITEM_FLYWING) >= 0;
}

/// Random teleport on the map, at most once per AI_FLEE_DELAY. Returns true if it teleported.
static bool autoai_teleport(map_session_data& sd, s_autoai& ai, t_tick tick) {
	if (DIFF_TICK(tick, ai.next_flee) < 0 || !autoai_can_teleport(sd))
		return false;

	ai.next_flee = tick + AI_FLEE_DELAY;
	autoai_halt(sd, ai);
	ai.last_engage = tick;

	if (pc_checkskill(&sd, AL_TELEPORT) > 0 && sd.battle_status.sp >= static_cast<uint32>(skill_get_sp(AL_TELEPORT, 1))) {
		// The skill would open the "Random" menu on the client; do what picking it does
		status_zap(&sd, 0, skill_get_sp(AL_TELEPORT, 1));
		clif_skill_nodamage(&sd, sd, AL_TELEPORT, 1);
		pc_randomwarp(&sd, CLR_TELEPORT);
		return true;
	}
	int16 idx = pc_search_inventory(&sd, AI_ITEM_FLYWING);
	return idx >= 0 && pc_useitem(&sd, idx);
}

/// Escape teleport when HP or SP is still low after the potions. Returns true if it teleported.
static bool autoai_flee(map_session_data& sd, s_autoai& ai, t_tick tick) {
	if ((ai.flee_hp <= 0 && ai.flee_sp <= 0) || DIFF_TICK(tick, ai.next_flee) < 0)
		return false;

	const status_data& st = sd.battle_status;
	bool low_hp = ai.flee_hp > 0 && autoai_percent(st.hp, st.max_hp) < ai.flee_hp;
	bool low_sp = ai.flee_sp > 0 && autoai_percent(st.sp, st.max_sp) < ai.flee_sp;
	if (!low_hp && !low_sp)
		return false;
	return autoai_teleport(sd, ai, tick);
}

/// Back to the save point the chosen way. Returns false if it has to walk (the trip is started).
static bool autoai_go_home(map_session_data& sd, s_autoai& ai) {
	int16 save_m = autoai_save_m(sd);
	if (save_m < 0)
		return false;
	int32 how = ai.opt[AIOPT_HOME];
	bool noreturn = map_getmapflag(sd.m, MF_NORETURN) != 0;

	auto by_command = [&]() {
		if (!autoai_can_go(sd))
			return false;
		autoai_setpos(sd, ai, save_m, sd.status.save_point.x, sd.status.save_point.y);
		return true;
	};
	auto by_wing = [&]() {
		int16 idx = pc_search_inventory(&sd, AI_ITEM_BUTTERFLYWING);
		if (idx < 0 || noreturn)
			return false;
		autoai_halt(sd, ai);
		return pc_useitem(&sd, idx) != 0;
	};
	auto by_teleport = [&]() {
		if (pc_checkskill(&sd, AL_TELEPORT) < 2 || map_getmapflag(sd.m, MF_NOTELEPORT)
			|| sd.battle_status.sp < static_cast<uint32>(skill_get_sp(AL_TELEPORT, 2)))
			return false;
		status_zap(&sd, 0, skill_get_sp(AL_TELEPORT, 2));
		clif_skill_nodamage(&sd, sd, AL_TELEPORT, 2);
		autoai_setpos(sd, ai, save_m, sd.status.save_point.x, sd.status.save_point.y);
		return true;
	};

	// The trip ends at the save point however it gets there
	autoai_goto(sd, ai, save_m, sd.status.save_point.x, sd.status.save_point.y, 4, false);
	if (sd.m == save_m)
		return true;
	switch (how) {
		case AIHOME_COMMAND: if (by_command()) return true; break;
		case AIHOME_WING: if (by_wing()) return true; break;
		case AIHOME_TELEPORT: if (by_teleport()) return true; break;
		case AIHOME_WALK: return false;
	}
	return by_command() || by_wing() || by_teleport();
}

// --- Errands ----------------------------------------------------------------------

static const char* autoai_errand_text(const s_autoai& ai) {
	switch (ai.errand.type) {
		case ERRAND_GOTO: return "Going to the hunting map";
		case ERRAND_PVP: return "Going to the PvP arena";
		case ERRAND_HOME_STOP: return "Going home to stop";
		case ERRAND_REST: return ai.errand.there ? "Resting at the save point" : "Going to the save point to rest";
		case ERRAND_STORAGE: return ai.errand.there ? "At the storage" : "Going to the storage";
		case ERRAND_BUY: return ai.errand.there ? "Buying supplies" : "Going to a shop";
		default: return "";
	}
}

/// Starts an errand. Trips that end back on the hunting map are set up by the errand tick.
static void autoai_errand(map_session_data& sd, s_autoai& ai, e_autoai_errand type, const char* reason) {
	s_autoai_errand& e = ai.errand;
	e = {};
	e.type = type;
	e.started = gettick();
	e.reason = reason ? reason : "";
	ai.travel.active = false;
	ai.resting = false;
	autoai_halt(sd, ai);

	switch (type) {
		case ERRAND_GOTO:
			if (ai.home_x >= 0)
				autoai_goto(sd, ai, ai.m, ai.home_x, ai.home_y, 6, true);
			else
				autoai_goto(sd, ai, ai.m, 0, 0, -1, true);
			break;
		case ERRAND_PVP:
			if (!autoai_is_arena(ai.m))
				ai.m = autoai_arena(sd);
			if (ai.m < 0) {
				autoai_stop(sd, "no PvP arena found");
				return;
			}
			if (autoai_can_warp(sd)) {
				autoai_goto(sd, ai, ai.m, 0, 0, -1, true);
			} else {
				npc_data* nd = autoai_find_npc(sd, autoai_is_pvp_npc);
				if (nd == nullptr) {
					autoai_stop(sd, "no PvP NPC found to enter the arena");
					return;
				}
				e.npc_id = nd->id;
				autoai_goto(sd, ai, nd->m, nd->x, nd->y, 2, true);
			}
			break;
		case ERRAND_HOME_STOP:
		case ERRAND_REST:
			autoai_go_home(sd, ai);
			break;
		default:
			break;
	}
	if (!e.reason.empty()) {
		char msg[CHAT_SIZE_MAX];
		safesnprintf(msg, sizeof(msg), "AI: %s.", e.reason.c_str());
		autoai_message(sd, msg);
	}
}

/// The errand is over: back to the hunt
static void autoai_errand_back(map_session_data& sd, s_autoai& ai) {
	if (ai.mode == AIMODE_ROAM && ai.errand.type != ERRAND_GOTO) {
		// A roamer keeps roaming wherever it is
		ai.errand = {};
		ai.m = sd.m;
		return;
	}
	if (ai.mode == AIMODE_PVP && !map_flag_vs(sd.m))
		autoai_errand(sd, ai, ERRAND_PVP);
	else if (sd.m != ai.m)
		autoai_errand(sd, ai, ERRAND_GOTO);
	else
		ai.errand = {};
}

/// Puts the loot in the (open) storage. Keeps equipped, favorite and usable items.
static int32 autoai_store_loot(map_session_data& sd) {
	int32 stored = 0;
	for (int32 i = 0; i < MAX_INVENTORY; i++) {
		const item& it = sd.inventory.u.items_inventory[i];
		item_data* id = sd.inventory_data[i];
		if (it.nameid == 0 || id == nullptr || it.equip || it.favorite || it.nameid == AI_ITEM_CONTROL)
			continue;
		switch (id->type) {
			case IT_ETC:
			case IT_CARD:
			case IT_WEAPON:
			case IT_ARMOR:
			case IT_SHADOWGEAR:
				break;
			default:
				continue;
		}
		int32 before = it.amount;
		storage_storageadd(&sd, &sd.storage, i, it.amount);
		if (sd.inventory.u.items_inventory[i].nameid == 0 || sd.inventory.u.items_inventory[i].amount < before)
			stored++;
	}
	return stored;
}

/// Buys `item` at the shop until the bag holds `want`. Returns how many it bought.
static int32 autoai_buy_items(map_session_data& sd, npc_data* nd, t_itemid item, int32 want) {
	int32 price = autoai_shop_price(sd, nd, item);
	std::shared_ptr<item_data> id = item_db.find(item);
	if (price <= 0 || id == nullptr)
		return 0;
	int32 n = want - autoai_count_item(sd, item);
	n = std::min(n, static_cast<int32>(sd.status.zeny / price));
	if (id->weight > 0) {
		int64 room = static_cast<int64>(sd.max_weight) * AI_BUY_WEIGHT / 100 - sd.weight;
		n = static_cast<int32>(std::min<int64>(n, std::max<int64>(0, room / id->weight)));
	}
	if (n <= 0 || (pc_inventoryblank(&sd) == 0 && pc_search_inventory(&sd, item) < 0))
		return 0;
	if (pc_payzeny(&sd, price * n, LOG_TYPE_NPC) != 0)
		return 0;
	struct item it = {};
	it.nameid = item;
	it.identify = 1;
	if (pc_additem(&sd, &it, n, LOG_TYPE_NPC) != ADDITEM_SUCCESS) {
		pc_getzeny(&sd, price * n, LOG_TYPE_NPC);
		return 0;
	}
	return n;
}

// --- Supplies (potions, wings, ammunition) ----------------------------------------

/// Weapons that shoot the equipped ammunition
static bool autoai_uses_ammo(const map_session_data& sd) {
	switch (sd.status.weapon) {
		case W_BOW:
		case W_REVOLVER:
		case W_RIFLE:
		case W_GATLING:
		case W_SHOTGUN:
		case W_GRENADE:
			return true;
		default:
			return false;
	}
}

/// Remembers the equipped ammunition; equips more of it from the bag when it ran out
static void autoai_check_ammo(map_session_data& sd, s_autoai& ai) {
	int16 idx = sd.equip_index[EQI_AMMO];
	if (idx >= 0) {
		ai.ammo_id = sd.inventory.u.items_inventory[idx].nameid;
		return;
	}
	if (ai.ammo_id == 0 || !autoai_uses_ammo(sd))
		return;
	int16 bag = pc_search_inventory(&sd, ai.ammo_id);
	if (bag >= 0)
		pc_equipitem(&sd, bag, EQP_AMMO);
}

/// Items that count as the supply, best first. `buying`: the cheap ones shops sell when the list is empty.
static std::vector<t_itemid> autoai_supply_items(const s_autoai& ai, e_autoai_supply s, bool buying) {
	switch (s) {
		case SUPPLY_HP:
			if (!ai.hp_items.empty())
				return ai.hp_items;
			return buying ? std::vector<t_itemid>(std::begin(ai_hp_buy_default), std::end(ai_hp_buy_default))
				: std::vector<t_itemid>(std::begin(ai_hp_potions), std::end(ai_hp_potions));
		case SUPPLY_SP:
			if (!ai.sp_items.empty())
				return ai.sp_items;
			return buying ? std::vector<t_itemid>(std::begin(ai_sp_buy_default), std::end(ai_sp_buy_default))
				: std::vector<t_itemid>(std::begin(ai_sp_potions), std::end(ai_sp_potions));
		case SUPPLY_FLYWING:
			return { AI_ITEM_FLYWING };
		case SUPPLY_BWING:
			return { AI_ITEM_BUTTERFLYWING };
		case SUPPLY_AMMO:
			if (ai.ammo_id != 0)
				return { ai.ammo_id };
			return {};
		default:
			return {};
	}
}

/// How many to keep (0: the AI does not refill it)
static int32 autoai_supply_want(map_session_data& sd, const s_autoai& ai, e_autoai_supply s) {
	if (ai.opt[ai_supply_get_opt[s]] == AIGET_OFF || autoai_conf.supply[s].sources.empty())
		return 0;
	switch (s) {
		case SUPPLY_HP:
			if (ai.hp_pct <= 0)
				return 0;
			if (ai.opt[AIOPT_BUYHP] > 0)
				return ai.opt[AIOPT_BUYHP];
			return ai.opt[AIOPT_NOPOTS] == 2 ? AI_BUY_DEFAULT : 0;
		case SUPPLY_SP:
			return ai.sp_pct > 0 ? ai.opt[AIOPT_BUYSP] : 0;
		case SUPPLY_FLYWING:
			return ai.opt[AIOPT_BUYFLY];
		case SUPPLY_BWING:
			return ai.opt[AIOPT_BUYBWING];
		case SUPPLY_AMMO:
			return (ai.ammo_id != 0 && autoai_uses_ammo(sd)) ? ai.opt[AIOPT_BUYAMMO] : 0;
		default:
			return 0;
	}
}

static int32 autoai_supply_have(map_session_data& sd, const s_autoai& ai, e_autoai_supply s) {
	int32 n = 0;
	for (t_itemid id : autoai_supply_items(ai, s, false))
		n += autoai_count_item(sd, id);
	return n;
}

/// Ways to refill the supply, in order: the GM's order, narrowed to the player's pick
static std::vector<e_autoai_source> autoai_supply_sources(const s_autoai& ai, e_autoai_supply s) {
	std::vector<e_autoai_source> out;
	int32 get = ai.opt[ai_supply_get_opt[s]];
	for (e_autoai_source src : autoai_conf.supply[s].sources) {
		if ((get == AIGET_STORAGE && src != SOURCE_STORAGE) || (get == AIGET_SHOP && src != SOURCE_SHOP))
			continue;
		out.push_back(src);
	}
	return out;
}

/// The storage command (@storage by default) is on this server and the player's group may use it
static bool autoai_storage_anywhere(map_session_data& sd) {
	return !autoai_conf.storage_command.empty() && !sd.storage.lock
		&& pc_can_use_command(&sd, autoai_conf.storage_command.c_str(), COMMAND_ATCOMMAND);
}

static int32 autoai_storage_count(map_session_data& sd, t_itemid id) {
	int32 n = 0;
	for (size_t i = 0; i < ARRAYLENGTH(sd.storage.u.items_storage); i++)
		if (sd.storage.u.items_storage[i].nameid == id)
			n += sd.storage.u.items_storage[i].amount;
	return n;
}

/// Takes up to `amount` of the item out of the (open) storage, without going past AI_BUY_WEIGHT
static int32 autoai_storage_take(map_session_data& sd, t_itemid id, int32 amount) {
	std::shared_ptr<item_data> idb = item_db.find(id);
	if (idb == nullptr)
		return 0;
	if (idb->weight > 0) {
		int64 room = static_cast<int64>(sd.max_weight) * AI_BUY_WEIGHT / 100 - sd.weight;
		amount = static_cast<int32>(std::min<int64>(amount, std::max<int64>(0, room / idb->weight)));
	}
	int32 got = 0;
	for (size_t i = 0; i < ARRAYLENGTH(sd.storage.u.items_storage) && got < amount; i++) {
		const item& it = sd.storage.u.items_storage[i];
		if (it.nameid != id || it.amount <= 0)
			continue;
		int32 before = autoai_count_item(sd, id);
		storage_storageget(&sd, &sd.storage, static_cast<int32>(i), std::min<int32>(it.amount, amount - got));
		int32 n = autoai_count_item(sd, id) - before;
		if (n <= 0)
			break; // Bag full
		got += n;
	}
	return got;
}

/// At the storage (a Kafra, or the storage command): puts the loot away if asked, then takes out
/// what the supplies lack. Returns the loot stacks stored, -1 if the storage did not open.
static int32 autoai_storage_visit(map_session_data& sd, s_autoai& ai, bool store_loot, int32& taken) {
	taken = 0;
	if (storage_storageopen(&sd) != 0)
		return -1;
	int32 stored = store_loot ? autoai_store_loot(sd) : 0;
	for (int32 i = 0; i < SUPPLY_MAX; i++) {
		e_autoai_supply s = static_cast<e_autoai_supply>(i);
		std::vector<e_autoai_source> src = autoai_supply_sources(ai, s);
		if (std::find(src.begin(), src.end(), SOURCE_STORAGE) == src.end())
			continue;
		int32 want = autoai_supply_want(sd, ai, s);
		int32 have = autoai_supply_have(sd, ai, s);
		for (t_itemid id : autoai_supply_items(ai, s, false)) {
			if (have >= want)
				break;
			int32 n = autoai_storage_take(sd, id, want - have);
			have += n;
			taken += n;
		}
	}
	storage_storageclose(&sd);
	autoai_check_ammo(sd, ai);
	return stored;
}

/// A shop for the supply, by the GM's shop rules in order ("savepoint", "all", NPC names):
/// the first rule with a shop that sells one of the items at a price the player can pay
static npc_data* autoai_find_shop(map_session_data& sd, e_autoai_supply s, const std::vector<t_itemid>& items, t_itemid& item_out) {
	static const std::vector<std::string> any = { "all" };
	const std::vector<std::string>& rules = autoai_conf.supply[s].shops.empty() ? any : autoai_conf.supply[s].shops;
	int16 save_m = autoai_save_m(sd);
	for (const std::string& rule : rules) {
		for (t_itemid item : items) {
			npc_data* nd = autoai_find_npc(sd, [&](const npc_data* n) {
				int32 price = autoai_shop_price(sd, n, item);
				if (price <= 0 || price > static_cast<int32>(sd.status.zeny))
					return false;
				if (!strcmpi(rule.c_str(), "all"))
					return true;
				if (!strcmpi(rule.c_str(), "savepoint"))
					return n->m == save_m;
				return autoai_npc_named(n, rule);
			});
			if (nd != nullptr) {
				item_out = item;
				return nd;
			}
		}
	}
	return nullptr;
}

/// Refills one supply the first way that works. True if it did or set off to.
static bool autoai_restock_one(map_session_data& sd, s_autoai& ai, e_autoai_supply s, int32 want, t_tick tick) {
	char reason[CHAT_SIZE_MAX];
	for (e_autoai_source src : autoai_supply_sources(ai, s)) {
		if (src == SOURCE_STORAGE) {
			bool stored = false;
			for (t_itemid id : autoai_supply_items(ai, s, false))
				stored |= autoai_storage_count(sd, id) > 0;
			if (!stored)
				continue;
			if (autoai_storage_anywhere(sd)) {
				int32 taken = 0;
				autoai_storage_visit(sd, ai, false, taken);
				if (taken > 0 && autoai_supply_have(sd, ai, s) > 0) {
					safesnprintf(reason, sizeof(reason), "AI: took %s from the storage (@%s).", ai_supply_name[s], autoai_conf.storage_command.c_str());
					autoai_message(sd, reason);
					return true;
				}
				continue;
			}
			if (DIFF_TICK(tick, ai.no_kafra_until) < 0)
				continue;
			npc_data* nd = autoai_find_npc(sd, autoai_is_storage_npc);
			if (nd == nullptr) {
				ai.no_kafra_until = tick + AI_ERRAND_RETRY;
				continue;
			}
			safesnprintf(reason, sizeof(reason), "out of %s, getting more from the storage", ai_supply_name[s]);
			autoai_errand(sd, ai, ERRAND_STORAGE, reason);
			ai.errand.npc_id = nd->id;
			ai.errand.supply = s;
			ai.errand.for_supply = true;
			ai.errand.store_loot = ai.opt[AIOPT_OVERWEIGHT] == 2; // On the way anyway
			autoai_goto(sd, ai, nd->m, nd->x, nd->y, 2, true);
			return true;
		}
		t_itemid item = 0;
		npc_data* nd = autoai_find_shop(sd, s, autoai_supply_items(ai, s, true), item);
		if (nd == nullptr)
			continue;
		std::shared_ptr<item_data> id = item_db.find(item);
		safesnprintf(reason, sizeof(reason), "out of %s, going to buy %s", ai_supply_name[s], id ? id->ename.c_str() : "more");
		autoai_errand(sd, ai, ERRAND_BUY, reason);
		ai.errand.npc_id = nd->id;
		ai.errand.item = item;
		ai.errand.amount = want;
		ai.errand.supply = s;
		autoai_goto(sd, ai, nd->m, nd->x, nd->y, 2, true);
		return true;
	}
	return false;
}

/// Something the AI keeps a stock of ran out: refill it the ways the GM allows and the player
/// picked (storage, a shop). Returns true if it refilled on the spot or set off.
static bool autoai_restock(map_session_data& sd, s_autoai& ai, t_tick tick) {
	autoai_check_ammo(sd, ai);
	for (int32 i = 0; i < SUPPLY_MAX; i++) {
		e_autoai_supply s = static_cast<e_autoai_supply>(i);
		if (DIFF_TICK(tick, ai.no_supply_until[s]) < 0)
			continue;
		int32 want = autoai_supply_want(sd, ai, s);
		if (want <= 0 || autoai_supply_have(sd, ai, s) > 0)
			continue;
		if (autoai_restock_one(sd, ai, s, want, tick))
			return true;
		ai.no_supply_until[s] = tick + AI_ERRAND_RETRY;
		char msg[CHAT_SIZE_MAX];
		safesnprintf(msg, sizeof(msg), "AI: out of %s and no storage or shop has them; trying again in %d minutes.",
			ai_supply_name[s], static_cast<int32>(AI_ERRAND_RETRY / 60000));
		autoai_message(sd, msg);
	}
	return false;
}

/// Runs the errand. Returns true while it owns the turn.
static bool autoai_errand_tick(map_session_data& sd, s_autoai& ai, t_tick tick) {
	s_autoai_errand& e = ai.errand;
	if (e.type == ERRAND_NONE)
		return false;

	if (!e.there) {
		e_autoai_travel res = autoai_travel_tick(sd, ai, tick);
		if (res == TRAVEL_MOVING)
			return true;
		if (res == TRAVEL_FAILED) {
			switch (e.type) {
				case ERRAND_GOTO:
				case ERRAND_PVP:
					autoai_stop(sd, "cannot find the way there");
					return true;
				case ERRAND_HOME_STOP:
					autoai_stop(sd, e.reason.empty() ? "stopped (could not walk home)" : e.reason.c_str());
					return true;
				case ERRAND_STORAGE:
					ai.no_kafra_until = tick + AI_ERRAND_RETRY;
					break;
				case ERRAND_BUY:
					ai.no_supply_until[e.supply] = tick + AI_ERRAND_RETRY;
					break;
				default:
					break;
			}
			autoai_message(sd, "AI: could not get there, going back.");
			autoai_errand_back(sd, ai);
			return true;
		}
		e.there = true;
		e.until = tick;
		npc_data* nd = e.npc_id ? map_id2nd(e.npc_id) : nullptr;
		if (nd != nullptr && nd->m == sd.m) {
			unit_setdir(&sd, map_calc_dir(&sd, nd->x, nd->y));
		}
	}

	switch (e.type) {
		case ERRAND_GOTO:
			ai.home_x = sd.x;
			ai.home_y = sd.y;
			ai.m = sd.m;
			e = {};
			ai.last_engage = tick;
			return false;

		case ERRAND_PVP: {
			if (map_flag_vs(sd.m)) {
				ai.m = sd.m;
				e = {};
				return false;
			}
			// At the PvP NPC: it sends us into the arena
			int16 arena = autoai_is_arena(ai.m) ? ai.m : autoai_arena(sd);
			if (arena < 0) {
				autoai_stop(sd, "no PvP arena found");
				return true;
			}
			ai.m = arena;
			clif_emotion(sd, ET_GO);
			autoai_setpos(sd, ai, arena, 0, 0);
			e = {};
			return true;
		}

		case ERRAND_HOME_STOP: {
			std::string reason = e.reason;
			autoai_stop(sd, reason.empty() ? "back home" : reason.c_str());
			return true;
		}

		case ERRAND_REST: {
			const status_data& st = sd.battle_status;
			bool healed = autoai_percent(st.hp, st.max_hp) >= AI_REST_UNTIL && autoai_percent(st.sp, st.max_sp) >= AI_REST_UNTIL;
			if (DIFF_TICK(tick, e.until) < AI_SAVE_REST || (!healed && DIFF_TICK(tick, e.until) < AI_SAVE_REST_MAX)) {
				if (!pc_issit(&sd) && sd.ud.walktimer == INVALID_TIMER) {
					pc_setsit(&sd);
					skill_sit(&sd, true);
					clif_sitting(sd);
				}
				return true;
			}
			if (pc_issit(&sd))
				pc_setstand(&sd, true);
			ai.next_return = tick + ai.return_interval;
			autoai_errand_back(sd, ai);
			return true;
		}

		case ERRAND_STORAGE: {
			bool store = e.store_loot;
			e_autoai_supply supply = e.supply;
			bool for_supply = e.for_supply;
			int32 taken = 0;
			int32 n = autoai_storage_visit(sd, ai, store, taken);
			char msg[CHAT_SIZE_MAX];
			if (n < 0)
				safestrncpy(msg, "AI: the storage could not be opened.", sizeof(msg));
			else if (store)
				safesnprintf(msg, sizeof(msg), "AI: stored %d item(s), took %d supplies.", n, taken);
			else
				safesnprintf(msg, sizeof(msg), "AI: took %d item(s) from the storage.", taken);
			autoai_message(sd, msg);
			if (store && !for_supply && (n <= 0 || pc_getpercentweight(sd) >= ai.opt[AIOPT_LOOTWEIGHT])) {
				autoai_stop(sd, "storage full or nothing could be stored");
				return true;
			}
			if (for_supply && autoai_supply_have(sd, ai, supply) <= 0)
				ai.no_supply_until[supply] = tick + AI_ERRAND_RETRY; // Not there after all: try a shop next time
			autoai_errand_back(sd, ai);
			return true;
		}

		case ERRAND_BUY: {
			npc_data* nd = map_id2nd(e.npc_id);
			int32 n = nd != nullptr ? autoai_buy_items(sd, nd, e.item, e.amount) : 0;
			char msg[CHAT_SIZE_MAX];
			std::shared_ptr<item_data> id = item_db.find(e.item);
			safesnprintf(msg, sizeof(msg), "AI: bought %d %s.", n, id ? id->ename.c_str() : "items");
			autoai_message(sd, msg);
			if (n <= 0) {
				// Cannot pay or carry them: do not come back for this
				ai.no_supply_until[e.supply] = tick + AI_ERRAND_RETRY;
			}
			autoai_check_ammo(sd, ai);
			autoai_errand_back(sd, ai);
			return true;
		}

		default:
			e = {};
			return false;
	}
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

	if (ai.hp_pct > 0 && autoai_percent(st.hp, st.max_hp) < ai.hp_pct
		&& (!ai.hp_items.empty() ? use_first(ai.hp_items.data(), ai.hp_items.size()) : use_first(ai_hp_potions, ARRAYLENGTH(ai_hp_potions))))
		return true;
	if (ai.sp_pct > 0 && autoai_percent(st.sp, st.max_sp) < ai.sp_pct
		&& (!ai.sp_items.empty() ? use_first(ai.sp_items.data(), ai.sp_items.size()) : use_first(ai_sp_potions, ARRAYLENGTH(ai_sp_potions))))
		return true;
	return false;
}

/// None of the HP (or SP) potions is in the bag
static bool autoai_no_potions(map_session_data& sd, const s_autoai& ai, bool sp) {
	const std::vector<t_itemid>& list = sp ? ai.sp_items : ai.hp_items;
	if (!list.empty()) {
		for (t_itemid id : list)
			if (pc_search_inventory(&sd, id) >= 0)
				return false;
		return true;
	}
	const t_itemid* def = sp ? ai_sp_potions : ai_hp_potions;
	size_t n = sp ? ARRAYLENGTH(ai_sp_potions) : ARRAYLENGTH(ai_hp_potions);
	for (size_t i = 0; i < n; i++)
		if (pc_search_inventory(&sd, def[i]) >= 0)
			return false;
	return true;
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
		if (s.id == 0)
			continue;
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
		// On an errand: only fight back
		if (ai.errand.type != ERRAND_NONE)
			return attacking_me;
		auto rule_it = ai.mob_rules.find(md->mob_id);
		uint8 rule = rule_it == ai.mob_rules.end() ? AIRULE_NONE : rule_it->second;
		// Monsters to hunt: the ones marked "hunt", or else every one not marked "avoid" (plants only when marked)
		bool wanted = rule != AIRULE_AVOID && (ai.any_hunt_rule ? rule == AIRULE_HUNT : !autoai_is_plant(*md));

		switch (ai.mode) {
			case AIMODE_HUNT:
				return attacking_me || wanted;
			case AIMODE_ROAM:
				return attacking_me && ai.opt[AIOPT_RFIGHT];
			case AIMODE_PVP:
				return attacking_me || (ai.opt[AIOPT_PMOBS] && wanted);
			default:
				return false;
		}
	}

	if (bl->type == BL_PC) {
		map_session_data* tsd = reinterpret_cast<map_session_data*>(bl);
		if (ai.mode != AIMODE_PVP || ai.errand.type != ERRAND_NONE || !map_flag_vs(sd.m) || pc_isinvisible(tsd))
			return false;
		if (ai.opt[AIOPT_PPARTY] && sd.status.party_id != 0 && tsd->status.party_id == sd.status.party_id)
			return false;
		if (ai.opt[AIOPT_PGUILD] && sd.status.guild_id != 0 && tsd->status.guild_id == sd.status.guild_id)
			return false;
		return true;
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
	} else if (bl->type == BL_PC) {
		score -= 300; // PvP: players before monsters
		if (ai.opt[AIOPT_PWEAK]) {
			const status_data* st = status_get_status_data(*bl);
			if (st != nullptr && st->max_hp > 0)
				score += autoai_percent(st->hp, st->max_hp) - distance_bl(&sd, bl);
		}
	}

	if (search->best == nullptr || score < search->best_score) {
		search->best = bl;
		search->best_score = score;
	}
	return 1;
}

/// Normal attack on the target (walking into range first)
static bool autoai_attack(map_session_data& sd, block_list* target) {
	if (sd.ud.target == target->id && sd.ud.attacktimer != INVALID_TIMER)
		return true;

	int32 range = status_get_range(&sd);
	if (check_distance_bl(&sd, target, range)) {
		unit_attack(&sd, target->id, 1);
		return true;
	}
	return unit_walktobl(&sd, target, range, 2) != 0;
}

/// Tries one attack skill. 1 = cast (or walking into range), 0 = cannot use it now
static int32 autoai_use_attack_skill(map_session_data& sd, s_autoai& ai, const s_autoai_skill& s, block_list* target, t_tick tick) {
	int32 inf = skill_get_inf(s.id);
	if (!(inf & (INF_ATTACK_SKILL | INF_GROUND_SKILL)))
		return 0;

	uint16 lv = static_cast<uint16>(min(s.lv, pc_checkskill(&sd, s.id)));
	if (lv == 0 || sd.scd.find(s.id) != sd.scd.end())
		return 0;

	auto retry = ai.skill_retry.find(s.id);
	if (retry != ai.skill_retry.end() && DIFF_TICK(tick, retry->second) < 0)
		return 0;
	if (sd.battle_status.sp < static_cast<uint32>(skill_get_sp(s.id, lv)))
		return 0;

	int32 range = skill_get_range2(&sd, s.id, lv, true);
	if (!check_distance_bl(&sd, target, range)) {
		if (sd.ud.walktimer == INVALID_TIMER)
			unit_walktobl(&sd, target, range, 0);
		return 1;
	}

	ai.skill_retry[s.id] = tick + 1000;
	int32 ok = (inf & INF_GROUND_SKILL)
		? unit_skilluse_pos(&sd, target->x, target->y, s.id, lv)
		: unit_skilluse_id(&sd, target->id, s.id, lv);
	return ok ? 1 : 0;
}

static bool autoai_engage(map_session_data& sd, s_autoai& ai, block_list* target, t_tick tick) {
	if (autoai_heavy(sd))
		return false; // 90% weight: no attacks, no skills
	bool has_attack = std::any_of(ai.skills.begin(), ai.skills.end(), [](const s_autoai_skill& s) { return s.id == 0; });

	// Errand fights and plants (1 damage per hit) use normal attacks only
	bool plant = target->type == BL_MOB && autoai_is_plant(*reinterpret_cast<mob_data*>(target));
	if (ai.errand.type != ERRAND_NONE || plant || ai.skills.empty())
		return autoai_attack(sd, target);

	if (!has_attack) {
		// Skills first, in the order the player set them; normal attack when none can be used
		for (const auto& s : ai.skills)
			if (autoai_use_attack_skill(sd, ai, s, target, tick))
				return true;
		return autoai_attack(sd, target);
	}

	// "Normal attack" is on the list: take turns through the list, one swing for the attack entry
	if (DIFF_TICK(tick, ai.attack_until) < 0)
		return autoai_attack(sd, target);
	size_t n = ai.skills.size();
	for (size_t k = 0; k < n; k++) {
		size_t i = (ai.rotation + k) % n;
		const s_autoai_skill& s = ai.skills[i];
		if (s.id == 0) {
			ai.rotation = i + 1;
			ai.attack_until = tick + std::max<t_tick>(sd.battle_status.adelay, 300) + 100;
			return autoai_attack(sd, target);
		}
		int32 r = autoai_use_attack_skill(sd, ai, s, target, tick);
		if (r) {
			ai.rotation = i + 1;
			return true;
		}
	}
	return autoai_attack(sd, target);
}

static int32 autoai_loot_sub(block_list* bl, va_list ap) {
	s_autoai_search* search = va_arg(ap, s_autoai_search*);
	map_session_data& sd = *search->sd;
	flooritem_data* fitem = reinterpret_cast<flooritem_data*>(bl);

	if (search->ai->ignored.count(bl->id))
		return 0;

	std::shared_ptr<item_data> id = item_db.find(fitem->item.nameid);
	bool card = id != nullptr && id->type == IT_CARD;
	bool listed = search->ai->lootlist.count(fitem->item.nameid) > 0;
	int32 mode = search->ai->opt[AIOPT_LOOT];
	bool take;
	switch (mode) {
		case AILOOT_ALL: take = true; break;
		case AILOOT_LIST: take = listed; break;
		case AILOOT_NOTLIST: take = !listed; break;
		case AILOOT_CARDS: take = card; break;
		default: take = false; break;
	}
	if (card && search->ai->opt[AIOPT_LOOTCARDS])
		take = true;
	if (!take)
		return 0;

	t_tick tick = gettick();
	bool mine = fitem->first_get_charid == 0 || fitem->first_get_charid == sd.status.char_id
		|| DIFF_TICK(tick, fitem->first_get_tick) >= 0;
	if (!mine)
		return 0;

	int32 score = distance_bl(&sd, bl) - (card ? 50 : 0); // Cards first
	if (search->best == nullptr || score < search->best_score) {
		search->best = bl;
		search->best_score = score;
	}
	return 1;
}

/// Walks to and picks up loot. Returns true while busy looting.
static bool autoai_loot(map_session_data& sd, s_autoai& ai, t_tick tick) {
	if (pc_getpercentweight(sd) >= ai.opt[AIOPT_LOOTWEIGHT])
		return false;

	block_list* item = ai.loot_id ? map_id2bl(ai.loot_id) : nullptr;
	if (item == nullptr || item->type != BL_ITEM || item->m != sd.m) {
		s_autoai_search search = { &sd, &ai, nullptr, 0 };
		map_foreachinallrange(autoai_loot_sub, &sd, ai.opt[AIOPT_LOOTRANGE], BL_ITEM, &search);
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

static void autoai_roam(map_session_data& sd, int32 step = AI_ROAM_STEP) {
	if (sd.ud.walktimer != INVALID_TIMER)
		return;

	for (int32 i = 0; i < 10; i++) {
		int16 x = sd.x + rnd_value(-step, step);
		int16 y = sd.y + rnd_value(-step, step);

		if (map_getcell(sd.m, x, y, CELL_CHKPASS) && !npc_check_areanpc(1, sd.m, x, y, 0) && unit_walktoxy(&sd, x, y, 0))
			return;
	}
}

// --- Roam activities --------------------------------------------------------------

static void autoai_say(map_session_data& sd, const std::string& line) {
	char out[CHAT_SIZE_MAX];
	safesnprintf(out, sizeof(out), "%s : %s", sd.status.name, line.c_str());
	clif_disp_overhead(&sd, out);
}

static int32 autoai_roam_npc_sub(block_list* bl, va_list ap) {
	std::vector<int32>* list = va_arg(ap, std::vector<int32>*);
	npc_data* nd = reinterpret_cast<npc_data*>(bl);
	if (autoai_npc_visible(nd) && nd->subtype != NPCTYPE_WARP)
		list->push_back(nd->id);
	return 0;
}

static void autoai_roam_tick(map_session_data& sd, s_autoai& ai, t_tick tick) {
	// Chat now and then, whatever it is doing
	if (ai.opt[AIOPT_RCHAT] && !ai.chat.empty() && DIFF_TICK(tick, ai.next_chat) >= 0) {
		autoai_say(sd, ai.chat[rnd_value<size_t>(0, ai.chat.size() - 1)]);
		t_tick every = static_cast<t_tick>(ai.opt[AIOPT_RCHATMIN]) * 60000;
		ai.next_chat = tick + every * rnd_value(70, 130) / 100;
	}

	// Activity in progress
	switch (ai.roam_act) {
		case ROAM_NPC:
		case ROAM_MAP: {
			if (ai.travel.active) {
				e_autoai_travel res = autoai_travel_tick(sd, ai, tick);
				if (res == TRAVEL_MOVING)
					return;
				if (res == TRAVEL_ARRIVED && ai.roam_act == ROAM_NPC) {
					block_list* nd = map_id2bl(ai.roam_npc);
					if (nd != nullptr && nd->m == sd.m) {
						// Looks at the NPC a while, as if reading its dialog, then walks off
						unit_setdir(&sd, map_calc_dir(&sd, nd->x, nd->y));
						static const emotion_type looks[] = { ET_QUESTION, ET_THINK, ET_AHA, ET_OK };
						clif_emotion(sd, looks[rnd_value<size_t>(0, ARRAYLENGTH(looks) - 1)]);
					}
					ai.roam_until = tick + rnd_value(3000, 8000);
					return;
				}
				ai.m = sd.m; // Wandered onto another map (or gave up)
			}
			if (DIFF_TICK(tick, ai.roam_until) < 0)
				return;
			break;
		}
		case ROAM_SIT:
			if (DIFF_TICK(tick, ai.roam_until) < 0) {
				if (!pc_issit(&sd) && sd.ud.walktimer == INVALID_TIMER) {
					pc_setsit(&sd);
					skill_sit(&sd, true);
					clif_sitting(sd);
				}
				return;
			}
			break;
		default:
			if (DIFF_TICK(tick, ai.roam_until) < 0 || sd.ud.walktimer != INVALID_TIMER)
				return;
			break;
	}
	if (pc_issit(&sd))
		pc_setstand(&sd, true);

	// Next activity
	struct { e_autoai_roam_act act; int32 weight; } acts[] = {
		{ ROAM_WALK, 50 },
		{ ROAM_IDLE, 15 },
		{ ROAM_SIT, ai.opt[AIOPT_RSIT] ? 10 : 0 },
		{ ROAM_NPC, ai.opt[AIOPT_RNPC] ? 15 : 0 },
		{ ROAM_MAP, ai.opt[AIOPT_RMAPS] ? 5 : 0 },
	};
	int32 total = 0;
	for (const auto& a : acts)
		total += a.weight;
	int32 roll = rnd_value(0, total - 1);
	e_autoai_roam_act act = ROAM_WALK;
	for (const auto& a : acts) {
		if (roll < a.weight) {
			act = a.act;
			break;
		}
		roll -= a.weight;
	}

	ai.roam_act = act;
	switch (act) {
		case ROAM_SIT:
			unit_stop_walking(&sd, USW_FIXPOS);
			pc_setsit(&sd);
			skill_sit(&sd, true);
			clif_sitting(sd);
			ai.roam_until = tick + rnd_value(10000, 40000);
			break;
		case ROAM_IDLE: {
			// Stands and looks around, sometimes with an emote
			unit_setdir(&sd, static_cast<uint8>(rnd_value(0, 7)));
			if (ai.opt[AIOPT_REMOTE] && rnd_value(0, 2) == 0) {
				static const emotion_type moods[] = { ET_SMILE, ET_DELIGHT, ET_THINK, ET_SWEAT, ET_HNG, ET_QUESTION, ET_KEK, ET_BEST };
				clif_emotion(sd, moods[rnd_value<size_t>(0, ARRAYLENGTH(moods) - 1)]);
			}
			ai.roam_until = tick + rnd_value(2000, 6000);
			break;
		}
		case ROAM_NPC: {
			std::vector<int32> npcs;
			map_foreachinallrange(autoai_roam_npc_sub, &sd, 30, BL_NPC, &npcs);
			if (npcs.empty()) {
				ai.roam_act = ROAM_WALK;
				autoai_roam(sd, 20);
				ai.roam_until = tick + rnd_value(1000, 4000);
				break;
			}
			ai.roam_npc = npcs[rnd_value<size_t>(0, npcs.size() - 1)];
			block_list* nd = map_id2bl(ai.roam_npc);
			autoai_goto(sd, ai, sd.m, nd->x, nd->y, 2, false);
			ai.roam_until = tick;
			break;
		}
		case ROAM_MAP: {
			autoai_graph_build();
			const auto& warps = autoai_warps[sd.m];
			if (warps.empty()) {
				ai.roam_act = ROAM_WALK;
				autoai_roam(sd, 20);
				ai.roam_until = tick + rnd_value(1000, 4000);
				break;
			}
			const s_autoai_warp& w = warps[rnd_value<size_t>(0, warps.size() - 1)];
			autoai_goto(sd, ai, w.to_m, 0, 0, -1, false);
			ai.roam_until = tick;
			break;
		}
		default:
			autoai_roam(sd, 20);
			ai.roam_until = tick + rnd_value(1000, 5000);
			break;
	}
}

struct s_autoai_near {
	map_session_data* sd;
	s_autoai* ai;
	int32 bosses;   // Bosses / MVPs not marked "hunt"
	int32 players;  // Other players
	int32 enemies;  // Players the PvP AI would fight
};

static int32 autoai_near_sub(block_list* bl, va_list ap) {
	s_autoai_near* scan = va_arg(ap, s_autoai_near*);
	map_session_data& sd = *scan->sd;

	if (bl->id == sd.id || bl->prev == nullptr || status_isdead(*bl))
		return 0;
	if (bl->type == BL_MOB) {
		mob_data* md = reinterpret_cast<mob_data*>(bl);
		auto rule = scan->ai->mob_rules.find(md->mob_id);
		if (md->get_bosstype() != BOSSTYPE_NONE && (rule == scan->ai->mob_rules.end() || rule->second != AIRULE_HUNT))
			scan->bosses++;
	} else if (bl->type == BL_PC) {
		map_session_data* tsd = reinterpret_cast<map_session_data*>(bl);
		if (pc_isinvisible(tsd))
			return 0;
		scan->players++;
		if (scan->ai->mode == AIMODE_PVP && autoai_valid_target(sd, *scan->ai, bl))
			scan->enemies++;
	}
	return 0;
}

/// Teleports away from bosses, other players, or too many PvP enemies. Returns true if it teleported.
static bool autoai_avoid(map_session_data& sd, s_autoai& ai, t_tick tick) {
	bool boss = ai.opt[AIOPT_AVOIDBOSS] != 0;
	int32 pc_range = ai.opt[AIOPT_AVOIDPC];
	int32 run_at = ai.mode == AIMODE_PVP ? ai.opt[AIOPT_PRUN] : 0;
	if (!boss && pc_range <= 0 && run_at <= 0)
		return false;
	if (DIFF_TICK(tick, ai.next_flee) < 0)
		return false;

	if (boss || run_at > 0) {
		s_autoai_near scan = { &sd, &ai, 0, 0, 0 };
		map_foreachinallrange(autoai_near_sub, &sd, AI_SEARCH_RANGE, (boss ? BL_MOB : 0) | (run_at > 0 ? BL_PC : 0), &scan);
		if ((boss && scan.bosses > 0) || (run_at > 0 && scan.enemies >= run_at))
			return autoai_teleport(sd, ai, tick);
	}
	// Not in PvP: another player nearby (to share the map, or a GM watching)
	if (pc_range > 0 && ai.mode != AIMODE_PVP) {
		s_autoai_near scan = { &sd, &ai, 0, 0, 0 };
		map_foreachinallrange(autoai_near_sub, &sd, pc_range, BL_PC, &scan);
		if (scan.players > 0)
			return autoai_teleport(sd, ai, tick);
	}
	return false;
}

static int32 autoai_attacker_sub(block_list* bl, va_list ap) {
	int32 id = va_arg(ap, int32);
	mob_data* md = reinterpret_cast<mob_data*>(bl);
	return md->target_id == id && !status_isdead(*bl) ? 1 : 0;
}

/// Sits down to recover HP / SP when low; stands up when full, hit or attacked, when nothing
/// recovers any more (too heavy, a status stops regeneration) or after AI_REST_MAX.
/// Returns true while resting.
static bool autoai_rest(map_session_data& sd, s_autoai& ai, t_tick tick) {
	const status_data& st = sd.battle_status;
	int32 hp = autoai_percent(st.hp, st.max_hp);
	int32 sp = autoai_percent(st.sp, st.max_sp);
	int32 sit_hp = ai.opt[AIOPT_SITHP], sit_sp = ai.opt[AIOPT_SITSP];

	if (!ai.resting) {
		bool low = (sit_hp > 0 && hp < sit_hp) || (sit_sp > 0 && sp < sit_sp);
		if (!low || ai.target_id != 0 || sd.ud.walktimer != INVALID_TIMER || DIFF_TICK(tick, ai.next_rest) < 0)
			return false;
		// Too heavy to regenerate: sitting would never end. Keep going (potions still work).
		if (pc_getpercentweight(sd) >= AI_REST_WEIGHT)
			return false;
		ai.resting = true;
		ai.rest_hp = st.hp;
		ai.rest_sp = st.sp;
		ai.rest_since = tick;
		ai.rest_gain = tick;
	}

	if (st.hp > ai.rest_hp || st.sp > ai.rest_sp)
		ai.rest_gain = tick;
	bool full = (sit_hp <= 0 || hp >= AI_REST_UNTIL) && (sit_sp <= 0 || sp >= AI_REST_UNTIL);
	bool hit = st.hp < ai.rest_hp
		|| map_foreachinallrange(autoai_attacker_sub, &sd, AI_SEARCH_RANGE, BL_MOB, sd.id) > 0;
	bool stalled = DIFF_TICK(tick, ai.rest_gain) > AI_REST_STALL || DIFF_TICK(tick, ai.rest_since) > AI_REST_MAX;
	if (full || hit || stalled) {
		// Rested, attacked, or not recovering: back to work
		ai.resting = false;
		if (!full)
			ai.next_rest = tick + AI_REST_COOLDOWN;
		if (pc_issit(&sd)) {
			pc_setstand(&sd, true);
			skill_sit(&sd, false);
		}
		ai.last_engage = tick; // Look around here before an idle teleport
		ai.travel.path.clear();
		return false;
	}
	ai.rest_hp = st.hp;
	ai.rest_sp = st.sp;
	if (!pc_issit(&sd)) {
		unit_stop_walking(&sd, USW_FIXPOS);
		pc_setsit(&sd);
		skill_sit(&sd, true);
		clif_sitting(sd);
	}
	return true;
}

/// Looks for a monster attacking us (on errands and while roaming). Returns true while fighting.
static bool autoai_fight_back(map_session_data& sd, s_autoai& ai, t_tick tick) {
	if (autoai_heavy(sd)) {
		ai.target_id = 0; // Cannot fight at 90% weight: keep walking
		return false;
	}
	block_list* target = ai.target_id ? map_id2bl(ai.target_id) : nullptr;
	if (target != nullptr && !autoai_valid_target(sd, ai, target))
		target = nullptr;
	if (target == nullptr) {
		s_autoai_search search = { &sd, &ai, nullptr, 0 };
		map_foreachinallrange(autoai_search_sub, &sd, AI_SEARCH_RANGE, BL_MOB, &search);
		target = search.best;
		if (target == nullptr) {
			ai.target_id = 0;
			return false;
		}
		ai.target_id = target->id;
		ai.target_since = tick;
	}
	if (DIFF_TICK(tick, ai.target_since) > AI_TARGET_GIVEUP) {
		ai.ignored.insert(target->id);
		ai.target_id = 0;
		return false;
	}
	if (pc_issit(&sd))
		pc_setstand(&sd, true);
	ai.travel.path.clear(); // Plan the walk again from wherever the fight ends
	return autoai_engage(sd, ai, target, tick);
}

static void autoai_think(map_session_data& sd, s_autoai& ai, t_tick tick) {
	// An offline character has no client to say the new map is loaded: do it here,
	// or it would stay off the map after every warp
	if (ai.offline && sd.state.active && sd.prev == nullptr)
		clif_parse_LoadEndAck(sd.fd, &sd);

	// Still loading a map / warping
	if (!sd.state.active || sd.prev == nullptr || sd.state.warping || sd.state.changemap)
		return;

	if (pc_isdead(&sd)) {
		if (!ai.opt[AIOPT_ONDEATH]) {
			autoai_stop(sd, "you died");
			return;
		}
		if (ai.dead_since == 0) {
			ai.dead_since = tick;
			ai.deaths++;
			ai.resting = false;
			ai.target_id = 0;
			ai.loot_id = 0;
			ai.travel.active = false;
			if (ai.opt[AIOPT_MAXDEATH] > 0 && ai.deaths >= ai.opt[AIOPT_MAXDEATH]) {
				char msg[CHAT_SIZE_MAX];
				safesnprintf(msg, sizeof(msg), "you died %d times", ai.deaths);
				autoai_stop(sd, msg);
				return;
			}
		}
		if (DIFF_TICK(tick, ai.dead_since) < AI_RESPAWN_DELAY)
			return;
		// Respawn at the save point, heal up there, then go back
		ai.dead_since = 0;
		pc_respawn(&sd, CLR_OUTSIGHT);
		autoai_errand(sd, ai, ERRAND_REST, "you died; healing up at the save point, then going back");
		return;
	}

	if (DIFF_TICK(tick, ai.ignore_since) > AI_IGNORE_RESET) {
		ai.ignored.clear();
		ai.ignore_since = tick;
	}

	// The player is busy with something else; wait.
	if (sd.npc_id || sd.state.trading || sd.state.storage_flag || sd.chatID || sd.state.vending)
		return;
	if (sd.ud.skilltimer != INVALID_TIMER)
		return;

	// Errands: drink potions and fight back on the way
	if (ai.errand.type != ERRAND_NONE) {
		if (autoai_potions(sd, ai, tick))
			return;
		if (!ai.errand.there && autoai_fight_back(sd, ai, tick))
			return;
		autoai_errand_tick(sd, ai, tick);
		return;
	}

	if (sd.m != ai.m) {
		if (ai.mode == AIMODE_ROAM) {
			ai.m = sd.m;
		} else {
			autoai_errand(sd, ai, ai.mode == AIMODE_PVP ? ERRAND_PVP : ERRAND_GOTO);
			return;
		}
	}
	if (ai.mode == AIMODE_PVP && !map_flag_vs(sd.m)) {
		autoai_errand(sd, ai, ERRAND_PVP, "not on a PvP map, going to the arena");
		return;
	}

	// Weight. At 90% (major overweight) it cannot fight at all: never hunt on.
	bool heavy = autoai_heavy(sd);
	int32 weight = pc_getpercentweight(sd);
	if (heavy || (ai.opt[AIOPT_OVERWEIGHT] == 2 && weight >= ai.opt[AIOPT_LOOTWEIGHT])) {
		switch (ai.opt[AIOPT_OVERWEIGHT]) {
			case 2:
				if (autoai_storage_anywhere(sd)) {
					// The server has @storage (or the GM's storage command): store right here
					int32 taken = 0;
					int32 n = autoai_storage_visit(sd, ai, true, taken);
					if (n > 0 && pc_getpercentweight(sd) < ai.opt[AIOPT_LOOTWEIGHT]) {
						char msg[CHAT_SIZE_MAX];
						safesnprintf(msg, sizeof(msg), "AI: stored %d item(s) with @%s.", n, autoai_conf.storage_command.c_str());
						autoai_message(sd, msg);
						return;
					}
					autoai_stop(sd, "storage full or nothing could be stored");
					return;
				}
				if (DIFF_TICK(tick, ai.no_kafra_until) >= 0) {
					npc_data* kafra = autoai_find_npc(sd, autoai_is_storage_npc);
					if (kafra != nullptr) {
						autoai_errand(sd, ai, ERRAND_STORAGE, "bag is heavy, going to store items at a Kafra");
						ai.errand.npc_id = kafra->id;
						ai.errand.store_loot = true;
						autoai_goto(sd, ai, kafra->m, kafra->x, kafra->y, 2, true);
						return;
					}
					ai.no_kafra_until = tick + AI_ERRAND_RETRY;
					autoai_message(sd, "AI: no Kafra found to store items.");
				}
				if (!heavy)
					break; // Below 90%: keep going, without looting
				[[fallthrough]];
			case 1:
				autoai_errand(sd, ai, ERRAND_HOME_STOP, "you are overweight, going home");
				return;
			default:
				autoai_stop(sd, "you are overweight");
				return;
		}
	}

	if (ai.return_interval > 0 && DIFF_TICK(tick, ai.next_return) >= 0
		&& (ai.target_id == 0 || map_id2bl(ai.target_id) == nullptr || DIFF_TICK(tick, ai.next_return) > 60000)) {
		autoai_errand(sd, ai, ERRAND_REST, "going to the save point for a short rest");
		return;
	}

	if (autoai_potions(sd, ai, tick))
		return;

	// Out of potions, wings or ammunition: take more from the storage or buy them; else go home
	if (autoai_restock(sd, ai, tick))
		return;
	if (ai.opt[AIOPT_NOPOTS] == 1 && ai.hp_pct > 0 && autoai_percent(sd.battle_status.hp, sd.battle_status.max_hp) < ai.hp_pct
		&& autoai_no_potions(sd, ai, false)) {
		autoai_errand(sd, ai, ERRAND_HOME_STOP, "out of potions, going home");
		return;
	}

	if (ai.mode != AIMODE_ROAM && autoai_rest(sd, ai, tick))
		return;

	if (autoai_flee(sd, ai, tick))
		return;
	if (autoai_avoid(sd, ai, tick))
		return;

	if (ai.mode == AIMODE_ROAM) {
		if (ai.opt[AIOPT_RFIGHT] && autoai_fight_back(sd, ai, tick)) {
			ai.roam_act = ROAM_IDLE;
			ai.travel.active = false;
			return;
		}
		autoai_roam_tick(sd, ai, tick);
		return;
	}

	if (pc_issit(&sd))
		pc_setstand(&sd, true);
	if (autoai_buff_items(sd, ai, tick))
		return;
	if (autoai_buffs(sd, ai, tick))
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
	if (target == nullptr && (ai.opt[AIOPT_LOOT] || ai.opt[AIOPT_LOOTCARDS]) && ai.mode == AIMODE_HUNT && autoai_loot(sd, ai, tick)) {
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

	// Nothing to do here: teleport somewhere else on the map (skill or Fly Wing), or walk on
	if (DIFF_TICK(tick, ai.last_engage) > ai.idle_teleport) {
		ai.last_engage = tick;
		ai.loot_id = 0;
		if (autoai_teleport(sd, ai, tick))
			return;
		autoai_roam(sd, 25); // No way to teleport: walk further instead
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

// --- AI window (roBrowser) ---------------------------------------------------
//
// Client -> server 0x0cf0: <cmd>.W <len>.W <text>.?B, one command per packet:
//   hello                      the client has the window (the AI Control item then opens it)
//   get                        send the settings
//   start <mode> <0|1>         start (on the picked map / arena); 1 = stop at logout
//   stop                       stop
//   mode <mode>                switch a running AI to another mode now
//   skills <id:lv,...>         replace the skill list (id 0 = normal attack)
//   buffs <id:minutes,...>     replace the buff item list (0 minutes = when it wears off)
//   hp|sp <percent> <id,...>   potions in order (none = default list), percent -1 = off
//   return <minutes>           rest at the save point every N minutes, 0 = never
//   safety <idle s> <hp %> <sp %>  idle teleport (0 = default), escape teleport (0 = off)
//   opt <key> <value>          one option from ai_opt_info (loot, ondeath, home, rchat...)
//   mobs <id:rule,...>         replace the monster rules (1 = hunt, 2 = avoid)
//   lootlist <id,...>          replace the loot list (items, see option loot)
//   where <map|->              map to hunt / roam on (- = where it is started)
//   pvpmap <map|->             PvP arena (- = the first one)
//   roamchat <line|line...>    roam chat lines (- = none)
// Server -> client 0x0cf1: <cmd>.W <len>.W <open>.B <text>.?B, "key=value" lines.
//   Besides the settings: deaths, errand, canwarp / cango, then
//   "mob=<id>,<level>,<spawned>,<flags>,<alive>,<hp>,<race>,<element>,<element lv>,<size>,<base exp>,<job exp>,<name>"
//   for every monster on "listmap" (the hunt map, else the picked map, else the player's map) (flags: 1 boss, 2 aggressive, 4 plant, 8 MVP),
//   "field=<map>,<spawns>" for maps with monsters, "arena=<map>,<players>" for PvP arenas.

/// Maps with monster spawns (not towns), computed once
static const std::vector<std::pair<std::string, int32>>& autoai_field_maps() {
	static std::vector<std::pair<std::string, int32>> list;
	static bool done = false;
	if (done)
		return list;
	done = true;
	for (int16 m = 0; m < map_num; m++) {
		map_data* mapdata = map_getmapdata(m);
		if (mapdata == nullptr || mapdata->getMapFlag(MF_TOWN) || mapdata->getMapFlag(MF_PVP) || mapdata->getMapFlag(MF_GVG)
			|| mapdata->getMapFlag(MF_GVG_CASTLE) || mapdata->getMapFlag(MF_BATTLEGROUND) || mapdata->instance_id > 0)
			continue;
		int32 spawns = 0;
		for (int32 i = 0; i < MAX_MOB_LIST_PER_MAP; i++)
			if (mapdata->moblist[i] != nullptr && mapdata->moblist[i]->id > 0)
				spawns += mapdata->moblist[i]->num;
		if (spawns > 0)
			list.emplace_back(mapdata->name, spawns);
	}
	std::sort(list.begin(), list.end());
	return list;
}

struct s_autoai_mobcount {
	int32 id;
	int32 spawned;
	int32 alive;
};

static int32 autoai_count_mob_sub(block_list* bl, va_list ap) {
	std::vector<s_autoai_mobcount>* counts = va_arg(ap, std::vector<s_autoai_mobcount>*);
	mob_data* md = reinterpret_cast<mob_data*>(bl);
	if (md->prev == nullptr || status_isdead(*md) || md->special_state.ai != AI_NONE)
		return 0;
	auto it = std::find_if(counts->begin(), counts->end(), [&](const auto& c) { return c.id == md->mob_id; });
	if (it == counts->end())
		counts->push_back({ md->mob_id, 0, 1 });
	else
		it->alive++;
	return 1;
}

static std::string autoai_window_state(map_session_data& sd) {
	s_autoai settings = {};
	autoai_potion_load(sd, settings);
	autoai_safety_load(sd, settings);
	autoai_settings_load(sd, settings);

	auto running = autoai_db.find(sd.id);
	std::string skills, buffs;
	for (const auto& sk : autoai_skill_load(sd))
		skills += (skills.empty() ? "" : ",") + std::to_string(sk.id) + ":" + std::to_string(sk.lv);
	for (const auto& b : autoai_buffitem_load(sd))
		buffs += (buffs.empty() ? "" : ",") + std::to_string(b.id) + ":" + std::to_string(b.minutes);

	auto strvar = [&](const char* var) {
		const char* v = pc_readglobalreg_str(&sd, add_str(var));
		return std::string(v != nullptr ? v : "");
	};

	std::string out;
	out += "mode=" + std::string(autoai_mode_name(autoai_get_mode(sd))) + "\n";
	out += "logoutstop=" + std::to_string(running != autoai_db.end() ? (running->second.keep_offline ? 0 : 1)
		: static_cast<int32>(pc_readglobalreg(&sd, add_str(AI_LOGOUT_STOP_VAR)))) + "\n";
	out += "map=" + std::string(map_getmapdata(sd.m) ? map_getmapdata(sd.m)->name : "") + "\n";
	out += "huntmap=" + std::string(running != autoai_db.end() && map_getmapdata(running->second.m) ? map_getmapdata(running->second.m)->name : "") + "\n";
	out += "errand=" + std::string(running != autoai_db.end() ? autoai_errand_text(running->second) : "") + "\n";
	out += "where=" + strvar(AI_MAP_VAR) + "\n";
	out += "pvpmap=" + strvar(AI_PVPMAP_VAR) + "\n";
	out += "canwarp=" + std::to_string(autoai_can_warp(sd) ? 1 : 0) + "\n";
	out += "cango=" + std::to_string(autoai_can_go(sd) ? 1 : 0) + "\n";
	out += "savemap=" + std::string(sd.status.save_point.map) + "\n";
	out += "skills=" + skills + "\n";
	out += "buffs=" + buffs + "\n";
	out += "hp=" + std::to_string(settings.hp_pct) + "|" + autoai_itemlist_string(settings.hp_items) + "\n";
	out += "sp=" + std::to_string(settings.sp_pct) + "|" + autoai_itemlist_string(settings.sp_items) + "\n";
	out += "return=" + std::to_string(autoai_return_get(sd)) + "\n";
	out += "idle=" + std::to_string(settings.idle_teleport / 1000) + "\n";
	out += "fleehp=" + std::to_string(settings.flee_hp) + "\n";
	out += "fleesp=" + std::to_string(settings.flee_sp) + "\n";
	out += "max=" + std::to_string(AUTOAI_MAX_SKILLS) + "," + std::to_string(AUTOAI_MAX_BUFFITEMS) + "," + std::to_string(AI_MAX_POTIONS) + "\n";

	std::string opts;
	for (int32 i = 0; i < AIOPT_MAX; i++)
		opts += (opts.empty() ? "" : ",") + std::string(ai_opt_info[i].key) + ":" + std::to_string(settings.opt[i]);
	out += "opt=" + opts + "\n";

	std::string rules;
	for (const auto& r : settings.mob_rules)
		rules += (rules.empty() ? "" : ",") + std::to_string(r.first) + ":" + std::to_string(r.second);
	out += "mobs=" + rules + "\n";
	std::string loot;
	for (t_itemid id : settings.lootlist)
		loot += (loot.empty() ? "" : ",") + std::to_string(id);
	out += "lootlist=" + loot + "\n";
	std::string chat;
	for (const auto& line : settings.chat)
		chat += (chat.empty() ? "" : "|") + line;
	out += "roamchat=" + chat + "\n";
	out += "deaths=" + std::to_string(running != autoai_db.end() ? running->second.deaths : 0) + "\n";

	// Supplies: what the GM allows, whether the storage opens anywhere, the ammunition in use
	out += "storagecmd=" + std::string(autoai_storage_anywhere(sd) ? autoai_conf.storage_command : "") + "\n";
	std::string supply;
	for (int32 i = 0; i < SUPPLY_MAX; i++) {
		std::string src, shops;
		for (e_autoai_source x : autoai_conf.supply[i].sources)
			src += (src.empty() ? "" : ",") + std::string(x == SOURCE_STORAGE ? "storage" : "shop");
		for (const auto& shop : autoai_conf.supply[i].shops)
			shops += (shops.empty() ? "" : ",") + shop;
		supply += (supply.empty() ? "" : ";") + std::string(ai_supply_key[i]) + ":" + src + "|" + shops;
	}
	out += "supply=" + supply + "\n";
	t_itemid ammo = running != autoai_db.end() ? running->second.ammo_id : 0;
	if (sd.equip_index[EQI_AMMO] >= 0)
		ammo = sd.inventory.u.items_inventory[sd.equip_index[EQI_AMMO]].nameid;
	out += "ammo=" + std::to_string(ammo) + "," + std::to_string(autoai_uses_ammo(sd) ? 1 : 0) + "\n";

	// Every monster on the map the AI hunts on: its spawns, plus what is alive now (script and
	// event monsters too). That is the running hunt's map, else the map picked in the window,
	// else where the player stands (a town only has event monsters, often bosses).
	int16 list_m = sd.m;
	if (running != autoai_db.end() && running->second.mode == AIMODE_HUNT && running->second.m >= 0) {
		list_m = running->second.m;
	} else {
		std::string where = strvar(AI_MAP_VAR);
		int16 wm = where.empty() ? -1 : map_mapname2mapid(where.c_str());
		if (wm >= 0)
			list_m = wm;
	}
	map_data* mapdata = map_getmapdata(list_m);
	out += "listmap=" + std::string(mapdata != nullptr ? mapdata->name : "") + "\n";
	out += "maplist=\n";
	if (mapdata != nullptr) {
		std::vector<s_autoai_mobcount> counts;
		// Every permanent spawn of the map, from the spawn index @whereis uses. It holds all of
		// them, spawned or not: with dynamic_mobs a map nobody is on has only its bosses alive,
		// and the map's own spawn list holds at most MAX_MOB_LIST_PER_MAP entries.
		for (const auto& entry : mob_spawn_data) {
			for (const spawn_info& sp : entry.second) {
				if (sp.mapindex != mapdata->index || sp.qty <= 0)
					continue;
				auto it = std::find_if(counts.begin(), counts.end(), [&](const auto& c) { return c.id == entry.first; });
				if (it == counts.end())
					counts.push_back({ entry.first, sp.qty, 0 });
				else
					it->spawned += sp.qty;
			}
		}
		// Spawns the index may not know (added by scripts after start-up)
		for (int32 i = 0; i < MAX_MOB_LIST_PER_MAP; i++) {
			const spawn_data* spawn = mapdata->moblist[i];
			if (spawn == nullptr || spawn->id <= 0)
				continue;
			if (std::none_of(counts.begin(), counts.end(), [&](const auto& c) { return c.id == spawn->id; }))
				counts.push_back({ spawn->id, spawn->num, 0 });
		}
		map_foreachinmap(autoai_count_mob_sub, list_m, BL_MOB, &counts);
		for (const auto& c : counts) {
			std::shared_ptr<s_mob_db> db = mob_db.find(c.id);
			if (db == nullptr)
				continue;
			int32 flags = 0;
			if (db->get_bosstype() != BOSSTYPE_NONE)
				flags |= 1;
			if (status_has_mode(&db->status, MD_AGGRESSIVE))
				flags |= 2;
			if (db->status.race == RC_PLANT && !status_has_mode(&db->status, MD_CANMOVE) && !status_has_mode(&db->status, MD_CANATTACK))
				flags |= 4;
			if (db->get_bosstype() == BOSSTYPE_MVP)
				flags |= 8;
			out += "mob=" + std::to_string(c.id) + "," + std::to_string(db->lv) + "," + std::to_string(c.spawned) + ","
				+ std::to_string(flags) + "," + std::to_string(c.alive) + "," + std::to_string(db->status.max_hp) + ","
				+ std::to_string(db->status.race) + "," + std::to_string(db->status.def_ele) + ","
				+ std::to_string(db->status.ele_lv) + "," + std::to_string(db->status.size) + ","
				+ std::to_string(db->base_exp) + "," + std::to_string(db->job_exp) + "," + db->jname + "\n";
		}
	}

	// Maps to hunt on, PvP arenas
	std::string fields;
	for (const auto& f : autoai_field_maps())
		fields += (fields.empty() ? "" : ";") + f.first + "," + std::to_string(f.second);
	out += "fields=" + fields + "\n";
	std::string arenas;
	for (int16 m : autoai_arenas()) {
		map_data* md = map_getmapdata(m);
		arenas += (arenas.empty() ? "" : ";") + std::string(md->name) + "," + std::to_string(md->users);
	}
	out += "arenas=" + arenas + "\n";
	if (!autoai_can_warp(sd)) {
		npc_data* nd = autoai_find_npc(sd, autoai_is_pvp_npc);
		out += "pvpnpc=" + (nd != nullptr ? std::string(nd->name).substr(0, std::string(nd->name).find('#')) + "@" + map_getmapdata(nd->m)->name : std::string()) + "\n";
	}
	return out;
}

void autoai_window_send(map_session_data& sd, bool open) {
	int32 fd = sd.fd;
	if (fd <= 0 || !session_isActive(fd))
		return;

	std::string text = autoai_window_state(sd);
	if (text.size() > 60000)
		text.resize(60000);
	uint16 len = static_cast<uint16>(5 + text.size());

	WFIFOHEAD(fd, len);
	WFIFOW(fd, 0) = AI_PACKET_STATE;
	WFIFOW(fd, 2) = len;
	WFIFOB(fd, 4) = open ? 1 : 0;
	memcpy(WFIFOP(fd, 5), text.data(), text.size());
	WFIFOSET(fd, len);
}

bool autoai_window_open(map_session_data& sd) {
	if (autoai_window_clients.find(sd.id) == autoai_window_clients.end())
		return false;
	autoai_window_send(sd, true);
	return true;
}

/// Splits "a:b,c:d" into number pairs
static std::vector<std::pair<int32, int32>> autoai_pairs(const std::string& str) {
	std::vector<std::pair<int32, int32>> out;
	size_t pos = 0;

	while (pos < str.size()) {
		size_t end = str.find(',', pos);
		std::string part = str.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
		int32 a = 0, b = 0;
		if (sscanf(part.c_str(), "%d:%d", &a, &b) == 2)
			out.emplace_back(a, b);
		if (end == std::string::npos)
			break;
		pos = end + 1;
	}
	return out;
}

static void autoai_window_command(map_session_data& sd, const std::string& line) {
	char error[CHAT_SIZE_MAX] = "";
	char cmd[16] = "";
	sscanf(line.c_str(), "%15s", cmd);
	std::string args = line.size() > strlen(cmd) ? line.substr(strlen(cmd) + 1) : "";
	auto fail = [&]() { if (error[0]) autoai_message(sd, error); };

	if (!strcmp(cmd, "hello")) {
		autoai_window_clients.insert(sd.id);
		return;
	}
	autoai_window_clients.insert(sd.id);

	if (!strcmp(cmd, "get")) {
		// just the reply below
	} else if (!strcmp(cmd, "start")) {
		char mode[16] = "";
		int32 logout_stop = 0;
		sscanf(args.c_str(), "%15s %d", mode, &logout_stop);
		e_autoai_mode m = autoai_mode_from_name(mode);
		if (!autoai_start(sd, m, logout_stop == 0, error, sizeof(error), true))
			fail();
		else {
			safesnprintf(error, sizeof(error), "AI started: %s. %s", autoai_mode_name(m),
				logout_stop == 0 ? "It keeps playing after you log out." : "It stops when you log out.");
			autoai_message(sd, error);
		}
	} else if (!strcmp(cmd, "stop")) {
		autoai_stop(sd, "stopped from the AI window");
		return; // autoai_stop sent the window state
	} else if (!strcmp(cmd, "mode")) {
		// Switch a running AI to another mode at once (picking a mode while it runs)
		char name[16] = "";
		sscanf(args.c_str(), "%15s", name);
		e_autoai_mode m = autoai_mode_from_name(name);
		auto it = autoai_db.find(sd.id);
		if (m == AIMODE_NONE) {
			safestrncpy(error, "Unknown AI mode.", sizeof(error));
		} else if (it != autoai_db.end() && it->second.mode != m) {
			s_autoai& ai = it->second;
			if (m == AIMODE_PVP && !map_flag_vs(sd.m) && autoai_arenas().empty()) {
				safestrncpy(error, "No PvP arena found on this server.", sizeof(error));
			} else {
				t_tick tick = gettick();
				autoai_halt(sd, ai);
				ai.mode = m;
				ai.resting = false;
				ai.ignored.clear();
				ai.last_engage = tick;
				ai.roam_act = ROAM_IDLE;
				ai.roam_until = tick;
				// A trip to the old mode's map or arena no longer applies; rest, shopping and storage go on
				if (ai.errand.type == ERRAND_GOTO || ai.errand.type == ERRAND_PVP) {
					ai.errand = {};
					ai.travel.active = false;
				}
				if (pc_issit(&sd)) {
					pc_setstand(&sd, true);
					skill_sit(&sd, false);
				}
				if (m == AIMODE_ROAM) {
					ai.m = sd.m; // Roams where it is
				} else if (m == AIMODE_HUNT) {
					const char* where = pc_readglobalreg_str(&sd, add_str(AI_MAP_VAR));
					int16 wm = (where != nullptr && *where) ? map_mapname2mapid(where) : -1;
					ai.m = wm >= 0 ? wm : sd.m;
					ai.home_x = ai.m == sd.m ? sd.x : -1;
					ai.home_y = ai.m == sd.m ? sd.y : -1;
				} else {
					ai.m = sd.m;
					if (!map_flag_vs(sd.m))
						autoai_errand(sd, ai, ERRAND_PVP, "going to the PvP arena");
				}
				safesnprintf(error, sizeof(error), "AI mode: %s.", autoai_mode_name(m));
			}
		}
		fail();
	} else if (!strcmp(cmd, "skills")) {
		std::vector<s_autoai_skill> list;
		for (const auto& p : autoai_pairs(args)) {
			if (list.size() >= AUTOAI_MAX_SKILLS)
				break;
			uint16 id = static_cast<uint16>(p.first);
			uint16 lv = 1;
			if (id != 0) {
				if (autoai_skill_usable_name(id) == nullptr || pc_checkskill(&sd, id) <= 0)
					continue;
				lv = static_cast<uint16>(cap_value(p.second, 1, static_cast<int32>(pc_checkskill(&sd, id))));
			}
			bool dup = false;
			for (const auto& s : list)
				dup |= s.id == id;
			if (!dup)
				list.push_back({ id, lv });
		}
		autoai_skill_save(sd, list);
	} else if (!strcmp(cmd, "buffs")) {
		autoai_buffitem_clear(sd);
		for (const auto& p : autoai_pairs(args)) {
			if (!autoai_buffitem_add(sd, static_cast<t_itemid>(p.first), p.second, error, sizeof(error))) {
				fail();
				break;
			}
		}
	} else if (!strcmp(cmd, "hp") || !strcmp(cmd, "sp")) {
		int32 pct = 0;
		char ids[128] = "";
		sscanf(args.c_str(), "%d %127s", &pct, ids);
		if (!autoai_potion_set(sd, cmd[0] == 's', autoai_itemlist_parse(ids, AI_MAX_POTIONS + 1), pct, error, sizeof(error)))
			fail();
	} else if (!strcmp(cmd, "return")) {
		if (!autoai_return_set(sd, atoi(args.c_str()), error, sizeof(error)))
			fail();
	} else if (!strcmp(cmd, "opt")) {
		char key[16] = "";
		int32 value = 0;
		if (sscanf(args.c_str(), "%15s %d", key, &value) != 2)
			return;
		int32 i = autoai_opt_index(key);
		if (i < 0)
			return;
		int32 opts[AIOPT_MAX];
		autoai_opts_load(sd, opts);
		opts[i] = cap_value(value, ai_opt_info[i].min, ai_opt_info[i].max);
		autoai_opts_save(sd, opts);
		auto it = autoai_db.find(sd.id);
		if (it != autoai_db.end()) {
			std::copy(opts, opts + AIOPT_MAX, it->second.opt);
			// A changed rule may make a shop / Kafra worth looking for again
			std::fill(std::begin(it->second.no_supply_until), std::end(it->second.no_supply_until), 0);
			it->second.no_kafra_until = 0;
		}
	} else if (!strcmp(cmd, "mobs")) {
		std::string str;
		size_t n = 0;
		for (const auto& p : autoai_pairs(args)) {
			if (n >= AI_MAX_MOB_RULES)
				break;
			if ((p.second != AIRULE_HUNT && p.second != AIRULE_AVOID) || mob_db.find(p.first) == nullptr)
				continue;
			str += (str.empty() ? "" : ",") + std::to_string(p.first) + ":" + std::to_string(p.second);
			n++;
		}
		pc_setglobalreg_str(&sd, add_str(AI_MOBS_VAR), str.c_str());
		auto it = autoai_db.find(sd.id);
		if (it != autoai_db.end())
			autoai_rules_load(sd, it->second);
	} else if (!strcmp(cmd, "lootlist")) {
		std::vector<t_itemid> ids;
		for (t_itemid id : autoai_itemlist_parse(args.c_str(), AI_MAX_LOOT))
			if (item_db.find(id) != nullptr)
				ids.push_back(id);
		pc_setglobalreg_str(&sd, add_str(AI_LOOT_VAR), autoai_itemlist_string(ids).c_str());
		auto it = autoai_db.find(sd.id);
		if (it != autoai_db.end())
			autoai_rules_load(sd, it->second);
	} else if (!strcmp(cmd, "where") || !strcmp(cmd, "pvpmap")) {
		char name[MAP_NAME_LENGTH_EXT] = "";
		sscanf(args.c_str(), "%15s", name);
		bool pvp = cmd[0] == 'p';
		int16 m = (name[0] && strcmp(name, "-")) ? map_mapname2mapid(name) : -1;
		if (m < 0 || (pvp && !autoai_is_arena(m)))
			name[0] = '\0';
		pc_setglobalreg_str(&sd, add_str(pvp ? AI_PVPMAP_VAR : AI_MAP_VAR), name);
	} else if (!strcmp(cmd, "roamchat")) {
		std::string text = args;
		text.erase(std::remove_if(text.begin(), text.end(), [](char c) { return c == '\n' || c == '\r' || c == ','; }), text.end());
		if (text.empty())
			text = "-";
		if (text.size() > AI_MAX_CHAT_LINES * (AI_CHAT_LINE_LEN + 1))
			text.resize(AI_MAX_CHAT_LINES * (AI_CHAT_LINE_LEN + 1));
		pc_setglobalreg_str(&sd, add_str(AI_ROAMCHAT_VAR), text.c_str());
		auto it = autoai_db.find(sd.id);
		if (it != autoai_db.end())
			it->second.chat = autoai_chat_load(sd);
	} else if (!strcmp(cmd, "safety")) {
		int32 idle = 0, fhp = 0, fsp = 0;
		sscanf(args.c_str(), "%d %d %d", &idle, &fhp, &fsp);
		if (!autoai_safety_set(sd, idle, fhp, fsp, error, sizeof(error)))
			fail();
	} else {
		return;
	}
	autoai_window_send(sd, false);
}

void autoai_parse_window(int32 fd, map_session_data* sd) {
	if (sd == nullptr)
		return;
	uint16 len = RFIFOW(fd, 2);
	if (len <= 4)
		return;
	const char* text = RFIFOCP(fd, 4);
	size_t n = strnlen(text, len - 4);
	autoai_window_command(*sd, std::string(text, n));
}

// --- Game Master settings ----------------------------------------------------------

static const char* AUTOAI_CONF_FILE = "conf/autoai_athena.conf";

static std::vector<std::string> autoai_conf_list(const char* value) {
	std::vector<std::string> out;
	std::string v(value);
	size_t pos = 0;
	while (pos <= v.size()) {
		size_t end = v.find(',', pos);
		std::string part = v.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
		char buf[256];
		safestrncpy(buf, part.c_str(), sizeof(buf));
		trim(buf);
		if (buf[0] && strcmpi(buf, "none") && strcmpi(buf, "off"))
			out.emplace_back(buf);
		if (end == std::string::npos)
			break;
		pos = end + 1;
	}
	return out;
}

static void autoai_conf_defaults() {
	autoai_conf = {};
	autoai_conf.storage_command = "storage";
	for (auto& s : autoai_conf.supply) {
		s.sources = { SOURCE_STORAGE, SOURCE_SHOP };
		s.shops = { "savepoint", "all" };
	}
}

static bool autoai_conf_read(const char* file, bool missing_ok) {
	FILE* fp = fopen(file, "r");
	if (fp == nullptr) {
		if (!missing_ok)
			ShowWarning("autoai: '%s' not found, using the default Auto AI settings.\n", file);
		return false;
	}
	char line[1024];
	while (fgets(line, sizeof(line), fp)) {
		trim(line);
		if (line[0] == '\0' || (line[0] == '/' && line[1] == '/'))
			continue;
		char* colon = strchr(line, ':');
		if (colon == nullptr)
			continue;
		*colon = '\0';
		char* key = trim(line);
		char* value = trim(colon + 1);

		if (!strcmpi(key, "import")) {
			autoai_conf_read(value, true);
		} else if (!strcmpi(key, "storage_command")) {
			std::vector<std::string> v = autoai_conf_list(value);
			std::string cmd = v.empty() ? "" : v[0];
			if (!cmd.empty() && (cmd[0] == '@' || cmd[0] == '#'))
				cmd.erase(0, 1);
			autoai_conf.storage_command = cmd;
		} else if (!strcmpi(key, "storage_npc")) {
			autoai_conf.storage_npcs = autoai_conf_list(value);
		} else {
			bool done = false;
			for (int32 i = 0; i < SUPPLY_MAX && !done; i++) {
				std::string k(ai_supply_key[i]);
				if (!strcmpi(key, (k + "_from").c_str())) {
					autoai_conf.supply[i].sources.clear();
					for (const auto& part : autoai_conf_list(value)) {
						if (!strcmpi(part.c_str(), "storage"))
							autoai_conf.supply[i].sources.push_back(SOURCE_STORAGE);
						else if (!strcmpi(part.c_str(), "shop") || !strcmpi(part.c_str(), "buy"))
							autoai_conf.supply[i].sources.push_back(SOURCE_SHOP);
						else
							ShowWarning("autoai: unknown source '%s' for %s in '%s' (use storage, shop).\n", part.c_str(), key, file);
					}
					done = true;
				} else if (!strcmpi(key, (k + "_shops").c_str())) {
					autoai_conf.supply[i].shops = autoai_conf_list(value);
					done = true;
				}
			}
			if (!done)
				ShowWarning("autoai: unknown setting '%s' in '%s'.\n", key, file);
		}
	}
	fclose(fp);
	return true;
}

/// (Re)reads conf/autoai_athena.conf and its import
void autoai_reload_conf() {
	autoai_conf_defaults();
	autoai_conf_read(AUTOAI_CONF_FILE, false);
	for (auto& ai : autoai_db) {
		std::fill(std::begin(ai.second.no_supply_until), std::end(ai.second.no_supply_until), 0);
		ai.second.no_kafra_until = 0;
	}
}

void do_init_autoai() {
	autoai_reload_conf();
	add_timer_func_list(autoai_timer, "autoai_timer");
	autoai_timer_id = add_timer_interval(gettick() + AI_TICK_INTERVAL, autoai_timer, 0, 0, AI_TICK_INTERVAL);
}

void do_final_autoai() {
	if (autoai_timer_id != INVALID_TIMER) {
		delete_timer(autoai_timer_id, autoai_timer);
		autoai_timer_id = INVALID_TIMER;
	}
	autoai_db.clear();
	autoai_warps.clear();
}
