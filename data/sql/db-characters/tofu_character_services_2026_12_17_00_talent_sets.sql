-- tofu_character_services_2026_12_17_00_talent_sets.sql (mod-tofu-character-services module SQL)
-- What: the saved talent sets of "Manage my talents" (Archivist Ellery Ashby). A set is one snapshot of a character's active spec: talents (talent id and 0-based rank, as Talent.dbc and Player::LearnTalent count them), the six glyphs, the 144 action buttons, and, per hunter pet (pet_number = character_pet.id), the pet's talents and its 10-slot action bar (CharmInfo packed data).
-- Schema: acore_characters. Applied by the worldserver's updater as a module file (state MODULE). Re-runnable (CREATE TABLE IF NOT EXISTS). No stock rows or tables change.
-- Rows are deleted with the character (OnPlayerDeleteFromDB), and at every startup rows of missing characters and missing pets are purged, because the core reuses the GUID of a deleted newest character after a restart.
-- Check: SHOW TABLES FROM acore_characters LIKE 'tofu_talent_set%';  -- expected 5 rows: tofu_talent_set, tofu_talent_set_action, tofu_talent_set_pet_bar, tofu_talent_set_pet_talent, tofu_talent_set_talent
-- Revert: sql-revert/db-characters/revert_tofu_character_services_2026_12_17_00_talent_sets.sql (drops every saved set; run by hand after the module is removed from the build).

CREATE TABLE IF NOT EXISTS `tofu_talent_set` (
    `guid` INT UNSIGNED NOT NULL,
    `set_id` TINYINT UNSIGNED NOT NULL,
    `name` VARCHAR(24) NOT NULL,
    `class` TINYINT UNSIGNED NOT NULL,
    `saved_at` INT UNSIGNED NOT NULL DEFAULT 0,
    `glyph1` INT UNSIGNED NOT NULL DEFAULT 0,
    `glyph2` INT UNSIGNED NOT NULL DEFAULT 0,
    `glyph3` INT UNSIGNED NOT NULL DEFAULT 0,
    `glyph4` INT UNSIGNED NOT NULL DEFAULT 0,
    `glyph5` INT UNSIGNED NOT NULL DEFAULT 0,
    `glyph6` INT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (`guid`, `set_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='mod-tofu-character-services: saved talent sets';

CREATE TABLE IF NOT EXISTS `tofu_talent_set_talent` (
    `guid` INT UNSIGNED NOT NULL,
    `set_id` TINYINT UNSIGNED NOT NULL,
    `talent_id` INT UNSIGNED NOT NULL,
    `talent_rank` TINYINT UNSIGNED NOT NULL,
    PRIMARY KEY (`guid`, `set_id`, `talent_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='mod-tofu-character-services: talents of each saved set';

CREATE TABLE IF NOT EXISTS `tofu_talent_set_action` (
    `guid` INT UNSIGNED NOT NULL,
    `set_id` TINYINT UNSIGNED NOT NULL,
    `button` TINYINT UNSIGNED NOT NULL,
    `action` INT UNSIGNED NOT NULL,
    `type` TINYINT UNSIGNED NOT NULL,
    PRIMARY KEY (`guid`, `set_id`, `button`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='mod-tofu-character-services: action buttons of each saved set';

CREATE TABLE IF NOT EXISTS `tofu_talent_set_pet_talent` (
    `guid` INT UNSIGNED NOT NULL,
    `set_id` TINYINT UNSIGNED NOT NULL,
    `pet_number` INT UNSIGNED NOT NULL,
    `talent_id` INT UNSIGNED NOT NULL,
    `talent_rank` TINYINT UNSIGNED NOT NULL,
    PRIMARY KEY (`guid`, `set_id`, `pet_number`, `talent_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='mod-tofu-character-services: hunter pet talents of each saved set';

CREATE TABLE IF NOT EXISTS `tofu_talent_set_pet_bar` (
    `guid` INT UNSIGNED NOT NULL,
    `set_id` TINYINT UNSIGNED NOT NULL,
    `pet_number` INT UNSIGNED NOT NULL,
    `slot` TINYINT UNSIGNED NOT NULL,
    `packed` INT UNSIGNED NOT NULL,
    PRIMARY KEY (`guid`, `set_id`, `pet_number`, `slot`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='mod-tofu-character-services: hunter pet action bars of each saved set';
