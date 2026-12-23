/*
 * mod-tofu-character-services: saved talent sets.
 *
 * tofu_character_services_api.h is the way in for the Journal; everything else about talent sets lives in
 * tofu_talent_sets.cpp.
 */

#ifndef TOFU_TALENT_SETS_H
#define TOFU_TALENT_SETS_H

#include "Define.h"

#include <array>
#include <string>
#include <vector>

class Player;

namespace TofuTalentSets
{
    struct Summary
    {
        uint32 id;
        std::string name;
        std::array<uint32, 3> points;   // per tree, in the client's order
        bool active;                    // the active spec was last loaded from or saved to it, and still matches
    };

    struct Talent
    {
        uint32 id;                      // Talent.dbc
        uint32 rank;                    // 1 = first
    };

    struct Glyph
    {
        uint32 spellId;
        bool major;
    };

    void LoadConfig();
    bool IsEnabled();
    std::string StatusText();
    uint32 MaxSets();
    uint32 LoadCost();

    // The character's sets, by id.
    std::vector<Summary> List(Player* player);

    // One set's talents and glyphs; false when it does not exist.
    bool Describe(Player* player, uint32 id, std::vector<Talent>& talents, std::vector<Glyph>& glyphs);

    // Each answers on screen and in chat, and refuses what it cannot do.
    void SaveNew(Player* player, std::string const& name);
    void Load(Player* player, uint32 id);
    void Overwrite(Player* player, uint32 id);
    void Rename(Player* player, uint32 id, std::string const& name);
    void Delete(Player* player, uint32 id);

    // Registers the player, pet, and world scripts (delete with the character, sync at logout, pet talents on summon, startup purge).
    void AddScripts();
}

#endif
