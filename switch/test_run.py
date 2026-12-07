#!/usr/bin/env python3
"""One unattended run of nv-rs on a Nintendo Switch, from the PC (switch/README.md).

    NVRS_SWITCH_FTP=user:password python3 switch/test_run.py --ip 192.168.0.46 [--seconds 120]

What it does, in order:
  1. sets env.txt's variables (--env NAME=VALUE, replacing the file's lines for those names;
     --env-clear starts from an empty file) on the console, through FTP;
  2. uploads the NRO as sdmc:/switch/nv-rs/nv-rs.nro (FTP; --no-upload keeps the one there);
  3. from the HOME menu starts the first tile, an NSP forwarder for sdmc:/switch/nv-rs/nv-rs.nro
     (through sys-botbase), closing whatever runs first;
  4. takes a screenshot every --shot-every seconds while it runs, and after --seconds closes it
     (HOME, X, A) if it still runs;
  5. downloads game.log, game.old.log, status.log and every new Atmosphère crash report into
     target/switch-logs/<time>/, prints the end of the logs, and names a crash's frames
     (switch/decode_crash.py on target/switch/nv-rs.elf).

Needs on the console: Atmosphère with sys-ftpd and sys-botbase running (port 5000 and 6000), the
game in sdmc:/switch/FalloutNV, an NSP forwarder for sdmc:/switch/nv-rs/nv-rs.nro as the first
tile of the HOME menu (made with sphaira, for one: it starts the NRO as an application, with the
whole application memory, as title takeover does), and the console left on the HOME menu. The FTP
login comes from NVRS_SWITCH_FTP (sys-ftpd's config.ini), never from the command line.
"""

import argparse
import datetime
import ftplib
import os
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
OWN = "/switch/nv-rs"
CRASHES = "/atmosphere/crash_reports"


class BotBase:
    """sys-botbase: text commands ending in CRLF; some answer with a line."""

    def __init__(self, ip, port=6000):
        self.sock = socket.create_connection((ip, port), timeout=20)

    def send(self, command):
        self.sock.sendall((command + "\r\n").encode())

    def ask(self, command):
        self.send(command)
        data = b""
        while not data.endswith(b"\n"):
            chunk = self.sock.recv(1 << 16)
            if not chunk:
                break
            data += chunk
        return data.decode(errors="replace").strip()

    def click(self, button, wait=0.6):
        self.send("click " + button)
        time.sleep(wait)

    def title_id(self):
        return self.ask("getTitleID")

    def screenshot(self, path):
        with open(path, "wb") as f:
            f.write(bytes.fromhex(self.ask("pixelPeek")))


def ftp_connect(ip, port):
    login = os.environ.get("NVRS_SWITCH_FTP", "")
    if ":" not in login:
        sys.exit("Set NVRS_SWITCH_FTP=user:password (sys-ftpd's login, sdmc:/config/sys-ftpd/config.ini)")
    user, password = login.split(":", 1)
    ftp = ftplib.FTP()
    ftp.connect(ip, port, timeout=30)
    ftp.login(user, password)
    return ftp


def ftp_retry(ip, port, action, tries=3):
    """action(ftp) on a fresh connection, again after a dropped one (sys-ftpd drops some)."""
    for attempt in range(tries):
        try:
            ftp = ftp_connect(ip, port)
            try:
                return action(ftp)
            finally:
                try:
                    ftp.quit()
                except ftplib.all_errors:
                    pass
        except ftplib.all_errors as e:
            if attempt + 1 == tries:
                raise
            print(f"  FTP: {e}; again")
            time.sleep(5)


def ftp_read(ftp, path):
    chunks = []
    try:
        ftp.retrbinary("RETR " + path, chunks.append)
    except (ftplib.error_perm, ftplib.error_temp):
        return None
    return b"".join(chunks)


def ftp_names(ftp, path):
    try:
        return [n.rsplit("/", 1)[-1] for n in ftp.nlst(path)]
    except (ftplib.error_perm, ftplib.error_temp):
        return []


def set_env(ftp, pairs, clear):
    """env.txt with each NAME's line replaced by NAME=VALUE (an empty VALUE removes it)."""
    old = b"" if clear else (ftp_read(ftp, OWN + "/env.txt") or b"")
    names = {name for name, _ in pairs}
    lines = [l for l in old.decode(errors="replace").splitlines()
             if l.split("=", 1)[0].strip() not in names]
    lines += [f"{name}={value}" for name, value in pairs if value != ""]
    data = ("\n".join(lines) + "\n").encode()
    ftp.storbinary("STOR " + OWN + "/env.txt", __import__("io").BytesIO(data))
    print("  env.txt: " + ", ".join(l for l in lines if l and not l.startswith("#")) or "  env.txt: empty")


def upload_nro(ftp, nro):
    size = os.path.getsize(nro)
    print(f"  uploading {os.path.basename(nro)} ({size >> 20} MB)")
    with open(nro, "rb") as f:
        ftp.storbinary("STOR " + OWN + "/nv-rs.nro", f, blocksize=1 << 16)
    if ftp.size(OWN + "/nv-rs.nro") != size:
        sys.exit("the NRO on the console does not have the size of the one sent")


def close_running(bot):
    running = bot.title_id()
    if running and int(running, 16) != 0:
        print(f"  software running ({running}): closing it")
        bot.click("HOME", 2)
        bot.click("X", 1.5)
        bot.click("A", 5)


def launch(bot, shots):
    """HOME menu -> the first tile (nv-rs's forwarder) -> A."""
    close_running(bot)
    # To the first tile: up to the profiles from any row, down to the tile row, then left held
    # (taps get dropped) until the row stops.
    bot.click("DUP", 0.6)
    bot.click("DUP", 0.6)
    bot.click("DDOWN", 0.8)
    bot.send("press DLEFT")
    time.sleep(5)
    bot.send("release DLEFT")
    time.sleep(1)
    bot.screenshot(os.path.join(shots, "00_home.jpg"))
    bot.click("A", 3)


def run(bot, seconds, shot_every, shots):
    """Waits while it runs; closes it after `seconds`. True when it ended by itself."""
    start = time.time()
    next_shot = start + 10
    index = 1
    game_id = None
    while time.time() - start < seconds:
        time.sleep(1)
        now = time.time()
        if int(now - start) % 3:
            continue
        try:
            tid = bot.title_id()
        except OSError:
            tid = ""
        if game_id is None and tid and int(tid, 16) != 0:
            game_id = tid
        elif game_id and tid != game_id:
            print(f"  ended by itself after {now - start:.0f} s")
            return True
        if now >= next_shot:
            name = f"{index:02d}_{now - start:.0f}s.jpg"
            try:
                bot.screenshot(os.path.join(shots, name))
                print(f"  screenshot {name}")
            except (OSError, ValueError) as e:
                print(f"  screenshot failed: {e}")
            index += 1
            next_shot += shot_every
    print(f"  still running after {seconds} s: closing it")
    close_running(bot)
    return False


def download(ftp, out, crashes_before):
    for name in ("game.log", "game.old.log", "status.log"):
        data = ftp_read(ftp, OWN + "/logs/" + name)
        if data is not None:
            with open(os.path.join(out, name), "wb") as f:
                f.write(data)
            print(f"  {name} ({len(data)} bytes)")
    new = [n for n in ftp_names(ftp, CRASHES) if n.endswith(".log") and n not in crashes_before]
    reports = []
    for name in new:
        data = ftp_read(ftp, CRASHES + "/" + name)
        if data is not None:
            path = os.path.join(out, name)
            with open(path, "wb") as f:
                f.write(data)
            reports.append(path)
            print(f"  crash report {name}")
    return reports


def summarize(out, reports, elf):
    for name, lines in (("status.log", 12), ("game.log", 25)):
        path = os.path.join(out, name)
        if os.path.exists(path):
            tail = open(path, errors="replace").read().splitlines()[-lines:]
            print(f"\n--- {name} (end)")
            for line in tail:
                if not line.startswith(("Preset fixes", "UI Organizer: supported.txt")):
                    print("  " + line[:200])
    for report in reports:
        print(f"\n--- {os.path.basename(report)}")
        if os.path.exists(elf):
            subprocess.run([sys.executable, os.path.join(HERE, "decode_crash.py"), elf, report])
        else:
            print(f"  (no {elf} to name the frames)")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--ip", required=True)
    ap.add_argument("--ftp-port", type=int, default=5000)
    ap.add_argument("--seconds", type=int, default=120, help="how long it may run (default 120)")
    ap.add_argument("--shot-every", type=int, default=20, help="seconds between screenshots")
    ap.add_argument("--nro", default=os.path.join(REPO, "target/switch/nv-rs.nro"))
    ap.add_argument("--elf", default=os.path.join(REPO, "target/switch/nv-rs.elf"))
    ap.add_argument("--env", action="append", default=[], metavar="NAME=VALUE",
                    help="a line of env.txt for this and later runs (an empty VALUE removes it)")
    ap.add_argument("--env-clear", action="store_true", help="start env.txt empty")
    ap.add_argument("--no-upload", action="store_true", help="run the NRO already on the console")
    ap.add_argument("--no-launch", action="store_true", help="only download and summarize")
    args = ap.parse_args()

    out = os.path.join(REPO, "target/switch-logs", datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))
    shots = os.path.join(out, "screens")
    os.makedirs(shots, exist_ok=True)
    crashes_before = ftp_retry(args.ip, args.ftp_port, lambda ftp: ftp_names(ftp, CRASHES))
    if not args.no_launch:
        pairs = [tuple(p.split("=", 1)) for p in args.env]
        if pairs or args.env_clear:
            ftp_retry(args.ip, args.ftp_port, lambda ftp: set_env(ftp, pairs, args.env_clear))
        if not args.no_upload:
            ftp_retry(args.ip, args.ftp_port, lambda ftp: upload_nro(ftp, args.nro))
        bot = BotBase(args.ip)
        print(f"launching ({args.seconds} s at most)")
        launch(bot, shots)
        run(bot, args.seconds, args.shot_every, shots)
        time.sleep(5)
    print(f"logs -> {out}")
    reports = ftp_retry(args.ip, args.ftp_port, lambda ftp: download(ftp, out, crashes_before))
    summarize(out, reports, args.elf)


if __name__ == "__main__":
    main()
