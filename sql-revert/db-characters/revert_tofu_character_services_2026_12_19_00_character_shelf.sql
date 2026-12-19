-- revert_tofu_character_services_2026_12_19_00_character_shelf.sql
-- Drops the table that tofu_character_services_2026_12_19_00_character_shelf.sql creates. No character is lost: every shelved character simply shows on its account's character list again (an account with more than 10 characters then sends them all, so lower CharactersPerRealm first or keep each account at 10). Run by hand in HeidiSQL against acore_characters only after the module is removed from the build; otherwise the updater creates the table again at the next start.
-- Schema: acore_characters. Re-runnable. No stock rows or tables change.
-- Check: SHOW TABLES FROM acore_characters LIKE 'tofu_character_shelf';  -- expected no rows

DROP TABLE IF EXISTS `tofu_character_shelf`;
