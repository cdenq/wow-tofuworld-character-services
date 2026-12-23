/*
 * mod-tofu-character-services: Unstuck (tofu_unstuck.h).
 *
 * Destinations, as the core's Spell::EffectStuck picks them:
 * - dead or a ghost: the graveyard the character would be sent to (here it also comes back to life there);
 * - alive with a Hearthstone that is ready: the inn, and the Hearthstone goes on cooldown;
 * - alive otherwise: a spot 5 yards away. Unstuck.AlwaysInn = 1 sends these to the inn too, with no Hearthstone needed.
 *
 * Refused on a flight path (as stock), in a battleground or arena and during a duel (it would be a way out of a lost
 * fight; Unstuck.InPvp = 1 allows it), for a Hardcore character that has died (mod-challenge-modes), and under an aura
 * that prevents resurrection (as stock).
 */

#include "tofu_unstuck.h"

#include "Battlefield.h"
#include "BattlefieldMgr.h"
#include "Chat.h"
#include "Config.h"
#include "DBCStores.h"
#include "GameGraveyard.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "Player.h"
#include "Random.h"
#include "SpellAuras.h"
#include "SpellHistory.h"
#include "SpellMgr.h"
#include "World.h"
#include "WorldConfig.h"
#include "WorldSession.h"

#include <algorithm>
#include <cmath>

namespace
{
    constexpr uint32 ITEM_HEARTHSTONE = 6948;
    constexpr uint32 SPELL_HEARTHSTONE = 8690;
    constexpr uint32 SPELL_RESURRECTION_SICKNESS = 15007;
    constexpr float NUDGE_YARDS = 5.0f;

    // The module's player settings: index 3 is the unix time Unstuck is ready again (0 is the refund, 1 and 2 the talent sets, 4 Leave Combat).
    constexpr char SETTING_SOURCE[] = "mod-tofu-character-services";
    constexpr uint32 SETTING_READY_AT = 3;

    // mod-challenge-modes keeps its challenges as player settings; index 0 is Hardcore (dead is dead for good).
    constexpr char CHALLENGE_SETTING_SOURCE[] = "mod-challenge-modes";
    constexpr uint32 CHALLENGE_HARDCORE = 0;

    struct Settings
    {
        bool enable = false;
        uint32 cooldown = 3600;
        uint32 healthPct = 10;
        bool alwaysInn = false;
        bool inPvp = false;
    };

    Settings g_Settings;

    enum class Way { Graveyard, Inn, Nudge };

    void Notify(Player* player, std::string const& text)
    {
        ChatHandler handler(player->GetSession());
        handler.SendNotification(text);
        handler.SendSysMessage(text);
    }

    bool HearthstoneReady(Player* player)
    {
        return player->GetItemByEntry(ITEM_HEARTHSTONE) && !player->GetSpellHistory()->HasCooldown(SPELL_HEARTHSTONE);
    }

    Way PickWay(Player* player)
    {
        if (!player->IsAlive())
            return Way::Graveyard;
        return g_Settings.alwaysInn || HearthstoneReady(player) ? Way::Inn : Way::Nudge;
    }

    GraveyardStruct const* FindGraveyard(Player* player)
    {
        if (Battlefield* field = sBattlefieldMgr->GetBattlefieldToZoneId(player->GetZoneId()))
            return field->GetClosestGraveyard(player);
        return sGraveyard->GetClosestGraveyard(player, player->GetTeamId());
    }

    // As the end of Player::ResurrectPlayer: none below the core's level for it, a minute for each level just above it, then ten minutes.
    void ApplySickness(Player* player)
    {
        int32 const startLevel = sWorld->getIntConfig(CONFIG_DEATH_SICKNESS_LEVEL);
        int32 const level = player->GetLevel();
        if (level < startLevel)
            return;
        player->CastSpell(player, SPELL_RESURRECTION_SICKNESS, true);
        if (level < startLevel + 9)
            if (Aura* aura = player->GetAura(SPELL_RESURRECTION_SICKNESS, player->GetGUID()))
                aura->SetDuration((level - startLevel + 1) * MINUTE * IN_MILLISECONDS);
    }

    void StartHearthstoneCooldown(Player* player)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(SPELL_HEARTHSTONE);
        if (!info || !player->GetItemByEntry(ITEM_HEARTHSTONE))
            return;
        player->GetSpellHistory()->StartCooldown(info, ITEM_HEARTHSTONE);
        if (uint32 remaining = player->GetSpellHistory()->GetRemainingCooldown(info))
        {
            WorldPacket data;
            player->BuildCooldownPacket(data, SPELL_COOLDOWN_FLAG_NONE, SPELL_HEARTHSTONE, remaining);
            player->SendDirectMessage(&data);
        }
    }
}

namespace TofuUnstuck
{
    void LoadConfig()
    {
        g_Settings.enable = sConfigMgr->GetOption<bool>("TofuCharServices.Unstuck.Enable", false);
        g_Settings.cooldown = sConfigMgr->GetOption<uint32>("TofuCharServices.Unstuck.Cooldown", 3600);
        g_Settings.healthPct = std::clamp<uint32>(sConfigMgr->GetOption<uint32>("TofuCharServices.Unstuck.HealthPct", 10), 1, 100);
        g_Settings.alwaysInn = sConfigMgr->GetOption<bool>("TofuCharServices.Unstuck.AlwaysInn", false);
        g_Settings.inPvp = sConfigMgr->GetOption<bool>("TofuCharServices.Unstuck.InPvp", false);
    }

    bool IsEnabled()
    {
        return g_Settings.enable;
    }

    std::string StatusText()
    {
        if (!g_Settings.enable)
            return "unstuck off";
        return "unstuck on (every " + std::to_string(g_Settings.cooldown) + "s, " + std::to_string(g_Settings.healthPct) + "%" + (g_Settings.alwaysInn ? ", always the inn" : "") + (g_Settings.inPvp ? ", in PvP" : "") + ")";
    }

    uint32 HealthPct()
    {
        return g_Settings.healthPct;
    }

    uint32 CooldownLeft(Player* player)
    {
        uint32 const readyAt = player->GetPlayerSetting(SETTING_SOURCE, SETTING_READY_AT).value;
        uint32 const now = uint32(GameTime::GetGameTime().count());
        // Never longer than the cooldown set now, so a shorter one in the conf counts at once.
        return readyAt > now ? std::min(readyAt - now, g_Settings.cooldown) : 0;
    }

    std::string Refusal(Player* player)
    {
        if (!g_Settings.enable)
            return "Unstuck is turned off.";
        if (player->IsBeingTeleported() || !player->IsInWorld())
            return "You are already on your way somewhere.";
        if (player->IsInFlight())
            return "You cannot use Unstuck on a flight path.";
        if (!g_Settings.inPvp)
        {
            if (player->InBattleground() || player->InArena() || player->GetMap()->IsBattlegroundOrArena())
                return "You cannot use Unstuck in a battleground or arena.";
            if (player->duel)
                return "You cannot use Unstuck during a duel.";
        }
        if (!player->IsAlive())
        {
            if (player->GetPlayerSetting(CHALLENGE_SETTING_SOURCE, CHALLENGE_HARDCORE).value)
                return "A Hardcore character cannot come back from the dead.";
            if (player->HasPreventResurectionAura())
                return "Something here keeps you from coming back to life.";
        }
        return "";
    }

    std::string Destination(Player* player)
    {
        switch (PickWay(player))
        {
            case Way::Graveyard:
                return "the nearest graveyard";
            case Way::Inn:
            {
                std::string place = "your inn";
                if (AreaTableEntry const* area = sAreaTableStore.LookupEntry(player->m_homebindAreaId))
                    if (char const* name = area->area_name[player->GetSession()->GetSessionDbcLocale()]; name && *name)
                        place = name;
                return g_Settings.alwaysInn ? place : place + ", by your Hearthstone";
            }
            default:
                return "a spot 5 yards from here";
        }
    }

    void Use(Player* player)
    {
        std::string const refusal = Refusal(player);
        if (!refusal.empty())
        {
            Notify(player, refusal);
            return;
        }
        if (uint32 const left = CooldownLeft(player))
        {
            Notify(player, "Unstuck is ready again in " + std::to_string((left + 59) / 60) + " min.");
            return;
        }

        // The destination is settled first, so nothing is taken from the player when there is none.
        Way const way = PickWay(player);
        WorldLocation target;
        if (way == Way::Graveyard)
        {
            if (GraveyardStruct const* grave = FindGraveyard(player))
                target.WorldRelocate(grave->Map, grave->x, grave->y, grave->z, player->GetOrientation());
            else
                target.WorldRelocate(player->m_homebindMapId, player->m_homebindX, player->m_homebindY, player->m_homebindZ, player->GetOrientation());
        }
        else if (way == Way::Inn)
            target.WorldRelocate(player->m_homebindMapId, player->m_homebindX, player->m_homebindY, player->m_homebindZ, player->GetOrientation());

        if (way != Way::Nudge && !MapMgr::IsValidMapCoord(target))
        {
            Notify(player, "There is nowhere to send you. Ask a game master for help.");
            return;
        }

        std::string const destination = Destination(player);
        std::string const from = std::to_string(player->GetMapId()) + " " + std::to_string(player->GetPositionX()) + " " + std::to_string(player->GetPositionY()) + " " + std::to_string(player->GetPositionZ());

        player->ExitVehicle();
        player->CombatStopWithPets(true);
        if (player->IsNonMeleeSpellCast(false))
            player->InterruptNonMeleeSpells(false);

        // Back to life here first: a far teleport takes the player out of the world at once.
        if (!player->IsAlive())
        {
            player->ResurrectPlayer(g_Settings.healthPct / 100.0f, true);
            if (!player->IsAlive())
            {
                Notify(player, "Something here keeps you from coming back to life.");
                return;
            }
            player->SpawnCorpseBones();
        }
        else
            ApplySickness(player);

        // After the sickness, which lowers the maximums.
        player->SetHealth(std::max<uint32>(1, player->CountPctFromMaxHealth(g_Settings.healthPct)));
        if (player->GetMaxPower(POWER_MANA))
            player->SetPower(POWER_MANA, CalculatePct(player->GetMaxPower(POWER_MANA), g_Settings.healthPct));

        player->UpdatePlayerSetting(SETTING_SOURCE, SETTING_READY_AT, uint32(GameTime::GetGameTime().count()) + g_Settings.cooldown);
        if (way == Way::Inn && !g_Settings.alwaysInn)
            StartHearthstoneCooldown(player);
        player->SaveToDB(false, false);

        LOG_INFO("module", "mod-tofu-character-services: {} (guid {}) used Unstuck at {}; sent to {}.", player->GetName(), player->GetGUID().GetCounter(), from, destination);
        Notify(player, "Unstuck: you are sent to " + destination + ".");

        if (way == Way::Nudge)
        {
            Position pos = *player;
            player->MovePositionToFirstCollision(pos, NUDGE_YARDS, float(rand_norm()) * 2.0f * float(M_PI));
            player->NearTeleportTo(pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ(), player->GetOrientation());
        }
        else
            player->TeleportTo(target);
    }
}
