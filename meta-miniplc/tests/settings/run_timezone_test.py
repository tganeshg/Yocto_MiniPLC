#!/usr/bin/env python3
"""
Time zone REST test on the Pi (plc-firmware):
  GET  /api/config/timezone, GET /api/config/timezone/zones, POST /api/config/timezone

Checks: the zone list is sane, malformed / traversal / unknown / directory /
posix-tree names are rejected with 400 and change nothing, a valid zone is
applied (GET, /etc/localtime link, /etc/timezone, and the OS really reports
the new local time), then the original zone is restored.

Needs the tzdata packages on the device.  Env: PI_IP (default 10.42.0.252).
Pure stdlib + ssh.
"""
import json
import os
import subprocess
import sys
import urllib.error
import urllib.request

PI_IP = os.environ.get("PI_IP", "10.42.0.252")
BASE = f"http://{PI_IP}/api"
SSH = ["ssh", "-o", "UserKnownHostsFile=/tmp/known_hosts_pi",
       "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes", f"root@{PI_IP}"]
fails = 0


def check(name, ok, detail=""):
    global fails
    print(f"  {'PASS' if ok else 'FAIL'}  {name}" + (f"   [{detail}]" if detail else ""))
    fails += 0 if ok else 1


def ssh(cmd):
    return subprocess.run(SSH + [cmd], capture_output=True, text=True, timeout=20).stdout.strip()


def http(method, path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, data=data, method=method,
                                 headers={"Content-Type": "application/json"} if data else {})
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            t = r.read().decode()
            return r.status, (json.loads(t) if t else None)
    except urllib.error.HTTPError as e:
        t = e.read().decode()
        try:
            return e.code, json.loads(t)
        except Exception:
            return e.code, t


def main():
    print(f"== time zone API test against {BASE}")
    st, cur = http("GET", "/config/timezone")
    original = cur["timezone"]
    print(f"   original zone: {original}")
    try:
        print("\n-- zone list")
        st, z = http("GET", "/config/timezone/zones")
        zones = z.get("zones", []) if isinstance(z, dict) else []
        check("GET 200 with zones", st == 200 and len(zones) > 100, f"{len(zones)} zones")
        check("contains Asia/Kolkata, Europe/London, America/New_York, UTC",
              all(x in zones for x in ("Asia/Kolkata", "Europe/London", "America/New_York", "UTC")))
        check("sorted, no duplicates", zones == sorted(set(zones)))
        check("no posix/, right/, files with dots, or legacy aliases",
              not any(x.startswith(("posix/", "right/")) or "." in x or x.startswith("US/") for x in zones))
        st, d = http("GET", "/config/timezone")
        check("GET zone", st == 200 and d.get("available") is True and d["timezone"] in zones + [original], d)

        print("\n-- rejected names (400, nothing changes)")
        bad = ["", "../../etc/passwd", "/etc/passwd", "Asia/Nowhere", "Asia", "Asia/",
               "posix/UTC", "right/UTC", "Asia/Kolkata;reboot", "Asia/Kol kata", "a" * 70,
               "Asia/../Europe/London"]
        for name in bad:
            st, d = http("POST", "/config/timezone", {"timezone": name})
            check(f"reject {name[:28]!r}", st == 400 and isinstance(d, dict) and d.get("error"),
                  f"{st} {d.get('error') if isinstance(d, dict) else d}")
        st, d = http("POST", "/config/timezone", {"nope": 1})
        check("reject missing field", st == 400)
        check("zone unchanged after rejects", http("GET", "/config/timezone")[1]["timezone"] == original)

        print("\n-- apply a zone")
        target = "Asia/Kolkata" if original != "Asia/Kolkata" else "Europe/London"
        st, _ = http("POST", "/config/timezone", {"timezone": target})
        check("POST 204", st == 204, st)
        check("GET reports it", http("GET", "/config/timezone")[1]["timezone"] == target)
        check("/etc/localtime -> zoneinfo/" + target,
              ssh("readlink /etc/localtime") == f"/usr/share/zoneinfo/{target}")
        check("/etc/timezone written", ssh("cat /etc/timezone") == target)
        local_off, utc_off = ssh("date +%z"), ssh("TZ=UTC date +%z")
        expect = {"Asia/Kolkata": "+0530", "Europe/London": ("+0000", "+0100")}[target]
        check("OS now reports the new local offset",
              (local_off in expect) if isinstance(expect, tuple) else local_off == expect,
              f"date +%z = {local_off} (UTC {utc_off})")
    finally:
        st, _ = http("POST", "/config/timezone", {"timezone": original})
        print(f"\n(restored zone {original}: {'ok' if st == 204 else 'FAILED ' + str(st)})")

    print(f"\n{'ALL PASS' if fails == 0 else str(fails) + ' FAILED'}")
    return 0 if fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
