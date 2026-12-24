-- tofu_character_services_2026_12_24_00_unstuck.sql (mod-tofu-character-services module SQL)
-- What: ties the stock Stuck spell (7355) to this module's script spell_tofu_unstuck (src/tofu_unstuck.cpp), which replaces the spell's effect when the Journal's Unstuck button cast it and leaves every other cast stock.
-- IDs: none. Stock rows: none change; stock spell_script_names has no row for 7355 (read at core 020e207).
-- Schema: acore_world. Applied by the worldserver's updater as a module file (state MODULE). Re-runnable: DELETE, then INSERT with fixed values, on this row only.
-- Apply: worldserver restart.
-- Check:
--   SELECT spell_id, ScriptName FROM acore_world.spell_script_names WHERE spell_id = 7355;  -- expected 7355, spell_tofu_unstuck
-- Revert: sql-revert/db-world/revert_tofu_character_services_2026_12_24_00_unstuck.sql (run by hand after removing the module; the updater never runs it).

DELETE FROM `spell_script_names` WHERE `spell_id` = 7355 AND `ScriptName` = 'spell_tofu_unstuck';
INSERT INTO `spell_script_names` (`spell_id`, `ScriptName`) VALUES
(7355, 'spell_tofu_unstuck');
