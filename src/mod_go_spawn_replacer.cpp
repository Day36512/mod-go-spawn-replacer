#include "ScriptMgr.h"
#include "DatabaseEnv.h"
#include "Configuration/Config.h"
#include "Log.h"
#include "Random.h"

#include <algorithm>
#include <cctype>
#include <limits>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace GoSpawnReplacer
{
    struct ParsedRule
    {
        uint32 ZoneId = 0;
        uint32 OriginalEntry = 0;
        uint32 ReplacementEntry = 0;
        float Chance = 0.0f;
    };

    struct ReplacementOption
    {
        uint32 ReplacementEntry = 0;
        float Chance = 0.0f;
    };

    struct RuleGroup
    {
        uint32 ZoneId = 0;
        uint32 OriginalEntry = 0;
        float TotalChance = 0.0f;
        std::vector<ReplacementOption> Options;
    };

    bool Enabled = true;
    bool RestorePreviousReplacements = true;
    bool Verbose = true;
    bool AppliedThisBoot = false;
    bool ConfigLoaded = false;

    std::vector<RuleGroup> RuleGroups;
    std::mutex RulesMutex;

    std::string Trim(std::string value)
    {
        auto notSpace = [](unsigned char c) { return !std::isspace(c); };

        value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
        value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());

        return value;
    }

    std::vector<std::string> SplitRuleParts(std::string const& text)
    {
        std::vector<std::string> parts;
        std::stringstream stream(text);
        std::string part;

        while (std::getline(stream, part, ':'))
            parts.emplace_back(Trim(part));

        return parts;
    }

    bool ParseUInt32(std::string const& text, uint32& value)
    {
        try
        {
            if (text.empty())
                return false;

            std::size_t consumed = 0;
            unsigned long parsed = std::stoul(text, &consumed, 10);

            if (consumed != text.size())
                return false;

            if (parsed == 0 || parsed > std::numeric_limits<uint32>::max())
                return false;

            value = static_cast<uint32>(parsed);
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    bool ParseChance(std::string const& text, float& value)
    {
        try
        {
            if (text.empty())
                return false;

            std::size_t consumed = 0;
            float parsed = std::stof(text, &consumed);

            if (consumed != text.size())
                return false;

            if (parsed <= 0.0f || parsed > 100.0f)
                return false;

            value = parsed;
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    bool ParseRule(std::string const& token, ParsedRule& rule)
    {
        std::string clean = Trim(token);
        if (clean.empty())
            return false;

        std::vector<std::string> parts = SplitRuleParts(clean);
        if (parts.size() != 4)
            return false;

        uint32 zoneId = 0;
        uint32 originalEntry = 0;
        uint32 replacementEntry = 0;
        float chance = 0.0f;

        if (!ParseUInt32(parts[0], zoneId))
            return false;

        if (!ParseUInt32(parts[1], originalEntry))
            return false;

        if (!ParseUInt32(parts[2], replacementEntry))
            return false;

        if (!ParseChance(parts[3], chance))
            return false;

        if (originalEntry == replacementEntry)
            return false;

        rule.ZoneId = zoneId;
        rule.OriginalEntry = originalEntry;
        rule.ReplacementEntry = replacementEntry;
        rule.Chance = chance;
        return true;
    }

    RuleGroup* FindRuleGroup(std::vector<RuleGroup>& groups, uint32 zoneId, uint32 originalEntry)
    {
        for (RuleGroup& group : groups)
        {
            if (group.ZoneId == zoneId && group.OriginalEntry == originalEntry)
                return &group;
        }

        return nullptr;
    }

    std::vector<RuleGroup> BuildRuleGroups(std::vector<ParsedRule> const& parsedRules)
    {
        std::vector<RuleGroup> groups;

        for (ParsedRule const& rule : parsedRules)
        {
            RuleGroup* group = FindRuleGroup(groups, rule.ZoneId, rule.OriginalEntry);
            if (!group)
            {
                RuleGroup newGroup;
                newGroup.ZoneId = rule.ZoneId;
                newGroup.OriginalEntry = rule.OriginalEntry;
                groups.emplace_back(newGroup);
                group = &groups.back();
            }

            ReplacementOption option;
            option.ReplacementEntry = rule.ReplacementEntry;
            option.Chance = rule.Chance;
            group->Options.emplace_back(option);
            group->TotalChance += rule.Chance;
        }

        std::vector<RuleGroup> validGroups;

        for (RuleGroup const& group : groups)
        {
            if (group.TotalChance > 100.0f)
            {
                LOG_ERROR("module", "GoSpawnReplacer: ignored rule group zone {} original GO {} because replacement chances total {}%, which exceeds 100%.",
                          group.ZoneId,
                          group.OriginalEntry,
                          group.TotalChance);
                continue;
            }

            validGroups.emplace_back(group);
        }

        return validGroups;
    }

    void LoadConfig(bool reload)
    {
        Enabled = sConfigMgr->GetOption<bool>("GoSpawnReplacer.Enabled", true);
        RestorePreviousReplacements = sConfigMgr->GetOption<bool>("GoSpawnReplacer.RestorePreviousReplacements", true);
        Verbose = sConfigMgr->GetOption<bool>("GoSpawnReplacer.Verbose", true);

        std::vector<ParsedRule> parsedRules;

        std::string rulesText = sConfigMgr->GetOption<std::string>("GoSpawnReplacer.Rules", "");
        std::replace(rulesText.begin(), rulesText.end(), ',', ';');

        std::stringstream stream(rulesText);
        std::string token;

        while (std::getline(stream, token, ';'))
        {
            ParsedRule rule;
            if (!ParseRule(token, rule))
            {
                if (!Trim(token).empty())
                    LOG_ERROR("module", "GoSpawnReplacer: ignored invalid rule '{}'. Expected zoneId:originalGameObjectEntry:replacementGameObjectEntry:chancePct, for example 3521:183044:181276:25", token);

                continue;
            }

            parsedRules.emplace_back(rule);
        }

        std::vector<RuleGroup> loadedGroups = BuildRuleGroups(parsedRules);

        {
            std::lock_guard<std::mutex> guard(RulesMutex);
            RuleGroups.swap(loadedGroups);
        }

        ConfigLoaded = true;

        LOG_INFO("module", "GoSpawnReplacer: {} with {} configured replacement group(s){}.",
                 Enabled ? "enabled" : "disabled",
                 RuleGroups.size(),
                 reload ? " after config reload" : "");
    }

    std::vector<RuleGroup> GetRuleGroupsSnapshot()
    {
        std::lock_guard<std::mutex> guard(RulesMutex);
        return RuleGroups;
    }

    bool BackupTableHasColumn(std::string const& columnName)
    {
        QueryResult result = WorldDatabase.Query(
            "SELECT 1 FROM INFORMATION_SCHEMA.COLUMNS "
            "WHERE TABLE_SCHEMA = DATABASE() "
            "AND TABLE_NAME = 'mod_go_spawn_replacer_backup' "
            "AND COLUMN_NAME = '{}' LIMIT 1",
            columnName);

        return !!result;
    }

    void EnsureBackupTable()
    {
        WorldDatabase.DirectExecute(
            "CREATE TABLE IF NOT EXISTS `mod_go_spawn_replacer_backup` ("
            "`spawn_guid` INT UNSIGNED NOT NULL,"
            "`zone_id` SMALLINT UNSIGNED NOT NULL DEFAULT 0,"
            "`original_entry` INT UNSIGNED NOT NULL DEFAULT 0,"
            "`replacement_entry` INT UNSIGNED NOT NULL DEFAULT 0,"
            "`created_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,"
            "PRIMARY KEY (`spawn_guid`)"
            ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;");

        // Upgrade older versions of this module that used map_id in the backup table.
        if (!BackupTableHasColumn("zone_id"))
            WorldDatabase.DirectExecute("ALTER TABLE `mod_go_spawn_replacer_backup` ADD COLUMN `zone_id` SMALLINT UNSIGNED NOT NULL DEFAULT 0 AFTER `spawn_guid`");
    }

    uint32 RestoreBackedUpSpawns()
    {
        QueryResult countResult = WorldDatabase.Query("SELECT COUNT(*) FROM `mod_go_spawn_replacer_backup`");
        if (!countResult)
            return 0;

        Field* countFields = countResult->Fetch();
        uint64 backupCount = countFields[0].Get<uint64>();
        if (!backupCount)
            return 0;

        // Only restore rows that are still set to the replacement entry the module wrote.
        // If someone manually edited the spawn while the server was offline, do not clobber that edit.
        WorldDatabase.DirectExecute(
            "UPDATE `gameobject` go "
            "INNER JOIN `mod_go_spawn_replacer_backup` backup ON backup.`spawn_guid` = go.`guid` "
            "SET go.`id` = backup.`original_entry` "
            "WHERE go.`id` = backup.`replacement_entry`");

        WorldDatabase.DirectExecute("DELETE FROM `mod_go_spawn_replacer_backup`");

        return backupCount > std::numeric_limits<uint32>::max() ? std::numeric_limits<uint32>::max() : static_cast<uint32>(backupCount);
    }

    bool GameObjectTemplateExists(uint32 entry)
    {
        QueryResult result = WorldDatabase.Query("SELECT `entry` FROM `gameobject_template` WHERE `entry` = {} LIMIT 1", entry);
        return !!result;
    }

    bool RuleGroupTemplatesExist(RuleGroup const& group)
    {
        bool allTemplatesExist = true;

        if (!GameObjectTemplateExists(group.OriginalEntry))
        {
            LOG_ERROR("module", "GoSpawnReplacer: original gameobject template {} does not exist. Rule group for zone {} skipped.",
                      group.OriginalEntry,
                      group.ZoneId);
            allTemplatesExist = false;
        }

        for (ReplacementOption const& option : group.Options)
        {
            if (!GameObjectTemplateExists(option.ReplacementEntry))
            {
                LOG_ERROR("module", "GoSpawnReplacer: replacement gameobject template {} does not exist. Rule group zone {} original GO {} skipped.",
                          option.ReplacementEntry,
                          group.ZoneId,
                          group.OriginalEntry);
                allTemplatesExist = false;
            }
        }

        return allTemplatesExist;
    }

    uint32 CountMatchingSpawnsInZone(uint32 zoneId, uint32 entry)
    {
        QueryResult result = WorldDatabase.Query(
            "SELECT COUNT(*) FROM `gameobject` WHERE `zoneId` = {} AND `id` = {}",
            zoneId,
            entry);

        if (!result)
            return 0;

        uint64 count = result->Fetch()[0].Get<uint64>();
        return count > std::numeric_limits<uint32>::max() ? std::numeric_limits<uint32>::max() : static_cast<uint32>(count);
    }

    uint32 CountMatchingSpawnsWithEmptyZone(uint32 entry)
    {
        QueryResult result = WorldDatabase.Query(
            "SELECT COUNT(*) FROM `gameobject` WHERE `zoneId` = 0 AND `id` = {}",
            entry);

        if (!result)
            return 0;

        uint64 count = result->Fetch()[0].Get<uint64>();
        return count > std::numeric_limits<uint32>::max() ? std::numeric_limits<uint32>::max() : static_cast<uint32>(count);
    }

    uint32 ChooseReplacementEntry(RuleGroup const& group)
    {
        float roll = rand_chance();

        if (roll >= group.TotalChance)
            return 0;

        float cumulativeChance = 0.0f;

        for (ReplacementOption const& option : group.Options)
        {
            cumulativeChance += option.Chance;

            if (roll < cumulativeChance)
                return option.ReplacementEntry;
        }

        return 0;
    }

    std::size_t FindReplacementIndex(RuleGroup const& group, uint32 replacementEntry)
    {
        for (std::size_t i = 0; i < group.Options.size(); ++i)
        {
            if (group.Options[i].ReplacementEntry == replacementEntry)
                return i;
        }

        return group.Options.size();
    }

    uint32 ApplyRuleGroup(RuleGroup const& group)
    {
        if (!RuleGroupTemplatesExist(group))
            return 0;

        QueryResult result = WorldDatabase.Query(
            "SELECT `guid` FROM `gameobject` WHERE `zoneId` = {} AND `id` = {}",
            group.ZoneId,
            group.OriginalEntry);

        if (!result)
        {
            if (Verbose)
            {
                uint32 emptyZoneMatches = CountMatchingSpawnsWithEmptyZone(group.OriginalEntry);

                if (emptyZoneMatches)
                {
                    LOG_INFO("module", "GoSpawnReplacer: no spawns found for zone {} original GO {}, but {} matching spawn(s) have zoneId=0. Enable Calculate.Gameoject.Zone.Area.Data and restart once so AzerothCore can populate gameobject.zoneId, then restart again to apply replacements.",
                             group.ZoneId,
                             group.OriginalEntry,
                             emptyZoneMatches);
                }
                else
                {
                    LOG_INFO("module", "GoSpawnReplacer: no spawns found for zone {} original GO {}.", group.ZoneId, group.OriginalEntry);
                }
            }

            return 0;
        }

        uint32 replaced = 0;
        uint32 considered = 0;
        uint32 unchanged = 0;
        std::vector<uint32> replacementCounts(group.Options.size(), 0);

        do
        {
            Field* fields = result->Fetch();
            uint32 guid = fields[0].Get<uint32>();
            ++considered;

            uint32 replacementEntry = ChooseReplacementEntry(group);
            if (!replacementEntry)
            {
                ++unchanged;
                continue;
            }

            WorldDatabase.DirectExecute(
                "INSERT INTO `mod_go_spawn_replacer_backup` "
                "(`spawn_guid`, `zone_id`, `original_entry`, `replacement_entry`) "
                "VALUES ({}, {}, {}, {}) "
                "ON DUPLICATE KEY UPDATE "
                "`zone_id` = VALUES(`zone_id`), "
                "`original_entry` = VALUES(`original_entry`), "
                "`replacement_entry` = VALUES(`replacement_entry`)",
                guid,
                group.ZoneId,
                group.OriginalEntry,
                replacementEntry);

            WorldDatabase.DirectExecute(
                "UPDATE `gameobject` SET `id` = {} WHERE `guid` = {} AND `zoneId` = {} AND `id` = {}",
                replacementEntry,
                guid,
                group.ZoneId,
                group.OriginalEntry);

            ++replaced;

            std::size_t optionIndex = FindReplacementIndex(group, replacementEntry);
            if (optionIndex < replacementCounts.size())
                ++replacementCounts[optionIndex];
        }
        while (result->NextRow());

        if (Verbose)
        {
            LOG_INFO("module", "GoSpawnReplacer: zone {} original GO {} considered {} spawn(s), replaced {} total, left {} unchanged. Total replacement chance: {}%.",
                     group.ZoneId,
                     group.OriginalEntry,
                     considered,
                     replaced,
                     unchanged,
                     group.TotalChance);

            for (std::size_t i = 0; i < group.Options.size(); ++i)
            {
                ReplacementOption const& option = group.Options[i];
                LOG_INFO("module", "GoSpawnReplacer:   GO {} -> GO {} at {}% replaced {} spawn(s).",
                         group.OriginalEntry,
                         option.ReplacementEntry,
                         option.Chance,
                         replacementCounts[i]);
            }
        }

        return replaced;
    }

    void ApplyConfiguredReplacements(char const* reason)
    {
        if (AppliedThisBoot)
            return;

        if (!ConfigLoaded)
            LoadConfig(false);

        AppliedThisBoot = true;

        EnsureBackupTable();

        if (!Enabled)
        {
            if (RestorePreviousReplacements)
            {
                uint32 restored = RestoreBackedUpSpawns();
                LOG_INFO("module", "GoSpawnReplacer: disabled; restored {} previously tracked replacement spawn(s).", restored);
            }
            else
                LOG_INFO("module", "GoSpawnReplacer: disabled; no spawn replacement changes applied.");

            return;
        }

        if (RestorePreviousReplacements)
        {
            uint32 restored = RestoreBackedUpSpawns();
            if (Verbose || restored)
                LOG_INFO("module", "GoSpawnReplacer: restored {} previously tracked replacement spawn(s) before rerolling.", restored);
        }

        std::vector<RuleGroup> groups = GetRuleGroupsSnapshot();
        uint32 totalReplaced = 0;

        for (RuleGroup const& group : groups)
            totalReplaced += ApplyRuleGroup(group);

        LOG_INFO("module", "GoSpawnReplacer: applied {} replacement(s) from {} replacement group(s) during {}.", totalReplaced, groups.size(), reason);
    }
}

class mod_go_spawn_replacer_worldscript : public WorldScript
{
public:
    mod_go_spawn_replacer_worldscript() : WorldScript("mod_go_spawn_replacer_worldscript") { }

    void OnAfterConfigLoad(bool reload) override
    {
        GoSpawnReplacer::LoadConfig(reload);
    }

    void OnBeforeWorldInitialized() override
    {
        GoSpawnReplacer::ApplyConfiguredReplacements("world initialization");
    }

    void OnShutdown() override
    {
        // Do not restore here. If the process crashes or is killed, OnShutdown will not run anyway.
        // Restoring at the next startup is safer and deterministic.
    }
};

void AddSC_mod_go_spawn_replacer()
{
    new mod_go_spawn_replacer_worldscript();
}
