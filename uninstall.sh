#!/bin/sh
# The daemon is stopped by oc-plugin. Temporary files go; backups stay on the SBC
# (config/oc-cfg-sync-backup/).
rm -rf /tmp/oc-cfg-sync
echo "oc-cfg-sync removed. Backups on the SBC are kept in config/oc-cfg-sync-backup/."
