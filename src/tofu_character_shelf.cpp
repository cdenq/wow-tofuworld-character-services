/*
 * mod-tofu-character-services: the character shelf (tofu_character_shelf.h).
 *
 * State: tofu_character_shelf (characters), one row per shelved character, read into memory at startup. A row's
 * notice is 1 when the shelf moved the character there by itself, until the account's next login names it in chat.
 *
 * The 9 rule (TofuCharServices.Shelf.MaxActive) is kept every time the character list is asked for
 * (OnBeforeAccountCharacterEnum), so it covers every way a character reaches an account: created, migrated in,
 * .character changeaccount, a restored deleted character, a player dump. Too many: the newest character (latest
 * creation) stays; of the rest, characters that never logged in go first (oldest created first), then those whose
 * last logout is oldest; a tie goes to the one lower on the character screen (Chris, 2026-12-21). None at all: the
 * shelved character played last comes back, so an account is never left with an empty list.
 *
 * Writes are synchronous (DirectExecute): the list query that follows a hook, a logout, or a swap must see them.
 */

#include "tofu_character_shelf.h"

#include "CharacterPackets.h"
#include "Chat.h"
#include "Config.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "ScriptedGossip.h"
#include "WorldSession.h"

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    constexpr uint32 NPC_TEXT_SHELF = 900085;

    constexpr uint32 SENDER_PAGE = 0x54430060;         // action 0: the shelf page
    constexpr uint32 SENDER_SHELVE_LIST = 0x54430061;  // action 0: the active characters, to put one on the shelf
    constexpr uint32 SENDER_SHELVE = 0x54430062;       // action = character GUID
    constexpr uint32 SENDER_TAKE_LIST = 0x54430063;    // action = page of the shelved list
    constexpr uint32 SENDER_TAKE = 0x54430064;         // action = shelved character GUID
    constexpr uint32 SENDER_SWAP = 0x54430065;         // action = active character GUID; the shelved one from g_SwapFor

    constexpr std::size_t PER_PAGE = 20;

    struct Config
    {
        bool enable = false;      // TofuCharServices.Shelf.Enable
        bool coreHooks = false;   // Tofu.CharacterShelf.EnumHooks (core patch 0007)
        uint32 maxActive = 9;     // TofuCharServices.Shelf.MaxActive, 1 to 10
    };

    Config g_Config;

    // Shelved character GUIDs. The hooks run on the world thread, gossip on map threads.
    std::mutex g_Mutex;
    std::unordered_set<uint32> g_Shelved;
    // The shelved character each player is swapping in (player GUID counter -> shelved GUID).
    std::unordered_map<uint32, uint32> g_SwapFor;

    bool On()
    {
        return g_Config.enable && g_Config.coreHooks;
    }

    bool IsShelved(uint32 guid)
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        return g_Shelved.contains(guid);
    }

    struct Entry
    {
        uint32 guid = 0;
        std::string name;
        uint8 level = 0;
        uint8 cls = 0;
        uint64 lastPlayed = 0;  // last logout, or creation for a character that never logged in
        uint64 logout = 0;      // characters.logout_time; 0 = never logged in
        uint64 created = 0;     // characters.creation_date as unix time
        std::size_t position = 0; // place on the character screen (COALESCE(order, guid) order)
        bool shelved = false;
    };

    std::vector<Entry> LoadAccount(uint32 accountId)
    {
        std::vector<Entry> list;
        QueryResult result = CharacterDatabase.Query("SELECT CAST(guid AS UNSIGNED), name, CAST(level AS UNSIGNED), CAST(class AS UNSIGNED), "
            "CAST(logout_time AS UNSIGNED), CAST(COALESCE(UNIX_TIMESTAMP(creation_date), 0) AS UNSIGNED) FROM characters "
            "WHERE account = {} AND deleteInfos_Name IS NULL ORDER BY COALESCE(`order`, guid)", accountId);
        if (!result)
            return list;
        std::lock_guard<std::mutex> lock(g_Mutex);
        do
        {
            Field* f = result->Fetch();
            Entry e;
            e.guid = uint32(f[0].Get<uint64>());
            e.name = f[1].Get<std::string>();
            e.level = uint8(f[2].Get<uint64>());
            e.cls = uint8(f[3].Get<uint64>());
            e.logout = f[4].Get<uint64>();
            e.created = f[5].Get<uint64>();
            e.lastPlayed = std::max(e.logout, e.created);
            e.position = list.size();
            e.shelved = g_Shelved.contains(e.guid);
            list.push_back(std::move(e));
        } while (result->NextRow());
        return list;
    }

    void Shelve(uint32 guid, bool notice)
    {
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_Shelved.insert(guid);
        }
        CharacterDatabase.DirectExecute("INSERT INTO tofu_character_shelf (guid, shelved_at, notice) VALUES ({}, {}, {}) "
            "ON DUPLICATE KEY UPDATE shelved_at = VALUES(shelved_at), notice = VALUES(notice)", guid, uint32(GameTime::GetGameTime().count()), notice ? 1 : 0);
    }

    void Unshelve(uint32 guid)
    {
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_Shelved.erase(guid);
        }
        CharacterDatabase.DirectExecute("DELETE FROM tofu_character_shelf WHERE guid = {}", guid);
    }

    // Keeps the account at 1 to MaxActive characters on the list (see the file comment).
    void Enforce(uint32 accountId)
    {
        std::vector<Entry> list = LoadAccount(accountId);
        std::vector<Entry const*> active;
        std::vector<Entry const*> shelved;
        for (Entry const& e : list)
            (e.shelved ? shelved : active).push_back(&e);

        LOG_INFO("module", "mod-tofu-character-services: shelf: character list for account {}: {} listed, {} shelved.", accountId, active.size(), shelved.size());

        auto older = [](Entry const* a, Entry const* b) { return a->lastPlayed != b->lastPlayed ? a->lastPlayed < b->lastPlayed : a->guid < b->guid; };
        if (active.size() > g_Config.maxActive)
        {
            // The newest character stays (the one just made); the rest are candidates in shelving order.
            auto newest = std::max_element(active.begin(), active.end(), [](Entry const* a, Entry const* b) { return a->created != b->created ? a->created < b->created : a->guid < b->guid; });
            std::vector<Entry const*> candidates;
            for (auto itr = active.begin(); itr != active.end(); ++itr)
                if (itr != newest)
                    candidates.push_back(*itr);
            std::sort(candidates.begin(), candidates.end(), [](Entry const* a, Entry const* b)
            {
                bool const aNever = a->logout == 0;
                bool const bNever = b->logout == 0;
                if (aNever != bNever)
                    return aNever;
                uint64 const aTime = aNever ? a->created : a->logout;
                uint64 const bTime = bNever ? b->created : b->logout;
                if (aTime != bTime)
                    return aTime < bTime;
                return a->position > b->position;
            });
            for (std::size_t i = 0; i < active.size() - g_Config.maxActive && i < candidates.size(); ++i)
            {
                Shelve(candidates[i]->guid, true);
                LOG_INFO("module", "mod-tofu-character-services: shelf: {} (guid {}, account {}) went to the shelf to keep {} characters on the list.", candidates[i]->name, candidates[i]->guid, accountId, g_Config.maxActive);
            }
        }
        else if (active.empty() && !shelved.empty())
        {
            Entry const* last = *std::max_element(shelved.begin(), shelved.end(), older);
            Unshelve(last->guid);
            LOG_INFO("module", "mod-tofu-character-services: shelf: {} (guid {}, account {}) came back from the shelf: the list was empty.", last->name, last->guid, accountId);
        }
    }

    std::string Describe(Entry const& e)
    {
        std::string text = e.name + " - Level " + std::to_string(e.level);
        if (ChrClassesEntry const* cls = sChrClassesStore.LookupEntry(e.cls))
            if (cls->name[0] && *cls->name[0])
                text += std::string(" ") + cls->name[0];
        return text;
    }

    void Notify(Player* player, std::string const& text)
    {
        ChatHandler handler(player->GetSession());
        handler.SendNotification(text);
        handler.SendSysMessage(text);
    }

    // The player may not leave the world now (shelving the character being played logs it out).
    bool CannotLeave(Player* player, std::string& reason)
    {
        if (player->IsInCombat())
            reason = "You cannot do that while in combat.";
        else if (player->InBattleground() || player->InArena())
            reason = "You cannot do that in a battleground or arena.";
        else if (player->IsInFlight())
            reason = "You cannot do that while flying.";
        else
            return false;
        return true;
    }

    // An instant logout, as Migrate to new account does: the client goes to the character screen at once.
    void SendToCharacterScreen(Player* player)
    {
        WorldPackets::Character::LogoutResponse logoutResponse;
        logoutResponse.LogoutResult = 0;
        logoutResponse.Instant = true;
        player->GetSession()->SendPacket(logoutResponse.Write());
        player->GetSession()->SetLogoutStartTime(GameTime::GetGameTime().count() - 20);
    }

    Entry const* Find(std::vector<Entry> const& list, uint32 guid)
    {
        for (Entry const& e : list)
            if (e.guid == guid)
                return &e;
        return nullptr;
    }

    std::size_t CountActive(std::vector<Entry> const& list)
    {
        return std::count_if(list.begin(), list.end(), [](Entry const& e) { return !e.shelved; });
    }

    void ShowShelveList(Player* player, Creature* creature)
    {
        std::vector<Entry> list = LoadAccount(player->GetSession()->GetAccountId());
        uint32 const me = player->GetGUID().GetCounter();
        ClearGossipMenuFor(player);
        for (Entry const& e : list)
        {
            if (e.shelved)
                continue;
            std::string popup = "Put " + e.name + " on the shelf? It leaves your character list until you take it off the shelf here.";
            if (e.guid == me)
                popup += " You will return to the character screen.";
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, Describe(e) + (e.guid == me ? " (you)" : ""), SENDER_SHELVE, e.guid, popup, 0, false);
        }
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Back", SENDER_PAGE, 0);
        SendGossipMenuFor(player, NPC_TEXT_SHELF, creature->GetGUID());
    }

    void ShowTakeList(Player* player, Creature* creature, uint32 page)
    {
        std::vector<Entry> list = LoadAccount(player->GetSession()->GetAccountId());
        std::vector<Entry const*> shelved;
        for (Entry const& e : list)
            if (e.shelved)
                shelved.push_back(&e);
        std::sort(shelved.begin(), shelved.end(), [](Entry const* a, Entry const* b) { return a->name < b->name; });

        std::size_t const pages = std::max<std::size_t>(1, (shelved.size() + PER_PAGE - 1) / PER_PAGE);
        page = std::min<uint32>(page, uint32(pages - 1));
        bool const full = CountActive(list) >= g_Config.maxActive;

        ClearGossipMenuFor(player);
        for (std::size_t i = page * PER_PAGE; i < shelved.size() && i < (page + 1) * PER_PAGE; ++i)
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, Describe(*shelved[i]) + (full ? " (swap)" : ""), SENDER_TAKE, shelved[i]->guid);
        if (page > 0)
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Previous page", SENDER_TAKE_LIST, page - 1);
        if (page + 1 < pages)
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Next page (" + std::to_string(page + 2) + " of " + std::to_string(pages) + ")", SENDER_TAKE_LIST, page + 1);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Back", SENDER_PAGE, 0);
        SendGossipMenuFor(player, NPC_TEXT_SHELF, creature->GetGUID());
    }

    // The list is full: pick the active character that goes to the shelf in its place.
    void ShowSwapList(Player* player, Creature* creature, Entry const& incoming, std::vector<Entry> const& list)
    {
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_SwapFor[player->GetGUID().GetCounter()] = incoming.guid;
        }
        uint32 const me = player->GetGUID().GetCounter();
        ClearGossipMenuFor(player);
        for (Entry const& e : list)
        {
            if (e.shelved)
                continue;
            std::string popup = "Put " + e.name + " on the shelf and take " + incoming.name + " off it?";
            if (e.guid == me)
                popup += " You will return to the character screen.";
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Shelve " + Describe(e) + (e.guid == me ? " (you)" : ""), SENDER_SWAP, e.guid, popup, 0, false);
        }
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Back", SENDER_TAKE_LIST, 0);
        SendGossipMenuFor(player, NPC_TEXT_SHELF, creature->GetGUID());
    }

    void DoShelve(Player* player, uint32 guid)
    {
        CloseGossipMenuFor(player);
        uint32 const accountId = player->GetSession()->GetAccountId();
        std::vector<Entry> list = LoadAccount(accountId);
        Entry const* e = Find(list, guid);
        if (!e || e->shelved)
        {
            Notify(player, "That character is not on your character list.");
            return;
        }
        if (CountActive(list) <= 1)
        {
            Notify(player, "Your character list cannot be empty.");
            return;
        }
        bool const me = guid == player->GetGUID().GetCounter();
        std::string reason;
        if (me && CannotLeave(player, reason))
        {
            Notify(player, reason);
            return;
        }
        Shelve(guid, false);
        LOG_INFO("module", "mod-tofu-character-services: shelf: {} put {} (guid {}, account {}) on the shelf.", player->GetName(), e->name, guid, accountId);
        Notify(player, e->name + " is on the shelf.");
        if (me)
            SendToCharacterScreen(player);
    }

    void DoTake(Player* player, Creature* creature, uint32 guid)
    {
        uint32 const accountId = player->GetSession()->GetAccountId();
        std::vector<Entry> list = LoadAccount(accountId);
        Entry const* e = Find(list, guid);
        if (!e || !e->shelved)
        {
            CloseGossipMenuFor(player);
            Notify(player, "That character is not on your shelf.");
            return;
        }
        if (CountActive(list) >= g_Config.maxActive)
        {
            ShowSwapList(player, creature, *e, list);
            return;
        }
        CloseGossipMenuFor(player);
        Unshelve(guid);
        LOG_INFO("module", "mod-tofu-character-services: shelf: {} took {} (guid {}, account {}) off the shelf.", player->GetName(), e->name, guid, accountId);
        Notify(player, e->name + " is back on your character list.");
    }

    void DoSwap(Player* player, uint32 outgoing)
    {
        CloseGossipMenuFor(player);
        uint32 incoming = 0;
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto itr = g_SwapFor.find(player->GetGUID().GetCounter());
            if (itr != g_SwapFor.end())
            {
                incoming = itr->second;
                g_SwapFor.erase(itr);
            }
        }
        uint32 const accountId = player->GetSession()->GetAccountId();
        std::vector<Entry> list = LoadAccount(accountId);
        Entry const* in = Find(list, incoming);
        Entry const* out = Find(list, outgoing);
        if (!in || !in->shelved || !out || out->shelved)
        {
            Notify(player, "Those characters cannot be swapped now. Open the shelf again.");
            return;
        }
        bool const me = outgoing == player->GetGUID().GetCounter();
        std::string reason;
        if (me && CannotLeave(player, reason))
        {
            Notify(player, reason);
            return;
        }
        Shelve(outgoing, false);
        Unshelve(incoming);
        LOG_INFO("module", "mod-tofu-character-services: shelf: {} swapped {} (guid {}) onto the shelf for {} (guid {}), account {}.", player->GetName(), out->name, outgoing, in->name, incoming, accountId);
        Notify(player, out->name + " is on the shelf and " + in->name + " is back on your character list.");
        if (me)
            SendToCharacterScreen(player);
    }

    class TofuCharacterShelfAccountScript : public AccountScript
    {
    public:
        TofuCharacterShelfAccountScript() : AccountScript("TofuCharacterShelfAccountScript", { ACCOUNTHOOK_ON_BEFORE_ACCOUNT_CHARACTER_ENUM, ACCOUNTHOOK_CAN_ACCOUNT_SHOW_CHARACTER }) { }

        void OnBeforeAccountCharacterEnum(uint32 accountId) override
        {
            if (On())
                Enforce(accountId);
        }

        bool CanAccountShowCharacter(uint32 accountId, uint32 guidLow) override
        {
            if (!On() || !IsShelved(guidLow))
                return true;
            LOG_INFO("module", "mod-tofu-character-services: shelf: guid {} left out of account {}'s character list.", guidLow, accountId);
            return false;
        }
    };

    class TofuCharacterShelfPlayerScript : public PlayerScript
    {
    public:
        TofuCharacterShelfPlayerScript() : PlayerScript("TofuCharacterShelfPlayerScript", { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_DELETE_FROM_DB }) { }

        // Names the characters the shelf moved by itself since the account's last login.
        void OnPlayerLogin(Player* player) override
        {
            if (!On() || !player || !player->GetSession() || player->GetSession()->IsHeadless())
                return;
            QueryResult result = CharacterDatabase.Query("SELECT CAST(s.guid AS UNSIGNED), c.name FROM tofu_character_shelf s JOIN characters c ON c.guid = s.guid "
                "WHERE s.notice = 1 AND c.account = {}", player->GetSession()->GetAccountId());
            if (!result)
                return;
            ChatHandler handler(player->GetSession());
            do
            {
                Field* f = result->Fetch();
                handler.SendSysMessage("|cffffd200" + f[1].Get<std::string>() + " went to your character shelf to keep " + std::to_string(g_Config.maxActive) + " characters on your list. Archivist Ellery Ashby can bring it back.|r");
                CharacterDatabase.Execute("UPDATE tofu_character_shelf SET notice = 0 WHERE guid = {}", uint32(f[0].Get<uint64>()));
            } while (result->NextRow());
        }

        // Inside the core's character-delete transaction, so the row goes with the character.
        void OnPlayerDeleteFromDB(CharacterDatabaseTransaction trans, uint32 guid) override
        {
            if (!g_Config.enable)
                return;
            trans->Append("DELETE FROM tofu_character_shelf WHERE guid = {}", guid);
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_Shelved.erase(guid);
        }
    };

    class TofuCharacterShelfWorldScript : public WorldScript
    {
    public:
        TofuCharacterShelfWorldScript() : WorldScript("TofuCharacterShelfWorldScript", { WORLDHOOK_ON_STARTUP }) { }

        // Rows of characters deleted while the module was off go; the rest are read into memory.
        void OnStartup() override
        {
            if (!g_Config.enable)
                return;
            if (!g_Config.coreHooks)
                LOG_WARN("module", "mod-tofu-character-services: TofuCharServices.Shelf.Enable is 1 but Tofu.CharacterShelf.EnumHooks is 0 (core patch 0007): the character shelf stays off.");
            CharacterDatabase.DirectExecute("DELETE s FROM tofu_character_shelf s LEFT JOIN characters c ON c.guid = s.guid WHERE c.guid IS NULL");
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_Shelved.clear();
            if (QueryResult result = CharacterDatabase.Query("SELECT CAST(guid AS UNSIGNED) FROM tofu_character_shelf"))
            {
                do
                    g_Shelved.insert(uint32((*result)[0].Get<uint64>()));
                while (result->NextRow());
            }
            LOG_INFO("module", "mod-tofu-character-services: shelf: {} shelved characters.", g_Shelved.size());
        }
    };
}

void TofuCharacterShelf::LoadConfig()
{
    g_Config.enable = sConfigMgr->GetOption<bool>("TofuCharServices.Shelf.Enable", false);
    g_Config.coreHooks = sConfigMgr->GetOption<bool>("Tofu.CharacterShelf.EnumHooks", false, false);
    g_Config.maxActive = std::clamp<uint32>(sConfigMgr->GetOption<uint32>("TofuCharServices.Shelf.MaxActive", 9), 1, 10);
}

bool TofuCharacterShelf::IsEnabled()
{
    return On();
}

std::string TofuCharacterShelf::StatusText()
{
    if (!g_Config.enable)
        return "shelf off";
    if (!g_Config.coreHooks)
        return "shelf off (Tofu.CharacterShelf.EnumHooks is 0)";
    return "shelf on, " + std::to_string(g_Config.maxActive) + " on the list";
}

void TofuCharacterShelf::ShowPage(Player* player, Creature* creature)
{
    if (!On())
    {
        CloseGossipMenuFor(player);
        return;
    }
    std::vector<Entry> list = LoadAccount(player->GetSession()->GetAccountId());
    std::size_t const active = CountActive(list);
    std::size_t const shelved = list.size() - active;

    ClearGossipMenuFor(player);
    if (active > 1)
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Put a character on the shelf (" + std::to_string(active) + " of " + std::to_string(g_Config.maxActive) + " on your list).", SENDER_SHELVE_LIST, 0);
    if (shelved)
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Take a character off the shelf (" + std::to_string(shelved) + " on the shelf).", SENDER_TAKE_LIST, 0);
    AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Back to character services", MAIN_SENDER, MAIN_ACTION_BACK);
    SendGossipMenuFor(player, NPC_TEXT_SHELF, creature->GetGUID());
}

bool TofuCharacterShelf::HandleSelect(Player* player, Creature* creature, uint32 sender, uint32 action)
{
    if (sender < SENDER_FIRST || sender > SENDER_LAST)
        return false;
    if (!On() || !player || !creature || player->GetSession()->IsHeadless())
    {
        if (player)
            CloseGossipMenuFor(player);
        return true;
    }
    switch (sender)
    {
        case SENDER_PAGE: ShowPage(player, creature); break;
        case SENDER_SHELVE_LIST: ShowShelveList(player, creature); break;
        case SENDER_SHELVE: DoShelve(player, action); break;
        case SENDER_TAKE_LIST: ShowTakeList(player, creature, action); break;
        case SENDER_TAKE: DoTake(player, creature, action); break;
        case SENDER_SWAP: DoSwap(player, action); break;
        default: CloseGossipMenuFor(player); break;
    }
    return true;
}

void TofuCharacterShelf::AddScripts()
{
    new TofuCharacterShelfAccountScript();
    new TofuCharacterShelfPlayerScript();
    new TofuCharacterShelfWorldScript();
}
