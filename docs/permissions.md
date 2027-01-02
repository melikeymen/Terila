# Permissions: the ops.json permission store

This is the design note for the permission epic (#317). The stacked sub-PRs implement it
issue by issue; this page is what they all point back at.

## The problem

Every joined player runs commands as `Capability::Owner`. `Connection::handle_command`
hardcodes the capability because there is no permission store to ask, so `stop`, `fill`,
`plugins`, `give` and `kick` are reachable by anyone who connects. With the default config
(`online-mode=false`, `bind-address=0.0.0.0`) that is unauthenticated remote server control.

## The design

Per-world `ops.json`, vanilla parity, at `world/<name>/ops.json` beside the `players/`
directory. The file is a JSON array of `{"uuid": "...", "name": "...", "level": 0-3}`
entries, where the level is the `commands::Capability` the player gets: 0 Everyone,
1 Helper, 2 Operator, 3 Owner.

A new `OpStore` in `src/permissions/` owns the file:

- It loads through the existing `terila::data::json` DOM. A missing file is an empty
  store; a malformed file warns and stays empty. The store fails closed: a world that
  cannot be read grants nobody.
- An entry with a bad level, a bad uuid or a duplicate uuid is rejected with a warning;
  the rest of the file still loads. File order is preserved, so saves stay stable.
- `set` and `remove` write through an atomic save: the new content goes to
  `ops.json.tmp-<pid>-<counter>` and is renamed over the old file, so a crash halfway
  through a write leaves the last good file in place. The unique tmp name avoids the
  fixed-name race.
- `reload_if_changed()` stats the file once per command dispatch, so a hand-edited
  `ops.json` applies without a restart, and a deleted file empties the store.

`handle_command` derives `origin.capability` from `OpStore::level_for(uuid_)` using the
resolved uuid only, never the uuid the client claimed. `Origin::capability` defaults to
`Everyone`, so a site that forgets the wiring fails closed instead of granting Owner.

New commands: `/op <targets> [level]` (Owner only, default level Operator), `/deop`
(Owner only, refuses to remove the last remaining Owner so a live server cannot lock
itself out) and an ops listing readable by Operator.

Bootstrap is an `ops.json` edit plus a restart until the stdin console lands: stop the
server, edit `world/<name>/ops.json`, start again.

## Sub-issues

| Issue  | Scope                                                                  | Branch                              |
| ------ | ---------------------------------------------------------------------- | ----------------------------------- |
| #318   | `OpStore`: load, save, atomic writes (with #364, #365, #366)           | `feat/permissions-opstore`          |
| #319   | wiring: `OpStore` per world, `handle_command` capability, `Origin` default | `feat/commands-capability-source` |
| #320   | `/op`, `/deop` and the ops listing                                     | `feat/commands-op-deop`             |
| #321   | CHANGELOG, README and SECURITY bootstrap docs                          | `docs/ops-json`                     |
| #322   | stdin command console with an Owner origin (Phase B, separate PR)       | pending, not implemented yet        |

## Out of scope

The remaining security-review findings — `change_game_mode` authority, reach and
loaded-chunk checks, `max-players` enforcement, TLS verification — are separate issues.
The plugin permission surfaces (#323 tree) and the per-command audit (#327 tree) are
later epics.