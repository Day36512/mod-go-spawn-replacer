# mod-go-spawn-replacer

Config-driven gameobject spawn replacement for AzerothCore.

This module lets you replace selected gameobject entries in a specific zone with one or more replacement gameobject entries using percentage chances. It was built for cases like:

```ini
GoSpawnReplacer.Rules = "3521:183044:181276:25; 3521:183044:181277:25"
```

That means: in zone `3521` (Zangarmarsh), each matching Felweed gameobject spawn `183044` rolls once at startup:

- 25% chance to become Flame Cap `181276`
- 25% chance to become Terocone `181277`
- 50% chance to stay Felweed

Multiple replacement rules for the same `zoneId + originalGameObjectEntry` are grouped automatically, so the percentages are true cumulative choices against the same original spawn pool. They are **not** applied sequentially.

## How it works

This is a module-only implementation. It edits the world database's `gameobject`.`id` field before the world finishes loading, records each changed spawn in `mod_go_spawn_replacer_backup`, and restores tracked replacements on the next startup before rerolling.

That gives the replacement object native behavior: proper display, lock, loot template, skill requirement, despawn behavior, and respawn delay.

The tradeoff: the chance is rolled at server startup, not every single post-loot respawn. Once a spawn is replaced for that boot, it remains that replacement until the next restart and reroll.

## Important zoneId note

This module matches `gameobject.zoneId`, not `gameobject.map`.

If your `gameobject` rows have `zoneId = 0`, enable this in `worldserver.conf`:

```ini
Calculate.Gameoject.Zone.Area.Data = 1
```

Then restart once so AzerothCore can populate gameobject zone/area data. After that, restart again and the replacer can match by zone. Yes, `Gameoject` is spelled that way in the core setting. Computers are a trial permitted by Providence.

## Check which Felweed entry your DB uses

Different DBs may have more than one Felweed template. For Zangarmarsh, many DBs use `183044`; general Outland Felweed is often `181270`.

Run this before choosing your rule:

```sql
SELECT `id`, COUNT(*) AS `spawns`
FROM `gameobject`
WHERE `zoneId` = 3521
  AND `id` IN (181270, 183044)
GROUP BY `id`;
```

Then use whichever entry actually exists in your Zangarmarsh spawn rows.

## Install

Place the module folder in:

```text
azerothcore-wotlk/modules/mod-go-spawn-replacer
```

Copy:

```text
conf/go_spawn_replacer.conf.dist
```

into your server config/module config location as:

```text
go_spawn_replacer.conf
```

Then rerun CMake and rebuild `worldserver`.

The module auto-creates its backup table at startup. The SQL file under `sql/world/base` is included for reference/manual import if desired.

## Config

```ini
GoSpawnReplacer.Enabled = 1
GoSpawnReplacer.RestorePreviousReplacements = 1
GoSpawnReplacer.Verbose = 1
GoSpawnReplacer.Rules = "3521:183044:181276:25; 3521:183044:181277:25"
```

Rule syntax:

```text
zoneId:originalGameObjectEntry:replacementGameObjectEntry:chancePct
```

Multiple replacement rules for the same original spawn:

```ini
GoSpawnReplacer.Rules = "3521:183044:181276:25; 3521:183044:181277:25"
```

The combined replacement chance for one `zoneId + originalGameObjectEntry` must be `<= 100`.

Valid:

```ini
GoSpawnReplacer.Rules = "3521:183044:181276:25; 3521:183044:181277:25; 3521:183044:181275:10"
```

Invalid because it totals 110%:

```ini
GoSpawnReplacer.Rules = "3521:183044:181276:50; 3521:183044:181277:60"
```

If a group exceeds 100%, the whole group is skipped and an error is logged. The module does not normalize the numbers, because silently turning your economy dial into soup would be rude.

## Notes

Do not disable `RestorePreviousReplacements` unless you intentionally want previously replaced spawns to stay changed permanently.

If you already installed the earlier map-based version, this updated code automatically upgrades the backup table by adding `zone_id` if missing. It will still restore any older tracked replacements because restoration only needs spawn guid, original entry, and replacement entry.

If you want a true per-respawn reroll after each individual herb is picked, that requires a small core hook before `GameObject::Create(...)` consumes the database entry. AzerothCore's normal module gameobject hook runs after the GO has already entered the world, which is too late to safely change the object's real template and loot behavior.
