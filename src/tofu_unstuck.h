/*
 * mod-tofu-character-services: Unstuck.
 *
 * Moves a character that is bugged or stuck to where the stock Stuck spell (7355, Spell::EffectStuck) would, but in any
 * state: in combat, dead, or a ghost. The character arrives alive at Unstuck.HealthPct of its health and mana with
 * resurrection sickness, as if a spirit healer had revived it. A 10 second cast that moving, an interrupt, or a direct hit
 * stops; once every Unstuck.Cooldown seconds per character, counted from the end of the cast.
 */

#ifndef TOFU_UNSTUCK_H
#define TOFU_UNSTUCK_H

#include "Define.h"

#include <string>

class Player;

namespace TofuUnstuck
{
    void LoadConfig();
    bool IsEnabled();
    std::string StatusText();

    // Seconds until the character can use it again; 0 when ready.
    uint32 CooldownLeft(Player* player);

    // Why the character cannot use it now (the cooldown is not a reason), or empty.
    std::string Refusal(Player* player);

    // Where it would take the character now, for example "Dalaran, by your Hearthstone".
    std::string Destination(Player* player);

    // Health and mana left on arrival, in percent.
    uint32 HealthPct();

    // Starts the cast, or tells the player why not.
    void Use(Player* player);

    void AddScripts();
}

#endif
