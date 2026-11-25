# Security

Please report security problems privately through GitHub's
[private vulnerability reporting](https://github.com/hypery11/rpbridge/security/advisories/new), not in public
issues. You will get a reply from a person within 7 days.

Examples: anything that exposes the UDP ports or shared memory beyond the local user, leaks pairing keys or
account IDs into logs, or lets a local program press buttons without `--allow-buttons`.

Never paste your pairing file, account ID or PIN into an issue. rpbridge's logs do not print them.

## Trust model on your Mac

rpbridge only listens on `127.0.0.1` and creates its shared memory with mode 0600, but version 1 of the command
protocol has no authentication: **any program running on the same Mac, under any user account, can send controller
commands to the UDP port.** The safety rules still apply to such commands (your controller always wins, the watchdog
returns the console to neutral, buttons need `--allow-buttons`), but do not run rpbridge on a Mac that other people
can log in to or run programs on. Authenticated commands (a per-session secret in each packet) are planned for
protocol version 2.

Readers check that the shared memory belongs to the current user and is not readable by others before trusting
its frames.
