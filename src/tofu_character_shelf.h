/*
 * mod-tofu-character-services: the character shelf (Archivist menu "Character shelf").
 *
 * An account keeps any number of characters; at most TofuCharServices.Shelf.MaxActive (9) of them are on the
 * character list, the rest are on the shelf. Shelved characters stay on their account (characters.account is never
 * changed), so everything that reads an account's characters still sees them; only the character list leaves them
 * out. Needs core patch 0007 (the AccountScript hooks OnBeforeAccountCharacterEnum and CanAccountShowCharacter) with
 * Tofu.CharacterShelf.EnumHooks = 1: without the patch this file does not compile, and without the key the shelf
 * stays off.
 *
 * The Archivist's main file calls these; everything else about the shelf lives in tofu_character_shelf.cpp.
 */

#ifndef TOFU_CHARACTER_SHELF_H
#define TOFU_CHARACTER_SHELF_H

#include "Define.h"

#include <string>

class Creature;
class Player;

namespace TofuCharacterShelf
{
    // The main menu's sender and its "back to the main menu" action (mod_tofu_character_services.cpp checks they match).
    constexpr uint32 MAIN_SENDER = 0x54430001;
    constexpr uint32 MAIN_ACTION_BACK = 8;

    // Every shelf sender is in 0x54430060 to 0x5443006F.
    constexpr uint32 SENDER_FIRST = 0x54430060;
    constexpr uint32 SENDER_LAST = 0x5443006F;

    void LoadConfig();
    bool IsEnabled();
    std::string StatusText();

    // The "Character shelf" page.
    void ShowPage(Player* player, Creature* creature);

    // A click on a shelf option; false when the sender is not a shelf sender.
    bool HandleSelect(Player* player, Creature* creature, uint32 sender, uint32 action);

    // Registers the account, player, and world scripts (the character list hooks, the login line, delete with the
    // character, the startup load and purge).
    void AddScripts();
}

#endif
