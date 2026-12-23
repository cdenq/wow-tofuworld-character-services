-- tofu_character_services_2026_12_19_00_character_shelf.sql (mod-tofu-character-services module SQL)
-- What: removes npc_text 900085, the text of the Archivist's old Character shelf pages. The shelf is in the Journal's Character Services page now, which needs no database text.
-- IDs: registry/ids.tsv in wow-tofuworld-internal, npc_text 900085 (retired). No stock rows change.
-- Schema: acore_world. Applied by the worldserver's updater as a module file (state MODULE). Re-runnable.
-- Apply: worldserver restart.
-- Check: SELECT COUNT(*) FROM acore_world.npc_text WHERE ID = 900085;  -- expected 0

DELETE FROM `npc_text` WHERE `ID` = 900085;
