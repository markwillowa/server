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
 * @aistart <mode>    - roam|hunt|gather|pvp on the current map
 * @aistop            - stops your AI
 * @aiskill ...       - add/del/list/clear the skills the AI uses
 * @aistopall         - GM: stops every running AI
 *------------------------------------------*/
ACMD_FUNC(aistart)
{
	char mode[32] = "";
	char error[CHAT_SIZE_MAX];
	nullpo_retr(-1, sd);

	if (autoai_get_mode(*sd) != AIMODE_NONE) {
		clif_displaymessage(fd, "AI is already running. Use @aistop first.");
		return -1;
	}

	if (!message || !*message || sscanf(message, "%31s", mode) < 1) {
		if (npc_name2id("AI_Menu") != nullptr) {
			npc_event(sd, "AI_Menu::OnAIMenu", 0);
			return 0;
		}
		clif_displaymessage(fd, "Usage: @aistart <roam|hunt|gather|pvp> (runs on your current map)");
		return -1;
	}

	e_autoai_mode ai_mode = autoai_mode_from_name(mode);
	if (!autoai_start(*sd, ai_mode, error, sizeof(error))) {
		clif_displaymessage(fd, error);
		return -1;
	}

	safesnprintf(error, sizeof(error), "AI started: %s on this map. It keeps playing if you log out. Use @aistop to stop.", autoai_mode_name(ai_mode));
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

ACMD_FUNC(aistopall)
{
	char output[CHAT_SIZE_MAX];

	int32 count = autoai_stop_all("stopped by a GM");
	safesnprintf(output, sizeof(output), "Stopped %d AI player(s). Offline ones were logged out.", count);
	clif_displaymessage(fd, output);
	return 0;
}
