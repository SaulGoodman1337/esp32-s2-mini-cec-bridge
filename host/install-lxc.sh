#!/bin/sh
# Im UxPlay-LXC ausführen (als root): tvctl + Hook installieren.
# Vorher auf dem Host in /etc/pve/lxc/<vmid>.conf eintragen und den LXC neu starten:
#   lxc.mount.entry: /run/tvcec mnt/tvcec none bind,create=dir 0 0
set -eu
here=$(cd "$(dirname "$0")" && pwd)
install -m 0755 "$here/tvctl" /usr/local/bin/tvctl
install -m 0755 "$here/uxplay-cec-hook" /usr/local/bin/uxplay-cec-hook
[ -e /etc/default/uxplay-cec-hook ] || cat > /etc/default/uxplay-cec-hook <<'CONF'
# TV nach so vielen Sekunden ohne AirPlay-Client in Standby (0 = nie)
STANDBY_AFTER=0
TVCEC_DIR=/mnt/tvcec
CONF
install -d /etc/systemd/system/uxplay.service.d
install -m 0644 "$here/systemd/uxplay-cec.conf" /etc/systemd/system/uxplay.service.d/cec.conf
systemctl daemon-reload
echo "Fertig. ExecStart in uxplay.service.d/cec.conf prüfen, dann: systemctl restart uxplay"
