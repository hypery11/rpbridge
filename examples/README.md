# Examples

| Script | What it does |
|---|---|
| [`watch.py`](watch.py) | Shows the console's picture and prints frame rate, latency and telemetry. Sends nothing. |
| [`stick_test.py`](stick_test.py) | Sweeps the left stick for a few seconds. The human controller always wins. |

Both use [`python/rpbridge_client`](../python/). Try them without a console:

```bash
build/rpbridge selftest                 # terminal 1: synthetic frames, same shared memory and UDP code as `run`
.venv/bin/python examples/watch.py      # terminal 2 (after: python3 -m venv .venv && .venv/bin/pip install -e "python[view]")
```

Built something with rpbridge? Open a pull request that adds it to the "Built with rpbridge" list in the README.
