# Contributing to rpbridge

Thanks for helping. rpbridge is small on purpose: a dependable Remote Play client with a simple local API.

## Good first contributions

- Run `scripts/build.sh` and `.venv/bin/python tests/test_selftest_interop.py` on your Mac and report anything that breaks,
  with your macOS version and chip.
- A client for another language (Rust, Go, Swift, Node, C#) in `examples/<language>/`, following
  [PROTOCOL.md](PROTOCOL.md). Include a test that runs against `rpbridge selftest`.
- Better troubleshooting notes for a network or console setup you have.
- Add your project to "Built with rpbridge" in the README.

## Rules for pull requests

- **One clear goal per PR.** Under about 500 changed lines.
- **Show evidence.** Build and test output (`scripts/build.sh` runs the unit tests; also run the interop test).
  For streaming changes, include the 5-second decode statistics lines from a real session before and after.
- **Keep the protocol stable.** Version 1 changes only by adding flags or using reserved fields. Update
  `include/rpb_protocol.h`, `python/rpbridge_client/protocol.py` and [PROTOCOL.md](PROTOCOL.md) together.
- **Keep the safety rules.** The human controller always wins, commands expire after the watchdog, and programs
  cannot press buttons unless the user allows them. Changes that weaken these are not accepted.
- Pure style changes are closed.

## Scope

In scope: local-network Remote Play for your own console; decoding, latency, stability, controller handling;
the local API and its clients; macOS support.

Out of scope, and closed without discussion:

- Anything for online play, cheating, or getting around a game's or the console's rules.
- Internet relay through console-maker servers, account sharing, or using someone else's console.
- Writing our own cryptography, extracting keys, or storing other people's pairing data.
- Distributing game content.

## Development

```bash
scripts/build.sh --debug        # Debug build
build/rpbridge_unit_tests       # arbitration edge cases, pairing file read/write
.venv/bin/python tests/test_selftest_interop.py -v
```

Use non-default shared-memory names and ports in tests (the interop test does) so they never touch a running
`rpbridge run`.

## Licence of contributions

By contributing you agree that your contribution is licensed like the file you change: AGPL-3.0-only with the
OpenSSL exception for the bridge, MIT for the protocol, the Python client and the examples (see REUSE.toml).
