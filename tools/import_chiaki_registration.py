#!/usr/bin/env python3
"""Import a PS5 registration already completed in chiaki-ng (macOS app) into an rpbridge registration file (JSON, mode 0600).

chiaki-ng stores its settings with Qt QSettings: organization "Chiaki", application "Chiaki" (gui/src/main.cpp),
which on macOS is the CFPreferences domain com.chiaki.Chiaki, i.e.
    ~/Library/Preferences/com.chiaki.Chiaki.plist
(chiaki-ng settings profiles use com.chiaki.Chiaki-<profile> instead).
On macOS, Qt replaces "/" in key names with ".", so the QSettings array registered_hosts
(gui/src/settings.cpp SaveRegisteredHosts, gui/src/host.cpp RegisteredHost::SaveToSettings) becomes:
    registered_hosts.size            = N
    registered_hosts.<i>.target          int (PS5 = 1000100)
    registered_hosts.<i>.server_nickname str
    registered_hosts.<i>.server_mac      data (6 bytes)
    registered_hosts.<i>.rp_regist_key   data (16 bytes)
    registered_hosts.<i>.rp_key          data (16 bytes, = morning)
    registered_hosts.<i>.rp_key_type     int
    registered_hosts.<i>.console_pin     str
The PSN account ID is in settings.psn_account_id (base64). The console IP is not in registered_hosts; it is looked up in order from:
--host, manual_hosts.<i>.host (the one with the same registered_mac), `rpbridge discover --json` (by host-id).

It can also import the .ini produced by chiaki-ng "Export Settings" (--ini; Qt IniFormat, byte arrays are @ByteArray(...)).

Usage (from the project root):
    python3 tools/import_chiaki_registration.py --list
    python3 tools/import_chiaki_registration.py [--nickname PS5-123 | --host-id 0123456789AB] [--host 192.0.2.10]
    python3 tools/import_chiaki_registration.py --ini ~/Downloads/chiaki-settings.ini
Options: --profile NAME, --plist FILE, --out PATH (default ~/.config/rpbridge/ps5_registration.json), --force
"""

from __future__ import annotations

import argparse
import base64
import datetime as _dt
import json
import os
import plistlib
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_OUT = Path("~/.config/rpbridge/ps5_registration.json").expanduser()
DEFAULT_RPBRIDGE = ROOT / "bridge" / "build" / "rpbridge"
FORMAT = "rpbridge-ps5-registration"

TARGET_NAMES = {0: "PS4_UNKNOWN", 800: "PS4_8", 900: "PS4_9", 1000: "PS4_10", 1000000: "PS5_UNKNOWN", 1000100: "PS5_1"}
RP_VERSION = {800: "8.0", 900: "9.0", 1000: "10.0", 1000100: "1.0"}


# ---------------------------------------------------------------- Reading settings

def _flatten(obj, prefix: str, out: dict) -> None:
    """Flatten a nested dict into "a/b/c" keys (in case some Qt versions store it nested)."""
    if isinstance(obj, dict):
        for k, v in obj.items():
            _flatten(v, f"{prefix}/{k}" if prefix else str(k), out)
    else:
        out[prefix] = obj


def _qt_key_from_mac(key: str) -> str:
    """Qt key-name mapping on macOS (inverse of qsettings_mac.cpp rotateSlashesDotsAndMiddots): . -> /, · -> ., / -> ·"""
    table = {".": "/", "·": ".", "/": "·"}
    return "".join(table.get(c, c) for c in key)


def load_plist_domain(domain: str, plist_file: Path | None) -> tuple[dict, str]:
    """Returns ("/"-separated Qt key -> value, source description)."""
    raw = None
    src = ""
    if plist_file is not None:
        raw = plistlib.loads(plist_file.read_bytes())
        src = str(plist_file)
    else:
        # ask cfprefsd first (includes changes not yet written back to the file); on failure read the file directly
        try:
            out = subprocess.run(["defaults", "export", domain, "-"], check=True, capture_output=True, timeout=10).stdout
            raw = plistlib.loads(out)
            src = f"defaults export {domain}"
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired, plistlib.InvalidFileException, FileNotFoundError):
            path = Path(f"~/Library/Preferences/{domain}.plist").expanduser()
            if not path.exists():
                raise SystemExit(f"chiaki-ng settings not found ({domain}). Has chiaki-ng registered a PS5 on this Mac? "
                                 f"You can also use chiaki-ng \"Export Settings\" and pass that file with --ini.")
            raw = plistlib.loads(path.read_bytes())
            src = str(path)
    flat: dict = {}
    _flatten(raw, "", flat)
    return {_qt_key_from_mac(k) if "/" not in k else k: v for k, v in flat.items()}, src


def _ini_unescape(s: str) -> str:
    """Decode a Qt IniFormat value (a subset of QSettingsPrivate::iniUnescapedStringList)."""
    s = s.strip()
    if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
        s = s[1:-1]
    out = []
    i = 0
    simple = {"a": "\a", "b": "\b", "f": "\f", "n": "\n", "r": "\r", "t": "\t", "v": "\v", "'": "'", '"': '"',
              "?": "?", "\\": "\\", ";": ";", ",": ",", "=": "="}
    while i < len(s):
        c = s[i]
        if c != "\\" or i + 1 >= len(s):
            out.append(c)
            i += 1
            continue
        e = s[i + 1]
        i += 2
        if e in simple:
            out.append(simple[e])
        elif e == "x":  # all hex digits after \x (Qt also escapes immediately following hex characters, so reading greedily is correct)
            j = i
            while j < len(s) and s[j] in "0123456789abcdefABCDEF":
                j += 1
            out.append(chr(int(s[i:j] or "0", 16)))
            i = j
        elif e in "01234567":
            j = i
            while j < len(s) and s[j] in "01234567":
                j += 1
            out.append(chr(int(e + s[i:j], 8)))
            i = j
        else:
            out.append(e)
    return "".join(out)


def _ini_key(k: str) -> str:
    k = re.sub(r"%([0-9A-Fa-f]{2})", lambda m: chr(int(m.group(1), 16)), k.strip())
    return k.replace("\\", "/")


def load_ini(path: Path) -> tuple[dict, str]:
    data: dict = {}
    section = ""
    for line in path.read_text(encoding="utf-8", errors="surrogateescape").splitlines():
        line = line.strip()
        if not line or line.startswith(";") or line.startswith("#"):
            continue
        if line.startswith("[") and line.endswith("]"):
            section = _ini_key(line[1:-1])
            if section.lower() == "general":
                section = ""
            continue
        if "=" not in line:
            continue
        k, v = line.split("=", 1)
        key = _ini_key(k)
        val = _ini_unescape(v)
        if val.startswith("@ByteArray(") and val.endswith(")"):
            val = val[len("@ByteArray("):-1].encode("latin-1", errors="replace")
        data[f"{section}/{key}" if section else key] = val
    return data, str(path)


# ---------------------------------------------------------------- Parsing hosts

def _as_bytes(v) -> bytes | None:
    if isinstance(v, (bytes, bytearray)):
        return bytes(v)
    if isinstance(v, str) and v.startswith("@ByteArray(") and v.endswith(")"):
        return v[len("@ByteArray("):-1].encode("latin-1", errors="replace")
    return None


def _as_int(v, default: int = 0) -> int:
    try:
        return int(v)
    except (TypeError, ValueError):
        return default


def registered_hosts(d: dict) -> list[dict]:
    n = _as_int(d.get("registered_hosts/size"), 0)
    hosts = []
    for i in range(1, n + 1):
        p = f"registered_hosts/{i}/"
        h = {k[len(p):]: v for k, v in d.items() if k.startswith(p)}
        if not h:
            continue
        mac = _as_bytes(h.get("server_mac")) or b""
        h["_mac"] = mac
        h["_host_id"] = mac.hex().upper() if len(mac) == 6 else ""
        h["_target"] = _as_int(h.get("target"), 0)
        hosts.append(h)
    return hosts


def manual_host_ip(d: dict, mac: bytes) -> str | None:
    n = _as_int(d.get("manual_hosts/size"), 0)
    for i in range(1, n + 1):
        p = f"manual_hosts/{i}/"
        rm = _as_bytes(d.get(p + "registered_mac"))
        if rm == mac and d.get(p + "host"):
            return str(d[p + "host"])
    return None


def discover_ip(host_id: str, rpbridge: Path) -> str | None:
    if not rpbridge.exists():
        return None
    try:
        out = subprocess.run([str(rpbridge), "discover", "--json", "--timeout", "2"], capture_output=True, timeout=15).stdout
        for h in json.loads(out or b"[]"):
            if h.get("host_id", "").upper() == host_id.upper():
                return h.get("host")
    except (subprocess.SubprocessError, json.JSONDecodeError, OSError):
        pass
    return None


def write_registration(path: Path, reg: dict, force: bool) -> None:
    path = path.expanduser()
    if path.exists() and not force:
        raise SystemExit(f"{path} already exists (add --force to overwrite)")
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    tmp = path.with_name(path.name + f".tmp.{os.getpid()}")
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, "w") as f:
        json.dump(reg, f, indent=2, ensure_ascii=False)
        f.write("\n")
        f.flush()
        os.fsync(f.fileno())
    os.chmod(tmp, 0o600)
    os.replace(tmp, path)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Import a chiaki-ng PS5 registration -> rpbridge registration file")
    src = ap.add_mutually_exclusive_group()
    src.add_argument("--plist", type=Path, help="read this plist directly (default: defaults export com.chiaki.Chiaki)")
    src.add_argument("--ini", type=Path, help=".ini file from chiaki-ng \"Export Settings\"")
    ap.add_argument("--profile", help="chiaki-ng profile name (domain com.chiaki.Chiaki-<profile>)")
    ap.add_argument("--list", action="store_true", help="only list registered consoles (without keys)")
    ap.add_argument("--nickname", help="select the console (nickname)")
    ap.add_argument("--host-id", help="select the console (host-id / MAC, 12 hex characters)")
    ap.add_argument("--host", help="console IP (chiaki-ng does not store IPs; if omitted, look in manual hosts or use discover)")
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT, help=f"output file (default {DEFAULT_OUT})")
    ap.add_argument("--rpbridge", type=Path, default=DEFAULT_RPBRIDGE, help="rpbridge path used for discover")
    ap.add_argument("--force", action="store_true", help="overwrite an existing output file")
    a = ap.parse_args(argv)

    domain = "com.chiaki.Chiaki" + (f"-{a.profile}" if a.profile else "")
    if a.ini:
        d, source = load_ini(a.ini.expanduser())
    else:
        d, source = load_plist_domain(domain, a.plist.expanduser() if a.plist else None)
    hosts = registered_hosts(d)
    psn = d.get("settings/psn_account_id") or ""
    print(f"Source: {source}; registered consoles: {len(hosts)}; PSN account ID: {'present' if psn else 'missing'}", file=sys.stderr)

    if a.list or not hosts:
        for h in hosts:
            t = h["_target"]
            print(f"  {h.get('server_nickname', '?'):<20} host-id {h['_host_id'] or '?':<12}  {TARGET_NAMES.get(t, t)}")
        if not hosts:
            print("No registered consoles in chiaki-ng.", file=sys.stderr)
            return 1
        return 0

    cand = [h for h in hosts if h["_target"] >= 1000000] or hosts
    if a.nickname:
        cand = [h for h in cand if h.get("server_nickname") == a.nickname]
    if a.host_id:
        want = re.sub(r"[^0-9A-Fa-f]", "", a.host_id).upper()
        cand = [h for h in cand if h["_host_id"] == want]
    if len(cand) != 1:
        print(f"Found {len(cand)} matching consoles; pick one with --nickname or --host-id (--list shows them)", file=sys.stderr)
        return 2
    h = cand[0]

    rk = _as_bytes(h.get("rp_regist_key")) or b""
    key = _as_bytes(h.get("rp_key")) or b""
    if len(rk) != 16 or len(key) != 16:
        print(f"Incomplete registration data: rp_regist_key {len(rk)} bytes, rp_key {len(key)} bytes (both must be 16)", file=sys.stderr)
        return 1

    ip = a.host or manual_host_ip(d, h["_mac"]) or discover_ip(h["_host_id"], a.rpbridge.expanduser())
    if not ip:
        print("Console IP not found: add --host <PS5 IP> (PS5: Settings -> System -> System Software -> Console Information)", file=sys.stderr)
        return 2

    target = h["_target"] or 1000100
    mac = h["_mac"]
    pin = str(h.get("console_pin") or "")
    if pin in ("0", ""):
        pin = ""
    ascii_key = rk.split(b"\0", 1)[0].decode("ascii", errors="replace")
    reg = {
        "format": FORMAT,
        "format_version": 1,
        "host": ip,
        "host_id": h["_host_id"],
        "nickname": str(h.get("server_nickname") or ""),
        "ps5": target >= 1000000,
        "target": target,
        "target_name": TARGET_NAMES.get(target, "UNKNOWN"),
        "rp_version": RP_VERSION.get(target, ""),
        "system_version": "",
        "regist_key_hex": rk.hex(),
        "regist_key": ascii_key,
        "rp_key_hex": key.hex(),
        "rp_key_type": _as_int(h.get("rp_key_type"), 0),
        "server_mac": ":".join(f"{b:02X}" for b in mac) if len(mac) == 6 else "",
        "psn_account_id": str(psn),
        "ap_ssid": str(h.get("ap_ssid") or ""),
        "ap_bssid": str(h.get("ap_bssid") or ""),
        "ap_key": str(h.get("ap_key") or ""),
        "ap_name": str(h.get("ap_name") or ""),
        "login_pin": pin,
        "registered_at": _dt.datetime.now().astimezone().isoformat(timespec="seconds"),
        "source": f"chiaki-ng import ({source})",
    }
    if psn:
        try:
            if len(base64.b64decode(psn, validate=True)) != 8:
                print("Warning: settings/psn_account_id is not base64 of 8 bytes", file=sys.stderr)
        except ValueError:
            print("Warning: settings/psn_account_id is not valid base64", file=sys.stderr)
    write_registration(a.out, reg, a.force)
    print(f"Imported {reg['nickname']} (host-id {reg['host_id']}, {reg['target_name']}, {ip}) -> {a.out.expanduser()} (0600)")
    print("Note: chiaki-ng and rpbridge cannot be connected at the same time (the PS5 allows only one Remote Play client at a time).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
