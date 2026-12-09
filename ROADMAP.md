# Roadmap

Terila is a clean-room Minecraft 26.4 (protocol 778) server that also speaks
26.3 (protocol 777). This is what is planned, roughly in order. Nothing here is a
promise.

## Now

### Gameplay
- [x] Mob AI: pathfinding, goals, combat (`src/entity`, `MobManager`)
- [ ] Mob AI remainder: breeding, full goal coverage
- [x] Physics: falling blocks (`falling_blocks.hpp`), fluid flow (`fluid_flow.hpp`)
- [ ] Boats and minecarts — boats done (`boat.hpp`, `connection_boats.cpp`); minecarts pending
- [ ] Full command set: most of `/tp`, `/gamemode`, `/time`, `/weather`,
      `/kill`, `/summon`, `/xp`, `/setblock`, `/fill`, `/clone`, `/enchant` exist under
      `src/commands/commands`; still missing `/effect`
- [ ] Enchanting table: the rules and the roll live in `src/item/enchanting.cpp`, but the
      block has no window yet, so enchantments only arrive through `/enchant`

### World
- [x] Player persistence across restarts (inventory, position, health, XP) — `player_data.hpp`
- [ ] Entity persistence (mobs, items, projectiles across restarts)
- [ ] World border
- [ ] Scoreboard and teams

### Stability
- [ ] Stress test: 100 bots, 20 TPS, 1 hour
- [ ] Online-mode session auth (Mojang profile verification) — currently
      offline-mode fallback (`main.cpp`)
- [ ] Network encryption (AES/CFB8) — required for public servers

## Next

### Gameplay
- [ ] Villager trading and AI
- [x] Advancements (`advancements.hpp`, `connection_advancements.cpp`)
- [x] Redstone (`redstone.hpp`) — coverage vs vanilla untested
- [ ] Boats remainder: minecarts, elytra-related movement if any

### Extensibility
- [ ] Plugin API (LGPL, so plugins can stay closed-source) — **in progress**:
      host, manifest capabilities and guest ABI exist under `src/plugin`;
      reload work on `feat/plugin-reload`
- [ ] Event system: block break, player join, chat, entity spawn
- [ ] Datapack loading: recipes, loot tables, tags from the extractor —
      registry data partially consumed via `worldgen/json_cache.hpp`

### World
- [x] Multi-world support — dimensions, `dimension_kind.hpp`, nether portal,
      `/execute in` plumbing; custom dimensions pending
- [ ] Structure generation from templates

## Later

### Scale
- [ ] 200+ players on one server
- [ ] Async chunk I/O — **in progress**: stage timing split merged, region-hit
      reads on worker in flight (`perf/chunk-io-offload`), async persist next

### Extras
- [ ] Custom dimensions from datapacks
- [ ] Permissions: op levels, per-command — `Capability` enum and per-node
      checks exist; missing the player→capability store and `/op`/`/deop`
- [ ] Chat: signed messages, chat reports

## Not planned

- Bedrock protocol
- Anvil world import (the extractor produces data, not worlds)
- Java Edition client modifications
- Forge/Fabric mod compatibility (plugins are the extension path)
