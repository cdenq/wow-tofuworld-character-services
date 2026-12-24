-- Reverts tofu_character_services_2026_12_24_00_unstuck.sql: the stock Stuck spell (7355) has no script again. Schema: acore_world. Run by hand, only after the module is out of the build.
DELETE FROM `spell_script_names` WHERE `spell_id` = 7355 AND `ScriptName` = 'spell_tofu_unstuck';
