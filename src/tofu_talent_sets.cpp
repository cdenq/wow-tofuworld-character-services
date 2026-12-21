/*
 * mod-tofu-character-services: saved talent sets (Archivist menu "Manage my talents").
 *
 * A set is a snapshot of the active spec: talents (talent id and rank), glyphs, the 144 action buttons, and, for a
 * hunter, the talents and action bar of each pet that was out when the set was saved or synced. Loading a set rebuilds
 * the active spec from it, free of the stock reset cost; the other dual spec is never touched.
 *
 * The load follows Player::ActivateSpec (the dual spec switch) and Player::resetTalents in the core, and adds guards so
 * nothing from the tree being left carries over:
 * - refused for bots, when dead, in combat, in a duel, in a battleground or arena, on a flight path, in a vehicle, while
 *   mounted (dismount first), and for an Iron Man character; a pet put away by a teleport is unslotted;
 * - the pet, totems, guardians, and charmed units are sent away (a hunter calls the pet back; a warlock resummons);
 * - every positive aura the player cast from a spell, talent, or glyph that the new set does not have is removed from
 *   the player and from every group member and their pets on the same map, and so is every positive aura they
 *   triggered; with ClearOwnBuffs (default on) every other positive, non-passive aura from the player's own spellbook
 *   spells is removed too, because talents change a buff's strength when it is cast (Improved Power Word: Fortitude
 *   and the like), except the player's own stances, presences, and forms; negative auras (Forbearance, Weakened Soul,
 *   Hypothermia, Sated, Exhaustion) always stay;
 * - an offhand that only Titan's Grip or a shaman's Dual Wield allowed is put back on when the new set allows it, and
 *   the load is refused when it could not fit in the bags (the core would mail it);
 * - the player's single-target auras on others, Righteous Fury, and form bonuses are cleared as ActivateSpec does;
 * - mana and the current power go to 0, as a dual spec switch does;
 * - the cooldown-reset talents listed in CooldownOnLoadSpells (Cold Snap, Readiness, Preparation) start their
 *   cooldown when the new set has them, so a swap cannot be used to reset cooldowns spent under another set;
 * - other cooldowns are never reset (the core tracks them by spell id across talent changes).
 *
 * Bars: each set keeps its own 144 action buttons. Before a load, and at logout, the set the active spec was last
 * loaded from (or saved to) is synced with the current buttons, glyphs, and pet, but only while the talents still
 * match that set exactly, so a layout change is never lost and a set is never overwritten by different talents.
 *
 * Pet talents: hunter pets come back with their talents reset by the core when the owner loses Beast Mastery's extra
 * pet points (Pet::InitTalentForLevel). After a load, the first time each pet the set has talents for is called (before
 * logout), the pet is given those talents and its saved action bar a moment later; later summons leave the pet's
 * talents alone, so changes the player makes are kept (and saved into the set at the next save or load while the pet
 * is out).
 */

#include "tofu_talent_sets.h"

#include "CharmInfo.h"
#include "Chat.h"
#include "Config.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Group.h"
#include "GroupReference.h"
#include "Log.h"
#include "Pet.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "ScriptedGossip.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringConvert.h"
#include "Tokenize.h"
#include "WorldSession.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    constexpr uint32 NPC_TEXT_TALENTS = 900084;

    constexpr uint32 SENDER_PAGE = 0x54430050;        // action 0: the talent sets page
    constexpr uint32 SENDER_SAVE_NEW = 0x54430051;    // coded: the typed name
    constexpr uint32 SENDER_SET = 0x54430052;         // action: set id, opens that set's page
    constexpr uint32 SENDER_LOAD = 0x54430053;        // action: set id
    constexpr uint32 SENDER_OVERWRITE = 0x54430054;   // action: set id
    constexpr uint32 SENDER_RENAME = 0x54430055;      // coded, action: set id
    constexpr uint32 SENDER_DELETE = 0x54430056;      // action: set id

    static_assert(SENDER_PAGE >= TofuTalentSets::SENDER_FIRST && SENDER_DELETE <= TofuTalentSets::SENDER_LAST, "talent set senders must stay in their range");

    // Player settings: the same source as the main file (index 0 is its refund amount). Index 1 + spec holds the id of
    // the set that spec was last loaded from or saved to (0 = none).
    constexpr char SETTING_SOURCE[] = "mod-tofu-character-services";
    constexpr uint32 SETTING_ACTIVE_SET = 1;

    // mod-challenge-modes keeps its challenges as player settings; index 7 is Iron Man (no talents).
    constexpr char CHALLENGE_SETTING_SOURCE[] = "mod-challenge-modes";
    constexpr uint32 CHALLENGE_IRON_MAN = 7;

    constexpr std::size_t NAME_MAX_LENGTH = 24;
    constexpr uint32 MAX_SETS_LIMIT = 25;              // the page also has a save option and Back (gossip shows 32 at most)

    struct Config
    {
        bool enable = false;
        uint32 maxSets = 10;
        uint32 loadCost = 0;
        bool includeGlyphs = true;
        bool includeBars = true;
        bool clearOwnBuffs = true;
        std::vector<uint32> cooldownOnLoad;
    };

    Config g_Config;

    // Hunter pets that get their saved talents at their next summon: character GUID counter -> pet numbers. Filled by
    // a load, emptied as each pet is called (and at logout), so talents the player changes later are never reverted.
    // Gossip and pet events run on map threads, so access is locked.
    std::mutex g_PendingPetsMutex;
    std::unordered_map<uint32, std::unordered_set<uint32>> g_PendingPets;

    // talent id -> rank index (0 = rank 1), as Talent.dbc and Player::LearnTalent count them.
    using TalentMap = std::map<uint32, uint8>;

    struct BarButton
    {
        uint8 button = 0;
        uint32 action = 0;
        uint8 type = 0;
    };

    struct PetData
    {
        uint32 petNumber = 0;
        TalentMap talents;
        std::array<uint32, MAX_UNIT_ACTION_BAR_INDEX> bar{};
    };

    struct SetSummary
    {
        uint32 id = 0;
        std::string name;
        std::array<uint32, 3> points{};
    };

    struct SetData
    {
        uint32 id = 0;
        std::string name;
        uint8 classId = 0;
        std::array<uint32, MAX_GLYPH_SLOT_INDEX> glyphs{};
        TalentMap talents;
        std::vector<BarButton> bars;
    };

    std::string Icon(char const* name)
    {
        return std::string("|TInterface\\Icons\\") + name + ":30:30:-18:0|t ";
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

    std::string Trim(char const* code)
    {
        std::string text = code ? code : "";
        auto notSpace = [](unsigned char c) { return !std::isspace(c); };
        text.erase(text.begin(), std::find_if(text.begin(), text.end(), notSpace));
        text.erase(std::find_if(text.rbegin(), text.rend(), notSpace).base(), text.end());
        return text;
    }

    // Letters, digits, spaces, and - _ ( ) / + . , only: no quotes (names go into SQL text) and no | (chat escapes).
    bool IsValidSetName(std::string const& name)
    {
        if (name.empty() || name.size() > NAME_MAX_LENGTH)
            return false;
        for (unsigned char c : name)
            if (!std::isalnum(c) && c != ' ' && c != '-' && c != '_' && c != '(' && c != ')' && c != '/' && c != '+' && c != '.' && c != ',')
                return false;
        return true;
    }

    bool IsBot(Player* player)
    {
        return !player->GetSession() || player->GetSession()->IsHeadless();
    }

    // ---------- capture ----------

    TalentMap CaptureTalents(Player* player)
    {
        TalentMap talents;
        uint8 const spec = player->GetActiveSpec();
        for (auto const& [spellId, talent] : player->GetTalentMap())
        {
            if (!talent || talent->State == PLAYERSPELL_REMOVED || !talent->IsInSpec(spec))
                continue;
            TalentSpellPos const* pos = GetTalentSpellPos(spellId);
            if (!pos)
                continue;
            auto itr = talents.find(pos->talent_id);
            if (itr == talents.end() || itr->second < pos->rank)
                talents[pos->talent_id] = pos->rank;
        }
        return talents;
    }

    std::array<uint32, MAX_GLYPH_SLOT_INDEX> CaptureGlyphs(Player* player)
    {
        std::array<uint32, MAX_GLYPH_SLOT_INDEX> glyphs{};
        for (uint8 slot = 0; slot < MAX_GLYPH_SLOT_INDEX; ++slot)
            glyphs[slot] = player->GetGlyph(slot);
        return glyphs;
    }

    std::vector<BarButton> CaptureBars(Player* player)
    {
        std::vector<BarButton> bars;
        for (uint8 button = 0; button < MAX_ACTION_BUTTONS; ++button)
            if (ActionButton const* ab = player->GetActionButton(button))
                bars.push_back({ button, ab->GetAction(), uint8(ab->GetType()) });
        return bars;
    }

    TalentMap CapturePetTalents(Pet* pet)
    {
        TalentMap talents;
        for (auto const& [spellId, petSpell] : pet->m_spells)
        {
            if (petSpell.state == PETSPELL_REMOVED)
                continue;
            TalentSpellPos const* pos = GetTalentSpellPos(spellId);
            if (!pos)
                continue;
            auto itr = talents.find(pos->talent_id);
            if (itr == talents.end() || itr->second < pos->rank)
                talents[pos->talent_id] = pos->rank;
        }
        return talents;
    }

    // Only hunter pets have talents.
    std::optional<PetData> CapturePet(Player* player)
    {
        Pet* pet = player->GetPet();
        if (!pet || !pet->IsInWorld() || pet->getPetType() != HUNTER_PET || !pet->GetCharmInfo())
            return std::nullopt;

        PetData data;
        data.petNumber = pet->GetCharmInfo()->GetPetNumber();
        data.talents = CapturePetTalents(pet);
        for (uint8 i = 0; i < MAX_UNIT_ACTION_BAR_INDEX; ++i)
            data.bar[i] = pet->GetCharmInfo()->GetActionBarEntry(i)->packedData;
        return data;
    }

    // ---------- storage (acore_characters, tables from data/sql/db-characters) ----------

    std::vector<SetSummary> LoadSummaries(uint32 guid)
    {
        std::vector<SetSummary> sets;
        std::map<uint32, std::size_t> index;
        if (QueryResult result = CharacterDatabase.Query("SELECT set_id, name FROM tofu_talent_set WHERE guid = {} ORDER BY set_id", guid))
        {
            do
            {
                Field* fields = result->Fetch();
                SetSummary summary;
                summary.id = fields[0].Get<uint32>();
                summary.name = fields[1].Get<std::string>();
                index[summary.id] = sets.size();
                sets.push_back(summary);
            } while (result->NextRow());
        }

        if (QueryResult result = CharacterDatabase.Query("SELECT set_id, talent_id, talent_rank FROM tofu_talent_set_talent WHERE guid = {}", guid))
        {
            do
            {
                Field* fields = result->Fetch();
                auto itr = index.find(fields[0].Get<uint32>());
                if (itr == index.end())
                    continue;
                TalentEntry const* talent = sTalentStore.LookupEntry(fields[1].Get<uint32>());
                if (!talent)
                    continue;
                TalentTabEntry const* tab = sTalentTabStore.LookupEntry(talent->TalentTab);
                if (!tab || tab->tabpage > 2)
                    continue;
                sets[itr->second].points[tab->tabpage] += fields[2].Get<uint32>() + 1;
            } while (result->NextRow());
        }
        return sets;
    }

    std::optional<SetData> LoadSet(uint32 guid, uint32 id, bool withBars)
    {
        QueryResult result = CharacterDatabase.Query("SELECT name, class, glyph1, glyph2, glyph3, glyph4, glyph5, glyph6 FROM tofu_talent_set WHERE guid = {} AND set_id = {}", guid, id);
        if (!result)
            return std::nullopt;

        SetData set;
        set.id = id;
        Field* fields = result->Fetch();
        set.name = fields[0].Get<std::string>();
        set.classId = fields[1].Get<uint8>();
        for (uint8 slot = 0; slot < MAX_GLYPH_SLOT_INDEX; ++slot)
            set.glyphs[slot] = fields[2 + slot].Get<uint32>();

        if (QueryResult talents = CharacterDatabase.Query("SELECT talent_id, talent_rank FROM tofu_talent_set_talent WHERE guid = {} AND set_id = {}", guid, id))
        {
            do
            {
                Field* row = talents->Fetch();
                set.talents[row[0].Get<uint32>()] = row[1].Get<uint8>();
            } while (talents->NextRow());
        }

        if (withBars)
        {
            if (QueryResult bars = CharacterDatabase.Query("SELECT button, action, type FROM tofu_talent_set_action WHERE guid = {} AND set_id = {} ORDER BY button", guid, id))
            {
                do
                {
                    Field* row = bars->Fetch();
                    set.bars.push_back({ row[0].Get<uint8>(), row[1].Get<uint32>(), row[2].Get<uint8>() });
                } while (bars->NextRow());
            }
        }
        return set;
    }

    std::optional<PetData> LoadPet(uint32 guid, uint32 id, uint32 petNumber)
    {
        PetData data;
        data.petNumber = petNumber;
        bool found = false;

        if (QueryResult talents = CharacterDatabase.Query("SELECT talent_id, talent_rank FROM tofu_talent_set_pet_talent WHERE guid = {} AND set_id = {} AND pet_number = {}", guid, id, petNumber))
        {
            found = true;
            do
            {
                Field* row = talents->Fetch();
                data.talents[row[0].Get<uint32>()] = row[1].Get<uint8>();
            } while (talents->NextRow());
        }

        if (QueryResult bar = CharacterDatabase.Query("SELECT slot, packed FROM tofu_talent_set_pet_bar WHERE guid = {} AND set_id = {} AND pet_number = {}", guid, id, petNumber))
        {
            found = true;
            do
            {
                Field* row = bar->Fetch();
                uint8 slot = row[0].Get<uint8>();
                if (slot < MAX_UNIT_ACTION_BAR_INDEX)
                    data.bar[slot] = row[1].Get<uint32>();
            } while (bar->NextRow());
        }

        if (!found)
            return std::nullopt;
        return data;
    }

    void AppendPet(CharacterDatabaseTransaction trans, uint32 guid, uint32 id, PetData const& pet)
    {
        trans->Append("DELETE FROM tofu_talent_set_pet_talent WHERE guid = {} AND set_id = {} AND pet_number = {}", guid, id, pet.petNumber);
        trans->Append("DELETE FROM tofu_talent_set_pet_bar WHERE guid = {} AND set_id = {} AND pet_number = {}", guid, id, pet.petNumber);
        for (auto const& [talentId, rank] : pet.talents)
            trans->Append("INSERT INTO tofu_talent_set_pet_talent (guid, set_id, pet_number, talent_id, talent_rank) VALUES ({}, {}, {}, {}, {})", guid, id, pet.petNumber, talentId, uint32(rank));
        for (uint8 slot = 0; slot < MAX_UNIT_ACTION_BAR_INDEX; ++slot)
            trans->Append("INSERT INTO tofu_talent_set_pet_bar (guid, set_id, pet_number, slot, packed) VALUES ({}, {}, {}, {}, {})", guid, id, pet.petNumber, uint32(slot), pet.bar[slot]);
    }

    void AppendBars(CharacterDatabaseTransaction trans, uint32 guid, uint32 id, std::vector<BarButton> const& bars)
    {
        trans->Append("DELETE FROM tofu_talent_set_action WHERE guid = {} AND set_id = {}", guid, id);
        for (BarButton const& b : bars)
            trans->Append("INSERT INTO tofu_talent_set_action (guid, set_id, button, action, type) VALUES ({}, {}, {}, {}, {})", guid, id, uint32(b.button), b.action, uint32(b.type));
    }

    void AppendGlyphs(CharacterDatabaseTransaction trans, uint32 guid, uint32 id, std::array<uint32, MAX_GLYPH_SLOT_INDEX> const& g)
    {
        trans->Append("UPDATE tofu_talent_set SET glyph1 = {}, glyph2 = {}, glyph3 = {}, glyph4 = {}, glyph5 = {}, glyph6 = {} WHERE guid = {} AND set_id = {}", g[0], g[1], g[2], g[3], g[4], g[5], guid, id);
    }

    // Writes the player's current active spec into set id (new or overwritten). The name is validated by the caller.
    void WriteSet(Player* player, uint32 id, std::string const& name)
    {
        uint32 const guid = player->GetGUID().GetCounter();
        TalentMap const talents = CaptureTalents(player);

        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        trans->Append("DELETE FROM tofu_talent_set WHERE guid = {} AND set_id = {}", guid, id);
        trans->Append("DELETE FROM tofu_talent_set_talent WHERE guid = {} AND set_id = {}", guid, id);
        trans->Append("DELETE FROM tofu_talent_set_pet_talent WHERE guid = {} AND set_id = {}", guid, id);
        trans->Append("DELETE FROM tofu_talent_set_pet_bar WHERE guid = {} AND set_id = {}", guid, id);
        trans->Append("INSERT INTO tofu_talent_set (guid, set_id, name, class, saved_at) VALUES ({}, {}, '{}', {}, {})", guid, id, name, uint32(player->getClass()), uint32(GameTime::GetGameTime().count()));
        for (auto const& [talentId, rank] : talents)
            trans->Append("INSERT INTO tofu_talent_set_talent (guid, set_id, talent_id, talent_rank) VALUES ({}, {}, {}, {})", guid, id, talentId, uint32(rank));
        AppendGlyphs(trans, guid, id, CaptureGlyphs(player));
        AppendBars(trans, guid, id, CaptureBars(player));
        if (std::optional<PetData> pet = CapturePet(player))
            AppendPet(trans, guid, id, *pet);
        CharacterDatabase.DirectCommitTransaction(trans);

        player->UpdatePlayerSetting(SETTING_SOURCE, SETTING_ACTIVE_SET + player->GetActiveSpec(), id);
    }

    void DeleteSet(uint32 guid, uint32 id)
    {
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        trans->Append("DELETE FROM tofu_talent_set WHERE guid = {} AND set_id = {}", guid, id);
        trans->Append("DELETE FROM tofu_talent_set_talent WHERE guid = {} AND set_id = {}", guid, id);
        trans->Append("DELETE FROM tofu_talent_set_action WHERE guid = {} AND set_id = {}", guid, id);
        trans->Append("DELETE FROM tofu_talent_set_pet_talent WHERE guid = {} AND set_id = {}", guid, id);
        trans->Append("DELETE FROM tofu_talent_set_pet_bar WHERE guid = {} AND set_id = {}", guid, id);
        CharacterDatabase.DirectCommitTransaction(trans);
    }

    uint32 ActiveSetId(Player* player)
    {
        return player->GetPlayerSetting(SETTING_SOURCE, SETTING_ACTIVE_SET + player->GetActiveSpec()).value;
    }

    // Keeps the active spec's set current: bars, glyphs, and the pet that is out, only while the talents still match it.
    void SyncActiveSet(Player* player)
    {
        uint32 const id = ActiveSetId(player);
        if (!id)
            return;
        uint32 const guid = player->GetGUID().GetCounter();
        std::optional<SetData> set = LoadSet(guid, id, false);
        if (!set || set->classId != player->getClass() || set->talents != CaptureTalents(player))
            return;

        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        AppendGlyphs(trans, guid, id, CaptureGlyphs(player));
        AppendBars(trans, guid, id, CaptureBars(player));
        if (std::optional<PetData> pet = CapturePet(player))
            AppendPet(trans, guid, id, *pet);
        CharacterDatabase.DirectCommitTransaction(trans);
    }

    // ---------- applying ----------

    std::vector<std::pair<uint32, uint8>> SortedForLearning(TalentMap const& talents)
    {
        std::vector<std::pair<uint32, uint8>> order(talents.begin(), talents.end());
        std::sort(order.begin(), order.end(), [](auto const& a, auto const& b)
        {
            TalentEntry const* ta = sTalentStore.LookupEntry(a.first);
            TalentEntry const* tb = sTalentStore.LookupEntry(b.first);
            uint32 const rowA = ta ? ta->Row : 0;
            uint32 const rowB = tb ? tb->Row : 0;
            if (rowA != rowB)
                return rowA < rowB;
            uint32 const colA = ta ? ta->Col : 0;
            uint32 const colB = tb ? tb->Col : 0;
            if (colA != colB)
                return colA < colB;
            return a.first < b.first;
        });
        return order;
    }

    uint32 PointsIn(TalentMap const& talents)
    {
        uint32 points = 0;
        for (auto const& entry : talents)
            points += entry.second + 1;
        return points;
    }

    // Gives the pet the saved talents (through the normal pet talent rules) and its saved action bar.
    void ApplyPet(Player* player, Pet* pet, PetData const& data)
    {
        if (CapturePetTalents(pet) != data.talents)
        {
            pet->resetTalents();
            // Repeated passes, because a talent can depend on one later in the order (an arrow within a row).
            auto const order = SortedForLearning(data.talents);
            for (uint32 pass = 0; pass < MAX_TALENT_RANK + 1; ++pass)
            {
                TalentMap const before = CapturePetTalents(pet);
                for (auto const& [talentId, rank] : order)
                {
                    auto itr = before.find(talentId);
                    if (itr == before.end() || itr->second < rank)
                        player->LearnPetTalent(pet->GetGUID(), talentId, rank);
                }
                if (CapturePetTalents(pet) == before)
                    break;
            }
        }

        CharmInfo* charmInfo = pet->GetCharmInfo();
        if (!charmInfo)
            return;
        for (uint8 slot = 0; slot < MAX_UNIT_ACTION_BAR_INDEX; ++slot)
        {
            uint32 const packed = data.bar[slot];
            uint32 const action = UNIT_ACTION_BUTTON_ACTION(packed);
            ActiveStates const type = ActiveStates(UNIT_ACTION_BUTTON_TYPE(packed));
            bool const isSpell = type == ACT_PASSIVE || type == ACT_DISABLED || type == ACT_ENABLED;
            if (isSpell && action && !pet->HasSpell(action))
                continue;
            charmInfo->SetActionBar(slot, action, type);
            if (isSpell && action && type != ACT_PASSIVE)
                if (SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(action))
                    pet->ToggleAutocast(spellInfo, type == ACT_ENABLED);
        }
        player->PetSpellInitialize();
        player->SendTalentsInfoData(true);
    }

    // Every spell, talent, and glyph spell the player has in the active spec.
    std::unordered_set<uint32> KnownSpecSpells(Player* player)
    {
        std::unordered_set<uint32> known;
        uint8 const spec = player->GetActiveSpec();
        for (auto const& [spellId, spell] : player->GetSpellMap())
            if (spell && spell->State != PLAYERSPELL_REMOVED && spell->Active && spell->IsInSpec(spec))
                known.insert(spellId);
        for (auto const& [spellId, talent] : player->GetTalentMap())
            if (talent && talent->State != PLAYERSPELL_REMOVED && talent->IsInSpec(spec))
                known.insert(spellId);
        for (uint8 slot = 0; slot < MAX_GLYPH_SLOT_INDEX; ++slot)
            if (GlyphPropertiesEntry const* glyph = sGlyphPropertiesStore.LookupEntry(player->GetGlyph(slot)))
                known.insert(glyph->SpellId);
        return known;
    }

    // Removes the auras the player cast that must not outlive the swap (see the file comment), from one unit.
    // Only positive auras: lockouts and markers the player cast (Forbearance, Weakened Soul, Hypothermia, Sated,
    // Exhaustion, the immunity markers) must stay, or a load would allow a second immunity or Bloodlust.
    void ClearAurasOn(Player* player, Unit* target, std::unordered_set<uint32> const& lost, std::unordered_set<uint32> const& ownChains, uint32 classFamily)
    {
        std::set<uint32> remove;
        for (auto const& [spellId, application] : target->GetAppliedAuras())
        {
            Aura const* aura = application ? application->GetBase() : nullptr;
            if (!aura || aura->IsRemoved() || !application->IsPositive() || aura->GetCasterGUID() != player->GetGUID() || aura->GetCastItemGUID())
                continue;

            if (lost.count(aura->GetId()))
            {
                remove.insert(aura->GetId());
                continue;
            }
            if (SpellInfo const* trigger = aura->GetTriggeredByAuraSpellInfo())
                if (lost.count(trigger->Id))
                {
                    remove.insert(aura->GetId());
                    continue;
                }

            if (!g_Config.clearOwnBuffs || aura->IsPassive())
                continue;
            SpellInfo const* info = aura->GetSpellInfo();
            if (!info || info->SpellFamilyName != classFamily || !ownChains.count(sSpellMgr->GetFirstSpellInChain(info->Id)))
                continue;
            // The player's own stances, presences, and forms stay (one the new set lacks was removed above).
            if (target == player && info->HasAura(SPELL_AURA_MOD_SHAPESHIFT))
                continue;
            remove.insert(aura->GetId());
        }

        for (uint32 spellId : remove)
            target->RemoveAurasDueToSpell(spellId, player->GetGUID());
    }

    // before: every spell, talent, and glyph spell the player had before the load (KnownSpecSpells).
    void ClearAuras(Player* player, std::unordered_set<uint32> const& lost, std::unordered_set<uint32> const& before)
    {
        uint32 classFamily = 0;
        if (ChrClassesEntry const* classEntry = sChrClassesStore.LookupEntry(player->getClass()))
            classFamily = classEntry->spellfamily;

        // The own-buff sweep covers only spells the player could cast itself (by the first rank of each chain).
        std::unordered_set<uint32> ownChains;
        for (uint32 spellId : before)
            ownChains.insert(sSpellMgr->GetFirstSpellInChain(spellId));

        ClearAurasOn(player, player, lost, ownChains, classFamily);

        Group* group = player->GetGroup();
        if (!group)
            return;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || member == player || !member->IsInWorld() || member->GetMap() != player->GetMap())
                continue;
            ClearAurasOn(player, member, lost, ownChains, classFamily);
            if (Pet* pet = member->GetPet())
                if (pet->IsInWorld())
                    ClearAurasOn(player, pet, lost, ownChains, classFamily);
        }
    }

    // As Player::ActivateSpec: remove the player's single-target auras on others that the new spec cannot cast.
    void ClearSingleCastAuras(Player* player)
    {
        Unit::AuraList& auras = player->GetSingleCastAuras();
        for (auto itr = auras.begin(); itr != auras.end();)
        {
            Aura* aura = *itr;
            if (!player->HasActiveSpell(aura->GetId()) && !player->HasTalent(aura->GetId(), player->GetActiveSpec()) && !aura->GetCastItemGUID())
            {
                aura->Remove();
                itr = auras.begin();
            }
            else
                ++itr;
        }
    }

    void StartLoadCooldowns(Player* player)
    {
        for (uint32 spellId : g_Config.cooldownOnLoad)
        {
            if (!player->HasActiveSpell(spellId))
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info || player->GetSpellHistory()->HasCooldown(info))
                continue;
            player->GetSpellHistory()->StartCooldown(info, 0);
            if (uint32 remaining = player->GetSpellHistory()->GetRemainingCooldown(info))
            {
                WorldPacket data;
                player->BuildCooldownPacket(data, SPELL_COOLDOWN_FLAG_NONE, spellId, remaining);
                player->SendDirectMessage(&data);
            }
        }
    }

    // Why the player cannot load a set right now, or empty.
    std::string LoadRefusal(Player* player)
    {
        if (IsBot(player))
            return "Bots cannot use talent sets.";
        if (player->GetPlayerSetting(CHALLENGE_SETTING_SOURCE, CHALLENGE_IRON_MAN).value)
            return "Iron Man characters cannot use talent sets.";
        if (!player->IsAlive())
            return "You cannot change talents while dead.";
        if (player->IsInCombat())
            return "You cannot change talents in combat.";
        if (player->duel)
            return "You cannot change talents during a duel.";
        if (player->InBattleground() || player->InArena() || player->GetMap()->IsBattlegroundOrArena())
            return "You cannot change talents in a battleground or arena.";
        if (player->IsInFlight())
            return "You cannot change talents on a flight path.";
        if (player->GetVehicle())
            return "You cannot change talents in a vehicle.";
        if (player->IsMounted())
            return "Dismount first.";
        return "";
    }

    void LoadSetInto(Player* player, uint32 id)
    {
        std::string const refusal = LoadRefusal(player);
        if (!refusal.empty())
        {
            Notify(player, refusal);
            return;
        }

        uint32 const guid = player->GetGUID().GetCounter();
        if (g_Config.loadCost && !player->HasEnoughMoney(g_Config.loadCost))
        {
            Notify(player, "Loading a talent set costs " + MoneyText(g_Config.loadCost) + ".");
            return;
        }

        // The set being left keeps the buttons, glyphs, and pet it had.
        SyncActiveSet(player);

        std::optional<SetData> set = LoadSet(guid, id, true);
        if (!set)
        {
            Notify(player, "That talent set no longer exists.");
            return;
        }
        if (set->classId != player->getClass())
        {
            Notify(player, "That talent set belongs to another class.");
            return;
        }

        // The reset takes off an offhand that only Titan's Grip or a shaman's Dual Wield allowed (to the bags, or by mail
        // when they are full), and learning the talent again does not put it back. Refuse when it would be mailed, and
        // put it back below once the new set allows it.
        ObjectGuid offhandGuid;
        if (Item* offhand = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND))
        {
            if (player->CanTitanGrip() || (player->getClass() == CLASS_SHAMAN && player->CanDualWield()))
            {
                ItemPosCountVec dest;
                if (player->CanStoreItem(NULL_BAG, NULL_SLOT, dest, offhand, false) != EQUIP_ERR_OK)
                {
                    Notify(player, "Free a bag slot for your offhand first.");
                    return;
                }
            }
            offhandGuid = offhand->GetGUID();
        }

        std::unordered_set<uint32> const before = KnownSpecSpells(player);

        // As Player::ActivateSpec: stop casting, send away the pet and everything summoned or controlled.
        if (player->IsNonMeleeSpellCast(false))
            player->InterruptNonMeleeSpells(false);
        if (Pet* pet = player->GetPet())
            player->RemovePet(pet, PET_SAVE_NOT_IN_SLOT);
        // A pet put away by a teleport would otherwise come back on its own; unslot it with no reagent refund.
        if (player->GetTemporaryUnsummonedPetNumber())
        {
            player->RemovePet(nullptr, PET_SAVE_NOT_IN_SLOT);
            player->SetTemporaryUnsummonedPetNumber(0);
        }
        player->ClearAllReactives();
        player->UnsummonAllTotems();
        player->RemoveAllControlled();

        if (g_Config.includeBars)
            player->SendActionButtons(2);   // the client clears its bars until the new ones arrive

        if (g_Config.includeGlyphs)
            for (uint8 slot = 0; slot < MAX_GLYPH_SLOT_INDEX; ++slot)
                if (GlyphPropertiesEntry const* glyph = sGlyphPropertiesStore.LookupEntry(player->GetGlyph(slot)))
                    player->RemoveAurasDueToSpell(glyph->SpellId);

        // Free reset of the active spec (no cost, no reset counter); it also handles Titan's Grip, Dual Wield, and the
        // offhand. With no talents spent it does nothing, which is fine.
        player->resetTalents(true);

        // Through the normal talent rules, lowest tier first, in repeated passes, because a talent can depend on one
        // later in the order (an arrow within a row). A pass that learns nothing ends it.
        auto const order = SortedForLearning(set->talents);
        std::set<uint32> learned;
        for (uint32 pass = 0; pass < MAX_TALENT_RANK + 1 && learned.size() < order.size(); ++pass)
        {
            std::size_t const learnedBefore = learned.size();
            for (auto const& [talentId, rank] : order)
            {
                if (learned.count(talentId))
                    continue;
                TalentEntry const* talent = sTalentStore.LookupEntry(talentId);
                if (!talent || rank >= MAX_TALENT_RANK || !talent->RankID[rank])
                {
                    learned.insert(talentId);   // not learnable at all; do not retry
                    continue;
                }
                player->LearnTalent(talentId, rank);
                if (player->HasTalent(talent->RankID[rank], player->GetActiveSpec()))
                    learned.insert(talentId);
            }
            if (learned.size() == learnedBefore)
                break;
        }
        TalentMap const nowTalents = CaptureTalents(player);
        uint32 learnedPoints = 0;
        for (auto const& [talentId, rank] : set->talents)
        {
            auto itr = nowTalents.find(talentId);
            if (itr != nowTalents.end())
                learnedPoints += std::min(itr->second, rank) + 1;
        }

        if (g_Config.includeGlyphs)
        {
            uint32 const enabledSlots = player->GetUInt32Value(PLAYER_GLYPHS_ENABLED);
            for (uint8 slot = 0; slot < MAX_GLYPH_SLOT_INDEX; ++slot)
            {
                uint32 glyphId = set->glyphs[slot];
                GlyphPropertiesEntry const* glyph = glyphId ? sGlyphPropertiesStore.LookupEntry(glyphId) : nullptr;
                GlyphSlotEntry const* glyphSlot = sGlyphSlotStore.LookupEntry(player->GetGlyphSlot(slot));
                if (!glyph || !(enabledSlots & (1 << slot)) || (glyphSlot && glyph->TypeFlags != glyphSlot->TypeFlags))
                    glyphId = 0;
                if (glyphId)
                    player->CastSpell(player, glyph->SpellId, TriggerCastFlags(TRIGGERED_FULL_MASK & ~(TRIGGERED_IGNORE_SHAPESHIFT | TRIGGERED_IGNORE_CASTER_AURASTATE)));
                player->SetGlyph(slot, glyphId, true);
            }
        }

        // Everything the player had before and does not have now.
        std::unordered_set<uint32> lost;
        std::unordered_set<uint32> const after = KnownSpecSpells(player);
        for (uint32 spellId : before)
            if (!after.count(spellId))
                lost.insert(spellId);

        ClearAuras(player, lost, before);
        ClearSingleCastAuras(player);

        // As Player::ActivateSpec: Righteous Fury goes, form bonuses are re-checked, and the offhand re-checked.
        if (player->getClass() == CLASS_PALADIN)
            player->RemoveAurasDueToSpell(25780);
        for (AuraEffect* aurEff : player->GetAuraEffectsByType(SPELL_AURA_MOD_SHAPESHIFT))
        {
            aurEff->HandleShapeshiftBoosts(player, false);
            aurEff->HandleShapeshiftBoosts(player, true);
        }
        player->AutoUnequipOffhandIfNeed();

        // The offhand the reset took off goes back on when the new set allows it.
        if (offhandGuid && !player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND))
            if (Item* item = player->GetItemByGuid(offhandGuid))
                if (!item->IsEquipped())
                {
                    uint16 dest;
                    if (player->CanEquipItem(EQUIPMENT_SLOT_OFFHAND, dest, item, false) == EQUIP_ERR_OK)
                        player->SwapItem(item->GetPos(), dest);
                }

        // As a dual spec switch: mana and the current power start from 0.
        Powers const power = player->getPowerType();
        if (power != POWER_MANA)
            player->SetPower(POWER_MANA, 0);
        player->SetPower(power, 0);

        uint32 skipped = 0;
        if (g_Config.includeBars)
        {
            for (uint8 button = 0; button < MAX_ACTION_BUTTONS; ++button)
                player->removeActionButton(button);
            for (BarButton const& b : set->bars)
            {
                uint32 action = b.action;
                // A rank the character has since replaced: use the highest rank it has now.
                if (b.type == ACTION_BUTTON_SPELL && !player->HasActiveSpell(action))
                    for (uint32 rank = sSpellMgr->GetFirstSpellInChain(action); rank; rank = sSpellMgr->GetNextSpellInChain(rank))
                        if (player->HasActiveSpell(rank))
                            action = rank;
                if (!player->addActionButton(b.button, action, b.type))
                    ++skipped;
            }
        }
        player->SendActionButtons(1);

        StartLoadCooldowns(player);

        player->SendTalentsInfoData(false);
        player->UpdatePlayerSetting(SETTING_SOURCE, SETTING_ACTIVE_SET + player->GetActiveSpec(), id);

        if (g_Config.loadCost)
            player->ModifyMoney(-int32(g_Config.loadCost));

        // Each pet the set has talents for gets them at its next summon.
        {
            std::unordered_set<uint32> pets;
            if (QueryResult result = CharacterDatabase.Query("SELECT DISTINCT pet_number FROM tofu_talent_set_pet_talent WHERE guid = {} AND set_id = {}", guid, id))
            {
                do
                    pets.insert(result->Fetch()[0].Get<uint32>());
                while (result->NextRow());
            }
            std::lock_guard<std::mutex> lock(g_PendingPetsMutex);
            if (pets.empty())
                g_PendingPets.erase(guid);
            else
                g_PendingPets[guid] = std::move(pets);
        }

        player->SaveToDB(false, false);

        uint32 const wanted = PointsIn(set->talents);
        LOG_INFO("module", "mod-tofu-character-services: {} (guid {}) loaded talent set {} '{}' into spec {}: {} of {} points, {} buttons skipped, {} copper.", player->GetName(), guid, id, set->name, uint32(player->GetActiveSpec()) + 1, learnedPoints, wanted, skipped, g_Config.loadCost);

        std::string text = "Loaded " + set->name + ": " + std::to_string(learnedPoints) + " of " + std::to_string(wanted) + " points";
        if (learnedPoints < wanted)
            text += " (not enough talent points for the rest)";
        if (skipped)
            text += "; " + std::to_string(skipped) + " action buttons skipped (spells you do not know)";
        text += ".";
        Notify(player, text);
    }

    // ---------- menus ----------

    std::string SetLabel(SetSummary const& set, bool active)
    {
        std::string label = set.name + " (" + std::to_string(set.points[0]) + "/" + std::to_string(set.points[1]) + "/" + std::to_string(set.points[2]) + ")";
        if (active)
            label += " |cff1E7A1E- active|r";
        return label;
    }

    void ShowSetPage(Player* player, Creature* creature, uint32 id)
    {
        uint32 const guid = player->GetGUID().GetCounter();
        std::optional<SetData> set = LoadSet(guid, id, false);
        if (!set)
        {
            TofuTalentSets::ShowPage(player, creature);
            return;
        }

        ClearGossipMenuFor(player);
        SetSummary summary;
        for (SetSummary const& s : LoadSummaries(guid))
            if (s.id == id)
                summary = s;
        bool const active = ActiveSetId(player) == id && set->talents == CaptureTalents(player);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, SetLabel(summary, active), SENDER_SET, id);

        std::string loadPopup = "Load " + set->name + " into your active spec? Your pet, totems, and summons are sent away, your own buffs on yourself and your group are removed, and your mana starts from empty.";
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, Icon("Spell_Holy_MagicalSentry") + "Load into my active spec.", SENDER_LOAD, id, loadPopup, g_Config.loadCost, false);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, Icon("INV_Misc_Note_01") + "Overwrite with my current talents.", SENDER_OVERWRITE, id, "Replace " + set->name + " with your current talents, glyphs, and action bars?", 0, false);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, Icon("INV_Feather_04") + "Rename.", SENDER_RENAME, id, "Type a new name: 1 to 24 letters, digits, spaces, or - _ ( ) / + . ,", 0, true);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, Icon("Spell_ChargeNegative") + "Delete.", SENDER_DELETE, id, "Delete " + set->name + " for good?", 0, false);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Back to my talent sets", SENDER_PAGE, 0);
        SendGossipMenuFor(player, NPC_TEXT_TALENTS, creature->GetGUID());
    }

    uint32 FreeSetId(std::vector<SetSummary> const& sets)
    {
        for (uint32 id = 1; id <= MAX_SETS_LIMIT; ++id)
            if (std::none_of(sets.begin(), sets.end(), [id](SetSummary const& s) { return s.id == id; }))
                return id;
        return 0;
    }

    bool NameTaken(std::vector<SetSummary> const& sets, std::string const& name, uint32 exceptId)
    {
        for (SetSummary const& s : sets)
        {
            if (s.id == exceptId || s.name.size() != name.size())
                continue;
            if (std::equal(s.name.begin(), s.name.end(), name.begin(), [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); }))
                return true;
        }
        return false;
    }
}

namespace TofuTalentSets
{
    void LoadConfig()
    {
        g_Config.enable = sConfigMgr->GetOption<bool>("TofuCharServices.TalentSets.Enable", false);
        g_Config.maxSets = std::clamp<uint32>(sConfigMgr->GetOption<uint32>("TofuCharServices.TalentSets.MaxSets", 10), 1, MAX_SETS_LIMIT);
        g_Config.loadCost = sConfigMgr->GetOption<uint32>("TofuCharServices.TalentSets.LoadCost", 0);
        g_Config.includeGlyphs = sConfigMgr->GetOption<bool>("TofuCharServices.TalentSets.IncludeGlyphs", true);
        g_Config.includeBars = sConfigMgr->GetOption<bool>("TofuCharServices.TalentSets.IncludeActionBars", true);
        g_Config.clearOwnBuffs = sConfigMgr->GetOption<bool>("TofuCharServices.TalentSets.ClearOwnBuffs", true);

        // Only parsed here: config loads before the spell store (World::SetInitialWorldSettings), so StartLoadCooldowns
        // skips an id that is not a spell.
        std::vector<uint32> cooldownOnLoad;
        std::string const list = sConfigMgr->GetOption<std::string>("TofuCharServices.TalentSets.CooldownOnLoadSpells", "11958 23989 14185");
        for (std::string_view token : Acore::Tokenize(list, ' ', false))
        {
            Optional<uint32> spellId = Acore::StringTo<uint32>(token);
            if (!spellId)
            {
                LOG_ERROR("module", "mod-tofu-character-services: TofuCharServices.TalentSets.CooldownOnLoadSpells has '{}', which is not a number; it is ignored.", token);
                continue;
            }
            cooldownOnLoad.push_back(*spellId);
        }
        g_Config.cooldownOnLoad = std::move(cooldownOnLoad);
    }

    bool IsEnabled()
    {
        return g_Config.enable;
    }

    std::string StatusText()
    {
        if (!g_Config.enable)
            return "talent sets off";
        return "talent sets on (" + std::to_string(g_Config.maxSets) + " per character, load " + std::to_string(g_Config.loadCost) + "c, glyphs " + (g_Config.includeGlyphs ? "on" : "off") + ", bars " + (g_Config.includeBars ? "on" : "off") + ", clear own buffs " + (g_Config.clearOwnBuffs ? "on" : "off") + ", " + std::to_string(g_Config.cooldownOnLoad.size()) + " cooldown-on-load spells)";
    }

    void ShowPage(Player* player, Creature* creature)
    {
        ClearGossipMenuFor(player);
        uint32 const guid = player->GetGUID().GetCounter();
        std::vector<SetSummary> const sets = LoadSummaries(guid);

        if (sets.size() < g_Config.maxSets)
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, Icon("Spell_ChargePositive") + "Save my current talents as a new set.", SENDER_SAVE_NEW, 0, "Name the new set: 1 to 24 letters, digits, spaces, or - _ ( ) / + . ,", 0, true);
        else
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, "You have " + std::to_string(g_Config.maxSets) + " sets, the most you can keep. Overwrite or delete one.", SENDER_PAGE, 0);

        uint32 const activeId = ActiveSetId(player);
        bool const activeMatches = activeId && [&]()
        {
            std::optional<SetData> active = LoadSet(guid, activeId, false);
            return active && active->talents == CaptureTalents(player);
        }();
        for (SetSummary const& set : sets)
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, Icon("INV_Misc_Book_11") + SetLabel(set, activeMatches && set.id == activeId), SENDER_SET, set.id);

        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Back to character services", MAIN_SENDER, MAIN_ACTION_BACK);
        SendGossipMenuFor(player, NPC_TEXT_TALENTS, creature->GetGUID());
    }

    bool HandleSelect(Player* player, Creature* creature, uint32 sender, uint32 action)
    {
        if (sender < SENDER_FIRST || sender > SENDER_LAST)
            return false;
        if (!g_Config.enable || IsBot(player))
        {
            CloseGossipMenuFor(player);
            return true;
        }

        uint32 const guid = player->GetGUID().GetCounter();
        switch (sender)
        {
            case SENDER_PAGE:
                ShowPage(player, creature);
                break;
            case SENDER_SET:
                ShowSetPage(player, creature, action);
                break;
            case SENDER_LOAD:
                LoadSetInto(player, action);
                ShowPage(player, creature);
                break;
            case SENDER_OVERWRITE:
                if (std::optional<SetData> set = LoadSet(guid, action, false))
                {
                    WriteSet(player, action, set->name);
                    Notify(player, "Saved your current talents as " + set->name + ".");
                }
                ShowPage(player, creature);
                break;
            case SENDER_DELETE:
                if (std::optional<SetData> set = LoadSet(guid, action, false))
                {
                    DeleteSet(guid, action);
                    for (uint8 spec = 0; spec < MAX_TALENT_SPECS; ++spec)
                        if (player->GetPlayerSetting(SETTING_SOURCE, SETTING_ACTIVE_SET + spec).value == action)
                            player->UpdatePlayerSetting(SETTING_SOURCE, SETTING_ACTIVE_SET + spec, 0);
                    Notify(player, "Deleted " + set->name + ".");
                }
                ShowPage(player, creature);
                break;
            default:
                CloseGossipMenuFor(player);
                break;
        }
        return true;
    }

    bool HandleCode(Player* player, Creature* creature, uint32 sender, uint32 action, char const* code)
    {
        if (sender != SENDER_SAVE_NEW && sender != SENDER_RENAME)
            return false;
        if (!g_Config.enable || IsBot(player))
        {
            CloseGossipMenuFor(player);
            return true;
        }

        uint32 const guid = player->GetGUID().GetCounter();
        std::string const name = Trim(code);
        if (!IsValidSetName(name))
        {
            Notify(player, "A set name is 1 to 24 letters, digits, spaces, or - _ ( ) / + . ,");
            ShowPage(player, creature);
            return true;
        }

        std::vector<SetSummary> const sets = LoadSummaries(guid);
        if (NameTaken(sets, name, sender == SENDER_RENAME ? action : 0))
        {
            Notify(player, "You already have a set named " + name + ".");
            ShowPage(player, creature);
            return true;
        }

        if (sender == SENDER_SAVE_NEW)
        {
            uint32 const id = sets.size() < g_Config.maxSets ? FreeSetId(sets) : 0;
            if (!id)
            {
                Notify(player, "You have " + std::to_string(g_Config.maxSets) + " sets, the most you can keep. Overwrite or delete one.");
                ShowPage(player, creature);
                return true;
            }
            WriteSet(player, id, name);
            Notify(player, "Saved your current talents as " + name + ".");
            ShowPage(player, creature);
            return true;
        }

        if (std::optional<SetData> set = LoadSet(guid, action, false))
        {
            CharacterDatabase.DirectExecute("UPDATE tofu_talent_set SET name = '{}' WHERE guid = {} AND set_id = {}", name, guid, action);
            Notify(player, "Renamed " + set->name + " to " + name + ".");
        }
        ShowPage(player, creature);
        return true;
    }
}

namespace
{
    class TofuTalentSetsPlayerScript : public PlayerScript
    {
    public:
        TofuTalentSetsPlayerScript() : PlayerScript("TofuTalentSetsPlayerScript", { PLAYERHOOK_ON_DELETE_FROM_DB, PLAYERHOOK_ON_LOGOUT }) { }

        // Runs inside the core's character-delete transaction, so the sets go with the character (the core reuses the
        // GUID of a deleted newest character after a restart).
        void OnPlayerDeleteFromDB(CharacterDatabaseTransaction trans, uint32 guid) override
        {
            // Off: the tables may not exist (a missing table stops the worldserver); the startup purge catches up.
            if (!g_Config.enable)
                return;
            trans->Append("DELETE FROM tofu_talent_set WHERE guid = {}", guid);
            trans->Append("DELETE FROM tofu_talent_set_talent WHERE guid = {}", guid);
            trans->Append("DELETE FROM tofu_talent_set_action WHERE guid = {}", guid);
            trans->Append("DELETE FROM tofu_talent_set_pet_talent WHERE guid = {}", guid);
            trans->Append("DELETE FROM tofu_talent_set_pet_bar WHERE guid = {}", guid);
        }

        // The pet is already removed when this runs (WorldSession::LogoutPlayer), so only bars and glyphs are synced.
        void OnPlayerLogout(Player* player) override
        {
            if (!player)
                return;
            {
                std::lock_guard<std::mutex> lock(g_PendingPetsMutex);
                g_PendingPets.erase(player->GetGUID().GetCounter());
            }
            if (g_Config.enable && !IsBot(player))
                SyncActiveSet(player);
        }
    };

    class TofuTalentSetsPetScript : public PetScript
    {
    public:
        TofuTalentSetsPetScript() : PetScript("TofuTalentSetsPetScript", { PETHOOK_ON_PET_ADD_TO_WORLD }) { }

        void OnPetAddToWorld(Pet* pet) override
        {
            if (!g_Config.enable || !pet || pet->getPetType() != HUNTER_PET || !pet->GetCharmInfo())
                return;
            Player* owner = pet->GetOwner();
            if (!owner || IsBot(owner))
                return;

            // A moment later, from the owner's own update, once the pet is fully in the world.
            ObjectGuid const petGuid = pet->GetGUID();
            uint32 const petNumber = pet->GetCharmInfo()->GetPetNumber();
            owner->m_Events.AddEventAtOffset([owner, petGuid, petNumber]()
            {
                Pet* current = owner->GetPet();
                if (!g_Config.enable || !current || current->GetGUID() != petGuid || !current->IsInWorld())
                    return;
                uint32 const guid = owner->GetGUID().GetCounter();
                {
                    std::lock_guard<std::mutex> lock(g_PendingPetsMutex);
                    auto itr = g_PendingPets.find(guid);
                    if (itr == g_PendingPets.end() || !itr->second.erase(petNumber))
                        return;
                    if (itr->second.empty())
                        g_PendingPets.erase(itr);
                }
                uint32 const id = ActiveSetId(owner);
                if (!id)
                    return;
                std::optional<SetData> set = LoadSet(guid, id, false);
                if (!set || set->talents != CaptureTalents(owner))
                    return;
                if (std::optional<PetData> data = LoadPet(guid, id, petNumber))
                    if (CapturePetTalents(current) != data->talents)
                        ApplyPet(owner, current, *data);
            }, 500ms);
        }
    };

    class TofuTalentSetsWorldScript : public WorldScript
    {
    public:
        TofuTalentSetsWorldScript() : WorldScript("TofuTalentSetsWorldScript", { WORLDHOOK_ON_STARTUP }) { }

        // Sets of characters deleted while the module was off, and pets that no longer exist.
        void OnStartup() override
        {
            if (!g_Config.enable)
                return;
            for (char const* table : { "tofu_talent_set", "tofu_talent_set_talent", "tofu_talent_set_action", "tofu_talent_set_pet_talent", "tofu_talent_set_pet_bar" })
                CharacterDatabase.DirectExecute("DELETE t FROM {} t LEFT JOIN characters c ON c.guid = t.guid WHERE c.guid IS NULL", table);
            for (char const* table : { "tofu_talent_set_pet_talent", "tofu_talent_set_pet_bar" })
                CharacterDatabase.DirectExecute("DELETE t FROM {} t LEFT JOIN character_pet p ON p.id = t.pet_number WHERE p.id IS NULL", table);
        }
    };
}

void TofuTalentSets::AddScripts()
{
    new TofuTalentSetsPlayerScript();
    new TofuTalentSetsPetScript();
    new TofuTalentSetsWorldScript();
}
