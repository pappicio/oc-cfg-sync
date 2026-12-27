#!/usr/bin/env python3
"""usage: import_settings.py DATA_DIR     Copies the settings of the Config Sync of the other machine (printer or SBC), while
it still runs, if there are none here. The same file is in both versions. The API key is never copied."""
import json
import os
import subprocess
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
KEYS = ("repo", "ref", "subdir", "ignore", "override", "paths", "readonly")
DEFAULTS = {"repo": "FlashForge-C5-Modding-Group/opencreator-fs", "ref": "main", "subdir": "fs/usr/data/config",
            "ignore": "", "override": "my-printer.cfg", "paths": "", "readonly": ""}


def main():
    path = os.path.join(sys.argv[1], "settings.conf")
    if os.path.exists(path):
        return
    ip = subprocess.run([sys.executable, "-I", os.path.join(HERE, "..", "scripts", "oc_other.py"), "find"],
                        stdout=subprocess.PIPE, universal_newlines=True).stdout.strip()
    if not ip:
        return
    try:
        with urllib.request.urlopen("http://%s:%s/api/settings" % (ip, os.environ.get("OC_CS_OTHER_PORT") or 8791), timeout=10) as r:
            theirs = json.load(r)
        new = {k: str(theirs.get(k, "")) if k == "readonly" else str(theirs[k]) for k in KEYS}
        if any("\n" in v or "\r" in v for v in new.values()):
            return
        key = bool(theirs.get("apikey"))
        if new == DEFAULTS and not key:
            return
        os.makedirs(sys.argv[1], exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.writelines("%s=%s\n" % kv for kv in new.items())
        os.chmod(path, 0o600)
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return
    print("Settings of the other Config Sync copied here." + (" Type the Moonraker API key again in Settings." if key else ""))


main()
