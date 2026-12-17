# mod-tofu-character-services

An AzerothCore module for Tofu Worldview (mod-playerbots fork of azerothcore-wotlk, 3.3.5a). It adds one NPC, **Archivist Ellery Ashby <Character Services>** (creature 900042), whose menu offers:

1. **Arrange character order**: reorder the characters on your account. The new order shows on the character screen. Also available anywhere with the player command `.charorder`.
2. **Change my name**: the client asks for a new name at the character screen after you log out.
3. **Change my race**: the client's race change screen (same faction) opens at the character screen after you log out.
4. **Change my faction**: the client's faction change screen opens at the character screen after you log out. Your mailbox must be empty and you must have no auctions or bids.
5. **Leave combat**: shown only while you are in combat. Refused inside dungeons, raids, battlegrounds, and arenas, and while anything alive is attacking you nearby.
6. **Manage autonomous alts**: your other characters, each marked on or off; turn one on or off, or show its status (`.autoalt start|stop|status <char>`, `.autoalt list`); also a read-only list of every autonomous alt on the realm with its account name.
7. **Alt parties**: every party with its member count; create, join and lead, add one of your alts, remove a member, disband, or list (`.autoalt party ...`).
8. **Toggle AoE loot: ON/OFF** (`.aoeloot on|off`): one option that shows the current state, read from the player setting `mod-aoe-loot` index 0 kept by the Tofu mod-aoe-loot fork (the choice survives relogs and restarts). The new state is shown on screen.
9. **Change EXP rate**: show my XP rate, set a custom XP rate from 1 to 20, reset back to 1 (`.xp view|set|default`). Turning XP gain on or off is left to the Experience Eliminator NPCs.
10. **Toggle Realm-First eligibility: ON/OFF** (`.realmfirst optout on|off`, Tofu fork of mod-realm-first-titles with `RealmFirstTitles.AllowPlayerOptOut = 1`); the new state is shown on screen in yellow. Off keeps the Realm Firsts the character already holds and leaves new ones open for others; turning it back on counts only new progress.
11. **Refresh all cooldowns**: shown only out of combat. Clears every spell and item cooldown (Hearthstone, trinkets, and potions included) and your active pet's, at the price in `TofuCharServices.ResetCooldowns.Cost`. Refused inside dungeons, raids, battlegrounds, and arenas. Debuffs such as Forbearance, Sated, Exhaustion, Hypothermia, and Weakened Soul stay.
12. **Migrate to new account**: moves the character to another account, for good. A warning page comes first (Continue or Cancel); Continue asks for the account name. Refused when the account does not exist, is your own, is a bot account (name prefix `TofuCharServices.Migrate.ExcludedAccountPrefix`), has no free character slot (`CharactersPerRealm`), or, for a death knight, already has `HeroicCharactersPerRealm` death knights; also refused in combat, in a battleground or arena, and while a name, race, or faction change is waiting. An autonomous alt is turned off and taken out of its alt party first. You return to the character screen at once, and the character is on the other account.

13. **Manage my talents**: saved talent sets. Save your active spec as a named set (up to `TofuCharServices.TalentSets.MaxSets`, default 10), then load, overwrite, rename, or delete it. A set keeps your talents, glyphs, all 144 action buttons, and, for a hunter, the talents and action bar of each pet that was out when the set was saved. Loading rebuilds your active spec from the set at no reset cost (or `TalentSets.LoadCost`); your other dual spec is not touched.

Sections 6 to 13 each have their own settings key and are off by default.

While a name, race, or faction change is waiting, the menu shows **Cancel my pending change** instead, which refunds what you paid. Bots cannot use the services.

## How it works

- Character order writes `acore_characters.characters.order`, which the core's character list query already sorts by.
- Name, race, and faction change set the core's at-login flags (`AT_LOGIN_RENAME`, `AT_LOGIN_CHANGE_RACE`, `AT_LOGIN_CHANGE_FACTION`), the same flags as `.character rename`, `.character changerace`, and `.character changefaction`. The core's own character screen handlers then do the conversion (items, spells, reputations, titles, and quests through the stock `player_factionchange_*` tables).
- What was paid for the pending change is kept in the player setting `mod-tofu-character-services` index 0 (`character_settings`, needs `EnablePlayerSettings = 1`).
- Bots are recognized by their headless session, so the module does not depend on mod-playerbots.
- Sections 6 to 10 run the real player command for you through `ChatHandler::ParseCommands`, the same path as typing it, so each module's checks, permissions, challenge locks, and replies apply unchanged, and this module does not link against those modules. Typed input (a party name, an XP rate) comes from the dialog's text box and is validated before it goes into a command. The menus read state with SELECTs only: `character_settings` source `mod_autonomous_altbots` index 0, `tofu_autoalt_party`, `tofu_autoalt_party_member`, and the player settings `mod-realm-first-titles` index 0 and `mod-aoe-loot` index 0. The Autonomous alts menu also has a read-only list of every autonomous alt on the realm (any account) with its level, class, whether it is in the world, and its account name; it cannot change anything.
- Refresh all cooldowns calls `Player::RemoveAllSpellCooldown()` (the call behind the GM command `.cooldown`), then clears the active pet's `m_CreatureSpellCooldowns` and sends the client a clear for each, as `Player::RemoveArenaSpellCooldowns(true)` does. A cooldown that only starts when its aura ends (Stealth, Presence of Mind, Nature's Swiftness while active) is cleared on the server, but its icon stays grey until the aura drops.
- Migrate to new account remembers the destination, sends the client an instant logout, and writes the move in the logout hook (`OnPlayerLogout`, after the core's logout save, which never writes `characters.account`): `UPDATE characters SET account = <id>, order = NULL`, the character cache, and both accounts' `realmcharacters` counts, as the GM command `.character changeaccount` does. Data kept per character moves with it (bags, bank, gold, mail, guild, achievements, settings); data kept per account stays (client macros and keybinds, TCG codes). It runs `.autoalt stop <char>` and `.autoalt party remove <char>` first when they apply.
- If one of those modules renames a command or subcommand, its menu here must change the same way.
- Talent sets (`src/tofu_talent_sets.cpp`, tables `tofu_talent_set`, `tofu_talent_set_talent`, `tofu_talent_set_action`, `tofu_talent_set_pet_talent`, and `tofu_talent_set_pet_bar` in `acore_characters`):
  - A load follows the core's dual spec switch (`Player::ActivateSpec`) and talent reset (`Player::resetTalents(true)`, free and not counted as a reset), then learns the set's talents one by one through `Player::LearnTalent`, lowest tier first, so a set can never break the talent rules; with too few points the rest is skipped and the player is told how many points went in. Talent spell ranks bought from a trainer come back with rank 1 (the core keeps them at spec mask 0).
  - Nothing from the tree being left carries over: the load is refused for bots, when dead, in combat, in a duel, in a battleground or arena, on a flight path, in a vehicle, while mounted (a mounted hunter's pet is only put away and would come back), and for an Iron Man character (`mod-challenge-modes` setting 7); the pet, totems, guardians, and charmed units are sent away, and a pet put away by a teleport is unslotted (no reagent refund); every positive aura the player cast from a spell, talent, or glyph the new set lacks, and every positive aura those triggered, is removed from the player, group members, and their pets on the same map; with `TalentSets.ClearOwnBuffs` every other positive, non-passive aura from the player's own spellbook spells goes too (talents change a buff's strength when it is cast), except the player's own stances, presences, and forms; negative auras (Forbearance, Weakened Soul, Hypothermia, Sated, Exhaustion) always stay; buffs on players outside the group are not touched; single-target auras on others, Righteous Fury, and form bonuses are cleared as `ActivateSpec` does; mana and the current power go to 0, as a dual spec switch does; the spells in `TalentSets.CooldownOnLoadSpells` (Cold Snap, Readiness, Preparation) start their cooldown when the new set has them; other cooldowns are kept (the core tracks them by spell id).
  - Offhand: the core's reset takes off an offhand that only Titan's Grip or a shaman's Dual Wield allowed; the load is refused when it would not fit in the bags (the core would mail it), and it is put back on once the new set allows it.
  - Bars: before a load and at logout, the set the active spec was last loaded from or saved to (player setting `mod-tofu-character-services` index 1 + spec) is synced with the current buttons, glyphs, and pet, only while the talents still match it exactly. A spell button saved with a rank the character has since replaced gets the highest rank it has now; a button whose spell is unknown after a load stays empty (the core would delete it at the next login anyway).
  - Pets: after a load, the first time each pet the set has talents for (`character_pet.id`) is called before logout, it is given them through `Player::LearnPetTalent`, with its saved action bar and autocast, half a second later (the core resets a pet's talents itself when the owner loses Beast Mastery's extra pet points). Later summons leave the pet alone, so pet talents the player changes are kept, and saved into the set at the next save, or at a load while the pet is out.
  - Rows go with the character (`OnPlayerDeleteFromDB`), and at startup rows of missing characters and pets are purged (both only while `TalentSets.Enable` is on, since a missing table would stop the worldserver).

## Install

1. Clone into the deploy set as `mod-tofu-character-services` (the folder name sets the loader name `Addmod_tofu_character_servicesScripts`).
2. Re-run CMake and build worldserver.
3. Copy `conf/mod_tofu_character_services.conf.dist` to `configs/modules/mod_tofu_character_services.conf` and set `TofuCharServices.Enable = 1`.
4. Start the worldserver (the updater applies `data/sql/db-world/updates/*.sql` and `data/sql/db-characters/*.sql`), then `.npc add 900042`.

Removing it: take the folder out of the build, rebuild, then run `sql-revert/db-world/revert_tofu_character_services_2026_11_22_00_archivist.sql` and `sql-revert/db-characters/revert_tofu_character_services_2026_12_17_00_talent_sets.sql` (drops every saved talent set) by hand. Saved character orders stay; the core keeps honoring them.

## Notes

- With `.charorder` on, `.char` stops working as an abbreviation of `.character`. Type `.chara` or the full name.
- The menu icons are stock 3.3.5a icon names, and the class colors are darkened to stay readable on the parchment.

## Credits

- Character ordering is ported from [Souicia/mod-character-order](https://github.com/Souicia/mod-character-order) (commit 2270973, MIT; see `NOTICE`).
- Menu style (inline icons on each option) after [azerothcore/mod-npc-services](https://github.com/azerothcore/mod-npc-services); no code is copied from it.
