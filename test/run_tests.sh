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
printf '[x]\n[include ../notifier/notifier.cf[g]]\nbroken line here\n' > sbcroot/plugins/foo.cfg   # glob include is fine, line 3 is not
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
# a macro that is shorter on the SBC, whatever the upstream files say today: lines found on the left only
python3 - sbcroot/printer.mesh.cfg <<'PY'
import sys
p = sys.argv[1]; s = open(p).read().split("\n")
i = next(k for k, l in enumerate(s) if l.strip() == "[gcode_macro BED_MESH_CALIBRATE]")
i = next(k for k in range(i, len(s)) if s[k].startswith("gcode:")) + 2
del s[i:i + 5]
open(p, "w").write("\n".join(s))
PY
mkdir -p sbcroot/.opencreator-updater/base && echo "[b]" > sbcroot/.opencreator-updater/base/printer.cfg

api="api/repos/FlashForge-C5-Modding-Group/opencreator-fs/git/trees"
mkdir -p "$api"
git -C fs ls-tree -r --name-only HEAD fs/usr/data/config | python3 -c '
import json, sys
files = sys.stdin.read().split()
print(json.dumps({"tree": [{"path": f, "mode": "100644", "type": "blob"} for f in files], "truncated": False}, indent=2))' > "$api/main"

echo ">>> build (native)"
gcc -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -Wno-format-truncation -o "$W/oc-cfg-sync" "$P/src/oc_cfg_sync.c"

cleanup() { kill $PIDS 2>/dev/null || true; }
trap cleanup EXIT
PIDS=""
( cd api && exec python3 -m http.server $PORT_API >/dev/null 2>&1 ) & PIDS="$PIDS $!"
python3 -W ignore "$T/fake_moonraker.py" "$W/sbcroot" $PORT_MR > "$W/moonraker.log" 2>&1 & PIDS="$PIDS $!"
# SoC mode target: the Creator's own config (here: the repo config with a few local changes)
PORT_SOC=17126
mkdir -p socbase/klipper && cp -a fs/fs/usr/data/config socbase/klipper/config && ln -s socbase/klipper/config socroot
python3 - socroot/printer.cfg <<'PY'
import sys
p = sys.argv[1]; s = open(p).read()
open(p, "w").write("[gcode_macro LOCAL_ON_CREATOR]\ngcode:\n    M117 local\n\n" + s)
PY
printf '[gcode_macro MY_SOC_ONLY]\ngcode:\n    M117 hi\n' > socroot/my-soc.cfg
python3 -W ignore "$T/fake_moonraker.py" "$W/socroot" $PORT_SOC > "$W/moonraker-soc.log" 2>&1 & PIDS="$PIDS $!"
# the tunnel marker: executable = tunneled (as oc-plugin decides)
printf '#!/bin/sh\n' > "$W/tunneled.sh" && chmod 755 "$W/tunneled.sh"
mkdir -p "$W/data"
OC_GITHUB_API=http://127.0.0.1:$PORT_API OC_MOONRAKER_URL=http://127.0.0.1:$PORT_MR OC_PLUGIN_DATA="$W/data" \
OC_CFG_TUNNEL_MARK="$W/tunneled.sh" OC_CFG_SOC_MOONRAKER=http://127.0.0.1:$PORT_SOC \
OC_CFG_SOC_CONFIG="$W/socbase/klipper/config" \
    "$W/oc-cfg-sync" --dir "$P" --port $PORT_UI > "$W/daemon.log" 2>&1 & PIDS="$PIDS $!"
sleep 1

echo ">>> tests"
python3 "$T/test_api.py" "http://127.0.0.1:$PORT_UI" "$W/sbcroot"
python3 "$T/test_ui.py" "http://127.0.0.1:$PORT_UI" "$W"
python3 "$T/test_soc.py" "http://127.0.0.1:$PORT_UI" "$W"
python3 "$T/test_sides.py" "http://127.0.0.1:$PORT_UI" "$W"
echo ">>> ALL TESTS PASSED"
