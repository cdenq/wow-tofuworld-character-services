/*
 * mod-tofu-character-services (Tofu Worldview)
 *
 * Services for a player's own characters. Players reach them in the Journal (mod-forever-journal: Server, Character
 * Services), which calls tofu_character_services_api.h; the player command .charorder is the one menu left here.
 * Archivist Ellery Ashby (creature 900042), who used to offer them, is retired: his greeting is database gossip.
 * - Character order: reorder the characters on the account (writes characters.order, which the core's character list
 *   query sorts by). Ported from Souicia/mod-character-order (MIT, see NOTICE), as is .charorder.
 * - Name, race, and faction change: set the core's at-login flag (AT_LOGIN_RENAME, AT_LOGIN_CHANGE_RACE,
 *   AT_LOGIN_CHANGE_FACTION), the same flags .character rename, changerace and changefaction set. The 3.3.5a client
 *   then shows its own screen at the character list, and the core's CharacterHandler does the conversion.
 * - Move to another account: moves the character to the account whose name the player types (characters.account, as the
 *   GM command .character changeaccount does). The player is sent to the character screen at once, and the move is
 *   written in the logout hook, after the core's logout save.
 * - Unstuck (tofu_unstuck.cpp).
 * - Leave combat: ends the player's combat state outside instances when nothing alive is attacking nearby, once every
 *   LeaveCombat.Cooldown seconds.
 * - Refresh all cooldowns: clears every spell and item cooldown of the player and the active pet, out of combat and only
 *   in the zones of ResetCooldowns.Zones (the capital cities and GM Island). Never a group bot's.
 * - Character shelf: keeps at most 9 characters on the account's character list and the rest on a shelf, with swaps
 *   (tofu_character_shelf.cpp; needs core patch 0007).
 * - Talent sets: talents, glyphs, action bars, and hunter pet talents, loaded into the active spec with guards against
 *   carrying anything over from the tree being left (tofu_talent_sets.cpp).
 * - Other modules' player commands: AoE loot (.aoeloot, mod-aoe-loot), XP rate (.xp, mod-individual-xp), and the
 *   per-character Realm First opt-out (.realmfirst optout, Tofu fork of mod-realm-first-titles). Each runs the real
 *   command for the player through ChatHandler::ParseCommands, exactly as if it were typed, so every check, permission,
 *   lock, and reply of those modules applies unchanged and this module does not link against them. The state of
 *   autonomous alts (mod-autonomous-altbots) is read with SELECTs only, and AoE loot and Realm First from the player
 *   settings those modules keep (mod-aoe-loot needs the Tofu fork for that).
 *
 * Bots never get these services: every playerbot session is headless (no socket), so WorldSession::IsHeadless()
 * identifies them without depending on mod-playerbots.
 */

#include "AccountMgr.h"
#include "AuctionHouseMgr.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "Config.h"
#include "CharacterPackets.h"
#include "DataMap.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "Player.h"
#include "SpellHistory.h"
#include "ScriptMgr.h"
#include "ScriptedGossip.h"
#include "StringConvert.h"
#include "Tokenize.h"
#include "World.h"
#include "WorldConfig.h"
#include "WorldSession.h"
#include "tofu_character_services_api.h"
#include "tofu_character_shelf.h"
#include "tofu_talent_sets.h"
#include "tofu_unstuck.h"

#if __has_include("JournalTofuIsland.h")
#include "JournalTofuIsland.h"
#define TOFU_HAS_JOURNAL_ISLAND
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace Acore::ChatCommands;

namespace
{
    // npc_text of the .charorder menu (this module's SQL; registry: npc_text 900019).
    constexpr uint32 NPC_TEXT_ORDER = 900019;

    // mod-autonomous-altbots stores each character's on/off choice in this player setting (read only here).
    constexpr char AUTOALT_SETTING_SOURCE[] = "mod_autonomous_altbots";

    // The Tofu realm-first fork stores the character's opt-out in this player setting (1 = opted out; read only here).
    constexpr char REALM_FIRST_SETTING_SOURCE[] = "mod-realm-first-titles";
    constexpr uint8 REALM_FIRST_SETTING_INDEX = 0;
    // The Tofu mod-aoe-loot fork stores the character's .aoeloot choice in this player setting (1 = off; read only here).
    constexpr char AOE_LOOT_SETTING_SOURCE[] = "mod-aoe-loot";
    constexpr uint8 AOE_LOOT_SETTING_INDEX = 0;
    // The Tofu mod-auto-gather fork (.nodetrack) and mod-tofu-node-glow (.nodeglow) store what the character turned off as bits in index 0 of these player settings (0 = everything on; read only here).
    constexpr char TRACK_SETTING_SOURCE[] = "mod-auto-gather";
    constexpr char GLOW_SETTING_SOURCE[] = "mod-tofu-node-glow";
    constexpr uint8 NODE_SETTING_INDEX = 0;
    // Player setting that remembers what was paid for the pending change, so a cancel refunds exactly that.
    constexpr char SETTING_SOURCE[] = "mod-tofu-character-services";
    constexpr uint32 SETTING_PAID = 0;
    // Unix time Leave combat is ready again (1 and 2 are the talent sets, 3 is Unstuck).
    constexpr uint32 SETTING_CHANGE = 5; // the at-login flag of a paid change until the login after it is finished, for the Journal's achievements
    constexpr uint32 SETTING_LEAVE_READY_AT = 4;

    constexpr float XP_RATE_MIN = 1.0f;
    constexpr float XP_RATE_MAX = 20.0f;

    constexpr std::size_t ACCOUNT_NAME_MAX_LENGTH = 32;

    // Gossip senders and actions of the .charorder menu (the upstream values).
    constexpr uint32 CHARACTER_ORDER_SENDER_SELECT = 0x434F0001;
    constexpr uint32 CHARACTER_ORDER_SENDER_SELECTED = 0x434F0002;
    constexpr uint32 CHARACTER_ORDER_SENDER_NAVIGATION = 0x434F0003;
    constexpr uint32 CHARACTER_ORDER_SENDER_MOVE_UP = 0x434F0004;
    constexpr uint32 CHARACTER_ORDER_SENDER_MOVE_DOWN = 0x434F0005;
    constexpr uint32 CHARACTER_ORDER_SENDER_MOVE_TOP = 0x434F0006;
    constexpr uint32 CHARACTER_ORDER_SENDER_MOVE_BOTTOM = 0x434F0007;

    constexpr uint32 CHARACTER_ORDER_ACTION_BACK = 1;
    constexpr uint32 CHARACTER_ORDER_ACTION_MOVE_UP = 2;
    constexpr uint32 CHARACTER_ORDER_ACTION_MOVE_DOWN = 3;
    constexpr uint32 CHARACTER_ORDER_ACTION_MOVE_TOP = 4;
    constexpr uint32 CHARACTER_ORDER_ACTION_MOVE_BOTTOM = 5;

    constexpr uint32 PENDING_MASK = AT_LOGIN_RENAME | AT_LOGIN_CHANGE_RACE | AT_LOGIN_CHANGE_FACTION;

    // Stormwind City, Ironforge, Darnassus, The Exodar, Orgrimmar, Thunder Bluff, Undercity, Silvermoon City, Shattrath City, Dalaran, and GM Island (AreaTable.dbc zones).
    constexpr char RESET_ZONES[] = "1519 1537 1657 3557 1637 1638 1497 3487 3703 4395 876";

    struct ModuleConfig
    {
        bool enable = false;
        bool command = true;
        uint32 renameCost = 0;
        uint32 raceCost = 0;
        uint32 factionCost = 0;
        bool leaveCombat = true;
        float leaveCombatRange = 50.0f;
        uint32 leaveCombatCooldown = 600;
        bool autoAlt = false;
        bool aoeLoot = false;
        bool xp = false;
        bool realmFirst = false;
        bool nodeTracking = false;
        bool nodeGlow = false;
        bool resetCooldowns = false;
        uint32 resetCooldownsCost = 0;
        std::unordered_set<uint32> resetCooldownsZones;
        bool migrate = false;
        std::string migrateExcludedPrefix = "RND";
    };

    ModuleConfig g_Config;

    // Characters on their way to another account (character GUID counter -> destination account id). Written when the
    // player confirms, read and erased by the logout hook, which does the move after the core's logout save.
    std::mutex g_MigrateMutex;
    std::unordered_map<uint32, uint32> g_PendingMigrations;

    void LoadConfig()
    {
        g_Config.enable = sConfigMgr->GetOption<bool>("TofuCharServices.Enable", false);
        g_Config.command = sConfigMgr->GetOption<bool>("TofuCharServices.OrderCommand", true);
        g_Config.renameCost = sConfigMgr->GetOption<uint32>("TofuCharServices.RenameCost", 0);
        g_Config.raceCost = sConfigMgr->GetOption<uint32>("TofuCharServices.RaceChangeCost", 0);
        g_Config.factionCost = sConfigMgr->GetOption<uint32>("TofuCharServices.FactionChangeCost", 0);
        g_Config.leaveCombat = sConfigMgr->GetOption<bool>("TofuCharServices.LeaveCombat.Enable", true);
        g_Config.leaveCombatRange = sConfigMgr->GetOption<float>("TofuCharServices.LeaveCombat.Range", 50.0f);
        g_Config.leaveCombatCooldown = sConfigMgr->GetOption<uint32>("TofuCharServices.LeaveCombat.Cooldown", 600);
        g_Config.autoAlt = sConfigMgr->GetOption<bool>("TofuCharServices.AutoAlt.Enable", false);
        g_Config.aoeLoot = sConfigMgr->GetOption<bool>("TofuCharServices.AoeLoot.Enable", false);
        g_Config.xp = sConfigMgr->GetOption<bool>("TofuCharServices.Xp.Enable", false);
        g_Config.realmFirst = sConfigMgr->GetOption<bool>("TofuCharServices.RealmFirst.Enable", false);
        g_Config.nodeTracking = sConfigMgr->GetOption<bool>("TofuCharServices.NodeTracking.Enable", false);
        g_Config.nodeGlow = sConfigMgr->GetOption<bool>("TofuCharServices.NodeGlow.Enable", false);
        g_Config.resetCooldowns = sConfigMgr->GetOption<bool>("TofuCharServices.ResetCooldowns.Enable", false);
        g_Config.resetCooldownsCost = sConfigMgr->GetOption<uint32>("TofuCharServices.ResetCooldowns.Cost", 0);
        g_Config.resetCooldownsZones.clear();
        std::string const zones = sConfigMgr->GetOption<std::string>("TofuCharServices.ResetCooldowns.Zones", RESET_ZONES);
        for (std::string_view token : Acore::Tokenize(zones, ' ', false))
        {
            if (Optional<uint32> zone = Acore::StringTo<uint32>(token))
                g_Config.resetCooldownsZones.insert(*zone);
            else
                LOG_ERROR("module", "mod-tofu-character-services: TofuCharServices.ResetCooldowns.Zones has '{}', which is not a number; it is ignored.", token);
        }
        g_Config.migrate = sConfigMgr->GetOption<bool>("TofuCharServices.Migrate.Enable", false);
        g_Config.migrateExcludedPrefix = sConfigMgr->GetOption<std::string>("TofuCharServices.Migrate.ExcludedAccountPrefix", "RND");
        TofuUnstuck::LoadConfig();
        TofuTalentSets::LoadConfig();
        TofuCharacterShelf::LoadConfig();
    }

    void Notify(Player* player, std::string const& text)
    {
        ChatHandler handler(player->GetSession());
        handler.SendNotification(text);
        handler.SendSysMessage(text);
    }

    std::string MoneyText(uint32 copper)
    {
        uint32 gold = copper / 10000;
        uint32 silver = (copper % 10000) / 100;
        uint32 rest = copper % 100;
        std::string text;
        if (gold)
            text += std::to_string(gold) + "g ";
        if (silver)
            text += std::to_string(silver) + "s ";
        if (rest || text.empty())
            text += std::to_string(rest) + "c ";
        text.pop_back();
        return text;
    }

    // ---------------------------------------------------------------------------------------------------------
    // Character order (ported from Souicia/mod-character-order 2270973)
    // ---------------------------------------------------------------------------------------------------------

    struct CharacterOrderEntry
    {
        uint32 Guid;
        std::string Name;
        uint8 Level;
        uint8 Race;
        uint8 Class;
    };

    char const* GetRaceName(uint8 race)
    {
        switch (race)
        {
            case 1:  return "Human";
            case 2:  return "Orc";
            case 3:  return "Dwarf";
            case 4:  return "Night Elf";
            case 5:  return "Undead";
            case 6:  return "Tauren";
            case 7:  return "Gnome";
            case 8:  return "Troll";
            case 10: return "Blood Elf";
            case 11: return "Draenei";
            default: return "Unknown Race";
        }
    }

    char const* GetClassName(uint8 playerClass)
    {
        switch (playerClass)
        {
            case 1:  return "Warrior";
            case 2:  return "Paladin";
            case 3:  return "Hunter";
            case 4:  return "Rogue";
            case 5:  return "Priest";
            case 6:  return "Death Knight";
            case 7:  return "Shaman";
            case 8:  return "Mage";
            case 9:  return "Warlock";
            case 11: return "Druid";
            default: return "Unknown Class";
        }
    }

    // Class colors darkened so they stay readable on the gossip window's parchment (stock priest white and rogue
    // yellow are not).
    char const* GetClassColor(uint8 playerClass)
    {
        switch (playerClass)
        {
            case 1:  return "7A5230";
            case 2:  return "B0406F";
            case 3:  return "4F6E1F";
            case 4:  return "7D6E00";
            case 5:  return "5A5A5A";
            case 6:  return "A01A30";
            case 7:  return "0058B0";
            case 8:  return "1A6E91";
            case 9:  return "5E4396";
            case 11: return "B35300";
            default: return "000000";
        }
    }

    std::vector<CharacterOrderEntry> LoadAccountCharacters(Player* player)
    {
        std::vector<CharacterOrderEntry> characters;

        if (!player || !player->GetSession())
            return characters;

        uint32 accountId = player->GetSession()->GetAccountId();

        QueryResult result = CharacterDatabase.Query(
            "SELECT guid, name, level, race, class "
            "FROM characters "
            "WHERE account = {} "
            "AND deleteInfos_Name IS NULL "
            "ORDER BY COALESCE(`order`, guid), guid",
            accountId);

        if (!result)
            return characters;

        do
        {
            Field* fields = result->Fetch();

            CharacterOrderEntry entry;
            entry.Guid = fields[0].Get<uint32>();
            entry.Name = fields[1].Get<std::string>();
            entry.Level = fields[2].Get<uint8>();
            entry.Race = fields[3].Get<uint8>();
            entry.Class = fields[4].Get<uint8>();

            characters.push_back(entry);
        }
        while (result->NextRow());

        return characters;
    }

    void SaveCharacterOrder(Player* player, std::vector<CharacterOrderEntry> const& characters)
    {
        if (!player || !player->GetSession() || characters.empty())
            return;

        uint32 accountId = player->GetSession()->GetAccountId();

        CharacterDatabaseTransaction transaction = CharacterDatabase.BeginTransaction();

        for (std::size_t index = 0; index < characters.size(); ++index)
        {
            transaction->Append(
                "UPDATE characters "
                "SET `order` = {} "
                "WHERE guid = {} "
                "AND account = {} "
                "AND deleteInfos_Name IS NULL",
                static_cast<uint32>(index + 1),
                characters[index].Guid,
                accountId);
        }

        CharacterDatabase.DirectCommitTransaction(transaction);
    }

    std::string BuildCharacterText(CharacterOrderEntry const& entry, std::size_t position)
    {
        return std::to_string(position) + ". |cff" + GetClassColor(entry.Class) + entry.Name + "|r - Level " +
            std::to_string(entry.Level) + " " + GetRaceName(entry.Race) + " |cff" + GetClassColor(entry.Class) +
            GetClassName(entry.Class) + "|r";
    }

    void ShowCharacterList(Player* player)
    {
        if (!player)
            return;

        ClearGossipMenuFor(player);

        std::vector<CharacterOrderEntry> characters = LoadAccountCharacters(player);

        if (characters.empty())
        {
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, "No characters were found on this account.", CHARACTER_ORDER_SENDER_NAVIGATION, CHARACTER_ORDER_ACTION_BACK);
        }
        else
        {
            // The core aborts on a gossip menu of more than 32 options, and an account can hold more characters than that. The Journal's page lists them all.
            for (std::size_t index = 0; index < std::min<std::size_t>(characters.size(), GOSSIP_MAX_MENU_ITEMS); ++index)
            {
                CharacterOrderEntry const& entry = characters[index];
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, BuildCharacterText(entry, index + 1), CHARACTER_ORDER_SENDER_SELECT, entry.Guid);
            }
        }

        SendGossipMenuFor(player, NPC_TEXT_ORDER, player->GetGUID());
    }

    void ShowSelectedCharacter(Player* player, uint32 selectedGuid)
    {
        if (!player)
            return;

        // Refetch on every selection instead of trusting the gossip action.
        std::vector<CharacterOrderEntry> characters = LoadAccountCharacters(player);

        auto selected = std::find_if(characters.begin(), characters.end(),
            [selectedGuid](CharacterOrderEntry const& entry) { return entry.Guid == selectedGuid; });

        // Invalid or forged GUID: return safely to the authenticated account's character list.
        if (selected == characters.end())
        {
            ShowCharacterList(player);
            return;
        }

        std::size_t position = static_cast<std::size_t>(std::distance(characters.begin(), selected)) + 1;

        ClearGossipMenuFor(player);

        std::string information = "|cff" + std::string(GetClassColor(selected->Class)) + selected->Name + "|r - Level " +
            std::to_string(selected->Level) + " " + GetRaceName(selected->Race) + " " + GetClassName(selected->Class) +
            " - Position " + std::to_string(position) + " of " + std::to_string(characters.size());

        AddGossipItemFor(player, GOSSIP_ICON_CHAT, information, CHARACTER_ORDER_SENDER_SELECTED, selected->Guid);

        if (position > 1)
            AddGossipItemFor(player, GOSSIP_ICON_DOT, "Move up.", CHARACTER_ORDER_SENDER_MOVE_UP, selected->Guid);

        if (position < characters.size())
            AddGossipItemFor(player, GOSSIP_ICON_DOT, "Move down.", CHARACTER_ORDER_SENDER_MOVE_DOWN, selected->Guid);

        if (position > 1)
            AddGossipItemFor(player, GOSSIP_ICON_INTERACT_1, "Move to top.", CHARACTER_ORDER_SENDER_MOVE_TOP, selected->Guid);

        if (position < characters.size())
            AddGossipItemFor(player, GOSSIP_ICON_INTERACT_1, "Move to bottom.", CHARACTER_ORDER_SENDER_MOVE_BOTTOM, selected->Guid);

        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Return to character list", CHARACTER_ORDER_SENDER_NAVIGATION, CHARACTER_ORDER_ACTION_BACK);

        SendGossipMenuFor(player, NPC_TEXT_ORDER, player->GetGUID());
    }

    // Moves the character at index within the first count characters; true when the order changed.
    bool Reorder(std::vector<CharacterOrderEntry>& characters, std::size_t index, uint32 movement, std::size_t count)
    {
        if (index >= count)
            return false;
        auto const first = characters.begin();
        switch (movement)
        {
            case CHARACTER_ORDER_ACTION_MOVE_UP:
                if (index == 0)
                    return false;
                std::swap(characters[index], characters[index - 1]);
                return true;
            case CHARACTER_ORDER_ACTION_MOVE_DOWN:
                if (index + 1 >= count)
                    return false;
                std::swap(characters[index], characters[index + 1]);
                return true;
            case CHARACTER_ORDER_ACTION_MOVE_TOP:
                if (index == 0)
                    return false;
                std::rotate(first, first + index, first + index + 1);
                return true;
            case CHARACTER_ORDER_ACTION_MOVE_BOTTOM:
                if (index + 1 >= count)
                    return false;
                std::rotate(first + index, first + index + 1, first + count);
                return true;
            default:
                return false;
        }
    }

    void MoveCharacter(Player* player, uint32 selectedGuid, uint32 movement)
    {
        if (!player || !player->GetSession())
            return;

        // Refetch before every movement. Never trust the gossip GUID.
        std::vector<CharacterOrderEntry> characters = LoadAccountCharacters(player);

        auto selected = std::find_if(characters.begin(), characters.end(),
            [selectedGuid](CharacterOrderEntry const& entry) { return entry.Guid == selectedGuid; });

        // The GUID is invalid or does not belong to this account.
        if (selected == characters.end())
        {
            ShowCharacterList(player);
            return;
        }

        std::size_t index = static_cast<std::size_t>(std::distance(characters.begin(), selected));

        if (Reorder(characters, index, movement, characters.size()))
            SaveCharacterOrder(player, characters);

        // Stay on the selected character and display its new position.
        ShowSelectedCharacter(player, selectedGuid);
    }

    // Returns true when the sender belongs to the character order menu.
    bool HandleOrderSelect(Player* player, uint32 sender, uint32 action)
    {
        switch (sender)
        {
            case CHARACTER_ORDER_SENDER_SELECT:
            case CHARACTER_ORDER_SENDER_SELECTED:
                ShowSelectedCharacter(player, action);
                return true;
            case CHARACTER_ORDER_SENDER_MOVE_UP:
                MoveCharacter(player, action, CHARACTER_ORDER_ACTION_MOVE_UP);
                return true;
            case CHARACTER_ORDER_SENDER_MOVE_DOWN:
                MoveCharacter(player, action, CHARACTER_ORDER_ACTION_MOVE_DOWN);
                return true;
            case CHARACTER_ORDER_SENDER_MOVE_TOP:
                MoveCharacter(player, action, CHARACTER_ORDER_ACTION_MOVE_TOP);
                return true;
            case CHARACTER_ORDER_SENDER_MOVE_BOTTOM:
                MoveCharacter(player, action, CHARACTER_ORDER_ACTION_MOVE_BOTTOM);
                return true;
            case CHARACTER_ORDER_SENDER_NAVIGATION:
                if (action == CHARACTER_ORDER_ACTION_BACK)
                    ShowCharacterList(player);
                return true;
            default:
                return false;
        }
    }

    // The Journal's arrows: the listed characters move among themselves, and shelved ones keep their place after them.
    void MoveListed(Player* player, uint32 guid, uint32 movement)
    {
        std::vector<CharacterOrderEntry> characters = LoadAccountCharacters(player);
        auto const middle = std::stable_partition(characters.begin(), characters.end(), [](CharacterOrderEntry const& entry) { return !TofuCharacterShelf::OnShelf(entry.Guid); });
        auto const selected = std::find_if(characters.begin(), middle, [guid](CharacterOrderEntry const& entry) { return entry.Guid == guid; });
        if (selected == middle)
        {
            Notify(player, "That character is not on your character list.");
            return;
        }
        if (Reorder(characters, std::size_t(selected - characters.begin()), movement, std::size_t(middle - characters.begin())))
            SaveCharacterOrder(player, characters);
    }

    // ---------------------------------------------------------------------------------------------------------
    // Name, race, and faction change
    // ---------------------------------------------------------------------------------------------------------

    struct ServiceInfo
    {
        AtLoginFlags flag;
        char const* name;
        uint32 cost;
    };

    ServiceInfo GetService(AtLoginFlags flag)
    {
        switch (flag)
        {
            case AT_LOGIN_RENAME:       return { AT_LOGIN_RENAME, "name change", g_Config.renameCost };
            case AT_LOGIN_CHANGE_RACE:  return { AT_LOGIN_CHANGE_RACE, "race change", g_Config.raceCost };
            default:                    return { AT_LOGIN_CHANGE_FACTION, "faction change", g_Config.factionCost };
        }
    }

    bool HasPendingChange(Player* player)
    {
        return player->HasAtLoginFlag(AtLoginFlags(PENDING_MASK));
    }

    // Same refusals as the core's faction change (CharacterHandler::HandleCharFactionOrRaceChangeCallback): mail in
    // the mailbox, or an auction the character owns or bids on. This server allows cross-faction guilds and arena
    // teams, so those are not checked here; the core still checks them at the character screen.
    bool HasFactionChangeBlocker(Player* player, std::string& reason)
    {
        if (CharacterCacheEntry const* cache = sCharacterCache->GetCharacterCacheByGuid(player->GetGUID()))
        {
            if (cache->MailCount)
            {
                reason = "Empty your mailbox first: a character with mail cannot change faction.";
                return true;
            }
        }

        for (AuctionHouseId house : { AuctionHouseId::Alliance, AuctionHouseId::Horde, AuctionHouseId::Neutral })
        {
            AuctionHouseObject* auctionHouse = sAuctionMgr->GetAuctionsMapByHouseId(house);
            if (!auctionHouse)
                continue;

            for (auto const& [auctionId, auction] : auctionHouse->GetAuctions())
            {
                if (auction && (auction->owner == player->GetGUID() || auction->bidder == player->GetGUID()))
                {
                    reason = "Finish or cancel your auctions and bids first: a character with auctions cannot change faction.";
                    return true;
                }
            }
        }

        return false;
    }

    // Common refusals for name, race, and faction change. Returns true and sets reason when the player may not.
    bool IsRefused(Player* player, std::string& reason)
    {
        if (!g_Config.enable)
        {
            reason = "Character services are closed.";
            return true;
        }
        if (player->GetSession()->IsHeadless())
        {
            reason = "Bots cannot use character services.";
            return true;
        }
        if (player->IsInCombat())
        {
            reason = "You cannot do that while in combat.";
            return true;
        }
        if (player->InBattleground() || player->InArena())
        {
            reason = "You cannot do that in a battleground or arena.";
            return true;
        }
        if (HasPendingChange(player))
        {
            reason = "You already have a change waiting. Cancel it first, or log out to finish it.";
            return true;
        }
        return false;
    }

    void BuyService(Player* player, AtLoginFlags flag)
    {
        ServiceInfo const service = GetService(flag);

        std::string reason;
        if (IsRefused(player, reason) || (service.flag == AT_LOGIN_CHANGE_FACTION && HasFactionChangeBlocker(player, reason)))
        {
            Notify(player, reason);
            return;
        }

        if (service.cost && !player->HasEnoughMoney(service.cost))
        {
            Notify(player, "You need " + MoneyText(service.cost) + " for a " + service.name + ".");
            return;
        }

        if (service.cost)
            player->ModifyMoney(-int32(service.cost));

        player->UpdatePlayerSetting(SETTING_SOURCE, SETTING_PAID, service.cost);
        player->UpdatePlayerSetting(SETTING_SOURCE, SETTING_CHANGE, uint32(service.flag));
        player->SetAtLoginFlag(service.flag);
        // Save now so the flag, the payment, and the refund record cannot be lost to a crash before logout.
        player->SaveToDB(false, false);

        LOG_INFO("module", "mod-tofu-character-services: {} (guid {}, account {}) bought a {} for {} copper.", player->GetName(), player->GetGUID().GetCounter(), player->GetSession()->GetAccountId(), service.name, service.cost);
        Notify(player, std::string("Your ") + service.name + " is ready. Log out to the character screen to finish it.");
    }

    void CancelService(Player* player)
    {

        if (!HasPendingChange(player))
        {
            Notify(player, "You have no change waiting.");
            return;
        }

        uint32 const refund = player->GetPlayerSetting(SETTING_SOURCE, SETTING_PAID).value;

        player->RemoveAtLoginFlag(AtLoginFlags(PENDING_MASK), true);
        player->UpdatePlayerSetting(SETTING_SOURCE, SETTING_PAID, 0);
        player->UpdatePlayerSetting(SETTING_SOURCE, SETTING_CHANGE, 0);
        if (refund)
            player->ModifyMoney(int32(refund));
        player->SaveToDB(false, false);

        LOG_INFO("module", "mod-tofu-character-services: {} (guid {}) cancelled a pending change; refunded {} copper.", player->GetName(), player->GetGUID().GetCounter(), refund);
        Notify(player, refund ? "Your change is cancelled and " + MoneyText(refund) + " was refunded." : std::string("Your change is cancelled."));
    }

    // At login: a paid change whose at-login flag is gone was finished on the character screen. An altbot logs in without that screen, so its flag is still there and nothing happens.
    void ReportFinishedChange(Player* player)
    {
        uint32 const flag = player->GetPlayerSetting(SETTING_SOURCE, SETTING_CHANGE).value;
        if (!flag || player->HasAtLoginFlag(AtLoginFlags(flag)))
            return;
        player->UpdatePlayerSetting(SETTING_SOURCE, SETTING_CHANGE, 0);
#ifdef TOFU_HAS_JOURNAL_ISLAND
        Journal::Island::OnIdentityChanged(player, flag == AT_LOGIN_RENAME ? Journal::Island::Identity::NAME : flag == AT_LOGIN_CHANGE_RACE ? Journal::Island::Identity::RACE : Journal::Island::Identity::FACTION);
#endif
    }

    // ---------------------------------------------------------------------------------------------------------
    // Leave combat
    // ---------------------------------------------------------------------------------------------------------

    uint32 LeaveCombatLeft(Player* player)
    {
        uint32 const readyAt = player->GetPlayerSetting(SETTING_SOURCE, SETTING_LEAVE_READY_AT).value;
        uint32 const now = uint32(GameTime::GetGameTime().count());
        return readyAt > now ? std::min(readyAt - now, g_Config.leaveCombatCooldown) : 0;
    }

    // Why the player cannot leave combat now (the cooldown is not a reason), or empty.
    std::string LeaveCombatRefusal(Player* player)
    {
        if (!player->IsInCombat())
            return "You are not in combat.";
        if (player->GetMap()->Instanceable())
            return "You cannot leave combat inside a dungeon, raid, battleground, or arena.";
        for (Unit* attacker : player->getAttackers())
            if (attacker && attacker->IsAlive() && attacker->IsWithinDistInMap(player, g_Config.leaveCombatRange))
                return "Something is still attacking you.";
        return "";
    }

    void LeaveCombat(Player* player)
    {
        if (!g_Config.leaveCombat)
        {
            Notify(player, "That service is closed.");
            return;
        }
        std::string const refusal = LeaveCombatRefusal(player);
        if (!refusal.empty())
        {
            Notify(player, refusal);
            return;
        }
        if (uint32 const left = LeaveCombatLeft(player))
        {
            Notify(player, "Leave Combat is ready again in " + std::to_string((left + 59) / 60) + " min.");
            return;
        }

        player->CombatStopWithPets(true);
        player->UpdatePlayerSetting(SETTING_SOURCE, SETTING_LEAVE_READY_AT, uint32(GameTime::GetGameTime().count()) + g_Config.leaveCombatCooldown);
        Notify(player, "You are no longer in combat.");
    }

    // ---------------------------------------------------------------------------------------------------------
    // Refresh all cooldowns
    // ---------------------------------------------------------------------------------------------------------

    // Why the player cannot refresh cooldowns now, or empty.
    std::string ResetCooldownsRefusal(Player* player)
    {
        if (player->IsInCombat())
            return "You cannot refresh your cooldowns while in combat.";
        if (player->GetMap()->Instanceable())
            return "You cannot refresh your cooldowns inside a dungeon, raid, battleground, or arena.";
        if (!g_Config.resetCooldownsZones.contains(player->GetZoneId()))
            return "You can only refresh your cooldowns in a capital city or on GM Island.";
        return "";
    }

    void ResetCooldowns(Player* player)
    {
        if (!g_Config.resetCooldowns)
        {
            Notify(player, "That service is closed.");
            return;
        }
        std::string const refusal = ResetCooldownsRefusal(player);
        if (!refusal.empty())
        {
            Notify(player, refusal);
            return;
        }

        uint32 const cost = g_Config.resetCooldownsCost;
        if (cost && !player->HasEnoughMoney(cost))
        {
            Notify(player, "You need " + MoneyText(cost) + " to refresh your cooldowns.");
            return;
        }
        if (cost)
            player->ModifyMoney(-int32(cost));

        // Every spell and item cooldown (Hearthstone, trinkets, and potions included); the client is told each one is clear.
        player->GetSpellHistory()->ResetAllCooldowns();

        // The active pet's cooldowns, the same way Player::RemoveArenaSpellCooldowns(true) clears them.
        if (Pet* pet = player->GetPet())
            pet->GetSpellHistory()->ResetAllCooldowns();

        LOG_INFO("module", "mod-tofu-character-services: {} (guid {}) refreshed all cooldowns for {} copper.", player->GetName(), player->GetGUID().GetCounter(), cost);
        Notify(player, "Your cooldowns are refreshed.");
    }

    // ---------------------------------------------------------------------------------------------------------
    // Other modules' player commands
    // ---------------------------------------------------------------------------------------------------------

    // AoE loot is on unless the character turned it off (mod-aoe-loot's own default with no row).
    bool AoeLootOn(Player* player)
    {
        return player->GetPlayerSetting(AOE_LOOT_SETTING_SOURCE, AOE_LOOT_SETTING_INDEX).value == 0;
    }

    // Eligible for Realm Firsts unless the character opted out.
    bool RealmFirstEligible(Player* player)
    {
        return player->GetPlayerSetting(REALM_FIRST_SETTING_SOURCE, REALM_FIRST_SETTING_INDEX).value == 0;
    }

    // One kind of node in Node Tracking or Node Glow.
    struct NodeKind
    {
        char const* name; // the action's value and the command's word
        char const* key; // the Overview row
        uint32 offBit;
    };
    constexpr NodeKind TRACK_KINDS[] = { { "herbs", "trackHerbs", 0x1 }, { "ore", "trackOre", 0x2 }, { "fish", "trackFish", 0x4 } };
    constexpr NodeKind GLOW_KINDS[] = { { "herbs", "glowHerbs", 0x1 }, { "ore", "glowOre", 0x2 }, { "quest", "glowQuest", 0x4 } };
    constexpr uint32 SPELL_FIND_FISH = 43308;

    bool ConfOn(char const* key, bool fallback)
    {
        return sConfigMgr->GetOption<bool>(key, fallback, false);
    }

    // Why this character gets nothing from a kind whatever it picks, or empty. The other modules' own rules, so change them together.
    std::string NodeRefusal(Player* player, bool glow, std::string_view kind)
    {
        bool const herbs = kind == "herbs";
        bool offered = false;
        if (glow)
            offered = kind == "quest" ? ConfOn("NodeGlow.Herbs", false) || ConfOn("NodeGlow.Ore", false) : ConfOn(herbs ? "NodeGlow.Herbs" : "NodeGlow.Ore", false);
        else
            offered = ConfOn("AutoGather.Enable", true) && ConfOn("AutoGather.AutoTrack", true) && (kind != "fish" || ConfOn("AutoGather.TrackFishing", false));
        if (!offered)
            return "Not offered on this server right now.";

        if (kind == "quest")
            return "";
        if (kind != "fish")
            return player->GetSkillValue(herbs ? SKILL_HERBALISM : SKILL_MINING) > 0 ? "" : herbs ? "You need Herbalism." : "You need Mining.";
        if (!player->GetSkillValue(SKILL_FISHING))
            return "You need Fishing, and Find Fish from the Weather-Beaten Journal.";
        return player->HasSpell(SPELL_FIND_FISH) ? "" : "You need Find Fish, which the Weather-Beaten Journal teaches.";
    }

    // Runs a player command exactly as if the player had typed it (".xp set 2" and so on). The command's own module
    // checks permissions and replies in the player's chat. True when the command ran and did not refuse.
    bool RunCommand(Player* player, std::string const& command)
    {
        ChatHandler handler(player->GetSession());
        if (!handler.ParseCommands(command))
        {
            Notify(player, "That command is not available on this server right now.");
            return false;
        }
        return !handler.HasSentErrorMessage();
    }

    // Character settings are stored as space-separated values; returns the value at index, or 0.
    uint32 SettingValue(std::string const& data, uint32 index)
    {
        std::istringstream stream(data);
        std::string token;
        for (uint32 i = 0; stream >> token; ++i)
            if (i == index)
                return uint32(std::strtoul(token.c_str(), nullptr, 10));
        return 0;
    }

    // The rate this module last set for the player since login. mod-individual-xp keeps the live rate in memory only and
    // writes it to individualxp at logout, so the table alone would show the rate at login.
    struct PickedXpRate : public DataMap::Base
    {
        float rate = 0.0f;
    };
    constexpr char XP_RATE_KEY[] = "TofuCharServicesXpRate";

    // mod-challenge-modes keeps its challenges as player settings. These make a challenge character, which cannot pause its experience; Progression (10) does not. The Long Road alone also locks the rate (mod-individual-xp, IndividualXp.Tofu.OneRateIndex).
    constexpr char CHALLENGE_SETTING_SOURCE[] = "mod-challenge-modes";
    constexpr uint8 ONE_RATE_SETTING_INDEX = 9;
    constexpr std::pair<uint8, char const*> CHALLENGES[] = { { 0, "Hardcore" }, { 2, "Self-Made" }, { 3, "Threadbare" }, { 6, "Wayfarer" }, { ONE_RATE_SETTING_INDEX, "The Long Road" }, { 14, "Exiled" } };

    bool OnChallenge(Player* player, uint8 index)
    {
        return player->GetPlayerSetting(CHALLENGE_SETTING_SOURCE, index).value != 0;
    }

    // Died on Hardcore: Hardcore (0) is still on and the dead flag (8) is set. mod-challenge-modes calls it Oathfallen.
    constexpr uint8 HARDCORE_SETTING_INDEX = 0;
    constexpr uint8 HARDCORE_DEAD_SETTING_INDEX = 8;

    bool IsFallen(Player* player)
    {
        return OnChallenge(player, HARDCORE_SETTING_INDEX) && OnChallenge(player, HARDCORE_DEAD_SETTING_INDEX);
    }

    bool XpPaused(Player* player)
    {
        return player->HasPlayerFlag(PLAYER_FLAGS_NO_XP_GAIN);
    }

    // Why the rate cannot be changed now, or empty.
    std::string XpRateRefusal(Player* player)
    {
        if (OnChallenge(player, ONE_RATE_SETTING_INDEX))
            // Still on at level 80: Progression is on too (mod-challenge-modes), which ends when the final raid is beaten.
            return std::string("Turned off by The Long Road challenge, which keeps you at 1x ") + (player->GetLevel() >= 80 ? "until you beat the final raid." : "until level 80 (with Progression, until you beat the final raid).");
        if (XpPaused(player))
            return "Your experience is paused. Resume it to change the rate.";
        return "";
    }

    // Why experience cannot be paused, or empty. Resuming is never refused: a character paused before it took a challenge would be stuck at its level.
    std::string XpPauseRefusal(Player* player)
    {
        if (XpPaused(player))
            return "";
        std::string names;
        uint32 count = 0;
        for (auto const& [index, name] : CHALLENGES)
        {
            if (!OnChallenge(player, index))
                continue;
            names += (count++ ? ", " : "") + std::string(name);
        }
        if (!count)
            return "";
        return "Challenge characters cannot pause experience. Your " + std::string(count > 1 ? "challenges: " : "challenge: ") + names + ".";
    }

    // Pauses or resumes experience as the stock Experience Eliminators do: the same flag and the same cost (ToggleXP.Cost).
    void PauseXp(Player* player, bool pause)
    {
        if (pause == XpPaused(player))
            return;
        std::string const refusal = pause ? XpPauseRefusal(player) : "";
        if (!refusal.empty())
        {
            Notify(player, refusal);
            return;
        }
        uint32 const cost = sWorld->getIntConfig(CONFIG_TOGGLE_XP_COST);
        if (!player->HasEnoughMoney(cost))
        {
            Notify(player, "You need " + MoneyText(cost) + " to " + (pause ? "pause" : "resume") + " your experience.");
            return;
        }
        player->ModifyMoney(-int32(cost));
        if (pause)
            player->SetPlayerFlag(PLAYER_FLAGS_NO_XP_GAIN);
        else
            player->RemovePlayerFlag(PLAYER_FLAGS_NO_XP_GAIN);
        Notify(player, pause ? "Experience paused. You stay at this level until you resume it." : "Experience resumed.");
    }

    float CurrentXpRate(Player* player)
    {
        if (OnChallenge(player, ONE_RATE_SETTING_INDEX))
            // mod-individual-xp writes this rate itself at the next XP gain or login
            return player->CustomData.GetDefault<PickedXpRate>(XP_RATE_KEY)->rate = sConfigMgr->GetOption<float>("IndividualXp.Tofu.OneRateXP", 1.0f, false);
        if (PickedXpRate const* picked = player->CustomData.Get<PickedXpRate>(XP_RATE_KEY))
            return picked->rate;
        if (QueryResult result = CharacterDatabase.Query("SELECT XPRate FROM individualxp WHERE CharacterGUID = {}", player->GetGUID().GetCounter()))
            return (*result)[0].Get<float>();
        return sConfigMgr->GetOption<float>("IndividualXp.DefaultXPRate", 1.0f, false);
    }

    float MaxXpRate()
    {
        return std::clamp(sConfigMgr->GetOption<float>("IndividualXp.MaxXPRate", 10.0f, false), XP_RATE_MIN, XP_RATE_MAX);
    }

    // Digits with at most one decimal point.
    bool IsRateText(std::string const& text)
    {
        bool dot = false;
        bool digit = false;
        for (unsigned char c : text)
        {
            if (c == '.')
            {
                if (dot)
                    return false;
                dot = true;
            }
            else if (std::isdigit(c))
                digit = true;
            else
                return false;
        }
        return digit;
    }

    // A typed XP rate: digits with at most one decimal point, at most 6 characters, from XP_RATE_MIN to XP_RATE_MAX.
    bool IsValidRate(std::string const& text)
    {
        if (text.empty() || text.size() > 6)
            return false;
        if (!IsRateText(text))
            return false;
        float const rate = std::strtof(text.c_str(), nullptr);
        return rate >= XP_RATE_MIN && rate <= XP_RATE_MAX;
    }

    // kind is one of the kinds above or "all"; anything else is dropped, so no typed text reaches a command.
    template <std::size_t N>
    void SetNodeKind(Player* player, char const* command, NodeKind const (&kinds)[N], std::string const& kind, bool on)
    {
        if (kind == "all" || std::any_of(std::begin(kinds), std::end(kinds), [&kind](NodeKind const& entry) { return kind == entry.name; }))
            RunCommand(player, std::string(command) + " " + kind + (on ? " on" : " off"));
    }

    void SetXpRate(Player* player, std::string const& text)
    {
        if (std::string const refusal = XpRateRefusal(player); !refusal.empty())
        {
            Notify(player, refusal);
            return;
        }
        if (!IsValidRate(text))
        {
            Notify(player, "Pick an XP rate from 1 to 20.");
            return;
        }
        if (RunCommand(player, ".xp set " + text))
            player->CustomData.GetDefault<PickedXpRate>(XP_RATE_KEY)->rate = std::strtof(text.c_str(), nullptr);
    }

    void ResetXpRate(Player* player)
    {
        if (std::string const refusal = XpRateRefusal(player); !refusal.empty())
        {
            Notify(player, refusal);
            return;
        }
        if (RunCommand(player, ".xp default"))
            player->CustomData.GetDefault<PickedXpRate>(XP_RATE_KEY)->rate = sConfigMgr->GetOption<float>("IndividualXp.DefaultXPRate", 1.0f, false);
    }

    // ---------------------------------------------------------------------------------------------------------
    // Move to another account
    // ---------------------------------------------------------------------------------------------------------

    bool IsMigrationPending(Player* player)
    {
        std::lock_guard<std::mutex> lock(g_MigrateMutex);
        return g_PendingMigrations.contains(player->GetGUID().GetCounter());
    }

    // The service's own refusals on top of the name, race, and faction change ones (bots, combat, battleground or
    // arena, a pending change).
    bool IsMigrationRefused(Player* player, std::string& reason)
    {
        if (!g_Config.migrate)
        {
            reason = "That service is closed.";
            return true;
        }
        if (IsRefused(player, reason))
            return true;
        if (IsMigrationPending(player))
        {
            reason = "This character is already being moved.";
            return true;
        }
        return false;
    }

    bool StartsWithIgnoreCase(std::string const& text, std::string const& prefix)
    {
        if (prefix.empty() || text.size() < prefix.size())
            return false;
        return std::equal(prefix.begin(), prefix.end(), text.begin(), [](unsigned char a, unsigned char b) { return std::toupper(a) == std::toupper(b); });
    }

    // Validates the typed account name and the destination, turns the character off as an autonomous alt and takes
    // it out of its alt party, then sends the player to the character screen. The move itself is FinishMigration, in
    // the logout hook.
    void MigrateCharacter(Player* player, std::string const& typed)
    {
        std::string reason;
        if (IsMigrationRefused(player, reason))
        {
            Notify(player, reason);
            return;
        }

        // Account names are stored in upper case; anything that is not printable ASCII, or a | (chat escape), cannot
        // be an account name here and is not echoed back.
        if (typed.empty() || typed.size() > ACCOUNT_NAME_MAX_LENGTH || !std::all_of(typed.begin(), typed.end(), [](unsigned char c) { return c > 32 && c < 127 && c != '|'; }))
        {
            Notify(player, "That is not an account name.");
            return;
        }

        std::string accountName = typed;
        std::transform(accountName.begin(), accountName.end(), accountName.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });

        uint32 const accountId = AccountMgr::GetId(accountName);
        if (!accountId)
        {
            Notify(player, "No account named " + accountName + ".");
            return;
        }
        if (accountId == player->GetSession()->GetAccountId())
        {
            Notify(player, player->GetName() + " is already on account " + accountName + ".");
            return;
        }
        if (StartsWithIgnoreCase(accountName, g_Config.migrateExcludedPrefix))
        {
            Notify(player, "Characters cannot be moved to a bot account.");
            return;
        }
        if (AccountMgr::GetCharactersCount(accountId) >= sWorld->getIntConfig(CONFIG_CHARACTERS_PER_REALM))
        {
            Notify(player, "Account " + accountName + " has no free character slot.");
            return;
        }
        if (player->getClass() == CLASS_DEATH_KNIGHT)
        {
            uint64 deathKnights = 0;
            if (QueryResult result = CharacterDatabase.Query("SELECT COUNT(guid) FROM characters WHERE account = {} AND class = {}", accountId, uint32(CLASS_DEATH_KNIGHT)))
                deathKnights = (*result)[0].Get<uint64>();
            if (deathKnights >= sWorld->getIntConfig(CONFIG_HEROIC_CHARACTERS_PER_REALM))
            {
                Notify(player, "Account " + accountName + " already has as many death knights as it may.");
                return;
            }
        }

        // An autonomous alt would start playing on its own for the new account: turn it off and take it out of its
        // party with mod-autonomous-altbots' own commands, which also update that module's in-memory state.
        ChatHandler handler(player->GetSession());
        if (player->GetPlayerSetting(AUTOALT_SETTING_SOURCE, 0).value)
        {
            handler.ParseCommands(".autoalt stop " + player->GetName());
            if (player->GetPlayerSetting(AUTOALT_SETTING_SOURCE, 0).value)
            {
                Notify(player, "Turn " + player->GetName() + " off as an autonomous alt first.");
                return;
            }
        }
        if (CharacterDatabase.Query("SELECT 1 FROM tofu_autoalt_party_member WHERE guid = {}", player->GetGUID().GetCounter()))
        {
            handler.ParseCommands(".autoalt party remove " + player->GetName());
            if (CharacterDatabase.Query("SELECT 1 FROM tofu_autoalt_party_member WHERE guid = {}", player->GetGUID().GetCounter()))
            {
                Notify(player, "Take " + player->GetName() + " out of its alt party first.");
                return;
            }
        }

        {
            std::lock_guard<std::mutex> lock(g_MigrateMutex);
            g_PendingMigrations[player->GetGUID().GetCounter()] = accountId;
        }

        LOG_INFO("module", "mod-tofu-character-services: {} (guid {}, account {}) is moving to account {} ({}).", player->GetName(), player->GetGUID().GetCounter(), player->GetSession()->GetAccountId(), accountName, accountId);
        Notify(player, "Moving " + player->GetName() + " to account " + accountName + ".");

        // An instant logout, as in an inn: the session logs the player out at its next update, and the client returns
        // to the character screen (SMSG_LOGOUT_COMPLETE) without the 20-second wait.
        WorldPackets::Character::LogoutResponse logoutResponse;
        logoutResponse.LogoutResult = 0;
        logoutResponse.Instant = true;
        player->GetSession()->SendPacket(logoutResponse.Write());
        player->GetSession()->SetLogoutStartTime(GameTime::GetGameTime().count() - 20);
    }

    // Logout hook: moves a character whose migration was confirmed. Checks the destination once more, since another
    // character may have filled its last slot meanwhile; a refused move leaves the character where it was.
    void FinishMigration(Player* player)
    {
        uint32 const guid = player->GetGUID().GetCounter();
        uint32 accountId = 0;
        {
            std::lock_guard<std::mutex> lock(g_MigrateMutex);
            auto const it = g_PendingMigrations.find(guid);
            if (it == g_PendingMigrations.end())
                return;
            accountId = it->second;
            g_PendingMigrations.erase(it);
        }

        uint32 const oldAccountId = player->GetSession()->GetAccountId();
        std::string accountName;
        if (!AccountMgr::GetName(accountId, accountName) || AccountMgr::GetCharactersCount(accountId) >= sWorld->getIntConfig(CONFIG_CHARACTERS_PER_REALM))
        {
            LOG_WARN("module", "mod-tofu-character-services: {} (guid {}) was not moved: account {} is gone or full.", player->GetName(), guid, accountId);
            return;
        }

        // Synchronous, so the character list query that follows the logout already sees the new account. The order is
        // cleared so the character sorts last on the new account's character screen.
        CharacterDatabase.DirectExecute("UPDATE characters SET account = {}, `order` = NULL WHERE guid = {}", accountId, guid);
        sCharacterCache->UpdateCharacterAccountId(player->GetGUID(), accountId);
        sWorld->UpdateRealmCharCount(oldAccountId);
        sWorld->UpdateRealmCharCount(accountId);

        LOG_INFO("module", "mod-tofu-character-services: {} (guid {}) moved from account {} to account {} ({}).", player->GetName(), guid, oldAccountId, accountName, accountId);
    }

    std::string Number(float value)
    {
        std::ostringstream text;
        text << std::round(value * 100.0f) / 100.0f;
        return text.str();
    }

    std::string Flag(bool on)
    {
        return on ? "1" : "0";
    }

    // The player's own services, for a real player and only while the module is on.
    bool Serves(Player* player)
    {
        return g_Config.enable && player && player->GetSession() && !player->GetSession()->IsHeadless();
    }
}

namespace TofuCharServices
{
    std::vector<Row> Overview(Player* player)
    {
        std::vector<Row> rows;
        if (!Serves(player))
            return rows;

        auto add = [&rows](char const* key, std::string const& value) { rows.push_back({ key, value }); };

        std::string account;
        AccountMgr::GetName(player->GetSession()->GetAccountId(), account);
        add("account", account);

        add("unstuck", Flag(TofuUnstuck::IsEnabled()));
        if (TofuUnstuck::IsEnabled())
        {
            add("unstuckLeft", std::to_string(TofuUnstuck::CooldownLeft(player)));
            add("unstuckPct", std::to_string(TofuUnstuck::HealthPct()));
            add("unstuckTo", TofuUnstuck::Destination(player));
            add("unstuckNo", TofuUnstuck::Refusal(player));
        }

        add("leave", Flag(g_Config.leaveCombat));
        if (g_Config.leaveCombat)
        {
            add("leaveLeft", std::to_string(LeaveCombatLeft(player)));
            add("leaveNo", LeaveCombatRefusal(player));
        }

        add("refresh", Flag(g_Config.resetCooldowns));
        if (g_Config.resetCooldowns)
        {
            add("refreshNo", ResetCooldownsRefusal(player));
            add("refreshCost", std::to_string(g_Config.resetCooldownsCost));
        }

        add("pending", player->HasAtLoginFlag(AT_LOGIN_RENAME) ? "name" : player->HasAtLoginFlag(AT_LOGIN_CHANGE_RACE) ? "race" : player->HasAtLoginFlag(AT_LOGIN_CHANGE_FACTION) ? "faction" : "");
        add("nameCost", std::to_string(g_Config.renameCost));
        add("raceCost", std::to_string(g_Config.raceCost));
        add("factionCost", std::to_string(g_Config.factionCost));
        add("migrate", Flag(g_Config.migrate));

        add("aoe", g_Config.aoeLoot ? Flag(AoeLootOn(player)) : "-1");
        add("realm", g_Config.realmFirst ? Flag(RealmFirstEligible(player)) : "-1");
        auto addNodes = [&](auto const& kinds, bool offered, bool glow)
        {
            uint32 const off = offered ? player->GetPlayerSetting(glow ? GLOW_SETTING_SOURCE : TRACK_SETTING_SOURCE, NODE_SETTING_INDEX).value : 0;
            for (NodeKind const& kind : kinds)
            {
                add(kind.key, offered ? Flag(!(off & kind.offBit)) : "-1");
                if (offered)
                    add((std::string(kind.key) + "No").c_str(), NodeRefusal(player, glow, kind.name));
            }
        };
        addNodes(TRACK_KINDS, g_Config.nodeTracking, false);
        addNodes(GLOW_KINDS, g_Config.nodeGlow, true);
        add("xp", g_Config.xp ? Number(CurrentXpRate(player)) : "-1");
        add("xpMax", Number(MaxXpRate()));
        if (g_Config.xp)
        {
            add("xpNo", XpRateRefusal(player));
            add("xpPaused", Flag(XpPaused(player)));
            add("xpPauseNo", XpPauseRefusal(player));
            add("xpPauseCost", std::to_string(sWorld->getIntConfig(CONFIG_TOGGLE_XP_COST)));
        }

        add("shelf", Flag(TofuCharacterShelf::IsEnabled()));
        add("maxActive", std::to_string(TofuCharacterShelf::MaxActive()));
        add("talents", Flag(TofuTalentSets::IsEnabled()));
        add("maxSets", std::to_string(TofuTalentSets::MaxSets()));
        add("loadCost", std::to_string(TofuTalentSets::LoadCost()));
        add("alts", Flag(g_Config.autoAlt));
        return rows;
    }

    std::vector<Row> Roster(Player* player)
    {
        std::vector<Row> rows;
        if (!Serves(player))
            return rows;

        QueryResult result = CharacterDatabase.Query(
            "SELECT c.guid, c.name, c.level, c.race, c.gender, c.class, COALESCE(s.data, ''), COALESCE(h.data, '') FROM characters c "
            "LEFT JOIN character_settings s ON s.guid = c.guid AND s.source = '{}' "
            "LEFT JOIN character_settings h ON h.guid = c.guid AND h.source = '{}' "
            "WHERE c.account = {} AND c.deleteInfos_Name IS NULL ORDER BY COALESCE(c.`order`, c.guid), c.guid",
            AUTOALT_SETTING_SOURCE, CHALLENGE_SETTING_SOURCE, player->GetSession()->GetAccountId());
        if (!result)
            return rows;
        do
        {
            Field* fields = result->Fetch();
            uint32 const guid = fields[0].Get<uint32>();
            // The character being played may have settings the database does not hold yet.
            std::string const challenges = fields[7].Get<std::string>();
            bool const me = guid == player->GetGUID().GetCounter();
            bool const fallen = me ? IsFallen(player) : SettingValue(challenges, HARDCORE_SETTING_INDEX) && SettingValue(challenges, HARDCORE_DEAD_SETTING_INDEX);
            rows.push_back({ std::to_string(guid), fields[1].Get<std::string>(), std::to_string(fields[2].Get<uint8>()), std::to_string(fields[3].Get<uint8>()), std::to_string(fields[4].Get<uint8>()),
                std::to_string(fields[5].Get<uint8>()), Flag(TofuCharacterShelf::OnShelf(guid)), Flag(me), Flag(SettingValue(fields[6].Get<std::string>(), 0) != 0), Flag(fallen) });
        } while (result->NextRow());
        return rows;
    }

    std::vector<Row> Realm(Player* player)
    {
        std::vector<Row> rows;
        if (!Serves(player) || !g_Config.autoAlt)
            return rows;

        QueryResult result = CharacterDatabase.Query(
            "SELECT c.guid, c.name, c.level, c.class, s.data FROM character_settings s JOIN characters c ON c.guid = s.guid "
            "WHERE s.source = '{}' AND c.deleteInfos_Name IS NULL ORDER BY c.name", AUTOALT_SETTING_SOURCE);
        if (!result)
            return rows;
        do
        {
            Field* fields = result->Fetch();
            if (!SettingValue(fields[4].Get<std::string>(), 0))
                continue;
            Player* alt = ObjectAccessor::FindPlayerByLowGUID(fields[0].Get<uint32>());
            rows.push_back({ fields[1].Get<std::string>(), std::to_string(fields[2].Get<uint8>()), std::to_string(fields[3].Get<uint8>()), Flag(alt && alt->IsInWorld()) });
        } while (result->NextRow());
        return rows;
    }

    std::vector<Row> TalentSets(Player* player)
    {
        std::vector<Row> rows;
        if (!Serves(player))
            return rows;
        for (TofuTalentSets::Summary const& set : TofuTalentSets::List(player))
            rows.push_back({ std::to_string(set.id), set.name, std::to_string(set.points[0]), std::to_string(set.points[1]), std::to_string(set.points[2]), Flag(set.active) });
        return rows;
    }

    std::vector<Row> TalentSet(Player* player, unsigned int id)
    {
        std::vector<Row> rows;
        std::vector<TofuTalentSets::Talent> talents;
        std::vector<TofuTalentSets::Glyph> glyphs;
        if (!Serves(player) || !TofuTalentSets::Describe(player, id, talents, glyphs))
            return rows;
        for (TofuTalentSets::Talent const& talent : talents)
            rows.push_back({ "T", std::to_string(talent.id), std::to_string(talent.rank) });
        for (TofuTalentSets::Glyph const& glyph : glyphs)
            rows.push_back({ "G", Flag(glyph.major), std::to_string(glyph.spellId) });
        return rows;
    }

    bool Act(Player* player, std::string const& action, std::string const& a, std::string const& b)
    {
        if (!player || !player->GetSession() || player->GetSession()->IsHeadless())
            return true;
        if (!g_Config.enable)
        {
            Notify(player, "Character services are closed.");
            return true;
        }
        if (IsFallen(player))
        {
            Notify(player, "You are Oathfallen. Character services are closed to you.");
            return true;
        }

        uint32 const id = Acore::StringTo<uint32>(a).value_or(0);

        if (action == "name")
            BuyService(player, AT_LOGIN_RENAME);
        else if (action == "race")
            BuyService(player, AT_LOGIN_CHANGE_RACE);
        else if (action == "faction")
            BuyService(player, AT_LOGIN_CHANGE_FACTION);
        else if (action == "cancel")
            CancelService(player);
        else if (action == "migrate")
            MigrateCharacter(player, a);
        else if (action == "unstuck")
            TofuUnstuck::Use(player);
        else if (action == "leave")
            LeaveCombat(player);
        else if (action == "refresh")
            ResetCooldowns(player);
        else if (action == "aoe")
        {
            if (g_Config.aoeLoot)
                RunCommand(player, a == "1" ? ".aoeloot on" : ".aoeloot off");
        }
        else if (action == "realm")
        {
            if (g_Config.realmFirst)
                RunCommand(player, a == "1" ? ".realmfirst optout off" : ".realmfirst optout on");
        }
        else if (action == "track")
        {
            if (g_Config.nodeTracking)
                SetNodeKind(player, ".nodetrack", TRACK_KINDS, a, b == "1");
        }
        else if (action == "glow")
        {
            if (g_Config.nodeGlow)
                SetNodeKind(player, ".nodeglow", GLOW_KINDS, a, b == "1");
        }
        else if (action == "xp")
        {
            if (g_Config.xp)
                SetXpRate(player, a);
        }
        else if (action == "xpreset")
        {
            if (g_Config.xp)
                ResetXpRate(player);
        }
        else if (action == "xppause")
        {
            if (g_Config.xp)
                PauseXp(player, a == "1");
        }
        else if (action == "order")
            MoveListed(player, id, b == "up" ? CHARACTER_ORDER_ACTION_MOVE_UP : b == "down" ? CHARACTER_ORDER_ACTION_MOVE_DOWN : b == "top" ? CHARACTER_ORDER_ACTION_MOVE_TOP : CHARACTER_ORDER_ACTION_MOVE_BOTTOM);
        else if (action == "shelve")
            TofuCharacterShelf::Shelve(player, id);
        else if (action == "take")
            TofuCharacterShelf::Take(player, id);
        else if (action == "swap")
            TofuCharacterShelf::Swap(player, id, Acore::StringTo<uint32>(b).value_or(0));
        else if (action == "setsave")
            TofuTalentSets::SaveNew(player, a);
        else if (action == "setload")
            TofuTalentSets::Load(player, id);
        else if (action == "setover")
            TofuTalentSets::Overwrite(player, id);
        else if (action == "setname")
            TofuTalentSets::Rename(player, id, b);
        else if (action == "setdel")
            TofuTalentSets::Delete(player, id);
        else
            return false;
        return true;
    }
}

class TofuCharServicesCommandScript : public CommandScript
{
public:
    TofuCharServicesCommandScript() : CommandScript("TofuCharServicesCommandScript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable commandTable =
        {
            { "charorder", HandleCharacterOrderCommand, SEC_PLAYER, Console::No }
        };

        return commandTable;
    }

    static bool HandleCharacterOrderCommand(ChatHandler* handler, Optional<Tail>)
    {
        Player* player = handler->GetPlayer();

        if (!player || !player->GetSession())
            return false;

        if (!g_Config.enable || !g_Config.command)
        {
            handler->SendSysMessage("Character ordering by command is turned off. Use the Journal instead: Server, Character Services, My Characters.");
            return true;
        }

        ShowCharacterList(player);
        return true;
    }
};

// Handles the .charorder menu, whose gossip source is the player, and finishes an account migration at logout.
class TofuCharServicesPlayerScript : public PlayerScript
{
public:
    TofuCharServicesPlayerScript() : PlayerScript("TofuCharServicesPlayerScript", { PLAYERHOOK_ON_GOSSIP_SELECT, PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_LOGOUT }) { }

    void OnPlayerLogin(Player* player) override
    {
        if (player && player->GetSession() && !player->GetSession()->IsHeadless())
            ReportFinishedChange(player);
    }

    // Runs in WorldSession::LogoutPlayer after the logout save and before the client is sent to the character screen,
    // so the character list the client asks for next already shows the move. The save never writes characters.account.
    void OnPlayerLogout(Player* player) override
    {
        if (player)
            FinishMigration(player);
    }

    void OnPlayerGossipSelect(Player* player, uint32 /*menuId*/, uint32 sender, uint32 action) override
    {
        if (!player || !player->GetSession() || !g_Config.enable || !g_Config.command)
            return;

        HandleOrderSelect(player, sender, action);
    }
};

class TofuCharServicesWorldScript : public WorldScript
{
public:
    TofuCharServicesWorldScript() : WorldScript("TofuCharServicesWorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadConfig();
        LOG_INFO("module", "mod-tofu-character-services: {} (name {}c, race {}c, faction {}c, leave combat {} every {}s, .charorder {}, autoalt {}, aoeloot {}, xp {}, realm first {}, node tracking {}, node glow {}, migrate {}, refresh in {} zones, {}, {}, {}).", g_Config.enable ? "enabled" : "disabled", g_Config.renameCost, g_Config.raceCost, g_Config.factionCost, g_Config.leaveCombat ? "on" : "off", g_Config.leaveCombatCooldown, g_Config.command ? "on" : "off", g_Config.autoAlt ? "on" : "off", g_Config.aoeLoot ? "on" : "off", g_Config.xp ? "on" : "off", g_Config.realmFirst ? "on" : "off", g_Config.nodeTracking ? "on" : "off", g_Config.nodeGlow ? "on" : "off", g_Config.migrate ? "on" : "off", g_Config.resetCooldowns ? g_Config.resetCooldownsZones.size() : 0, TofuUnstuck::StatusText(), TofuTalentSets::StatusText(), TofuCharacterShelf::StatusText());
    }
};

void AddSC_mod_tofu_character_services()
{
    new TofuCharServicesCommandScript();
    new TofuCharServicesPlayerScript();
    new TofuCharServicesWorldScript();
    TofuTalentSets::AddScripts();
    TofuUnstuck::AddScripts();
    TofuCharacterShelf::AddScripts();
}
