/*
 * mod-tofu-character-services: what other modules may call.
 *
 * mod-forever-journal's Character Services page (src/JournalTofuServices.cpp there, included behind __has_include) reads
 * the state with the functions below and runs every button through Act. All of it is for the player's own character and
 * account, except Realm(), which lists names, levels, and classes only. Call from the world thread.
 *
 * A row is a list of plain values; the caller escapes them for its wire format.
 */

#ifndef TOFU_CHARACTER_SERVICES_API_H
#define TOFU_CHARACTER_SERVICES_API_H

#include <string>
#include <vector>

class Player;

namespace TofuCharServices
{
    using Row = std::vector<std::string>;

    // <key>, <value>, one row for each:
    //   account          the account's name
    //   unstuck          1 when offered; unstuckLeft seconds of cooldown, unstuckPct health and mana on arrival, unstuckTo where it goes now, unstuckNo why not now (empty: it can)
    //   leave            1 when offered; leaveLeft, leaveNo
    //   refresh          1 when offered; refreshNo, refreshCost copper
    //   pending          the change waiting for the character screen: name, race, faction, or empty
    //   nameCost, raceCost, factionCost copper; migrate 1 when offered
    //   aoe, realm       1 on, 0 off, -1 not offered
    //   trackHerbs, trackOre, trackFish, glowHerbs, glowOre, glowQuest    the same for each kind of Node Tracking and Node Glow; when offered also each key with No: why the character gets nothing from it (empty: it does)
    //   xp               the character's rate, or -1 when not offered; xpMax the highest it can pick; when offered also xpNo why the rate cannot change now (empty: it can), xpPaused 1 while experience is paused, xpPauseNo why it cannot be paused, xpPauseCost copper for either
    //   shelf            1 when offered; maxActive
    //   talents          1 when offered; maxSets, loadCost copper
    //   alts             1 when offered
    std::vector<Row> Overview(Player* player);

    // The account's characters in character screen order: <guid>, <name>, <level>, <race>, <gender 0 male 1 female>, <class>, <1 on the shelf>, <1 the character being played>, <1 an autonomous alt>, <1 fallen: it died on Hardcore>.
    std::vector<Row> Roster(Player* player);

    // Every autonomous alt on the realm: <name>, <level>, <class>, <1 in the world now>.
    std::vector<Row> Realm(Player* player);

    // The character's talent sets: <id>, <name>, <points tree 1>, <2>, <3>, <1 active>.
    std::vector<Row> TalentSets(Player* player);

    // One set: "T", <Talent.dbc id>, <rank from 1> for each talent, "G", <1 major 0 minor>, <spell> for each glyph.
    std::vector<Row> TalentSet(Player* player, unsigned int id);

    // Runs a button. The answer is a yellow line on screen and in chat, as every service gives. False for an action that does not exist.
    //   name, race, faction, cancel, unstuck, leave, refresh, xpreset          no values
    //   migrate <account name>, aoe <1 or 0>, realm <1 or 0>, track <herbs, ore, fish, or all> <1 or 0>, glow <herbs, ore, quest, or all> <1 or 0>, xp <rate>, xppause <1 pause or 0 resume>
    //   order <guid> <up, down, top, or bottom>, shelve <guid>, take <guid>, swap <shelved guid> <listed guid>
    //   setsave <name>, setload <id>, setover <id>, setname <id> <name>, setdel <id>
    bool Act(Player* player, std::string const& action, std::string const& a, std::string const& b);
}

#endif
