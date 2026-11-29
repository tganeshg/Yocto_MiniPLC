#!/usr/bin/env python3
"""
Phase 3 test: the DLMS master REST endpoints on the Pi (plc-firmware).

  GET  /api/config/dlms/master          current config (password never returned)
  POST /api/config/dlms/master          validate + persist + restart dlms-poller
  GET  /api/config/dlms/master/status   live counters from the register pool

Checks: defaults, every validation rule rejects bad input with HTTP 400 and
doesn't touch the stored file, a valid LOW-auth save works, the password is
write-only (GET shows only passwordSet; an empty password on POST keeps the
stored one), the file is mode 0600, status has the right shape.

All saves use enabled=false so no meter is contacted and no sim is needed.
The Pi's /etc/plc/dlms_master.json is restored (or removed) afterwards.

Env: PI_IP (default 10.42.0.252).  Pure stdlib + ssh.
"""
import copy
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request

PI_IP = os.environ.get("PI_IP", "10.42.0.252")
BASE = f"http://{PI_IP}/api"
CFG = "/etc/plc/dlms_master.json"
BACKUP = "/tmp/dlms_master.json.api-test-backup"
SSH = ["ssh", "-o", "UserKnownHostsFile=/tmp/known_hosts_pi",
       "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes", f"root@{PI_IP}"]

fails = 0


def check(name, ok, detail=""):
    global fails
    print(f"  {'PASS' if ok else 'FAIL'}  {name}" + (f"   [{detail}]" if detail else ""))
    fails += 0 if ok else 1


def ssh(cmd):
    return subprocess.run(SSH + [cmd], capture_output=True, text=True, timeout=20).stdout


def http(method, path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, data=data, method=method,
                                 headers={"Content-Type": "application/json"} if data else {})
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            txt = r.read().decode()
            return r.status, (json.loads(txt) if txt else None)
    except urllib.error.HTTPError as e:
        txt = e.read().decode()
        try:
            return e.code, json.loads(txt)
        except Exception:
            return e.code, txt


GOOD_READ = {"name": "E_IMP", "enabled": True, "obis": "1.0.1.8.0.255",
             "objectType": "register", "attribute": 2, "dataType": "uint32",
             "multiplier": 1, "unit": "Wh", "poolAddress": 6100}
GOOD = {"connection": {"enabled": False, "ip": "10.42.0.1", "port": 4059,
                       "clientAddress": 16, "serverAddress": 1,
                       "authentication": "none", "pollMs": 2000},
        "reads": [GOOD_READ]}


def mutate(fn):
    d = copy.deepcopy(GOOD)
    fn(d)
    return d


def main():
    print(f"== DLMS REST API test against {BASE}")
    ssh(f"if [ -f {CFG} ]; then cp -p {CFG} {BACKUP}; else rm -f {BACKUP}; fi; rm -f {CFG}")
    try:
        print("\n-- defaults (no file)")
        st, d = http("GET", "/config/dlms/master")
        c = (d or {}).get("connection", {})
        check("GET 200", st == 200, st)
        check("default disabled, port 4059, client 16, server 1, no auth",
              not c.get("enabled") and c.get("port") == 4059 and c.get("clientAddress") == 16
              and c.get("serverAddress") == 1 and c.get("authentication") == "none")
        check("default reads empty", d.get("reads") == [])

        print("\n-- validation rejects bad input with 400 and a message")
        bad = {
            "bad ip":            mutate(lambda d: d["connection"].update(ip="bad ip!")),
            "empty ip":          mutate(lambda d: d["connection"].update(ip="")),
            "port 0":            mutate(lambda d: d["connection"].update(port=0)),
            "port 70000":        mutate(lambda d: d["connection"].update(port=70000)),
            "client 0":          mutate(lambda d: d["connection"].update(clientAddress=0)),
            "server 70000":      mutate(lambda d: d["connection"].update(serverAddress=70000)),
            "pollMs 10":         mutate(lambda d: d["connection"].update(pollMs=10)),
            "auth hls":          mutate(lambda d: d["connection"].update(authentication="hls")),
            "low, no password":  mutate(lambda d: d["connection"].update(authentication="low")),
            "obis 5 parts":      mutate(lambda d: d["reads"][0].update(obis="1.0.1.8.0")),
            "obis 256":          mutate(lambda d: d["reads"][0].update(obis="1.0.1.8.0.256")),
            "dataType string":   mutate(lambda d: d["reads"][0].update(dataType="string")),
            "objectType clock":  mutate(lambda d: d["reads"][0].update(objectType="clock")),
            "attribute 0":       mutate(lambda d: d["reads"][0].update(attribute=0)),
            "pool below R":      mutate(lambda d: d["reads"][0].update(poolAddress=100)),
            "pool footprint end": mutate(lambda d: d["reads"][0].update(poolAddress=49999)),
            "unit too long":     mutate(lambda d: d["reads"][0].update(unit="12345678")),
            "name too long":     mutate(lambda d: d["reads"][0].update(name="x" * 40)),
            "33 reads":          mutate(lambda d: d.update(reads=[GOOD_READ] * 33)),
            "no connection":     {"reads": []},
            "no reads":          {"connection": GOOD["connection"]},
        }
        for name, body in bad.items():
            st, d = http("POST", "/config/dlms/master", body)
            check(f"reject: {name}", st == 400 and isinstance(d, dict) and d.get("error"),
                  f"{st} {d.get('error') if isinstance(d, dict) else d}")
        check("rejected posts left no file", ssh(f"ls {CFG} 2>&1").strip().endswith("No such file or directory"))

        print("\n-- valid LOW-auth save")
        low = copy.deepcopy(GOOD)
        low["connection"].update(authentication="low", password="s3cret-pw")
        st, _ = http("POST", "/config/dlms/master", low)
        check("POST 204", st == 204, st)
        time.sleep(3)   # dlms-poller restarts
        st, d = http("GET", "/config/dlms/master")
        c = d["connection"]
        check("GET returns config", st == 200 and c["authentication"] == "low" and c["ip"] == "10.42.0.1")
        check("password NOT returned", "password" not in c and "s3cret" not in json.dumps(d))
        check("passwordSet = true", c.get("passwordSet") is True)
        check("read round-trips", d["reads"] and d["reads"][0]["obis"] == "1.0.1.8.0.255"
              and d["reads"][0]["unit"] == "Wh" and d["reads"][0]["poolAddress"] == 6100)
        mode = ssh(f"stat -c %a {CFG}").strip()
        check("file mode is 0600", mode == "600", mode)
        check("password stored in file", "s3cret-pw" in ssh(f"cat {CFG}"))

        print("\n-- empty password keeps the stored one")
        keep = copy.deepcopy(low)
        keep["connection"]["password"] = ""
        keep["connection"]["pollMs"] = 3000
        st, _ = http("POST", "/config/dlms/master", keep)
        check("POST 204", st == 204, st)
        time.sleep(3)
        check("pollMs updated", http("GET", "/config/dlms/master")[1]["connection"]["pollMs"] == 3000)
        check("password still stored", "s3cret-pw" in ssh(f"cat {CFG}"))

        print("\n-- switching to no-auth drops the password")
        st, _ = http("POST", "/config/dlms/master", GOOD)
        time.sleep(3)
        check("password removed from file", "s3cret-pw" not in ssh(f"cat {CFG}"))
        check("passwordSet = false", http("GET", "/config/dlms/master")[1]["connection"]["passwordSet"] is False)

        print("\n-- status")
        st, d = http("GET", "/config/dlms/master/status")
        keys = {"connected", "enabled", "pollerRunning", "errorCount", "successCount", "lastUpdateSec"}
        check("status shape", st == 200 and keys <= set(d or {}), d)
        check("disabled config -> enabled=false, connected=false",
              d and d["enabled"] is False and d["connected"] is False)
    finally:
        ssh(f"if [ -f {BACKUP} ]; then mv {BACKUP} {CFG}; else rm -f {CFG}; fi; "
            "/etc/init.d/dlms-poller restart >/dev/null 2>&1")
        print("\n(restored the Pi's DLMS config state)")

    print(f"\n{'ALL PASS' if fails == 0 else str(fails) + ' FAILED'}")
    return 0 if fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
