#!/bin/sh
# x86 test run of oc-cfg-sync (not for the printer):
#   - builds the daemon natively into test/work/ (bin/ is left alone)
#   - SoC side: real files from raw.githubusercontent.com, file list from a local fake GitHub API
#   - SBC side: fake Moonraker over a copy of opencreator-tunnel/pi/config
#   - test_ui.py drives the page in headless Chrome/Chromium (pip install playwright)
# Usage: sh test/run_tests.sh      (needs git, gcc, curl, python3, playwright, chrome)
set -eu
T="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
P="$(dirname "$T")"
W="$T/work"
PORT_UI=18791 PORT_MR=17125 PORT_API=17200
rm -rf "$W" /tmp/oc-cfg-sync
mkdir -p "$W"
cd "$W"

echo ">>> sources"
git clone -q --depth 1 --filter=blob:none --sparse https://github.com/FlashForge-C5-Modding-Group/opencreator-fs.git fs
git -C fs sparse-checkout set fs/usr/data/config
git clone -q --depth 1 --filter=blob:none --sparse https://github.com/FlashForge-C5-Modding-Group/opencreator-tunnel.git tunnel
git -C tunnel sparse-checkout set pi/config
cp -a tunnel/pi/config sbcroot
mkdir -p sbcroot/plugins sbcroot/.opencreator-updater          # must be ignored
echo "[x]" > sbcroot/plugins/foo.cfg
echo "[y]" > sbcroot/.opencreator-updater/u.cfg
echo "[z]" > sbcroot/printer-20261201_120000.cfg
# as on an SBC with oc-plugin: [include plugins/*.cfg] right above SAVE_CONFIG
python3 - sbcroot/printer.cfg <<'PY'
import sys
p = sys.argv[1]; s = open(p).read()
m = "#*# <---------------------- SAVE_CONFIG"
s = s.replace(m, "[include plugins/*.cfg]\n\n" + m, 1)
open(p, "w").write(s)
PY
# a file included from two places (one relative, from a subfolder) for the delete test
mkdir -p sbcroot/extra && printf '[gcode_macro DEL_ME]\ngcode:\n    M117 x\n' > sbcroot/extra/test-del.cfg
python3 - sbcroot <<'PY'
import sys, os
d = sys.argv[1]
p = os.path.join(d, "printer.macro.cfg"); open(p, "a").write("\n[include extra/test-del.cfg]\n")
p = os.path.join(d, "KAMP_LiTE/KAMP_Settings.cfg"); open(p, "a").write("\n[include ../extra/test-del.cfg]\n")
PY
mkdir -p sbcroot/.opencreator-updater/base && echo "[b]" > sbcroot/.opencreator-updater/base/printer.cfg

api="api/repos/FlashForge-C5-Modding-Group/opencreator-fs/git/trees"
mkdir -p "$api"
git -C fs ls-tree -r --name-only HEAD fs/usr/data/config | python3 -c '
import json, sys
files = sys.stdin.read().split()
print(json.dumps({"tree": [{"path": f, "mode": "100644", "type": "blob"} for f in files], "truncated": False}, indent=2))' > "$api/main"

echo ">>> build (native)"
gcc -Os -Wall -Wextra -Werror -o "$W/oc-cfg-sync" "$P/src/oc_cfg_sync.c"

cleanup() { kill $PIDS 2>/dev/null || true; }
trap cleanup EXIT
PIDS=""
( cd api && exec python3 -m http.server $PORT_API >/dev/null 2>&1 ) & PIDS="$PIDS $!"
python3 -W ignore "$T/fake_moonraker.py" "$W/sbcroot" $PORT_MR > "$W/moonraker.log" 2>&1 & PIDS="$PIDS $!"
mkdir -p "$W/data"
OC_GITHUB_API=http://127.0.0.1:$PORT_API OC_MOONRAKER_URL=http://127.0.0.1:$PORT_MR OC_PLUGIN_DATA="$W/data" \
    "$W/oc-cfg-sync" --dir "$P" --port $PORT_UI > "$W/daemon.log" 2>&1 & PIDS="$PIDS $!"
sleep 1

echo ">>> tests"
python3 "$T/test_api.py" "http://127.0.0.1:$PORT_UI" "$W/sbcroot"
python3 "$T/test_ui.py" "http://127.0.0.1:$PORT_UI" "$W"
echo ">>> ALL TESTS PASSED"
