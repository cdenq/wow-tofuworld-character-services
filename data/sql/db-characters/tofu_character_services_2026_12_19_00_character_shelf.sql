-- tofu_character_services_2026_12_19_00_character_shelf.sql (mod-tofu-character-services module SQL)
-- What: the character shelf of Archivist Ellery Ashby (tofu_character_shelf.cpp): one row per shelved character. A shelved character stays on its account and is left out of the character list (core patch 0007, Tofu.CharacterShelf.EnumHooks = 1). notice is 1 when the shelf moved the character there by itself to keep the list at TofuCharServices.Shelf.MaxActive, until the account's next login names it in chat.
-- Schema: acore_characters. Applied by the worldserver's updater as a module file (state MODULE). Re-runnable (CREATE TABLE IF NOT EXISTS). No stock rows or tables change.
-- Rows are deleted with the character (OnPlayerDeleteFromDB), and at every startup rows of missing characters are purged.
-- Check: SHOW TABLES FROM acore_characters LIKE 'tofu_character_shelf';  -- expected 1 row
-- Revert: sql-revert/db-characters/revert_tofu_character_services_2026_12_19_00_character_shelf.sql (every shelved character comes back to its account's character list; run by hand after the module is removed from the build).

CREATE TABLE IF NOT EXISTS `tofu_character_shelf` (
    `guid` INT UNSIGNED NOT NULL,
    `shelved_at` INT UNSIGNED NOT NULL DEFAULT 0,
    `notice` TINYINT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='mod-tofu-character-services: shelved characters';
