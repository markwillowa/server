// Copyright (c) rAthena Dev Teams - Licensed under GNU GPL
// For more information, see LICENCE in the main folder

#ifndef CONFIG_CUSTOM_DEFINES_POST_HPP
#define CONFIG_CUSTOM_DEFINES_POST_HPP

/**
 * rAthena configuration file (http://rathena.org)
 * For detailed guidance on these check http://rathena.org/wiki/SRC/config/
 **/

// Disable the official packet obfuscation support (src\config\packets.hpp)
#undef PACKET_OBFUSCATION
#undef PACKET_OBFUSCATION_WARN

// Pre-renewal guild storage: always available, fixed size, no Guild Storage skill (src\config\packets.hpp)
#undef OFFICIAL_GUILD_STORAGE

#endif /* CONFIG_CUSTOM_DEFINES_POST_HPP */
