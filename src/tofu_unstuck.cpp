/*
 * mod-tofu-character-services: Unstuck (tofu_unstuck.h).
 *
 * The button casts the stock Stuck spell (7355, 10 seconds). Such a cast carries UNSTUCK_CAST, a cast flag that nothing
 * in the core reads for this spell; a Stuck cast without it (the client's own Help window, .unstuck) stays stock.
 * spell_tofu_unstuck (spell_script_names, this module's SQL) puts Complete in place of the stock effect. The cooldown
 * starts there, so an interrupted cast costs nothing.
 *
 * Destinations, as the core's Spell::EffectStuck picks them:
 * - dead or a ghost: the graveyard the character would be sent to (here it also comes back to life there);
 * - alive with a Hearthstone that is ready: the inn, and the Hearthstone goes on cooldown;
 * - alive otherwise: a spot 5 yards away. Unstuck.AlwaysInn = 1 sends these to the inn too, with no Hearthstone needed.
 *
 * Refused on a flight path (as stock), in a battleground or arena and during a duel (it would be a way out of a lost
 * fight; Unstuck.InPvp = 1 allows it), for a dead character in an arena, for a Hardcore character that has died (mod-challenge-modes), and under an aura
 * that prevents resurrection (as stock).
 */

#include "tofu_unstuck.h"

#include "AllSpellScript.h"
#include "Battlefield.h"
#include "BattlefieldMgr.h"
#include "Battleground.h"
#include "Chat.h"
#include "Config.h"
#include "DBCStores.h"
#include "GameGraveyard.h"
#include "GameTime.h"
#include "GlobalScript.h"
#include "Item.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "Player.h"
#include "Random.h"
#include "Spell.h"
#include "SpellAuras.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "SpellScript.h"
#include "SpellScriptLoader.h"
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
    constexpr uint32 SPELL_STUCK = 7355;
    constexpr float NUDGE_YARDS = 5.0f;

    // Marks a Stuck cast as Unstuck's. The spell needs no equipped item, so the flag changes nothing else, and it is not one of the flags that make a cast count as triggered (those are not stopped by moving).
    constexpr TriggerCastFlags UNSTUCK_CAST = TRIGGERED_IGNORE_EQUIPPED_ITEM_REQUIREMENT;
    // Added while the character is falling: the core starts no cast that moving would stop during a fall, and this flag makes the cast count as triggered. OnSpellCheckCast refuses the end of such a cast unless the character is still falling.
    constexpr TriggerCastFlags FALLING_CAST = TRIGGERED_DISALLOW_PROC_EVENTS;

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

    // As Player::RepopAtGraveyard.
    GraveyardStruct const* FindGraveyard(Player* player)
    {
        if (Battleground* bg = player->GetBattleground())
            return bg->GetClosestGraveyard(player);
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

    bool IsUnstuckCast(Spell const* spell)
    {
        return spell->GetSpellInfo()->Id == SPELL_STUCK && spell->HasTriggeredCastFlag(UNSTUCK_CAST);
    }

    bool IsCasting(Player* player)
    {
        Spell* spell = player->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        return spell && spell->getState() == SPELL_STATE_PREPARING && IsUnstuckCast(spell);
    }

    // Why the cast did not start, for the player.
    char const* CastProblem(SpellCastResult result)
    {
        switch (result)
        {
            case SPELL_FAILED_MOVING:
                return "Stand still to use Unstuck.";
            case SPELL_FAILED_STUNNED:
            case SPELL_FAILED_CONFUSED:
            case SPELL_FAILED_FLEEING:
            case SPELL_FAILED_PACIFIED:
            case SPELL_FAILED_CHARMED:
                return "You cannot use Unstuck while you are not in control of your character.";
            default:
                return "You cannot use Unstuck right now.";
        }
    }

    // The end of the cast: the character is moved. Everything is checked again, because 10 seconds have passed.
    void Complete(Player* player)
    {
        std::string const refusal = TofuUnstuck::Refusal(player);
        if (!refusal.empty())
        {
            Notify(player, refusal);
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

        std::string const destination = TofuUnstuck::Destination(player);
        std::string const from = std::to_string(player->GetMapId()) + " " + std::to_string(player->GetPositionX()) + " " + std::to_string(player->GetPositionY()) + " " + std::to_string(player->GetPositionZ());

        player->ExitVehicle();
        player->CombatStopWithPets(true);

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

    // In place of the stock effect, for Unstuck's own casts only.
    class spell_tofu_unstuck : public SpellScript
    {
        PrepareSpellScript(spell_tofu_unstuck);

        void HandleStuck(SpellEffIndex effIndex)
        {
            if (IsUnstuckCast(GetSpell()))
                PreventHitDefaultEffect(effIndex);
        }

        // After the cast is finished, so that nothing Complete does can interrupt it.
        void HandleAfterCast()
        {
            if (!IsUnstuckCast(GetSpell()))
                return;
            if (Player* player = GetCaster() ? GetCaster()->ToPlayer() : nullptr)
                Complete(player);
        }

        void Register() override
        {
            OnEffectHit += SpellEffectFn(spell_tofu_unstuck::HandleStuck, EFFECT_0, SPELL_EFFECT_STUCK);
            AfterCast += SpellCastFn(spell_tofu_unstuck::HandleAfterCast);
        }
    };

    class TofuUnstuckSpellScript : public AllSpellScript
    {
    public:
        TofuUnstuckSpellScript() : AllSpellScript("TofuUnstuckSpellScript", { ALLSPELLHOOK_ON_SPELL_CHECK_CAST, ALLSPELLHOOK_ON_CAST_CANCEL }) { }

        void OnSpellCheckCast(Spell* spell, bool strict, SpellCastResult& res) override
        {
            if (spell->GetSpellInfo()->Id != SPELL_STUCK)
                return;
            Player* player = spell->GetCaster() ? spell->GetCaster()->ToPlayer() : nullptr;
            if (!player)
                return;

            // The limits TofuUnstuckGlobalScript takes off the spell stay for a stock cast.
            if (!IsUnstuckCast(spell))
            {
                if (player->IsInCombat())
                    res = SPELL_FAILED_AFFECTING_COMBAT;
                else if (player->IsMounted() || player->GetVehicle())
                    res = SPELL_FAILED_NOT_MOUNTED;
                return;
            }

            // The second check, at the end of the cast.
            if (!strict && spell->HasTriggeredCastFlag(FALLING_CAST) && !player->HasUnitMovementFlag(MOVEMENTFLAG_FALLING_FAR))
            {
                res = SPELL_FAILED_MOVING;
                Notify(player, "You landed, so Unstuck was stopped. It is still ready: stand still to use it.");
            }
        }

        void OnSpellCastCancel(Spell* spell, Unit* caster, SpellInfo const* /*spellInfo*/, bool /*bySelf*/) override
        {
            if (!IsUnstuckCast(spell))
                return;
            if (Player* player = caster ? caster->ToPlayer() : nullptr; player && player->IsInWorld() && !player->GetSession()->PlayerLogout())
                Notify(player, "Unstuck was interrupted. It is still ready.");
        }
    };

    // Changes Stuck in the server's memory at startup, not in any file: it can be cast in combat and while mounted (a stock cast is held to both limits above), and a direct hit stops it, as it stops a Hearthstone.
    class TofuUnstuckGlobalScript : public GlobalScript
    {
    public:
        TofuUnstuckGlobalScript() : GlobalScript("TofuUnstuckGlobalScript", { GLOBALHOOK_ON_LOAD_SPELL_CUSTOM_ATTR }) { }

        void OnLoadSpellCustomAttr(SpellInfo* spell) override
        {
            if (spell->Id != SPELL_STUCK)
                return;
            spell->Attributes &= ~SPELL_ATTR0_NOT_IN_COMBAT_ONLY_PEACEFUL;
            spell->Attributes |= SPELL_ATTR0_ALLOW_WHILE_MOUNTED;
            spell->InterruptFlags |= SPELL_INTERRUPT_FLAG_ABORT_ON_DMG;
        }
    };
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
            if (player->InArena() || player->GetMap()->IsBattleArena())
                return "You cannot come back to life in an arena.";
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
        if (IsCasting(player))
            return;

        uint32 flags = UNSTUCK_CAST;
        if (player->HasUnitMovementFlag(MOVEMENTFLAG_FALLING_FAR))
            flags |= FALLING_CAST;

        // The spell's own 5 minutes do not count here: Unstuck has its own cooldown.
        player->GetSpellHistory()->ResetCooldown(SPELL_STUCK);
        SpellCastResult const result = player->CastSpell(player, SPELL_STUCK, TriggerCastFlags(flags));
        if (result != SPELL_CAST_OK)
            Notify(player, CastProblem(result));
        else if (IsCasting(player))
            Notify(player, "Unstuck: stand still for 10 seconds.");
    }

    void AddScripts()
    {
        RegisterSpellScript(spell_tofu_unstuck);
        new TofuUnstuckSpellScript();
        new TofuUnstuckGlobalScript();
    }
}
