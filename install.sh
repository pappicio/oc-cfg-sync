#!/bin/sh
# oc-cfg-sync: Creator 5 only (also in tunneled mode). Needs Entware curl (HTTPS to GitHub).
set -eu
SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
OPKG="${OPKG:-/opt/bin/opkg}"
PATH="/opt/bin:/opt/sbin:$PATH"; export PATH

[ -d /usr/data/opencreator ] ||
    { echo "ERROR: oc-cfg-sync runs on the Creator 5 (it aligns the SBC from there)"; exit 1; }
PY=/usr/data/python-hf/bin/python3; [ -x "$PY" ] || PY=/usr/prog/Python-3.8.2/bin/python3
DATA="${OC_PLUGIN_DATA:-/usr/data/opencreator/plugins/.data/oc-cfg-sync}"
# the settings of the one on the SBC, if this one has none: done now, because that one must be removed
COPIED="$("$PY" -I "$SCRIPT_DIR/app/import_settings.py" "$DATA" 2>/dev/null || true)"
if [ -n "$COPIED" ]; then ( echo "$COPIED" > /dev/tty ) 2>/dev/null || echo "$COPIED"; fi
# one Config Sync is enough: stop if the SBC has its own
sh "$SCRIPT_DIR/scripts/oc-side.sh" only oc-tunneled-cfg-sync "Config Sync" 8791 "${1:-}"
# Other side (SoC / SBC), mDNS, API Server and Mode Monitor: asks, and installs only what is missing. Never fatal.
OC_PEER_OUT="$(mktemp 2>/dev/null || echo "/tmp/oc-peer.$$")"; export OC_PEER_OUT    # its answers, for the SBC step below
OC_PEER_KEEP=1 sh "$SCRIPT_DIR/scripts/oc-peer.sh" soc "${1:-}" || true
if [ "${1:-}" != --update ]; then
    # here or on the SBC?
    OC_SBC_NOTE="It works there also with the printer off" \
        sh "$SCRIPT_DIR/scripts/oc-side.sh" choose oc-tunneled-cfg-sync "Config Sync" 8791 --any-size || { rm -f "$OC_PEER_OUT"; exit 1; }
fi
rm -f "$OC_PEER_OUT"

BIN="$SCRIPT_DIR/bin/oc-cfg-sync"
[ -f "$BIN" ] || { echo "ERROR: compiled daemon not found: $BIN (build it with make, see README)"; exit 1; }

if [ ! -x /opt/bin/curl ]; then
    [ -x "$OPKG" ] || { echo "ERROR: Entware opkg not found at $OPKG (needed for curl with HTTPS)"; exit 1; }
    echo "Installing Entware curl..."
    "$OPKG" update
    "$OPKG" install curl ca-bundle
fi
/opt/bin/curl -s -o /dev/null --max-time 15 https://raw.githubusercontent.com/ ||
    echo "WARNING: GitHub not reachable right now (HTTPS); Check diff needs it"

"$BIN" --version >/dev/null || { echo "ERROR: $BIN does not run on this printer"; exit 1; }
IP="$(ip -4 -o addr show scope global 2>/dev/null | awk 'NR==1{split($4,a,"/"); print a[1]}')"
echo "OpenCreator Config Sync: http://${IP:-<printer>}:${OC_CFG_SYNC_PORT:-8791}/"
