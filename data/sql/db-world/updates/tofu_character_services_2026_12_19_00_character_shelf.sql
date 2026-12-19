-- tofu_character_services_2026_12_19_00_character_shelf.sql (mod-tofu-character-services module SQL)
-- What: the greeting of Archivist Ellery Ashby's Character shelf pages, npc_text 900085.
-- IDs: registry/ids.tsv in wow-tofuworld-internal, npc_text 900085. No stock rows change.
-- Schema: acore_world. Applied by the worldserver's updater as a module file (state MODULE). Re-runnable: DELETE, then INSERT with fixed values, on this file's ID only.
-- Apply: worldserver restart. A new text, so no client Cache deletion is needed now; after a later change to it, players relaunch through the Tofu launcher (clears Cache).
-- Check: SELECT ID FROM acore_world.npc_text WHERE ID = 900085;  -- expected 900085
-- Revert: sql-revert/db-world/revert_tofu_character_services_2026_12_19_00_character_shelf.sql (run by hand after removing the module; the updater never runs it).

DELETE FROM `npc_text` WHERE `ID` = 900085;
INSERT INTO `npc_text` (`ID`, `text0_0`, `text0_1`, `BroadcastTextID0`, `lang0`, `Probability0`, `VerifiedBuild`) VALUES
(900085, 'Your ledger shows nine names at a time, $n. Every other page stays on my shelf, safe and unchanged, until you want it back.$B$BA character on the shelf keeps everything it has earned, and it still counts for your Journal.', 'Your ledger shows nine names at a time, $n. Every other page stays on my shelf, safe and unchanged, until you want it back.$B$BA character on the shelf keeps everything it has earned, and it still counts for your Journal.', 0, 0, 1, 0);
