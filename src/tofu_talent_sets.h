/*
 * mod-tofu-character-services: saved talent sets (Archivist menu "Manage my talents").
 *
 * The Archivist's main file calls these; everything else about talent sets lives in tofu_talent_sets.cpp.
 */

#ifndef TOFU_TALENT_SETS_H
#define TOFU_TALENT_SETS_H

#include "Define.h"

#include <string>

class Creature;
class Player;

namespace TofuTalentSets
{
    // The main menu's sender and its "back to the main menu" action (mod_tofu_character_services.cpp checks they match).
    constexpr uint32 MAIN_SENDER = 0x54430001;
    constexpr uint32 MAIN_ACTION_BACK = 8;

    // Every talent set sender is in 0x54430050 to 0x5443005F.
    constexpr uint32 SENDER_FIRST = 0x54430050;
    constexpr uint32 SENDER_LAST = 0x5443005F;

    void LoadConfig();
    bool IsEnabled();
    std::string StatusText();

    // The "Manage my talents" page.
    void ShowPage(Player* player, Creature* creature);

    // A click on a talent set option; false when the sender is not a talent set sender.
    bool HandleSelect(Player* player, Creature* creature, uint32 sender, uint32 action);

    // A typed name from a text box; false when the sender is not a talent set sender.
    bool HandleCode(Player* player, Creature* creature, uint32 sender, uint32 action, char const* code);

    // Registers the player, pet, and world scripts (delete with the character, sync at logout, pet talents on summon, startup purge).
    void AddScripts();
}

#endif
