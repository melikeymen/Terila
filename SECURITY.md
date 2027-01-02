# Security Policy

Terila is pre-alpha. Only the latest release receives security fixes.

## Reporting a vulnerability

Do not open a public issue for security problems. Use
[GitHub Security Advisories](https://github.com/melikeymen/terila/security/advisories/new)
so the report stays private until a fix ships.

Include:

- Terila version and Minecraft protocol version
- Server OS
- Steps to reproduce
- What you expected vs what happened
- Impact: crash, dupe, corruption, privilege escalation, RCE

Acknowledgment within 72 hours. We do not run a bug bounty.

## In scope

- Item duplication
- Remote crash from a malformed packet
- Authentication bypass
- World data corruption from client input
- Remote code execution through NBT, chunk or packet parsing

## Out of scope

- Missing features (see roadmap)
- Client-side desync with no server-side effect
- Crashes caused by a hand-edited config or a corrupt world file
- Performance issues

## Permission model

Privileged commands are gated by a per-world `ops.json` file at
`world/<name>/ops.json`; the format, the capability levels and the bootstrap
procedure are documented in [docs/permissions.md](docs/permissions.md). What
matters from a security standpoint:

- **Fail-closed.** A missing file means nobody is op; a malformed file logs a
  warning and leaves nobody op. The server never guesses who is trusted, so a
  broken or deleted file costs privileges instead of granting them.
- **Resolved uuids only.** Command capability is looked up by the uuid the
  server resolved at login, never by a uuid a client claims, so a client
  cannot claim another player's identity to gain rights.
- **Atomic writes.** Saves go to a temporary file that is renamed over
  `ops.json`, so a crash mid-write leaves the last good file in place instead
  of a half-written store.
- **Treat it like a credential.** An entry in `ops.json` is a grant of real
  server privileges. Keep the file small and grant Owner only to accounts
  that need it; until the stdin console lands, bootstrap by stopping the
  server, editing the file and starting again.

## Disclosure

After a fix is released we publish a GitHub Security Advisory. The reporter
is credited unless they ask otherwise.
