#!/bin/sh
# Installiert tvcecd + tvctl auf dem Proxmox-Host (als root ausführen).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
install -d /opt/tvcec
install -m 0755 "$here/tvcecd.py" /opt/tvcec/tvcecd.py
install -m 0755 "$here/tvctl" /usr/local/bin/tvctl
install -m 0644 "$here/systemd/tvcecd.service" /etc/systemd/system/tvcecd.service
install -m 0644 "$here/systemd/tvcec.tmpfiles.conf" /etc/tmpfiles.d/tvcec.conf
install -m 0644 "$here/systemd/99-tvcec.rules" /etc/udev/rules.d/99-tvcec.rules
systemd-tmpfiles --create /etc/tmpfiles.d/tvcec.conf
udevadm control --reload-rules && udevadm trigger --subsystem-match=tty
systemctl daemon-reload
systemctl enable --now tvcecd.service
echo "tvcecd läuft: journalctl -u tvcecd -f    Test: tvctl status"
