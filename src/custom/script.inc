// Copyright (c) rAthena Dev Teams - Licensed under GNU GPL
// For more information, see LICENCE in the main folder

/**
 * Custom Script Commands
 * Place the body of custom script commands in this file.
 * Format:
 *	BUILDIN_FUNC(command_name)
 *	{
 *		<code>;
 *	}
 **/

//BUILDIN_FUNC(example)
//{
//	ShowInfo("buildin_example: It works!\n");
//	script_pushint(st,1);
//	return 0;
//}

/// aistart "<roam|hunt|gather|pvp>"{,<keep after logout: 1 (default)|0>{,<char id>}};
/// Starts the auto-play AI on the player's current map. Returns 1 on success, 0 on failure (reason shown to the player).
BUILDIN_FUNC(aistart)
{
	map_session_data* sd;
	char error[CHAT_SIZE_MAX];

	if (!script_charid2sd(4, sd)) {
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}

	e_autoai_mode mode = autoai_mode_from_name(script_getstr(st, 2));
	bool keep_offline = script_hasdata(st, 3) ? script_getnum(st, 3) != 0 : true;
	if (!autoai_start(*sd, mode, keep_offline, error, sizeof(error))) {
		clif_displaymessage(sd->fd, error);
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}
	script_pushint(st, 1);
	return SCRIPT_CMD_SUCCESS;
}

/// aistop {<char id>};
BUILDIN_FUNC(aistop)
{
	map_session_data* sd;

	if (!script_charid2sd(2, sd)) {
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}
	script_pushint(st, autoai_stop(*sd, "stopped by script") ? 1 : 0);
	return SCRIPT_CMD_SUCCESS;
}

/// aimode({<char id>}) -> "roam", "hunt", "gather", "pvp" or "none"
BUILDIN_FUNC(aimode)
{
	map_session_data* sd;

	if (!script_charid2sd(2, sd)) {
		script_pushconststr(st, "none");
		return SCRIPT_CMD_SUCCESS;
	}
	script_pushconststr(st, autoai_mode_name(autoai_get_mode(*sd)));
	return SCRIPT_CMD_SUCCESS;
}

/// aiskilladd <skill id>,<level>{,<char id>};
/// Adds a skill to the AI (or changes its level). Returns 1 on success, 0 on failure (reason shown to the player).
BUILDIN_FUNC(aiskilladd)
{
	map_session_data* sd;
	char error[CHAT_SIZE_MAX];

	if (!script_charid2sd(4, sd)) {
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}
	int32 level = script_getnum(st, 3);
	if (level <= 0)
		level = pc_checkskill(sd, script_getnum(st, 2));
	if (!autoai_skill_add(*sd, static_cast<uint16>(script_getnum(st, 2)), static_cast<uint16>(level), error, sizeof(error))) {
		clif_displaymessage(sd->fd, error);
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}
	script_pushint(st, 1);
	return SCRIPT_CMD_SUCCESS;
}

/// aiskilldel <skill id>{,<char id>};
BUILDIN_FUNC(aiskilldel)
{
	map_session_data* sd;

	if (!script_charid2sd(3, sd)) {
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}
	script_pushint(st, autoai_skill_remove(*sd, static_cast<uint16>(script_getnum(st, 2))) ? 1 : 0);
	return SCRIPT_CMD_SUCCESS;
}

/// aiskillclear {<char id>};
BUILDIN_FUNC(aiskillclear)
{
	map_session_data* sd;

	if (!script_charid2sd(2, sd))
		return SCRIPT_CMD_SUCCESS;
	autoai_skill_clear(*sd);
	return SCRIPT_CMD_SUCCESS;
}

/// aiskillname(<skill id>) -> the skill's name if the AI can use it, "" for passive or unknown skills
BUILDIN_FUNC(aiskillname)
{
	const char* name = autoai_skill_usable_name(static_cast<uint16>(script_getnum(st, 2)));
	script_pushstrcopy(st, name != nullptr ? name : "");
	return SCRIPT_CMD_SUCCESS;
}

/// aibuffitemadd <item id>,<minutes: 0 = when the effect ends>{,<char id>};
BUILDIN_FUNC(aibuffitemadd)
{
	map_session_data* sd;
	char error[CHAT_SIZE_MAX];

	if (!script_charid2sd(4, sd)) {
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}
	if (!autoai_buffitem_add(*sd, static_cast<t_itemid>(script_getnum(st, 2)), script_getnum(st, 3), error, sizeof(error))) {
		clif_displaymessage(sd->fd, error);
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}
	script_pushint(st, 1);
	return SCRIPT_CMD_SUCCESS;
}

/// aibuffitemdel <item id>{,<char id>};
BUILDIN_FUNC(aibuffitemdel)
{
	map_session_data* sd;

	if (!script_charid2sd(3, sd)) {
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}
	script_pushint(st, autoai_buffitem_remove(*sd, static_cast<t_itemid>(script_getnum(st, 2))) ? 1 : 0);
	return SCRIPT_CMD_SUCCESS;
}

/// aibuffitemclear {<char id>};
BUILDIN_FUNC(aibuffitemclear)
{
	map_session_data* sd;

	if (!script_charid2sd(2, sd))
		return SCRIPT_CMD_SUCCESS;
	autoai_buffitem_clear(*sd);
	return SCRIPT_CMD_SUCCESS;
}

/// aipotion "<hp|sp>",<item id: 0 = best in inventory (replaces the whole potion list)>,<percent: 1-99, 0 = default, -1 = never>{,<char id>};
BUILDIN_FUNC(aipotion)
{
	map_session_data* sd;
	char error[CHAT_SIZE_MAX];

	if (!script_charid2sd(5, sd)) {
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}
	const char* type = script_getstr(st, 2);
	if (strcmpi(type, "hp") && strcmpi(type, "sp")) {
		ShowError("buildin_aipotion: type must be \"hp\" or \"sp\", got \"%s\".\n", type);
		script_pushint(st, 0);
		return SCRIPT_CMD_FAILURE;
	}
	std::vector<t_itemid> items;
	if (script_getnum(st, 3) > 0)
		items.push_back(static_cast<t_itemid>(script_getnum(st, 3)));
	if (!autoai_potion_set(*sd, !strcmpi(type, "sp"), items, script_getnum(st, 4), error, sizeof(error))) {
		clif_displaymessage(sd->fd, error);
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}
	script_pushint(st, 1);
	return SCRIPT_CMD_SUCCESS;
}

/// aireturn <minutes: 0 = never>{,<char id>};
/// Every N minutes the AI rests at the save point, then goes back.
BUILDIN_FUNC(aireturn)
{
	map_session_data* sd;
	char error[CHAT_SIZE_MAX];

	if (!script_charid2sd(3, sd)) {
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}
	if (!autoai_return_set(*sd, script_getnum(st, 2), error, sizeof(error))) {
		clif_displaymessage(sd->fd, error);
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}
	script_pushint(st, 1);
	return SCRIPT_CMD_SUCCESS;
}

/// aiwindow({<char id>}) -> 1 if the player's client has the AI window and it was opened,
/// 0 if it has none (then use the NPC panel).
BUILDIN_FUNC(aiwindow)
{
	map_session_data* sd;

	if (!script_charid2sd(2, sd)) {
		script_pushint(st, 0);
		return SCRIPT_CMD_SUCCESS;
	}
	script_pushint(st, autoai_window_open(*sd) ? 1 : 0);
	return SCRIPT_CMD_SUCCESS;
}
