#!/usr/bin/env python3
"""tvcecd: Daemon für die ESP32-S2-CEC-Bridge (nur Python-Standardbibliothek).

- besitzt die serielle Schnittstelle des ESP (USB-CDC, /dev/ttyACM*), verbindet
  sich nach Abziehen/Reset des ESP selbständig neu
- liest die Physical Address aus der EDID des TVs (/sys/class/drm/...) und
  überträgt sie an den ESP, sobald sie sich ändert oder der ESP neu startet
- Unix-Socket (bidirektional, für tvctl) und FIFO (nur schreiben, für Shell-
  Hooks ohne Python) in /run/tvcec; das Verzeichnis lässt sich per Bind-Mount
  in einen LXC reichen
- eigene Befehle: standby-in <s>, cancel, events, daemon-status

Protokoll zum Client: eine Befehlszeile rein, Antwortzeilen raus; die letzte
Zeile beginnt mit "ok" oder "err".
"""

import argparse
import glob
import logging
import os
import queue
import select
import socket
import stat
import sys
import termios
import threading
import time
import tty

ESPRESSIF_VID = "303a"
REPLY_TIMEOUT = 5.0

log = logging.getLogger("tvcecd")


# --------------------------------------------------------------------------
# EDID
# --------------------------------------------------------------------------
def edid_physical_address(edid: bytes):
    """Physical Address aus dem HDMI-VSDB (OUI 00-0C-03) der CEA-861-Erweiterung."""
    if len(edid) < 256:
        return None
    for ext in range(1, edid[126] + 1):
        blk = edid[ext * 128:(ext + 1) * 128]
        if len(blk) < 128 or blk[0] != 0x02:
            continue
        dtd_start = blk[2]
        i = 4
        while i < dtd_start and i < 127:
            tag, length = blk[i] >> 5, blk[i] & 0x1F
            if tag == 3 and length >= 5 and blk[i + 1:i + 4] == b"\x03\x0c\x00":
                a, b = blk[i + 4], blk[i + 5]
                return f"{a >> 4}.{a & 15}.{b >> 4}.{b & 15}"
            i += 1 + length
    return None


def find_edid(connector):
    """EDID-Datei des angegebenen (oder ersten verbundenen) HDMI-Connectors."""
    pattern = f"/sys/class/drm/card*-{connector}" if connector else "/sys/class/drm/card*-HDMI-A-*"
    for d in sorted(glob.glob(pattern)):
        try:
            with open(os.path.join(d, "status")) as f:
                if f.read().strip() != "connected":
                    continue
            with open(os.path.join(d, "edid"), "rb") as f:
                data = f.read()
            if data:
                return d, data
        except OSError:
            continue
    return None, None


# --------------------------------------------------------------------------
# Serielle Schnittstelle
# --------------------------------------------------------------------------
def find_device():
    if os.path.exists("/dev/tvcec"):
        return "/dev/tvcec"
    for tty_dir in sorted(glob.glob("/sys/class/tty/ttyACM*")):
        dev = os.path.realpath(os.path.join(tty_dir, "device"))
        # .../usbX/X-Y/X-Y:1.0 -> idVendor liegt eine Ebene höher
        for cand in (dev, os.path.dirname(dev)):
            try:
                with open(os.path.join(cand, "idVendor")) as f:
                    if f.read().strip().lower() == ESPRESSIF_VID:
                        return "/dev/" + os.path.basename(tty_dir)
            except OSError:
                pass
    return None


class Bridge:
    """Serielle Verbindung zum ESP mit Befehl/Antwort-Zuordnung."""

    def __init__(self, device_arg, on_async, on_connect):
        self.device_arg = device_arg
        self.on_async = on_async
        self.on_connect = on_connect
        self.fd = None
        self.device = None
        self.lock = threading.Lock()        # ein Befehl gleichzeitig
        self.replies = queue.Queue()
        self.connected = threading.Event()

    def _open(self, path):
        fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        tty.setraw(fd)
        attrs = termios.tcgetattr(fd)
        # 115200 Bd; bei USB-CDC egal, aber nie 1200 (löst beim ESP den
        # Bootloader-Reset aus)
        attrs[4] = attrs[5] = termios.B115200
        attrs[2] |= termios.CLOCAL | termios.CREAD
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
        termios.tcflush(fd, termios.TCIOFLUSH)
        return fd

    def run(self):
        while True:
            path = self.device_arg if self.device_arg != "auto" else find_device()
            if not path or not os.path.exists(path):
                self.connected.clear()
                time.sleep(2)
                continue
            try:
                self.fd = self._open(path)
            except OSError as e:
                log.warning("kann %s nicht öffnen: %s", path, e)
                time.sleep(2)
                continue
            self.device = path
            log.info("verbunden mit %s", path)
            self.connected.set()
            threading.Thread(target=self.on_connect, daemon=True).start()
            try:
                self._read_loop()
            except OSError as e:
                log.warning("Verbindung zu %s verloren: %s", path, e)
            self.connected.clear()
            try:
                os.close(self.fd)
            except OSError:
                pass
            self.fd = None
            self.replies.put(None)  # wartenden Befehl aufwecken
            time.sleep(1)

    def _read_loop(self):
        buf = b""
        while True:
            r, _, _ = select.select([self.fd], [], [], 5)
            if not r:
                continue
            chunk = os.read(self.fd, 4096)
            if not chunk:
                raise OSError("EOF")
            buf += chunk
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode("utf-8", "replace").strip()
                if not line:
                    continue
                if line.startswith(("ok", "err", "#")):
                    self.replies.put(line)
                else:
                    self.on_async(line)

    def command(self, line, timeout=REPLY_TIMEOUT):
        """Sendet eine Befehlszeile, liefert Liste der Antwortzeilen (letzte ok/err)."""
        if not self.connected.wait(timeout=3):
            return ["err no-device"]
        with self.lock:
            while not self.replies.empty():
                self.replies.get_nowait()
            try:
                os.write(self.fd, (line.strip() + "\n").encode())
            except (OSError, TypeError) as e:
                return [f"err write-failed {e}"]
            out = []
            deadline = time.monotonic() + timeout
            while True:
                remain = deadline - time.monotonic()
                if remain <= 0:
                    out.append("err timeout")
                    return out
                try:
                    r = self.replies.get(timeout=remain)
                except queue.Empty:
                    continue
                if r is None:
                    out.append("err device-lost")
                    return out
                out.append(r)
                if not r.startswith("#"):
                    return out


def command_timeout(parts):
    """Lang laufende ESP-Befehle brauchen mehr als die Standardzeit."""
    cmd = parts[0]
    if cmd == "probe":
        return 150
    if cmd == "scan":
        return 60
    if cmd == "tvinfo":
        return 20
    if cmd == "learn":
        try:
            return min(int(parts[2]), 60) + 10
        except (IndexError, ValueError):
            return 20
    if cmd in ("play", "pwrbtn"):
        return 60
    if cmd == "wifi" and parts[1:2] == ["scan"]:
        return 15
    return REPLY_TIMEOUT


# --------------------------------------------------------------------------
# Daemon
# --------------------------------------------------------------------------
class Daemon:
    def __init__(self, args):
        self.args = args
        self.bridge = Bridge(args.device, self.on_async, self.on_connect)
        self.standby_timer = None
        self.standby_due = None
        self.timer_lock = threading.Lock()
        self.subscribers = []
        self.sub_lock = threading.Lock()
        self.pushed_pa = None

    # ---- asynchrone Meldungen vom ESP ----
    def on_async(self, line):
        if line.startswith("ev "):
            log.info("%s", line)
        else:
            log.debug("%s", line) if not self.args.log_rx else log.info("%s", line)
        if line.startswith("ev boot"):
            self.pushed_pa = None
            threading.Thread(target=self.sync_pa, daemon=True).start()
        with self.sub_lock:
            dead = []
            for s in self.subscribers:
                try:
                    s.sendall((line + "\n").encode())
                except OSError:
                    dead.append(s)
            for s in dead:
                self.subscribers.remove(s)

    def on_connect(self):
        time.sleep(0.5)
        self.pushed_pa = None
        self.sync_pa()

    # ---- Physical Address aus EDID ----
    def sync_pa(self):
        if self.args.pa:
            pa = self.args.pa
        elif self.args.edid == "none":
            return
        else:
            if self.args.edid == "auto":
                src, data = find_edid(self.args.connector)
            else:
                src = self.args.edid
                try:
                    with open(src, "rb") as f:
                        data = f.read()
                except OSError:
                    data = None
            pa = edid_physical_address(data) if data else None
            if not pa:
                return
        if pa == self.pushed_pa:
            return
        reply = self.bridge.command(f"pa {pa}")
        if reply and reply[-1].startswith("ok"):
            log.info("Physical Address %s gesetzt", pa)
            self.pushed_pa = pa
        else:
            log.warning("pa %s fehlgeschlagen: %s", pa, reply)

    def pa_loop(self):
        while True:
            time.sleep(60)
            if self.bridge.connected.is_set():
                self.sync_pa()

    # ---- Standby-Timer ----
    def cancel_standby(self):
        with self.timer_lock:
            if self.standby_timer:
                self.standby_timer.cancel()
                self.standby_timer = None
                self.standby_due = None
                return True
        return False

    def schedule_standby(self, seconds):
        self.cancel_standby()

        def fire():
            with self.timer_lock:
                self.standby_timer = None
                self.standby_due = None
            log.info("Standby-Timer abgelaufen: %s", self.bridge.command("standby")[-1])

        with self.timer_lock:
            self.standby_timer = threading.Timer(seconds, fire)
            self.standby_timer.daemon = True
            self.standby_due = time.time() + seconds
            self.standby_timer.start()

    # ---- Befehle ----
    def handle(self, line):
        parts = line.split()
        if not parts:
            return []
        cmd = parts[0].lower()
        if cmd == "off":
            parts[0] = cmd = "standby"
        elif cmd == "raw":
            parts[0] = cmd = "tx"
        if cmd == "standby-in":
            try:
                sec = float(parts[1])
            except (IndexError, ValueError):
                return ["err standby-in <sekunden>"]
            if sec <= 0:
                self.cancel_standby()
                return ["ok standby-in cancelled"]
            self.schedule_standby(sec)
            return [f"ok standby-in {sec:g}"]
        if cmd == "cancel":
            return ["ok cancel" if self.cancel_standby() else "ok cancel none"]
        if cmd == "daemon-status":
            due = self.standby_due
            return [
                "ok daemon device=%s connected=%d pa=%s standby_in=%s"
                % (
                    self.bridge.device,
                    self.bridge.connected.is_set(),
                    self.pushed_pa,
                    "%d" % max(0, due - time.time()) if due else "-",
                )
            ]
        if cmd in ("on", "ivo", "as"):
            self.cancel_standby()
        if cmd == "standby":
            self.cancel_standby()
        reply = self.bridge.command(" ".join(parts), timeout=command_timeout(parts))
        log.info("%s -> %s", " ".join(parts), reply[-1] if reply else "?")
        return reply

    # ---- Socket ----
    def client(self, conn):
        with conn:
            f = conn.makefile("rwb", buffering=0)
            for raw in f:
                line = raw.decode("utf-8", "replace").strip()
                if not line:
                    continue
                if line == "events":
                    with self.sub_lock:
                        self.subscribers.append(conn)
                    conn.sendall(b"ok events\n")
                    try:
                        while conn.recv(1):  # bis der Client schließt
                            pass
                    except OSError:
                        pass
                    with self.sub_lock:
                        if conn in self.subscribers:
                            self.subscribers.remove(conn)
                    return
                for r in self.handle(line):
                    conn.sendall((r + "\n").encode())

    def socket_loop(self):
        path = self.args.socket
        try:
            os.unlink(path)
        except FileNotFoundError:
            pass
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(path)
        os.chmod(path, 0o666)  # auch für den (unprivilegierten) LXC-Root
        srv.listen(8)
        log.info("Socket %s", path)
        while True:
            conn, _ = srv.accept()
            threading.Thread(target=self.client, args=(conn,), daemon=True).start()

    # ---- FIFO ----
    def fifo_loop(self):
        path = self.args.fifo
        if os.path.exists(path) and not stat.S_ISFIFO(os.stat(path).st_mode):
            os.unlink(path)
        if not os.path.exists(path):
            os.mkfifo(path)
        os.chmod(path, 0o622)
        # O_RDWR: der Daemon hält selbst ein Schreibende offen, dadurch nie EOF
        # und Schreiber blockieren nicht, solange der Daemon läuft
        fd = os.open(path, os.O_RDWR)
        log.info("FIFO %s", path)
        buf = b""
        while True:
            buf += os.read(fd, 1024)
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode("utf-8", "replace").strip()
                if line:
                    self.handle(line)

    def run(self):
        os.makedirs(os.path.dirname(self.args.socket), exist_ok=True)
        threading.Thread(target=self.bridge.run, daemon=True).start()
        threading.Thread(target=self.pa_loop, daemon=True).start()
        if self.args.fifo:
            threading.Thread(target=self.fifo_loop, daemon=True).start()
        self.socket_loop()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--device", default="auto", help="serielles Gerät (auto: /dev/tvcec bzw. Espressif-ttyACM)")
    ap.add_argument("--socket", default="/run/tvcec/tvcec.sock")
    ap.add_argument("--fifo", default="/run/tvcec/cmd", help="leer = kein FIFO")
    ap.add_argument("--edid", default="auto", help="auto | Pfad zur EDID | none")
    ap.add_argument("--connector", default="", help="DRM-Connector, z. B. HDMI-A-1 (Standard: erster verbundener HDMI)")
    ap.add_argument("--pa", default="", help="Physical Address fest vorgeben, z. B. 1.0.0.0 (statt EDID)")
    ap.add_argument("--log-rx", action="store_true", help="alle CEC-Frames ins Journal")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()
    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(message)s" if not sys.stderr.isatty() else "%(asctime)s %(message)s",
    )
    Daemon(args).run()


if __name__ == "__main__":
    main()
