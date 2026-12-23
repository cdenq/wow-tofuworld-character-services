-- tofu_character_services_2026_11_22_00_archivist.sql (mod-tofu-character-services module SQL)
-- What: Archivist Ellery Ashby <Retired Archivist> (creature_template 900042) with the model of Clerk Horrace Whitesteed (2448, display 3644, not changed). He offers no services any more: his gossip is menu 900070 with no options, whose text 900018 sends players to the Journal's Character Services page. Also npc_text 900019, the text of the .charorder menu. Neutral (faction 35), not attackable by players (unit_flags 256), gossip only (npcflag 1), no script.
-- Removed here: npc_text 900064 to 900066, 900083, and 900084, the pages of his old menus.
-- IDs: registry/ids.tsv in wow-tofuworld-internal, creature 900042, gossip_menu 900070, and npc_text 900018 to 900019 (900064 to 900066, 900083, and 900084 retired). No stock rows change.
-- Schema: acore_world. Applied by the worldserver's updater as a module file (state MODULE). Re-runnable: DELETE, then INSERT with fixed values, on this file's IDs only.
-- Apply: worldserver restart; players relaunch through the Tofu launcher after a change to the name, the subname, or a text (clears Cache). No spawn here: his on GM Island is in the internal repo.
-- Check:
--   SELECT entry, name, subname, faction, npcflag, unit_flags, gossip_menu_id, ScriptName FROM acore_world.creature_template WHERE entry = 900042;  -- expected 900042, Archivist Ellery Ashby, Retired Archivist, 35, 1, 256, 900070, (empty)
--   SELECT CreatureID, Idx, CreatureDisplayID FROM acore_world.creature_template_model WHERE CreatureID = 900042;  -- expected 900042, 0, 3644
--   SELECT g.TextID, (SELECT COUNT(*) FROM acore_world.gossip_menu_option WHERE MenuID = 900070) AS options FROM acore_world.gossip_menu g WHERE g.MenuID = 900070;  -- expected 900018, 0
--   SELECT ID FROM acore_world.npc_text WHERE ID BETWEEN 900018 AND 900019 OR ID BETWEEN 900064 AND 900066 OR ID BETWEEN 900083 AND 900085;  -- expected 900018, 900019
-- Revert: sql-revert/db-world/revert_tofu_character_services_2026_11_22_00_archivist.sql (run by hand after removing the module; the updater never runs it).

DELETE FROM `creature_template` WHERE `entry` = 900042;
INSERT INTO `creature_template` (`entry`, `difficulty_entry_1`, `difficulty_entry_2`, `difficulty_entry_3`, `KillCredit1`, `KillCredit2`, `name`, `subname`, `IconName`, `gossip_menu_id`, `minlevel`, `maxlevel`, `exp`, `faction`, `npcflag`, `speed_walk`, `speed_run`, `speed_swim`, `speed_flight`, `detection_range`, `rank`, `dmgschool`, `DamageModifier`, `BaseAttackTime`, `RangeAttackTime`, `BaseVariance`, `RangeVariance`, `unit_class`, `unit_flags`, `unit_flags2`, `dynamicflags`, `family`, `type`, `type_flags`, `lootid`, `pickpocketloot`, `skinloot`, `PetSpellDataId`, `VehicleId`, `mingold`, `maxgold`, `AIName`, `MovementType`, `HoverHeight`, `HealthModifier`, `ManaModifier`, `ArmorModifier`, `ExperienceModifier`, `RacialLeader`, `movementId`, `RegenHealth`, `CreatureImmunitiesId`, `flags_extra`, `ScriptName`, `VerifiedBuild`) VALUES
(900042, 0, 0, 0, 0, 0, 'Archivist Ellery Ashby', 'Retired Archivist', '', 900070, 80, 80, 0, 35, 1, 1, 1.14286, 1, 1, 20, 0, 0, 1, 2000, 2000, 1, 1, 1, 256, 2048, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 0, '', 0, 1, 1, 1, 1, 1, 0, 0, 1, 0, 0, '', 0);

DELETE FROM `creature_template_model` WHERE `CreatureID` = 900042;
INSERT INTO `creature_template_model` (`CreatureID`, `Idx`, `CreatureDisplayID`, `DisplayScale`, `Probability`, `VerifiedBuild`) VALUES
(900042, 0, 3644, 1, 1, 0);

DELETE FROM `npc_text` WHERE `ID` BETWEEN 900018 AND 900019 OR `ID` BETWEEN 900064 AND 900066 OR `ID` BETWEEN 900083 AND 900084;
INSERT INTO `npc_text` (`ID`, `text0_0`, `text0_1`, `BroadcastTextID0`, `lang0`, `Probability0`, `VerifiedBuild`) VALUES
(900018, 'The last ledger is closed, $n. After a lifetime of names, oaths, and changes of heart, I have put down my quill. The records of Tofu Worldview keep themselves now, and I keep this chair, which is a far better arrangement than it sounds.$B$BMy old services have not gone anywhere. You will find every one of them in your Journal.$B$B|cff8b0000How to reach Character Services:|r$B|cff8b00001. Click the question mark on your menu bar, or press Shift-J to open your Journal.|r$B|cff8b00002. Choose the Server tab at the bottom of the Journal.|r$B|cff8b00003. Choose Character Services.|r', 'The last ledger is closed, $n. After a lifetime of names, oaths, and changes of heart, I have put down my quill. The records of Tofu Worldview keep themselves now, and I keep this chair, which is a far better arrangement than it sounds.$B$BMy old services have not gone anywhere. You will find every one of them in your Journal.$B$B|cff8b0000How to reach Character Services:|r$B|cff8b00001. Click the question mark on your menu bar, or press Shift-J to open your Journal.|r$B|cff8b00002. Choose the Server tab at the bottom of the Journal.|r$B|cff8b00003. Choose Character Services.|r', 0, 0, 1, 0),
(900019, 'Here is your account''s roster, in the order the character screen shows it. Choose a character, then tell me where its page belongs.$B$BThe new order shows the next time you return to the character screen.', 'Here is your account''s roster, in the order the character screen shows it. Choose a character, then tell me where its page belongs.$B$BThe new order shows the next time you return to the character screen.', 0, 0, 1, 0);

DELETE FROM `gossip_menu_option` WHERE `MenuID` = 900070;
DELETE FROM `gossip_menu` WHERE `MenuID` = 900070;
INSERT INTO `gossip_menu` (`MenuID`, `TextID`) VALUES
(900070, 900018);
