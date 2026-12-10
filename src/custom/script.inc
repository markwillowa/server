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
