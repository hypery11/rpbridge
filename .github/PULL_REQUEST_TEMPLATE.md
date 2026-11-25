## What and why

## Evidence

- [ ] `scripts/build.sh` (builds and runs the unit tests)
- [ ] `.venv/bin/python tests/test_selftest_interop.py`
- [ ] Real-session decode statistics before and after (streaming changes only)

## Checklist

- [ ] One goal, under about 500 lines
- [ ] Protocol changes update the header, the Python client and PROTOCOL.md together
- [ ] The safety rules still hold (human wins, watchdog, button allow-list)
