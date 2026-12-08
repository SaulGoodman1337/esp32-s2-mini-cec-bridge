#!/bin/sh
# Im UxPlay-LXC ausführen (als root): CEC-Hook installieren.
#   ./install-lxc.sh [bridge-ip]
# Der Hook nimmt bevorzugt USB (tvcecd auf dem Host, Bind-Mount /mnt/tvcec, siehe
# README), sonst HTTP im WLAN. Für WLAN allein ist kein Bind-Mount nötig.
# Die IP angeben: .local-Namen löst ein LXC ohne avahi/nss-mdns meist nicht auf.
# Voraussetzung: UxPlay mit Option -hook (SaulGoodman1337/UxPlay) und curl oder wget.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
ip=${1:-}

command -v curl >/dev/null 2>&1 || command -v wget >/dev/null 2>&1 || {
    echo "curl fehlt: apt install curl" >&2
    exit 1
}
install -m 0755 "$here/uxplay-cec-hook" /usr/local/bin/uxplay-cec-hook
[ -e "$here/tvctl" ] && install -m 0755 "$here/tvctl" /usr/local/bin/tvctl

if [ ! -e /etc/default/uxplay-cec-hook ]; then
    cat > /etc/default/uxplay-cec-hook <<CONF
# Bridge-Adressen, der Reihe nach probiert (Name und/oder IP)
TVCEC_HOSTS="tvcec.local${ip:+ $ip}"
# TV so viele Sekunden nach dem letzten AirPlay-Disconnect in Standby (0 = nie)
STANDBY_AFTER=0
CONF
    echo "/etc/default/uxplay-cec-hook angelegt"
else
    echo "/etc/default/uxplay-cec-hook existiert, unverändert"
fi

install -d /etc/systemd/system/uxplay.service.d
install -m 0644 "$here/systemd/uxplay-cec.conf" /etc/systemd/system/uxplay.service.d/cec.conf
systemctl daemon-reload

if ! getent hosts tvcec.local >/dev/null 2>&1; then
    echo "HINWEIS: tvcec.local löst hier nicht auf. apt install libnss-mdns (avahi läuft für UxPlay" >&2
    echo "         ohnehin) oder die IP in TVCEC_HOSTS in /etc/default/uxplay-cec-hook eintragen." >&2
fi
if /usr/local/bin/uxplay -h 2>&1 | grep -q -- '-hook'; then
    echo "UxPlay kennt -hook. Test: /usr/local/bin/uxplay-cec-hook client test; dann systemctl restart uxplay"
else
    echo "WARNUNG: /usr/local/bin/uxplay kennt -hook noch nicht (UxPlay aus dem Fork aktualisieren)." >&2
fi
