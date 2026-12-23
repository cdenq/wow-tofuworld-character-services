/*
 * mod-tofu-character-services: the character shelf.
 *
 * An account keeps any number of characters; at most TofuCharServices.Shelf.MaxActive (9) of them are on the
 * character list, the rest are on the shelf. Shelved characters stay on their account (characters.account is never
 * changed), so everything that reads an account's characters still sees them; only the character list leaves them
 * out. Needs core patch 0007 (the AccountScript hooks OnBeforeAccountCharacterEnum and CanAccountShowCharacter) with
 * Tofu.CharacterShelf.EnumHooks = 1: without the patch this file does not compile, and without the key the shelf
 * stays off.
 *
 * tofu_character_services_api.h is the way in for the Journal; everything else about the shelf lives in
 * tofu_character_shelf.cpp.
 */

#ifndef TOFU_CHARACTER_SHELF_H
#define TOFU_CHARACTER_SHELF_H

#include "Define.h"

#include <string>

class Player;

namespace TofuCharacterShelf
{
    void LoadConfig();
    bool IsEnabled();
    std::string StatusText();

    // How many characters the character list holds.
    uint32 MaxActive();

    // Whether a character is on the shelf (false while the shelf is off).
    bool OnShelf(uint32 guid);

    // Each works on the player's own account only, answers on screen and in chat, and refuses what it cannot do.
    // Shelving the character being played sends the player to the character screen.
    void Shelve(Player* player, uint32 guid);
    void Take(Player* player, uint32 guid);
    void Swap(Player* player, uint32 incoming, uint32 outgoing);

    // Registers the account, player, and world scripts (the character list hooks, the login line, delete with the
    // character, the startup load and purge).
    void AddScripts();
}

#endif
