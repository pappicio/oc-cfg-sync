#!/usr/bin/env python3
"""Daemon API tests (run by run_tests.sh)."""
import json, os, sys, urllib.request, urllib.error
BASE, SBC = sys.argv[1], sys.argv[2]
fails = 0

def call(path, data=None, method=None):
    req = urllib.request.Request(BASE + path, data=data, method=method or ("POST" if data is not None else "GET"))
    try:
        with urllib.request.urlopen(req, timeout=120) as r:
            body = r.read().decode()
            return r.status, body
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode()

def check(name, cond):
    global fails
    print(("  ok   " if cond else "  FAIL ") + name)
    fails += not cond

code, body = call("/api/fetch?left=repo&right=sbc", b"")
j = json.loads(body)
check("fetch ok", code == 200 and j["ok"])
check("SoC files downloaded", len(j["left"]) > 20 and "printer.cfg" in j["left"])
check("SBC files listed", "printer.cfg" in j["right"])
check("hidden folders skipped", not any(p.startswith(".") or "/." in p for p in j["left"] + j["right"]))
code, body = call("/api/file?side=repo&path=printer.base.cfg")
check("SoC file served", code == 200 and "[mcu]" in body)
code, _ = call("/api/file?side=repo&path=../etc/passwd")
check("path traversal refused (read)", code == 400)
code, _ = call("/api/save?side=sbc&path=../x.cfg", b"x")
check("path traversal refused (save)", code == 400)
code, _ = call("/api/save?side=sbc&path=oc-cfg-sync-backup/x.cfg", b"x")
check("writing into the backup folder refused", code == 400)
orig = open(os.path.join(SBC, "printer.probe.cfg")).read()
code, body = call("/api/save?side=sbc&path=printer.probe.cfg", b"# test\n")
j = json.loads(body)
check("save ok with backup", code == 200 and j["ok"] and j["backup"].endswith("printer.probe.cfg.bak"))
check("file written on SBC", open(os.path.join(SBC, "printer.probe.cfg")).read() == "# test\n")
check("backup holds the old file", open(os.path.join(SBC, j["backup"])).read() == orig)
call("/api/save?side=sbc&path=printer.probe.cfg", orig.encode())
code, body = call("/api/save?side=sbc&path=sub/new.cfg", b"[new]\n")
check("new file in subfolder", code == 200 and os.path.isfile(os.path.join(SBC, "sub/new.cfg")))
code, body = call("/api/delete?side=sbc&path=sub/new.cfg", b"")
check("delete with backup", code == 200 and not os.path.exists(os.path.join(SBC, "sub/new.cfg")) and json.loads(body)["backup"])
code, body = call("/api/state")
check("printer state", code == 200 and json.loads(body)["state"] == "standby")
code, body = call("/api/settings", b"repo=a/b&ref=main&subdir=x&moonraker=&apikey=SECRET")
check("settings: api key masked", json.loads(body)["apikey"] == "********")
code, body = call("/api/settings", b"repo=FlashForge-C5-Modding-Group/opencreator-fs&ref=main&subdir=fs/usr/data/config&moonraker=&apikey=********")
code, body = call("/api/settings", b"repo=a b&ref=main&subdir=x&moonraker=&apikey=")
check("settings: spaces refused", code == 400)
code, body = call("/api/settings", b"repo=FlashForge-C5-Modding-Group/opencreator-fs&ref=main&subdir=fs/usr/data/config&moonraker=&apikey=")
open(os.path.join(SBC, "live.cfg"), "w").write("changed by Klipper")
code, body = call("/api/save?side=sbc&path=live.cfg", b"new")
check("a file that changed since the check is not overwritten", code == 409 and "Check diff again" in body and open(os.path.join(SBC, "live.cfg")).read() == "changed by Klipper")
check("the repo is never written", call("/api/save?side=repo&path=x.cfg", b"x")[0] == 400 and call("/api/fetch?left=sbc&right=repo", b"")[0] == 400)
os.remove(os.path.join(SBC, "live.cfg"))
req = urllib.request.Request(BASE + "/api/delete?side=sbc&path=printer.cfg", data=b"", headers={"Origin": "http://evil.example"})
try: urllib.request.urlopen(req); check("other sites refused", False)
except urllib.error.HTTPError as e: check("other sites refused", e.code == 403 and os.path.exists(os.path.join(SBC, "printer.cfg")))
if fails:
    print("%d API test(s) failed" % fails)
    sys.exit(1)
