#!/bin/sh
# oc-cfg-sync: Creator 5 only (also in tunneled mode). Needs Entware curl (HTTPS to GitHub).
set -eu
SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
OPKG="${OPKG:-/opt/bin/opkg}"
PATH="/opt/bin:/opt/sbin:$PATH"; export PATH

[ -d /usr/data/opencreator ] ||
    { echo "ERROR: oc-cfg-sync runs on the Creator 5 (it aligns the SBC from there)"; exit 1; }
# Other side (SoC / SBC), mDNS, API Server and Mode Monitor: asks, and installs only what is missing. Never fatal.
sh "$SCRIPT_DIR/scripts/oc-peer.sh" soc "${1:-}" || true

BIN="$SCRIPT_DIR/bin/oc-cfg-sync"
[ -f "$BIN" ] || { echo "ERROR: compiled daemon not found: $BIN (build it with make, see README)"; exit 1; }
chmod 755 "$BIN" "$SCRIPT_DIR/bin/oc-cfg-sync-service.sh"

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
