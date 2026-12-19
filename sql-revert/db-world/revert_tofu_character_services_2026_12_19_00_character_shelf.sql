-- revert_tofu_character_services_2026_12_19_00_character_shelf.sql
-- Removes npc_text 900085, which tofu_character_services_2026_12_19_00_character_shelf.sql adds. Run by hand in HeidiSQL against acore_world only after the module is removed from the build; otherwise the updater adds the row back at the next start.
-- Schema: acore_world. Re-runnable. No stock rows change.
-- Check: SELECT COUNT(*) FROM acore_world.npc_text WHERE ID = 900085;  -- expected 0

DELETE FROM `npc_text` WHERE `ID` = 900085;
