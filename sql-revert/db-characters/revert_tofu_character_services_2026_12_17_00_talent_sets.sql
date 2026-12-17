-- revert_tofu_character_services_2026_12_17_00_talent_sets.sql
-- Drops the five talent set tables that tofu_character_services_2026_12_17_00_talent_sets.sql creates. Every saved talent set of every character is lost; back up acore_characters first. Run by hand in HeidiSQL against acore_characters only after the module is removed from the build; otherwise the updater creates the tables again at the next start. The player settings index 1 and 2 of source mod-tofu-character-services (the set each spec was last loaded from) stay and are ignored.
-- Schema: acore_characters. Re-runnable. No stock rows or tables change.
-- Check: SHOW TABLES FROM acore_characters LIKE 'tofu_talent_set%';  -- expected no rows

DROP TABLE IF EXISTS `tofu_talent_set_pet_bar`;
DROP TABLE IF EXISTS `tofu_talent_set_pet_talent`;
DROP TABLE IF EXISTS `tofu_talent_set_action`;
DROP TABLE IF EXISTS `tofu_talent_set_talent`;
DROP TABLE IF EXISTS `tofu_talent_set`;
