# Security policy

## Supported versions

MaxDaw is in early development; only the latest `main` receives fixes.

## Reporting a vulnerability

Please **do not open a public issue** for security problems. Use GitHub's private
reporting instead: **Security → Report a vulnerability** on
<https://github.com/felipemmax/MaxDaw/security/advisories/new>.

Include what is affected, how to reproduce it and the impact you expect. You will get an
answer as soon as possible, and credit in the fix if you want it.

## What is in scope

- The local JSON-RPC server of `maxdaw-host` (it listens on `127.0.0.1` and requires the
  token from the discovery file).
- Loading project files (`project.json`, plugin state) and MIDI/audio files.
- The MCP server (`maxdaw mcp`).

Third-party plugins run inside the host process and are trusted by design; problems in a
plugin itself should be reported to its vendor.
