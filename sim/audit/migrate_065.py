#!/usr/bin/env python3
"""Audit pre-0.66.0, finding B1: a TXT book's saved position moves when 0.65.0 is updated.

Run on the x4pro sim, each step inside `flock /tmp/lector-pio.lock`, with LECTOR_QEMU_DIR set:
  1. gh release download lector-0.65.0 --repo diogo7dias/lector -D build/rel065 \
       -p firmware-x4pro.bin -p bootloader-x4pro.bin -p partitions-x4pro.bin
  2. pio run -e x4pro
  3. migrate_065.py old 40 open   # 0.65.0 release image: opens /big.txt, turns 40 pages, sleeps
  4. migrate_065.py new 0         # this checkout's build on the same card: reopens the book
Compare build/migrate/old-2-after-40-turns.png with new-2-after-0-turns.png: same page
number, different text (evidence/ holds the two frames from the audit run)."""
import json, os, subprocess, sys, time
REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../.."))
HERE = os.path.join(REPO, "build/migrate")  # build output: card, flash images, screenshots
os.makedirs(HERE, exist_ok=True)
sys.path.insert(0, os.path.join(REPO, "sim"))
import lector_sim as ls

phase = sys.argv[1]
turns = int(sys.argv[2]) if len(sys.argv) > 2 else 0
work = os.path.join(HERE, "run")
os.makedirs(work, exist_ok=True)
sd = os.path.join(HERE, "sd.img")
flash = os.path.join(HERE, f"flash-{phase}.bin")
py = os.path.expanduser("~/.platformio/penv/bin/python")

if phase == "old":
    rel = os.path.join(REPO, "build/rel065")
    parts = ["0x0", f"{rel}/bootloader-x4pro.bin", "0x8000", f"{rel}/partitions-x4pro.bin", "0x10000", f"{rel}/firmware-x4pro.bin"]
    extra = os.path.join(HERE, "extra")
    os.makedirs(os.path.join(extra, ".crosspoint"), exist_ok=True)
    with open(os.path.join(extra, "big.txt"), "w") as f:
        for i in range(1, 4001):
            f.write(f"Line {i:05d} of the audit text file, long enough to fill most of one row.\n")
    with open(os.path.join(extra, ".crosspoint", "state.json"), "w") as f:
        json.dump({"openEpubPath": "/big.txt", "lastSleepFromReader": True}, f)
    os.environ["LECTOR_SD_EXTRA"] = extra
    ls.make_sd(sd)
else:
    b = os.path.join(REPO, ".pio/build/x4pro")
    parts = ["0x0", f"{b}/bootloader.bin", "0x8000", f"{b}/partitions.bin", "0x10000", f"{b}/firmware.bin"]
subprocess.run([py, "-m", "esptool", "--chip", "esp32s3", "merge-bin", "--fill-flash-size", "16MB", "-o", flash, *parts],
               check=True, stdout=subprocess.DEVNULL)

sim = ls.LectorSim("x4pro", flash, sd, work)
print("boot", sim.boot(120))
sim.wait_idle(quiet=40, timeout=400)
sim.screenshot(os.path.join(HERE, f"{phase}-1-boot.png"))
if "open" in sys.argv:
    sim.tap(130, 260)  # the recent book on Home
    sim.wait_idle(quiet=40, timeout=400)
    sim.screenshot(os.path.join(HERE, f"{phase}-1b-opened.png"))
for i in range(turns):
    sim.press("down")
sim.screenshot(os.path.join(HERE, f"{phase}-2-after-{turns}-turns.png"))
if phase == "old":
    # sleep from the reader: saves progress and state the way a reader does
    sim.press("power", hold=1.5, settle=False)
    end = time.time() + 90
    while time.time() < end and not sim.asleep():
        time.sleep(0.5)
    print("asleep", sim.asleep())
    sim.screenshot(os.path.join(HERE, f"{phase}-3-asleep.png"))
log = sim.log_text()
open(os.path.join(HERE, f"{phase}-usb.log"), "w").write(log)
sim.stop()
for line in log.splitlines():
    if any(k in line for k in ("TRS", "Wake reason", "version", "ERR", "Guru", "abort", "SLP")):
        print(line[:200])
