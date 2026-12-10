// Copyright (c) rAthena Dev Teams - Licensed under GNU GPL
// For more information, see LICENCE in the main folder

/**
 * Custom Atcommands
 * Place the body of custom atcommands in this file.
 * Format:
 *	ACMD_FUNC(command_name)
 *	{
 *		<code>;
 *	}
 **/

//ACMD_FUNC(newcommand)
//{
//	clif_displaymessage(fd, "It works!");
//	clif_specialeffect(&sd->bl, EF_HEARTCASTING, AREA);
//	return 0;
//}

/*==========================================
 * Auto-play AI [Orbio]
 * @aistart           - opens the mode/map menu (NPC "AI_Menu")
 * @aistart <mode> [keep|stop]
 *                    - roam|hunt|gather|pvp on the current map;
 *                      keep (default) = continue after logout, stop = end at logout
 * @aistop            - stops your AI
 * @aiskill ...       - add/del/list/clear the skills the AI uses
 * @aipotion ...      - which HP/SP potion to drink and when
 * @aireturn <min|off> - go rest at the save point every N minutes, then go back
 * @aistopall         - GM: stops every running AI
 *------------------------------------------*/
ACMD_FUNC(aistart)
{
	char mode[32] = "", logout[16] = "";
	char error[CHAT_SIZE_MAX];
	nullpo_retr(-1, sd);

	if (autoai_get_mode(*sd) != AIMODE_NONE) {
		clif_displaymessage(fd, "AI is already running. Use @aistop first.");
		return -1;
	}

	if (!message || !*message || sscanf(message, "%31s %15s", mode, logout) < 1) {
		if (npc_name2id("AI_Menu") != nullptr) {
			npc_event(sd, "AI_Menu::OnAIMenu", 0);
			return 0;
		}
		clif_displaymessage(fd, "Usage: @aistart <roam|hunt|gather|pvp> [keep|stop] (runs on your current map)");
		return -1;
	}

	bool keep_offline = true;
	if (logout[0]) {
		if (!strcmpi(logout, "stop"))
			keep_offline = false;
		else if (strcmpi(logout, "keep")) {
			clif_displaymessage(fd, "Last option must be 'keep' (continue after logout) or 'stop' (end at logout).");
			return -1;
		}
	}

	e_autoai_mode ai_mode = autoai_mode_from_name(mode);
	if (!autoai_start(*sd, ai_mode, keep_offline, error, sizeof(error))) {
		clif_displaymessage(fd, error);
		return -1;
	}

	safesnprintf(error, sizeof(error), "AI started: %s on this map. %s Use @aistop to stop.", autoai_mode_name(ai_mode),
		keep_offline ? "It keeps playing after you log out." : "It stops when you log out.");
	clif_displaymessage(fd, error);
	return 0;
}

ACMD_FUNC(aistop)
{
	nullpo_retr(-1, sd);

	if (!autoai_stop(*sd, "@aistop")) {
		clif_displaymessage(fd, "Your AI is not running.");
		return -1;
	}
	return 0;
}

ACMD_FUNC(aiskill)
{
	char action[16] = "", skill[NAME_LENGTH] = "";
	int32 level = 0;
	char error[CHAT_SIZE_MAX];
	nullpo_retr(-1, sd);

	if (!message || !*message || sscanf(message, "%15s %23s %d", action, skill, &level) < 1) {
		clif_displaymessage(fd, "Usage: @aiskill add <skill id|name> [level] | del <skill id|name> | list | clear");
		return -1;
	}

	if (!strcmpi(action, "list")) {
		autoai_skill_list(*sd, fd);
		return 0;
	}
	if (!strcmpi(action, "clear")) {
		autoai_skill_clear(*sd);
		clif_displaymessage(fd, "AI skills cleared. The AI will use normal attacks.");
		return 0;
	}

	if (!skill[0]) {
		clif_displaymessage(fd, "Give a skill id or name, e.g. @aiskill add MG_FIREBOLT 10");
		return -1;
	}

	uint16 skill_id = static_cast<uint16>(atoi(skill));
	if (skill_id == 0)
		skill_id = skill_name2id(skill);
	if (skill_id == 0) {
		clif_displaymessage(fd, "Unknown skill.");
		return -1;
	}

	if (!strcmpi(action, "add")) {
		if (level <= 0)
			level = pc_checkskill(sd, skill_id);
		if (!autoai_skill_add(*sd, skill_id, static_cast<uint16>(level), error, sizeof(error))) {
			clif_displaymessage(fd, error);
			return -1;
		}
		autoai_skill_list(*sd, fd);
		return 0;
	}
	if (!strcmpi(action, "del")) {
		if (!autoai_skill_remove(*sd, skill_id)) {
			clif_displaymessage(fd, "That skill is not in your AI list.");
			return -1;
		}
		autoai_skill_list(*sd, fd);
		return 0;
	}

	clif_displaymessage(fd, "Usage: @aiskill add <skill id|name> [level] | del <skill id|name> | list | clear");
	return -1;
}

ACMD_FUNC(aipotion)
{
	char type[8] = "", item[ITEM_NAME_LENGTH] = "";
	int32 percent = 0;
	char error[CHAT_SIZE_MAX];
	nullpo_retr(-1, sd);

	const char* usage = "Usage: @aipotion hp|sp <item id|name> [percent 1-99] | hp|sp off | hp|sp default | (no args) show";

	if (!message || !*message) {
		autoai_potion_show(*sd, fd);
		clif_displaymessage(fd, usage);
		return 0;
	}

	// The item name may contain spaces; percent is the last word if it is a number.
	if (sscanf(message, "%7s %49[^\n]", type, item) < 1 || (strcmpi(type, "hp") && strcmpi(type, "sp"))) {
		clif_displaymessage(fd, usage);
		return -1;
	}
	bool sp = !strcmpi(type, "sp");

	char* last = strrchr(item, ' ');
	if (last != nullptr && ISDIGIT(last[1])) {
		percent = atoi(last + 1);
		*last = '\0';
		if (percent < 1 || percent > 99) {
			clif_displaymessage(fd, "Percent must be between 1 and 99.");
			return -1;
		}
	}

	t_itemid nameid = 0;
	if (!item[0]) {
		clif_displaymessage(fd, usage);
		return -1;
	} else if (!strcmpi(item, "off")) {
		percent = -1;
	} else if (!strcmpi(item, "default")) {
		percent = 0;
	} else {
		std::shared_ptr<item_data> id = item_db.searchname(item);
		if (id == nullptr)
			id = item_db.find(strtoul(item, nullptr, 10));
		if (id == nullptr) {
			clif_displaymessage(fd, "Unknown item.");
			return -1;
		}
		nameid = id->nameid;
	}

	if (!autoai_potion_set(*sd, sp, nameid, percent, error, sizeof(error))) {
		clif_displaymessage(fd, error);
		return -1;
	}
	autoai_potion_show(*sd, fd);
	return 0;
}

ACMD_FUNC(aireturn)
{
	char arg[16] = "", error[CHAT_SIZE_MAX];
	nullpo_retr(-1, sd);

	if (!message || !*message || sscanf(message, "%15s", arg) < 1) {
		int32 minutes = autoai_return_get(*sd);
		if (minutes > 0)
			safesnprintf(error, sizeof(error), "AI returns to your save point every %d minutes, rests, then goes back.", minutes);
		else
			safesnprintf(error, sizeof(error), "AI does not return to your save point.");
		clif_displaymessage(fd, error);
		clif_displaymessage(fd, "Usage: @aireturn <minutes> | off   (e.g. @aireturn 15, @aireturn 60)");
		return 0;
	}

	int32 minutes = !strcmpi(arg, "off") ? 0 : atoi(arg);
	if (minutes == 0 && strcmpi(arg, "off") && strcmp(arg, "0")) {
		clif_displaymessage(fd, "Usage: @aireturn <minutes> | off   (e.g. @aireturn 15, @aireturn 60)");
		return -1;
	}
	if (!autoai_return_set(*sd, minutes, error, sizeof(error))) {
		clif_displaymessage(fd, error);
		return -1;
	}
	if (minutes > 0)
		safesnprintf(error, sizeof(error), "AI will return to your save point every %d minutes, rest, then go back.", minutes);
	else
		safesnprintf(error, sizeof(error), "AI will no longer return to your save point.");
	clif_displaymessage(fd, error);
	return 0;
}

ACMD_FUNC(aistopall)
{
	char output[CHAT_SIZE_MAX];

	int32 count = autoai_stop_all("stopped by a GM");
	safesnprintf(output, sizeof(output), "Stopped %d AI player(s). Offline ones were logged out.", count);
	clif_displaymessage(fd, output);
	return 0;
}
