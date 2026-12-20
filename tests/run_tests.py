#!/usr/bin/env python3
"""Runs the finished programs against the simulated ZoomFloppy and drives.

Usage: run_tests.py IMAGE-PROGRAM [--rom FILE] [--only TEXT]

The `file` and `drive` programs are expected in the same folder as `image`.

The 1541 tests need the drive's original 16 KB DOS ROM, which is not included
because it is Commodore's. Give its name with --rom or in ZB_SIM_ROM. Without
it those tests are skipped and only the IEEE-488 drive tests run. The same goes
for the 32 KB ROMs of a 1571 and 1581, with --rom1571 and --rom1581 or
ZB_SIM_ROM1571 and ZB_SIM_ROM1581, and the 2031's 16 KB ROM, with --rom2031 or
ZB_SIM_ROM2031.
SPDX-License-Identifier: GPL-2.0-or-later"""
import argparse, concurrent.futures, os, random, subprocess, sys, tempfile

parser = argparse.ArgumentParser()
parser.add_argument("program"); parser.add_argument("--rom", default=os.environ.get("ZB_SIM_ROM")); parser.add_argument("--rom1571", default=os.environ.get("ZB_SIM_ROM1571")); parser.add_argument("--rom1581", default=os.environ.get("ZB_SIM_ROM1581")); parser.add_argument("--rom2031", default=os.environ.get("ZB_SIM_ROM2031")); parser.add_argument("--only", default="")
options = parser.parse_args()
program = os.path.abspath(options.program)
file_program = os.path.join(os.path.dirname(program), os.path.basename(program).replace("image", "file"))
drive_program = file_program.replace("file-simulated", "drive-simulated")
folder = tempfile.mkdtemp(prefix="zoomblaster-")
generator = random.Random(1982)

def make_disk(name, size, header=None):
    data = bytearray(generator.randbytes(size))
    if header: data[0x16500:0x16502] = b"\x12\x01"; data[0x165a2:0x165a4] = b"CB"
    path = os.path.join(folder, name)
    open(path, "wb").write(data)
    return path, bytes(data)

D64, d64 = make_disk("source.d64", 174848, True)
D82, d82 = make_disk("source.d82", 1066496)
D80, d80 = make_disk("source.d80", 533248)

def d64_block(track, sector): return sum(21 if t < 18 else 19 if t < 25 else 18 if t < 31 else 17 for t in range(1, track)) + sector
def zeroed(data, *blocks):
    data = bytearray(data)
    for block in blocks: data[block * 256:block * 256 + 256] = bytes(256)
    return bytes(data)
def error_map(blocks, **codes):
    codes_map = bytearray(b"\x01" * blocks)
    for block, code in codes.items(): codes_map[int(block[1:])] = code
    return bytes(codes_map)

tests = []
def test(name, rom=False):
    def add(function): tests.append((name, rom, function)); return function
    return add

class Run:
    def __init__(self, name, arguments, output=None, answer=None, tool=None, cwd=None, **settings):
        self.path = os.path.join(folder, "".join(c if c.isalnum() else "_" for c in name) + "_" + output) if output else None
        environment = {k: v for k, v in os.environ.items() if not k.startswith("ZB_SIM")}
        environment.update({"ZB_SIM_STATS": "1", "ZB_SIM_ROM": options.rom or ""})
        environment.update({"ZB_SIM_" + key.upper(): str(value) for key, value in settings.items()})
        if answer is not None: environment["ZB_TEST_ANSWERS"] = "1"
        result = subprocess.run([tool or program] + arguments + ([self.path] if output else []), env=environment, capture_output=True, text=True, input=answer or "", timeout=1500, cwd=cwd or folder)
        self.code, self.text = result.returncode, result.stdout + result.stderr
    def image(self): return open(self.path, "rb").read()
    def partial(self): return open(self.path + ".partial", "rb").read()
    def log(self): return open(self.path + ".log").read()

def check(run, condition, what):
    if not condition: raise AssertionError(f"{what}\nexit code {run.code}\n{run.text[-2500:]}")

def perfect(run, expected):
    check(run, run.code == 0, "should succeed"); check(run, run.image() == expected, "the image should be identical")

# ---- 1571, real DOS ROM ----
def make_d71(name):
    data = bytearray(generator.randbytes(349696)); start = d64_block(18, 0) * 256; second = 174848 + start
    bam = bytearray(b"\x12\x01A\x80") + bytes(140) + b"TWO SIDES" + b"\xa0" * 9 + b"AB\xa02A" + b"\xa0" * 4 + bytes(85)
    for t in range(1, 36):
        n = d64_block(t + 1, 0) - d64_block(t, 0)
        if t != 18: bam[4 * t:4 * t + 4] = bytes([n]) + ((1 << n) - 1).to_bytes(3, "little"); bam[0xdc + t] = n; data[second + 3 * t - 3:second + 3 * t] = ((1 << n) - 1).to_bytes(3, "little")
        else: data[second + 51:second + 54] = bytes(3)
    data[start:start + 256] = bam; data[start + 256:start + 512] = b"\0\xff" + bytes(254)
    path = os.path.join(folder, name); open(path, "wb").write(data); return path, bytes(data)
D71, d71 = make_d71("source.d71")
T71, t71 = make_d71("target.d71")
def sim71(**more): return dict(drive="1571", rom=options.rom1571, **more)
def is_fast(r, limit): check(r, seconds_taken(r) < limit, "use fast transfer")

@test("1571 detect", rom="1571")
def _(n):
    r = Run(n, ["detect"], **sim71()); check(r, r.code == 0 and "Device  8: 1571\n" in r.text and "uses both sides" in r.text, "find it")
    r = Run(n, ["detect", "--device", "9"], **sim71()); check(r, r.code == 3 and "No drive answers as device 9" in r.text, "look only there")
@test("1571 fast read, both sides", rom="1571")
def _(n): r = Run(n, ["read"], "a.d71", **sim71(disk=D71)); perfect(r, d71); is_fast(r, 300)
@test("1571 fast read, one side", rom="1571")
def _(n): r = Run(n, ["read"], "a.d64", **sim71(disk=D71)); perfect(r, d71[:174848]); is_fast(r, 200)
@test("1571 standard read", rom="1571")
def _(n): perfect(Run(n, ["read", "--speed", "standard"], "a.d71", **sim71(disk=D71)), d71)
@test("1571 fast write", rom="1571")
def _(n): disk = saved(n); r = Run(n, ["write", "--force", T71], **sim71(disk=D71, save=disk)); wrote(r, 1366); is_fast(r, 500); on_disk(n, disk, t71, "d71", **sim71())
@test("1571 write one side", rom="1571")
def _(n): disk = saved(n); wrote(Run(n, ["write", "--force", G64], **sim71(disk=D71, save=disk)), 683); on_disk(n, disk, g64, **sim71())
@test("1571 bad sectors on both sides", rom="1571")
def _(n):
    r = Run(n, ["read"], "a.d71", **sim71(disk=D71, errors="5:3:5,60:2:2")); bad = [d64_block(5, 3), 683 + d64_block(25, 2)]
    check(r, r.code == 1 and r.image() == zeroed(d71, *bad) + error_map(1366, **{f"b{bad[0]}": 5, f"b{bad[1]}": 2}), "mark them")
@test("1571 jam", rom="1571")
def _(n): r = Run(n, ["read"], "a.d71", **sim71(disk=D71, freeze_ms=60000)); perfect(r, d71); check(r, "got stuck 1 time" in r.text, "carry on")
@test("1571 format a new disk", rom="1571")
def _(n):
    disk = saved(n); formatted(Run(n, ["format", "--name", "both sides", "--force"], **sim71(blank=1, save=disk)), "BOTH SIDES", 1328)
    r = Run(n, ["list"], tool=file_program, **sim71(disk=disk)); check(r, "1328 blocks free" in r.text, "see both sides right after it was switched on")

# ---- 1581, real DOS ROM ----
def make_d81(name):
    """Random data, but with a map of free blocks and an empty directory like the DOS makes them."""
    data = bytearray(generator.randbytes(819200)); start = 39 * 40 * 256
    data[start:start + 40 * 256] = bytes(40 * 256)
    data[start:start + 29] = b"\x28\x03D\0" + b"A 1581 DISK".ljust(16, b"\xa0") + b"\xa0\xa0AB\xa03D\xa0\xa0"
    for half in (0, 1):
        at = start + 256 * (half + 1); data[at:at + 7] = (b"\x28\x02" if not half else b"\0\xff") + b"D\xbbAB\xc0"
        for t in range(40): data[at + 16 + 6 * t:at + 22 + 6 * t] = bytes(6) if not half and t == 39 else b"\x28" + b"\xff" * 5
    data[start + 256 * 3:start + 256 * 3 + 2] = b"\0\xff"
    path = os.path.join(folder, name); open(path, "wb").write(data); return path, bytes(data)
D81, d81 = make_d81("source.d81")
T81, t81 = make_d81("target.d81")
def sim81(**more): return dict(drive="1581", rom=options.rom1581, **more)

@test("1581 detect", rom="1581")
def _(n): r = Run(n, ["detect"], **sim81(disk=D81)); check(r, r.code == 0 and "Device  8: 1581" in r.text and "uses both sides" in r.text, "find it")
@test("1581 fast read", rom="1581")
def _(n): r = Run(n, ["read"], "a.d81", **sim81(disk=D81)); perfect(r, d81); is_fast(r, 400); check(r, float(r.text.split("light was on for ")[1].split()[0]) > 200, "the drive's light is on meanwhile")
@test("1581 standard read", rom="1581")
def _(n): perfect(Run(n, ["read", "--speed", "standard"], "a.d81", **sim81(disk=D81)), d81)
@test("1581 fast write", rom="1581")
def _(n):
    disk = os.path.join(folder, "written.d81"); r = Run(n, ["write", "--force", T81], **sim81(disk=D81, save=disk)); wrote(r, 3200); is_fast(r, 900); check(r, open(disk, "rb").read() == t81, "the right thing on the disk")
@test("1581 one damaged sector does not take its neighbours along", rom="1581")
def _(n):
    r = Run(n, ["read"], "a.d81", **sim81(disk=D81, errors="5:3:5,60:38:2")); bad = [162, 163, 2398, 2399]
    check(r, r.code == 1 and r.image() == zeroed(d81, *bad) + error_map(3200, **{f"b{b}": 5 if b < 200 else 2 for b in bad}), "only the two halves of each")
@test("1581 jam", rom="1581")
def _(n): r = Run(n, ["read"], "a.d81", **sim81(disk=D81, freeze_ms=60000)); perfect(r, d81); check(r, "got stuck 1 time" in r.text, "carry on")
@test("1581 format a disk that was never formatted, right after switching on", rom="1581")
def _(n):
    disk = os.path.join(folder, "formatted.d81"); formatted(Run(n, ["format", "--name", "fresh", "--force"], **sim81(blank=1, save=disk)), "FRESH", 3160)
    r = Run(n, ["list"], tool=file_program, **sim81(disk=disk)); check(r, '"FRESH"' in r.text and "3160 blocks free" in r.text, "and it is there")
@test("1581 files", rom="1581")
def _(n):
    cards = os.path.join(folder, "cards81.rel"); open(cards, "wb").write(b"".join(f"CARD {i:03d}".encode().ljust(99) + b"\r" for i in range(1, 301)))
    disk, back = os.path.join(folder, "files.d81"), os.path.join(folder, "back81"); os.mkdir(back)
    r = Run(n, ["write", "--record-length", "100", cards], tool=file_program, **sim81(disk=D81, save=disk)); check(r, r.code == 0 and "matches" in r.text, "write")
    r = Run(n, ["read", "--to", back, "*"], tool=file_program, **sim81(disk=disk)); check(r, r.code == 0 and open(os.path.join(back, "CARDS81.R00"), "rb").read()[26:].startswith(open(cards, "rb").read()), "read")

# ---- 1541, real DOS ROM ----
@test("1541 detect", rom=True)
def _(n): r = Run(n, ["detect"]); check(r, r.code == 0 and "Device  8: 1541\n" in r.text and 'DOS: "CBM DOS V2.6 1541"' in r.text and "ROM: 325302-01 and 901229-05" in r.text and "One drive, uses one side" in r.text, "find it")
@test("1541 detect as device 10", rom=True)
def _(n): r = Run(n, ["detect"], device=10); check(r, r.code == 0 and "Device 10: 1541\n" in r.text and "Device  8" not in r.text, "find it")
@test("1541 fast read", rom=True)
def _(n): perfect(Run(n, ["read", "--device", "8"], "a.d64", disk=D64), d64)
@test("1541 standard read", rom=True)
def _(n): perfect(Run(n, ["read", "--speed", "standard"], "a.d64", disk=D64), d64)
@test("1541 error map on request", rom=True)
def _(n): r = Run(n, ["read", "--error-map", "always"], "a.d64", disk=D64); perfect(r, d64 + b"\x01" * 683)

BAD = "1:5:5,10:3:2,18:7:4,30:2:11"
BAD_IMAGE = zeroed(d64, d64_block(1, 5), d64_block(10, 3), d64_block(18, 7), d64_block(30, 2)) + error_map(683,
    **{f"b{d64_block(1,5)}": 5, f"b{d64_block(10,3)}": 2, f"b{d64_block(18,7)}": 4, f"b{d64_block(30,2)}": 2})
# The last one has another disk's ID. The real DOS calls that "header not found"
# when it looks for this one sector, and may blame a healthy neighbour with
# error 29. The neighbour has to come out fine.
def bad_sectors(r):
    check(r, r.code == 1, "exit code 1"); check(r, r.image() == BAD_IMAGE, "bad sectors zeroed and marked, the rest perfect")
    check(r, "4 bad sectors" in r.text and "track  1 sector  5: data is damaged" in r.text.lower(), "report them")
@test("1541 bad sectors, fast", rom=True)
def _(n): bad_sectors(Run(n, ["read", "--retries", "1"], "a.d64", disk=D64, errors=BAD))
@test("1541 bad sectors, standard", rom=True)
def _(n): bad_sectors(Run(n, ["read", "--retries", "1", "--speed", "standard"], "a.d64", disk=D64, errors=BAD))
@test("1541 unformatted track", rom=True)
def _(n):
    r = Run(n, ["read", "--retries", "1"], "a.d64", disk=D64, errors="20:0:3")
    check(r, r.code == 1 and "19 bad sectors" in r.text, "only that track is bad")
    blocks = range(d64_block(20, 0), d64_block(21, 0))
    check(r, r.image()[:174848] == zeroed(d64, *blocks), "everything else is perfect")
    check(r, all(r.image()[174848 + b] in (2, 3) for b in blocks), "the track is marked")
    check(r, float(r.text.split("simulator: ")[1].split()[0]) < 300, "do not spend minutes on a dead track")
@test("1541 directory track unreadable", rom=True)
def _(n):
    r = Run(n, ["read", "--retries", "0"], "a.d64", disk=D64, errors="18:0:5")
    check(r, r.code == 1 and "1 bad sector " in r.text and r.image()[:174848] == zeroed(d64, d64_block(18, 0)), "read the rest")

for label, when in (("early", 4000), ("in the middle", 60000), ("near the end", 130000)):
    @test(f"1541 drive jams {label}, fast", rom=True)
    def _(n, when=when):
        r = Run(n, ["read"], "a.d64", disk=D64, freeze_ms=when); perfect(r, d64)
        check(r, "got stuck 1 time" in r.text and "JAM" in r.log() and "answers again" in r.log(), "notice, recover, log")
@test("1541 drive jams, standard", rom=True)
def _(n): r = Run(n, ["read", "--speed", "standard"], "a.d64", disk=D64, freeze_ms=100000); perfect(r, d64); check(r, "got stuck 1 time" in r.text, "recover")
@test("1541 drive dies for good", rom=True)
def _(n):
    r = Run(n, ["read"], "a.d64", disk=D64, dead_ms=60000)
    check(r, r.code == 3 and "does not answer, even after several resets" in r.text, "stop by itself")
    check(r, float(r.text.split("simulator: ")[1].split()[0]) < 60 + 60, "within a minute")
    check(r, not os.path.exists(r.path) and len(r.partial()) == 174848 + 683, "keep what was read, under another name")
    good = r.partial()[174848:].count(1)
    check(r, 100 < good < 400 and all(r.partial()[b * 256:b * 256 + 256] == d64[b * 256:b * 256 + 256] for b in range(683) if r.partial()[174848 + b] == 1), "the part that was read is right")
@test("1541 adapter left stuck by an earlier program", rom=True)
def _(n): r = Run(n, ["read"], "a.d64", disk=D64, start_jammed=1); perfect(r, d64); check(r, "earlier program left the ZoomFloppy stuck. Freed it" in r.text, "say so")
@test("1541 reset frees a stuck adapter", rom=True)
def _(n): r = Run(n, ["reset"], start_jammed=1); check(r, r.code == 0 and "have been reset" in r.text and "1 drive resets" in r.text, "reset them once")
@test("1541 cancel while reading", rom=True)
def _(n):
    r = Run(n, ["read"], "a.d64", disk=D64, cancel_ms=30000)
    check(r, r.code == 4 and "Cancelled" in r.text and not os.path.exists(r.path) and os.path.exists(r.path + ".partial"), "stop cleanly")
    check(r, "1 drive resets" in r.text and float(r.text.split("simulator: ")[1].split()[0]) < 35, "leave the drive reset, quickly")
@test("1541 cable pulled", rom=True)
def _(n): r = Run(n, ["read"], "a.d64", disk=D64, unplug_ms=30000); check(r, r.code == 3 and "disappeared from USB" in r.text and os.path.exists(r.path + ".partial"), "explain")
@test("1541 no disk", rom=True)
def _(n): r = Run(n, ["read"], "a.d64"); check(r, r.code == 3 and "Is there a formatted disk in it" in r.text, "explain")
@test("1541 asked for the wrong kind of image", rom=True)
def _(n): r = Run(n, ["read"], "a.d81", disk=D64); check(r, r.code == 3 and "ending in .d64" in r.text, "explain")
@test("1541 wrong device number", rom=True)
def _(n): r = Run(n, ["read", "--device", "9"], "a.d64", disk=D64); check(r, r.code == 3 and "No drive answers as device 9" in r.text, "explain")

# ---- IEEE-488 ----
@test("SFD-1001 detect")
def _(n): r = Run(n, ["detect"], drive="sfd1001"); check(r, r.code == 0 and "Device  8: SFD-1001\n" in r.text and "One drive, uses both" in r.text and "ROM: 901887-01 and 901888-01" in r.text and "Disk controller ROM: 251257-02A" in r.text and r.text.count("Device") == 1, "find it, once")
@test("SFD-1001 detect as device 11")
def _(n): r = Run(n, ["detect"], drive="sfd1001", device=11); check(r, r.code == 0 and "Device 11: SFD-1001" in r.text, "find it")
@test("SFD-1001 detect, controller ROM not known")
def _(n): r = Run(n, ["detect"], drive="sfd1001", odd_rom=1); check(r, r.code == 0 and "Device  8: SFD-1001\n" in r.text and "Disk controller ROM: an unknown version" in r.text, "find it")
@test("SFD-1001 detect, controller does not come back")
def _(n):
    r = Run(n, ["detect"], drive="sfd1001", controller_crash=1); check(r, r.code == 0 and "Resetting it" in r.text and "Device  8: 8250 or SFD-1001\n" in r.text and "901887-01" in r.text, "do without it")
    perfect(Run(n, ["read"], "a.d82", drive="sfd1001", disk=D82, controller_crash=1), d82)
@test("8250 detect")
def _(n): r = Run(n, ["detect"], drive="8250"); check(r, r.code == 0 and "Device  8: 8250\n" in r.text and "Two drives, uses both" in r.text and "901885-04" in r.text, "find it")
@test("8250 detect, controller ROM not known")
def _(n): r = Run(n, ["detect"], drive="8250", odd_rom=1); check(r, r.code == 0 and "Device  8: 8250\n" in r.text, "find it")
@test("8050 detect")
def _(n): r = Run(n, ["detect"], drive="8050"); check(r, r.code == 0 and "Device  8: 8050\n" in r.text and "901482-06 and 901482-07" in r.text, "find it")
@test("8050 with DOS 2.7 detect")
def _(n): r = Run(n, ["detect"], drive="8050-27"); check(r, r.code == 0 and "Device  8: 8050\n" in r.text and "Two drives, uses one side" in r.text and "901887-01" in r.text, "find it")
@test("detect with an old DOS that gives single bytes only")
def _(n): r = Run(n, ["detect"], drive="sfd1001", one_byte=1); check(r, r.code == 0 and "Device  8: SFD-1001\n" in r.text and "901888-01" in r.text, "find it")
@test("SFD-1001 has no drive 1")
def _(n): r = Run(n, ["read", "--drive", "1"], "a.d82", drive="sfd1001", disk=D82); check(r, r.code == 2 and "only one drive" in r.text, "say so")
# The SFD-1001 and 8250 read and write with the same programs as the 8050.
@test("SFD-1001 read")
def _(n): r = Run(n, ["read"], "a.d82", drive="sfd1001", disk=D82); perfect(r, d82); check(r, seconds_taken(r) < 140, "read it fast")
# Standard speed: with 190 ms no gap can work, and the shortest one is the best left.
for delay in (5, 60, 90, 120, 190):
    @test(f"SFD-1001 tunes itself, {delay} ms delay")
    def _(n, delay=delay):
        r = Run(n, ["read", "--speed", "standard"], "a.d82", drive="sfd1001", disk=D82, job_ms=delay); perfect(r, d82)
        seconds = float(r.text.split("simulator: ")[1].split()[0])
        check(r, seconds < 4166 * 0.25 or delay == 190, "catch sectors in the same turn")
# The 8050 reads with fastieee.a65 in the drive; the standard way takes over 4 minutes.
def d80_block(track, sector): return sum(29 if t < 40 else 27 if t < 54 else 25 if t < 65 else 23 for t in range(1, track)) + sector
@test("8050 read")
def _(n): r = Run(n, ["read"], "a.d80", drive="8050", disk=D80); perfect(r, d80); check(r, seconds_taken(r) < 70, "read it fast")
@test("8050 second drive")
def _(n): r = Run(n, ["read", "--drive", "1"], "a.d80", drive="8050", disk1=D80); perfect(r, d80); check(r, seconds_taken(r) < 70, "read it fast")
@test("8050 bad sectors and a track with nothing on it")
def _(n):
    dead = [d80_block(5, s) for s in range(29)]
    r = Run(n, ["read"], "a.d80", drive="8050", disk=D80, errors=",".join(f"5:{s}:3" for s in range(29)) + ",1:0:5,10:3:2,77:22:9")
    codes = {f"b{b}": 3 for b in dead}; codes.update({"b0": 5, f"b{d80_block(10, 3)}": 2, f"b{d80_block(77, 22)}": 9})
    check(r, r.code == 1 and r.image() == zeroed(d80, 0, d80_block(10, 3), d80_block(77, 22), *dead) + error_map(2083, **codes), "zero and mark them")
for block in (1, 900, 2083):
    @test(f"8050 jams at block {block}")
    def _(n, block=block): r = Run(n, ["read"], "a.d80", drive="8050", disk=D80, freeze_block=block); perfect(r, d80); check(r, "got stuck 1 time" in r.text, "recover")
@test("8050 cancel")
def _(n): r = Run(n, ["read"], "a.d80", drive="8050", disk=D80, cancel_ms=15000); check(r, r.code == 4 and len(r.partial()) == 533248 + 2083, "stop cleanly")
@test("8050 with another DOS reads at standard speed")
def _(n): r = Run(n, ["read"], "a.d80", drive="8050", disk=D80, odd_dos=1); perfect(r, d80); check(r, seconds_taken(r) > 150, "the standard way")
@test("8250 second drive")
def _(n): r = Run(n, ["read", "--drive", "1"], "a.d82", drive="8250", disk1=D82); perfect(r, d82); check(r, seconds_taken(r) < 140, "read it fast")
@test("8050 with DOS 2.7 read")
def _(n): r = Run(n, ["read"], "a.d80", drive="8050-27", disk=D80); perfect(r, d80); check(r, seconds_taken(r) < 70, "read it fast")
@test("SFD-1001 jams at block 3000")
def _(n): r = Run(n, ["read"], "a.d82", drive="sfd1001", disk=D82, freeze_block=3000); perfect(r, d82); check(r, "got stuck 1 time" in r.text, "recover")
@test("SFD-1001 bad sectors")
def _(n):
    r = Run(n, ["read"], "a.d82", drive="sfd1001", disk=D82, errors="1:0:5,100:3:2")
    second = 29 * 39 + 27 * 14 + 25 * 11 + 23 * 13 + 29 * 22 + 3
    check(r, r.code == 1 and r.image() == zeroed(d82, 0, second) + error_map(4166, b0=5, **{f"b{second}": 2}), "zero and mark them")
for block in (1, 2, 700, 4166):
    @test(f"SFD-1001 jams at block {block}, standard speed")
    def _(n, block=block): r = Run(n, ["read", "--speed", "standard"], "a.d82", drive="sfd1001", disk=D82, freeze_block=block); perfect(r, d82); check(r, "got stuck 1 time" in r.text, "recover")
@test("SFD-1001 dies for good")
def _(n): r = Run(n, ["read"], "a.d82", drive="sfd1001", disk=D82, dead_ms=20000); check(r, r.code == 3 and "even after several resets" in r.text and os.path.exists(r.path + ".partial"), "stop by itself")
@test("SFD-1001 adapter left stuck")
def _(n): r = Run(n, ["read"], "a.d82", drive="sfd1001", disk=D82, start_jammed=1); perfect(r, d82)
@test("SFD-1001 cancel")
def _(n): r = Run(n, ["read"], "a.d82", drive="sfd1001", disk=D82, cancel_ms=15000); check(r, r.code == 4 and os.path.exists(r.path + ".partial"), "stop cleanly")

# ---- no drive, and the command line ----
@test("nothing connected")
def _(n): r = Run(n, ["detect"], drive="none"); check(r, r.code == 3 and "No drives found" in r.text and "switch the drive on first" in r.text, "explain")
@test("nothing connected, read")
def _(n): r = Run(n, ["read"], "a.d64", drive="none"); check(r, r.code == 3 and "No drives found" in r.text, "explain")
@test("existing file is safe")
def _(n):
    path = os.path.join(folder, "precious.d82"); open(path, "w").write("precious")
    r = Run(n, ["read", "precious.d82"], drive="sfd1001", disk=D82); check(r, r.code == 2 and open(path).read() == "precious", "refuse")
    r = Run(n, ["read", "--force", "precious.d82"], drive="sfd1001", disk=D82); check(r, r.code == 0 and open(path, "rb").read() == d82, "unless forced")
@test("wrong command lines")
def _(n):
    for words in (["read"], ["read", "x.txt"], ["read", "--device", "x", "a.d64"], ["read", "--device"], ["frobnicate"], ["read", "a.d64", "b.d64"], ["read", "--frob", "a.d64"], ["read", "--drive", "8", "a.d64"], ["detect", "a"], []):
        r = Run(n, words, drive="none"); check(r, r.code == 2, f"refuse {words}")
    r = Run(n, ["--help"]); check(r, r.code == 0 and "zbimage read mydisk.d64" in r.text, "help")

# ---- formatting ----
def saved(n): return os.path.join(folder, "".join(c if c.isalnum() else "_" for c in n) + "_saved.raw")
def formatted(r, title, free): check(r, r.code == 0 and f'Done: "{title}"' in r.text and f"{free} blocks free" in r.text, "format it")
def refused(r, words, code=3): check(r, r.code == code and words in r.text and "Done" not in r.text, "explain: " + words)

@test("1541 format a new disk, read it, quick format it", rom=True)
def _(n):
    # The real DOS formats a disk that was never formatted. It must then read
    # perfectly, with a proper directory.
    disk, again = saved(n), saved(n + "2")
    formatted(Run(n, ["format", "--name", "my disk", "--id", "a1", "--force"], blank=1, save=disk), "MY DISK", 664)
    r = Run(n, ["read"], "a.d64", disk=disk)
    check(r, r.code == 0, "read it"); image = r.image(); start = d64_block(18, 0) * 256
    check(r, image[start:start + 4] == b"\x12\x01\x41\x00" and image[start + 0x90:start + 0xa7] == b"MY DISK" + b"\xa0" * 11 + b"A1\xa02A", "proper directory")
    r = Run(n, ["format", "--name", "second", "--quick", "--force"], disk=disk, save=again)
    formatted(r, "SECOND", 664); check(r, 'called "MY DISK" (ID A1)' in r.text and "(ID A1), 664" in r.text, "show the old name, keep the ID")
    r = Run(n, ["read"], "b.d64", disk=again); check(r, r.code == 0 and b"SECOND" in r.image(), "read it again")
@test("1541 format with no name calls the disk UNTITLED", rom=True)
def _(n): formatted(Run(n, ["format", "--force"], disk=D64), "UNTITLED", 664)
@test("relabel needs a name")
def _(n): refused(Run(n, ["relabel", "--force"], disk=D64), "give the disk a name", 2)
@test("1541 format a disk with an unreadable directory", rom=True)
def _(n): formatted(Run(n, ["format", "--name", "REPAIRED", "--force"], disk=D64, errors="18:0:5"), "REPAIRED", 664)
@test("1541 quick format needs a formatted disk", rom=True)
def _(n): refused(Run(n, ["format", "--name", "X", "--quick", "--force"], blank=1), "leave out --quick")
@test("1541 format protected disk", rom=True)
def _(n):
    for extra in [], ["--quick"]: refused(Run(n, ["format", "--name", "X", "--force"] + extra, disk=D64, protected=1), "write protected")
@test("1541 format without a disk", rom=True)
def _(n): refused(Run(n, ["format", "--name", "X", "--force"]), "with the door closed")
@test("1541 format cancel", rom=True)
def _(n): r = Run(n, ["format", "--name", "X", "--force"], disk=D64, cancel_ms=30000); refused(r, "only partly formatted", 4); check(r, "1 drive resets" in r.text, "stop the drive")
@test("1541 format unplugged", rom=True)
def _(n): refused(Run(n, ["format", "--name", "X", "--force"], disk=D64, unplug_ms=30000), "disappeared from USB")
@test("SFD-1001 format a new disk")
def _(n):
    disk = saved(n)
    r = Run(n, ["format", "--device", "11", "--name", "sfd test", "--id", "s1", "--force"], drive="sfd1001", device=11, blank=1, save=disk)
    formatted(r, "SFD TEST", 4133); check(r, "(ID S1)" in r.text, "use the ID")
    perfect(Run(n, ["read", "--device", "11"], "a.d82", drive="sfd1001", device=11, disk=disk), open(disk, "rb").read())
@test("SFD-1001 quick format")
def _(n): r = Run(n, ["format", "--name", "QUICK", "--quick", "--force"], drive="sfd1001", disk=D82); formatted(r, "QUICK", 4133); check(r, "(0:0" in r.text, "be quick")
@test("SFD-1001 quick format needs a formatted disk")
def _(n): refused(Run(n, ["format", "--name", "X", "--quick", "--force"], drive="sfd1001", blank=1), "leave out --quick")
@test("SFD-1001 format protected disk")
def _(n): refused(Run(n, ["format", "--name", "X", "--force"], drive="sfd1001", disk=D82, protected=1), "write protected")
@test("8250 format drive 1")
def _(n): formatted(Run(n, ["format", "--name", "SECOND", "--drive", "1", "--force"], drive="8250", disk1=D82), "SECOND", 4133)
@test("format asks first")
def _(n):
    common = dict(drive="sfd1001", disk=D82)
    refused(Run(n, ["format", "--name", "X"], **common), "needs your permission", 2)
    for answer, go in ("yes\n", True), ("no\n", False), ("\n", False), ("", False), ("y\n", False):
        r = Run(n, ["format", "--name", "X", "--quick"], answer=answer, **common)
        check(r, "ERASES EVERYTHING" in r.text and (r.code == 0 if go else r.code == 4 and "Nothing was erased" in r.text), "obey " + repr(answer))
@test("format checks what was typed")
def _(n):
    for arguments, words in (["--name", "A,B"], "may only have"), (["--name", "12345678901234567"], "up to 16"), (["--name", ""], "is empty"), \
            (["--name", "A", "--id", "123"], "exactly 2"), (["--name", "A", "--id", "1,"], "may only have"), (["--name", "A", "--id", "12", "--quick"], "keeps the disk's old ID"), (["--name", "A", "file.d64"], ""):
        refused(Run(n, ["format", "--force"] + arguments, drive="sfd1001", disk=D82), words, 2)

# ---- writing ----
def titled(name, data, at, title): data = bytearray(data); data[at:at + len(title)] = title; path = os.path.join(folder, name); open(path, "wb").write(data); return path, bytes(data)
TITLE = b"GAMES" + b"\xa0" * 13 + b"AB\xa02A" + b"\xa0" * 4
G64, g64 = titled("games.d64", generator.randbytes(174848), d64_block(18, 0) * 256, b"\x12\x01A\0" + bytes(140) + TITLE)
G82, g82 = titled("games.d82", generator.randbytes(1066496), 38 * 29 * 256, bytes(6) + TITLE)
G80, g80 = titled("games.d80", generator.randbytes(533248), 38 * 29 * 256, bytes(6) + TITLE)
def seconds_taken(r): return float(r.text.split("simulator: ")[1].split()[0])
def wrote(r, blocks): check(r, r.code == 0 and f"Done: all {blocks} sectors on the disk match the file" in r.text, "write it")
def on_disk(n, disk, expected, kind="d64", **more):
    """Reads the simulated disk back with a fresh start of the program."""
    r = Run(n + " back", ["read", "--force"], "back." + kind, disk=disk, **more); perfect(r, expected)

@test("1541 write over a used disk", rom=True)
def _(n):
    disk = saved(n); r = Run(n, ["write", "--force", G64], disk=D64, save=disk)
    wrote(r, 683); check(r, "Formatting" not in r.text and seconds_taken(r) < 400, "no need to format"); on_disk(n, disk, g64)
@test("1541 write a blank disk", rom=True)
def _(n):
    disk = saved(n); r = Run(n, ["write", "--force", G64, "--log", saved(n) + ".log"], blank=1, save=disk)
    wrote(r, 683); check(r, "Formatting" in r.text and "ZOOMBLASTER,AB" in open(saved(n) + ".log").read(), "format it with the ID from the file"); on_disk(n, disk, g64)
@test("1541 write, standard speed", rom=True)
def _(n): disk = saved(n); wrote(Run(n, ["write", "--force", "--speed", "standard", G64], disk=D64, save=disk), 683); on_disk(n, disk, g64)
@test("1541 write without comparing", rom=True)
def _(n):
    disk = saved(n); r = Run(n, ["write", "--force", "--no-compare", G64], disk=D64, save=disk)
    check(r, r.code == 0 and "not checked" in r.text and "Comparing" not in r.text and seconds_taken(r) < 200, "skip it"); on_disk(n, disk, g64)
@test("1541 write repairs bad data", rom=True)
def _(n): disk = saved(n); wrote(Run(n, ["write", "--force", G64], disk=D64, errors="1:5:5,18:7:4", save=disk), 683); on_disk(n, disk, g64)
@test("1541 write, broken sector header", rom=True)
def _(n):
    disk = saved(n)
    r = Run(n, ["write", "--force", "--retries", "1", G64], disk=D64, errors="10:3:2", save=disk)
    check(r, r.code == 1 and "1 of 683 sectors are not right" in r.text and "Track 10 sector  3" in r.text and "Try again with --format" in r.text, "say which")
    wrote(Run(n, ["write", "--force", "--format", G64], disk=disk, save=disk), 683); on_disk(n, disk, g64)
@test("1541 write a disk with an unformatted track", rom=True)
def _(n):
    r = Run(n, ["write", "--force", "--retries", "0", G64], disk=D64, errors="20:0:3")
    check(r, r.code == 1 and "19 of 683" in r.text and seconds_taken(r) < 500, "say which, without spending minutes on it")
@test("1541 write a disk of another DOS version", rom=True)
def _(n):
    odd, _data = titled("odd.d64", g64, d64_block(18, 0) * 256 + 2, b"E"); disk = saved(n)
    for speed in "auto", "standard": wrote(Run(n, ["write", "--force", "--speed", speed, G64], disk=odd, save=disk), 683)
    on_disk(n, disk, g64)
    wrote(Run(n, ["write", "--force", odd], disk=D64, save=disk), 683); on_disk(n, disk, _data)
for label, when in (("early", 6000), ("while writing", 90000), ("while comparing", 250000)):
    @test(f"1541 write, drive jams {label}", rom=True)
    def _(n, when=when):
        disk = saved(n); r = Run(n, ["write", "--force", G64], disk=D64, freeze_ms=when, save=disk)
        wrote(r, 683); check(r, "got stuck 1 time" in r.text, "recover"); on_disk(n, disk, g64)
@test("1541 write, standard speed, drive jams", rom=True)
def _(n): disk = saved(n); r = Run(n, ["write", "--force", "--speed", "standard", G64], disk=D64, freeze_ms=100000, save=disk); wrote(r, 683); check(r, "got stuck 1 time" in r.text, "recover"); on_disk(n, disk, g64)
@test("1541 write, drive dies for good", rom=True)
def _(n): r = Run(n, ["write", "--force", G64], disk=D64, dead_ms=60000); refused(r, "even after several resets"); check(r, "The disk is incomplete" in r.text, "warn")
@test("1541 write cancel", rom=True)
def _(n): r = Run(n, ["write", "--force", G64], disk=D64, cancel_ms=60000); refused(r, "The disk is incomplete", 4); check(r, "1 drive resets" in r.text, "leave the drive reset")
@test("1541 write unplugged", rom=True)
def _(n): refused(Run(n, ["write", "--force", G64], disk=D64, unplug_ms=60000), "disappeared from USB")
@test("1541 write protected disk", rom=True)
def _(n): disk = saved(n); refused(Run(n, ["write", "--force", G64], disk=D64, protected=1, save=disk), "write protected"); on_disk(n, disk, d64)

IEEE_DRIVE = dict(drive="sfd1001")
@test("SFD-1001 write over a used disk")
def _(n): disk = saved(n); r = Run(n, ["write", "--force", G82], disk=D82, save=disk, **IEEE_DRIVE); wrote(r, 4166); check(r, seconds_taken(r) < 300, "write it fast"); on_disk(n, disk, g82, "d82", **IEEE_DRIVE)
@test("SFD-1001 write over a used disk, standard speed")
def _(n): disk = saved(n); r = Run(n, ["write", "--force", "--speed", "standard", G82], disk=D82, save=disk, **IEEE_DRIVE); wrote(r, 4166); on_disk(n, disk, g82, "d82", **IEEE_DRIVE)
@test("SFD-1001 write, jams at block 2500")
def _(n): disk = saved(n); r = Run(n, ["write", "--force", G82], disk=D82, save=disk, freeze_block=2500, **IEEE_DRIVE); wrote(r, 4166); check(r, "got stuck 1 time" in r.text, "recover"); on_disk(n, disk, g82, "d82", **IEEE_DRIVE)
@test("SFD-1001 write a blank disk")
def _(n): disk = saved(n); r = Run(n, ["write", "--force", G82], blank=1, save=disk, **IEEE_DRIVE); wrote(r, 4166); check(r, "Formatting" in r.text, "format first"); on_disk(n, disk, g82, "d82", **IEEE_DRIVE)
# The 8050 writes with fastieeew.a65 in the drive, and reads back with fastieee.a65.
@test("8050 write")
def _(n): disk = saved(n); r = Run(n, ["write", "--force", G80], disk=D80, save=disk, drive="8050"); wrote(r, 2083); check(r, seconds_taken(r) < 150, "write it fast"); on_disk(n, disk, g80, "d80", drive="8050")
@test("8050 write, write protected")
def _(n): refused(Run(n, ["write", "--force", G80], disk=D80, protected=1, drive="8050"), "write protected")
@test("8050 write, jams at block 700")
def _(n): disk = saved(n); r = Run(n, ["write", "--force", G80], disk=D80, save=disk, freeze_block=700, drive="8050"); wrote(r, 2083); check(r, "got stuck 1 time" in r.text, "recover"); on_disk(n, disk, g80, "d80", drive="8050")
@test("8050 write, a spot that does not take data")
def _(n): disk = saved(n); r = Run(n, ["write", "--force", G80], disk=D80, save=disk, errors="20:1:14", drive="8050"); check(r, r.code == 1 and "Track 20 sector  1" in r.text, "find it when reading back")
@test("8050 write cancel")
def _(n): r = Run(n, ["write", "--force", G80], disk=D80, cancel_ms=20000, drive="8050"); refused(r, "The disk is incomplete", 4)
for block in (1, 900, 5000):
    @test(f"SFD-1001 write, jams at block {block}, standard speed")
    def _(n, block=block): disk = saved(n); r = Run(n, ["write", "--force", "--speed", "standard", G82], disk=D82, save=disk, freeze_block=block, **IEEE_DRIVE); wrote(r, 4166); check(r, "got stuck 1 time" in r.text, "recover"); on_disk(n, disk, g82, "d82", **IEEE_DRIVE)
@test("SFD-1001 write to a worn disk, standard speed")
def _(n):
    r = Run(n, ["write", "--force", "--speed", "standard", G82], disk=D82, errors="81:0:7,3:4:14", **IEEE_DRIVE)
    check(r, r.code == 1 and "2 of 4166 sectors are not right" in r.text, "also notice a sector the drive was happy with")
    check(r, "Track  3 sector  4: write did not verify" in r.text and "Track 81 sector  0" in r.text, "say which")
@test("SFD-1001 write protected disk")
def _(n): disk = saved(n); refused(Run(n, ["write", "--force", G82], disk=D82, protected=1, save=disk, **IEEE_DRIVE), "write protected"); on_disk(n, disk, d82, "d82", **IEEE_DRIVE)
@test("SFD-1001 write sectors that start with difficult bytes")
def _(n):
    # 3F 7F BF FF get lost or changed if they come too soon after addressing.
    path, data = titled("hard.d82", bytes(b"\x3f\xbf\x7f\xff"[(i + i // 256) % 4] if i % 256 < 8 else i // 256 * 5 + i & 255 for i in range(1066496)), 38 * 29 * 256, bytes(6) + TITLE)
    disk = saved(n); log = saved(n) + ".log"; r = Run(n, ["write", "--force", "--speed", "standard", "--log", log, path], disk=D82, save=disk, shaky=100, **IEEE_DRIVE)
    wrote(r, 4166); check(r, "got stuck" not in r.text and "written more than once" not in r.text, "right the first time"); on_disk(n, disk, data, "d82", **IEEE_DRIVE)
@test("SFD-1001 bus test")
def _(n):
    r = Run(n, ["bus-test", "--device", "11"], drive="sfd1001", device=11); lines = [l for l in r.text.splitlines() if "right," in l]
    check(r, r.code == 0 and "256 right" in lines[-1], "everything arrives")
    check(r, len(lines) == 10 and " 25 right" not in lines[0] and all(" 25 right" in l for l in lines[4:-1]), "show which pause is long enough")
@test("1541 bus test", rom=True)
def _(n): r = Run(n, ["bus-test"], disk=D64); check(r, r.code == 0 and r.text.count("256 right") == 1 and r.text.count(" 25 right") == 9, "everything arrives")
@test("write keeps the tuning in the log")
def _(n):
    path = saved(n) + ".log"; r = Run(n, ["write", "--force", "--speed", "standard", "--log", path, G82], disk=D82, **IEEE_DRIVE); log = open(path).read()
    check(r, "using a gap of" in log and "only the remarks" in log and log.count("TUNING") == 4, "keep the remarks"); check(r, float(log.splitlines()[5].split()[0]) < 10, "start at zero")
@test("write asks first")
def _(n):
    refused(Run(n, ["write", G64], drive="sfd1001", disk=D82), "needs your permission", 2)
    r = Run(n, ["write", G82], answer="no\n", disk=D82, **IEEE_DRIVE); check(r, r.code == 4 and "Nothing was erased" in r.text and 'called "GAMES" (ID AB)' in r.text, "obey")
@test("write checks the file")
def _(n):
    def file(name, data): path = os.path.join(folder, name); open(path, "wb").write(data); return path
    for path, words, code in (file("short.d64", g64[:-1]), "not a complete image", 2), (file("long.d64", g64 + bytes(21760)), "more than 35 tracks", 2), (file("empty.d64", b""), "not a complete image", 2), \
            (os.path.join(folder, "missing.d64"), "no file called", 2), (os.path.join(folder, "games.txt"), "must end in", 2), (G64, "only .d82", 3):
        refused(Run(n, ["write", "--force", path], disk=D82, **IEEE_DRIVE), words, code)
    marked = file("marked.d82", g82 + b"\x01" * 4000 + b"\x05" * 2 + b"\x01" * 164)
    r = Run(n, ["write", "--force", marked], disk=D82, **IEEE_DRIVE); wrote(r, 4166); check(r, "2 sectors could not be read when this image was made" in r.text, "mention it")


# ---- file ----
import functools, shutil, threading
PC = os.path.join(folder, "pc"); os.mkdir(PC)
CONTENT = {"big game.prg": b"\x01\x08" + generator.randbytes(60 * 254 - 2), "notes.seq": generator.randbytes(1000), "tiny.prg": b"x", "empty.usr": b"", "a_b.prg": b"\x3f\x7f\xbf\xff" * 1250}
for key, value in CONTENT.items(): open(os.path.join(PC, key), "wb").write(value)
SFD = dict(drive="sfd1001", device=11); BOTH = ((SFD, ["--device", "11"], "d82"), ({}, [], "raw"))
def drive_for(kind):
    """How to simulate it, how to address it, and the end of its disk's file name."""
    return BOTH[0] if kind == "sfd" else (sim71(), [], "raw") if kind == "1571" else (sim81(), [], "d81") if kind == "1581" else BOTH[1]
made = {}; making = threading.Lock()
def File(n, arguments, **settings): return Run(n, arguments, tool=file_program, **{"cwd": PC, **settings})
def prepared(kind, filled):
    """A formatted disk, with the test files on it if wanted."""
    with making:
        if (kind, filled) not in made:
            drive, device, end = drive_for(kind)
            path = os.path.join(folder, f"prepared_{kind}_{filled}.{end}")
            if filled:
                source = made.get((kind, False)) or prepared_now(kind)
                r = Run("prepare", ["write", *device, *CONTENT], tool=file_program, cwd=PC, disk=source, save=path, **drive); check(r, r.code == 0, "prepare")
            else: path = prepared_now(kind)
            made[kind, filled] = path
        return made[kind, filled]
def prepared_now(kind):
    drive, device, end = drive_for(kind)
    path = os.path.join(folder, f"prepared_{kind}_empty.{end}")
    r = Run("prepare", ["format", *device, "--name", "test disk", "--id", "AB", "--force"], blank=1, save=path, **drive); check(r, r.code == 0, "prepare")
    made[kind, False] = path; return path
def both(name):
    """The same test for an SFD-1001 and, with its ROM, a 1541."""
    def add(function):
        tests.append(("file SFD: " + name, False, functools.partial(function, "sfd", SFD, ["--device", "11"])))
        tests.append(("file 1541: " + name, True, functools.partial(function, "1541", {}, [])))
    return add
def after(n, kind): return os.path.join(folder, "".join(c if c.isalnum() else "_" for c in n) + "." + drive_for(kind)[2])
def intact(n, kind, drive, device, disk, names=CONTENT):
    """Reads everything back; nothing may be missing, changed or extra."""
    out = tempfile.mkdtemp(dir=folder)
    r = File(n, ["read", *device, "*", "--to", out], disk=disk, **drive)
    found = {f.lower(): open(os.path.join(out, f), "rb").read() for f in os.listdir(out)}
    expected = {k: v for k, v in CONTENT.items() if k in names}
    if "empty.usr" in found and len(found["empty.usr"]) <= 1: found["empty.usr"] = b""      # the DOS puts in one byte
    check(r, {k.split("/")[-1]: v for k, v in found.items()} == expected, f"the disk holds {sorted(found)}, not {sorted(expected)}")
    return r

@both("write, list and read")
def _(kind, drive, device, n):
    disk = prepared(kind, True)
    r = File(n, ["list", *device], disk=disk, **drive); check(r, r.code == 0 and '"TEST DISK" (ID AB)' in r.text and "5 files" in r.text and '60  "BIG GAME"' in r.text and "USR" in r.text, "list")
    check(r, ("4047" if kind == "sfd" else "578") + " blocks free" in r.text, "free space")
    r = intact(n, kind, drive, device, disk); check(r, r.code == 0 and "5 files copied" in r.text, "perfect")
@both("write at standard speed")
def _(kind, drive, device, n):
    disk = after(n, kind); r = File(n, ["write", *device, "--speed", "standard", *CONTENT], disk=prepared(kind, False), save=disk, **drive)
    check(r, r.code == 0 and "5 files on the disk match" in r.text, "match"); intact(n, kind, drive, device, disk)
@both("jam while writing")
def _(kind, drive, device, n):
    disk = after(n, kind)
    for when in (9000, 14000, 22000):
        r = File(n, ["write", *device, *CONTENT], disk=prepared(kind, False), save=disk, freeze_ms=when, **drive)
        check(r, r.code == 0 and "Resetting" in r.text and "5 files on the disk match" in r.text, f"recover from a jam at {when}"); intact(n, kind, drive, device, disk)
@both("Ctrl+C while writing")
def _(kind, drive, device, n):
    disk = after(n, kind)
    for when in (9000, 14000):
        r = File(n, ["write", *device, *CONTENT], disk=prepared(kind, False), save=disk, cancel_ms=when, **drive)
        check(r, r.code == 4 and "removed from the disk" in r.text and "0 drive resets" in r.text, f"stop cleanly at {when}")
        r = File(n, ["list", *device], disk=disk, **drive); check(r, "0 files" in r.text and ("4133" if kind == "sfd" else "664") + " blocks free" in r.text, "nothing left behind")
@both("jam while reading")
def _(kind, drive, device, n):
    r = intact(n, kind, {**drive, "freeze_ms": 9000}, device, prepared(kind, True)); check(r, r.code == 0 and "got stuck 1 time" in r.text, "recover")
@both("jam while listing")
def _(kind, drive, device, n):
    r = File(n, ["list", *device], disk=prepared(kind, True), freeze_ms=2350, **drive); check(r, r.code == 0 and r.text.count('"NOTES"') == 1 and "5 files" in r.text, "recover")
@both("replace needs permission")
def _(kind, drive, device, n):
    disk = after(n, kind); source = prepared(kind, True)
    r = File(n, ["write", *device, "notes.seq"], disk=source, save=disk, **drive); check(r, r.code == 3 and "already on the disk" in r.text and "Nothing was written" in r.text, "refuse"); intact(n, kind, drive, device, disk)
    r = File(n, ["write", *device, "--force", "notes.seq", "tiny.prg"], disk=source, save=disk, **drive); check(r, r.code == 0 and "2 files" in r.text, "replace"); intact(n, kind, drive, device, disk)
@both("delete")
def _(kind, drive, device, n):
    disk = after(n, kind); source = prepared(kind, True)
    r = File(n, ["delete", *device, "*g*"], disk=source); check(r, r.code == 2 and "needs your permission" in r.text, "ask")
    r = File(n, ["delete", *device, "*g*"], answer="no\n", disk=source, save=disk, **drive); check(r, r.code == 4 and "Nothing was deleted" in r.text, "obey"); intact(n, kind, drive, device, disk)
    r = File(n, ["delete", *device, "big*", "N?TES"], answer="yes\n", disk=source, save=disk, **drive); check(r, r.code == 0 and "2 files deleted" in r.text, "delete"); intact(n, kind, drive, device, disk, ("tiny.prg", "empty.usr", "a_b.prg"))
    r = File(n, ["delete", *device, "nothing"], answer="yes\n", disk=source, **drive); check(r, r.code == 1 and "No file on the disk is called nothing" in r.text, "explain")
@both("rename")
def _(kind, drive, device, n):
    disk = after(n, kind); source = prepared(kind, True)
    r = File(n, ["rename", *device, "tiny", "Sixteen letters!"], disk=source, save=disk, **drive); check(r, r.code == 0 and '"TINY" is now called "SIXTEEN LETTERS!"' in r.text, "rename")
    r = File(n, ["list", *device], disk=disk, **drive); check(r, "5 files" in r.text and '"SIXTEEN LETTERS!"' in r.text and '"TINY"' not in r.text, "on the disk")
    r = File(n, ["rename", *device, "sixteen*", "tiny"], disk=disk, save=disk, **drive); check(r, r.code == 0, "and back"); intact(n, kind, drive, device, disk)
    for words, text, code in ((["tiny", "notes"], "already on the disk", 3), (["*", "x"], "5 files fit", 3), (["nothing", "x"], "No file on the disk is called nothing", 1), (["tiny", "TINY"], "already is called", 0)):
        r = File(n, ["rename", *device, *words], disk=source, save=disk, **drive); check(r, r.code == code and text in r.text, text); intact(n, kind, drive, device, disk)
    r = File(n, ["rename", *device, "tiny", "x"], disk=source, protected=1, **drive); check(r, r.code == 3 and "Nothing was renamed" in r.text or "26" in r.text, "write protected")
@both("relabel the disk")
def _(kind, drive, device, n):
    disk = after(n, kind); source = prepared(kind, True)
    r = Run(n, ["relabel", *device, "--name", "Sixteen letters!"], disk=source, save=disk, **drive); check(r, r.code == 0 and 'The disk "TEST DISK" is now called "SIXTEEN LETTERS!"' in r.text, "relabel")
    r = File(n, ["list", *device], disk=disk, **drive); check(r, '"SIXTEEN LETTERS!" (ID AB)' in r.text and "5 files" in r.text and ("4047" if kind == "sfd" else "578") + " blocks free" in r.text, "only the name"); intact(n, kind, drive, device, disk)
    r = Run(n, ["relabel", *device, "--name", "x"], disk=disk, save=disk, **drive); check(r, r.code == 0, "shorter")
    r = File(n, ["write", *device, "--force", "notes.seq"], disk=disk, save=disk, **drive); check(r, r.code == 0 and 'to "X"' in r.text, "still writable"); intact(n, kind, drive, device, disk)
    r = File(n, ["list", *device], disk=disk, **drive); check(r, '"X" (ID AB)' in r.text, "the name stays")
    r = Run(n, ["relabel", *device, "--name", "x"], disk=source, save=disk, freeze_ms=3500 if kind == "sfd" else 4500, **drive); check(r, r.code == 0 and "Resetting" in r.text, "survive a jam"); intact(n, kind, drive, device, disk)
    r = Run(n, ["relabel", *device, "--name", "x"], disk=source, protected=1, **drive); check(r, r.code == 3 and "write protected" in r.text, "write protected")
    r = Run(n, ["relabel", *device, "--name", "x"], **drive); check(r, r.code == 3 and "Is there a formatted disk" in r.text, "no disk")
    for words in (["relabel"], ["relabel", "--name", "a,b"], ["relabel", "--name", "x" * 17]): r = Run(n, words + device, disk=source, **drive); check(r, r.code == 2, "command line")
@both("write protected")
def _(kind, drive, device, n):
    r = File(n, ["write", *device, "tiny.prg"], disk=prepared(kind, False), protected=1, **drive); check(r, r.code == 3 and "write protected" in r.text, "explain")
    r = File(n, ["delete", *device, "*", "--force"], disk=prepared(kind, True), protected=1, **drive); check(r, r.code == 3 and "write protected" in r.text and "0 files deleted" in r.text or "Nothing was deleted" in r.text, "explain")
@both("disk too small")
def _(kind, drive, device, n):
    big = os.path.join(folder, f"huge{kind}.prg"); open(big, "wb").write(bytes((4134 if kind == "sfd" else 665) * 254))
    r = File(n, ["write", *device, big], disk=prepared(kind, False), **drive); check(r, r.code == 3 and "does not fit" in r.text, "say so before writing")
@both("no disk")
def _(kind, drive, device, n):
    for words in (["list"], ["read", "*"], ["write", "tiny.prg"], ["delete", "*", "--force"]):
        r = File(n, words + device, **drive); check(r, r.code == 3 and "Is there a formatted disk" in r.text, "explain")
@test("file 1541: fill the disk", rom=True)
def _(n):
    path = os.path.join(folder, "filler.prg"); data = generator.randbytes(664 * 254); open(path, "wb").write(data); disk = after(n, "1541")
    r = File(n, ["write", path], disk=prepared("1541", False), save=disk); check(r, r.code == 0 and "matches" in r.text, "every last block")
    r = File(n, ["list"], disk=disk); check(r, "0 blocks free" in r.text, "full")
# Fast writing on the 1571 and 1581: both use programs of their own.
def both_new(name):
    def add(function):
        for kind in ("1571", "1581"): tests.append((f"file {kind}: {name}", kind, functools.partial(function, kind, *drive_for(kind)[:2])))
    return add
def log_option(n): return ["--log", after(n, "1541") + ".log"]
def wrote_fast(r, n): check(r, "fast write 255" in open(log_option(n)[1]).read(), "use the fast way")
FREE = {"1571": 1328, "1581": 3160}
@both_new("write and read")
def _(kind, drive, device, n):
    disk = after(n, kind); r = File(n, ["write", *device, *log_option(n), *CONTENT], disk=prepared(kind, False), save=disk, **drive)
    check(r, r.code == 0 and "5 files on the disk match" in r.text and "0 drive resets" in r.text, "match"); wrote_fast(r, n); intact(n, kind, drive, device, disk)
    r = File(n, ["list", *device], disk=disk, **drive); check(r, f"{FREE[kind] - 86} blocks free" in r.text, "free space")
@both_new("jam while writing")
def _(kind, drive, device, n):
    disk = after(n, kind)
    for when in (6000, 9000, 14000):
        r = File(n, ["write", *device, *CONTENT], disk=prepared(kind, False), save=disk, freeze_ms=when, **drive)
        check(r, r.code == 0 and "Resetting" in r.text and "5 files on the disk match" in r.text, f"recover from a jam at {when}"); intact(n, kind, drive, device, disk)
@both_new("Ctrl+C while writing")
def _(kind, drive, device, n):
    disk = after(n, kind); r = File(n, ["write", *device, *CONTENT], disk=prepared(kind, False), save=disk, cancel_ms=6000, **drive)
    check(r, r.code == 4 and "removed from the disk" in r.text and "0 drive resets" in r.text, "stop cleanly")
    r = File(n, ["list", *device], disk=disk, **drive); check(r, "0 files" in r.text and f"{FREE[kind]} blocks free" in r.text, "nothing left behind")
@both_new("fill the disk")
def _(kind, drive, device, n):
    path = os.path.join(folder, f"filler{kind}.prg"); open(path, "wb").write(generator.randbytes(FREE[kind] * 254)); disk = after(n, kind)
    r = File(n, ["write", *device, *log_option(n), path], disk=prepared(kind, False), save=disk, **drive); check(r, r.code == 0 and "matches" in r.text and "0 drive resets" in r.text, "every last block"); wrote_fast(r, n)
    r = File(n, ["list", *device], disk=disk, **drive); check(r, "0 blocks free" in r.text, "full")
@both_new("sizes around a full block")
def _(kind, drive, device, n):
    sizes = {f"s{k}.prg": generator.randbytes(k) for k in (1, 2, 253, 254, 255, 508, 509)}; paths = []
    for name, data in sizes.items(): paths.append(os.path.join(folder, kind + name)); open(paths[-1], "wb").write(data)
    disk = after(n, kind); out = tempfile.mkdtemp(dir=folder); r = File(n, ["write", *device, *paths], disk=prepared(kind, False), save=disk, **drive); check(r, r.code == 0 and "7 files on the disk match" in r.text, "match")
    r = File(n, ["read", *device, "*", "--to", out], disk=disk, **drive)
    check(r, {f.lower()[4:]: open(os.path.join(out, f), "rb").read() for f in os.listdir(out)} == sizes, "exactly as long as they were")
@both_new("REL file")
def _(kind, drive, device, n):
    path = os.path.join(folder, f"cards{kind}.rel"); cards = b"".join(f"CARD {i:03d}".encode().ljust(99) + b"\r" for i in range(1, 301)); open(path, "wb").write(cards)
    r = File(n, ["write", "--record-length", "100", path, *device, *log_option(n)], disk=prepared(kind, False), save=after(n, kind), **drive); check(r, r.code == 0 and "matches" in r.text, "match"); wrote_fast(r, n)

def altered(n, change):
    """The SFD disk with one byte or more changed in the directory."""
    data = bytearray(open(prepared("sfd", True), "rb").read()); start = sum(29 for _ in range(1, 39)) * 256 + 256
    change(data, start); path = after(n, "sfd"); open(path, "wb").write(data); return path
@test("file: strange directories")
def _(n):
    def entry(data, start, number, offset, value): data[start + number * 32 + offset] = value
    def files(change): r = File(n, ["read", "--device", "11", "*", "--to", tempfile.mkdtemp(dir=folder)], disk=altered(n, change), **SFD); return r
    r = files(lambda d, s: entry(d, s, 0, 2, 0x02)); check(r, r.code == 1 and "never finished" in r.text and "4 files copied" in r.text, "unfinished file")
    r = files(lambda d, s: entry(d, s, 0, 3, 99 + 99)); check(r, r.code == 1 and "does not exist" in r.text and "4 files copied" in r.text, "impossible track")
    r = files(lambda d, s: (entry(d, s, 0, 21, 5), entry(d, s, 0, 23, 1), entry(d, s, 0, 24, 5))); check(r, r.code == 1 and "GEOS" in r.text, "GEOS")
    r = files(lambda d, s: (entry(d, s, 1, 5, ord("T")), entry(d, s, 2, 2, 0x82), d.__setitem__(slice(s + 37, s + 41), b"TINY"), entry(d, s, 1, 41 - 32, 0xa0), entry(d, s, 1, 2, 0x82))); check(r, "TINY~2.prg" in r.text and "5 files copied" in r.text, "same name twice")
    r = files(lambda d, s: (entry(d, s, 0, 5, ord("/")), entry(d, s, 0, 6, 0xc9))); check(r, "_iG GAME.prg" in r.text and "could not be kept exactly" in r.text, "characters Windows does not take")
    r = files(lambda d, s: (d.__setitem__(s, 39), d.__setitem__(s + 1, 1))); check(r, r.code in (0, 1) and "5 files copied" in r.text or "copied" in r.text, "directory in a circle")
    r = files(lambda d, s: (d.__setitem__(s, 200), d.__setitem__(s + 1, 1))); check(r, r.code == 1 and "Part of the directory" in r.text, "directory leads nowhere")
    locked = altered(n, lambda d, s: entry(d, s, 0, 2, 0xc2)); r = File(n, ["delete", "--device", "11", "--force", "*"], disk=locked, **SFD); check(r, r.code == 1 and "is locked" in r.text and "4 files deleted" in r.text, "locked")
    star = altered(n, lambda d, s: entry(d, s, 0, 5, ord("*"))); r = File(n, ["delete", "--device", "11", "--force", "?ig game"], disk=star, **SFD); check(r, r.code == 1 and "special characters" in r.text and "Nothing was deleted" in r.text, "a name that would delete everything")
@test("file: bytes that an SFD-1001 trips over")
def _(n):
    path = os.path.join(folder, "shaky.prg"); data = b"".join(b"\x3f\xff\x7f\xbf\xff\x3f" + generator.randbytes(248) for _ in range(40)) + b"\x3f"; open(path, "wb").write(data)
    r = File(n, ["write", "--device", "11", path, "--log", path + ".log"], disk=prepared("sfd", False), shaky=100, **SFD); check(r, r.code == 0 and "Writing again" not in r.text and "matches" in r.text, "right the first time")
@test("file: bad sector while reading")
def _(n):
    out = tempfile.mkdtemp(dir=folder); r = File(n, ["read", "--device", "11", "*", "--to", out], disk=prepared("sfd", True), errors="37:15:5", **SFD)
    check(r, r.code == 1 and "data is damaged" in r.text and "4 files copied" in r.text and "BIG GAME.prg.partial" in os.listdir(out), "keep the rest")
@test("file: bad spot while writing")
def _(n):
    r = File(n, ["write", "--device", "11", "big game.prg", "tiny.prg"], disk=prepared("sfd", False), errors="37:15:14", **SFD)
    check(r, r.code == 1 and "DOES NOT MATCH" in r.text and "Writing again" in r.text and "1 file on the disk is not right" in r.text, "notice")
@test("file: command line")
def _(n):
    open(os.path.join(PC, "this name is much too long.prg"), "w"); open(os.path.join(PC, "readme.txt"), "w")
    for words, text in ((["write"], "which file"), (["read"], "which files"), (["rename", "x"], "old name and the new name"), (["rename", "x", "a:b"], "cannot be used"), (["burn"], "Unknown command"), (["list", "x"], "Not understood"), (["write", "missing.prg"], "no file called"), (["write", "q*.prg"], "no file called"),
            (["write", "this name is much too long.prg"], "too long"), (["write", "readme.txt"], "Cannot tell what type"), (["write", "tiny.prg", "notes.seq", "--name", "x"], "one file at a time"),
            (["write", "tiny.prg", "./tiny.prg"], "would both be called"), (["read", "*", "--to", "nowhere"], "no folder"), (["write", "tiny.prg", "--name", "a,b"], "cannot be used")):
        r = File(n, words, disk=prepared("sfd", False), **SFD); check(r, r.code == 2 and text in r.text, f"{words}: say {text}")
    r = File(n, ["--help"]); check(r, r.code == 0 and "zbfile delete" in r.text, "help")
@test("file: names and types")
def _(n):
    disk = after(n, "sfd"); r = File(n, ["write", "--device", "11", "tiny.prg", "--name", "Hello World!", "--type", "seq"], disk=prepared("sfd", False), save=disk, **SFD); check(r, r.code == 0 and '"HELLO WORLD!" SEQ' in r.text, "obey")
    r = File(n, ["read", "--device", "11", "hello*"], disk=disk, cwd=tempfile.mkdtemp(dir=folder), **SFD); check(r, r.code == 0 and "-> HELLO WORLD!.seq" in r.text, "match small letters")
@test("file: existing file on the PC is safe")
def _(n):
    out = tempfile.mkdtemp(dir=folder); open(os.path.join(out, "TINY.prg"), "w").write("precious")
    r = File(n, ["read", "--device", "11", "*", "--to", out], disk=prepared("sfd", True), **SFD); check(r, r.code == 1 and "already exists" in r.text and open(os.path.join(out, "TINY.prg")).read() == "precious", "skip")
    r = File(n, ["read", "--device", "11", "tiny", "--to", out, "--force"], disk=prepared("sfd", True), **SFD); check(r, r.code == 0 and open(os.path.join(out, "TINY.prg")).read() == "x", "unless forced")

# ---- REL files ----
def header(name, length, data): return b"C64File\0" + name.encode().ljust(17, b"\0") + bytes([length]) + data
RECORDS = {length: generator.randbytes(count * length) for length, count in ((1, 600), (13, 100), (100, 77), (127, 400), (254, 3))}
for length, data in RECORDS.items(): open(os.path.join(PC, f"data {length}.rel"), "wb").write(data)
open(os.path.join(PC, "book.R00"), "wb").write(header("ADDRESS BOOK", 100, RECORDS[100]))
open(os.path.join(PC, "shifted.P00"), "wb").write(header("\xc1 NAME", 0, b"\x01\x08hello").replace(b"\xc3\x81", b"\xc1"))
def records_back(n, drive, device, disk, name, length, expected):
    """Reads one REL file; after ours there may only be empty records."""
    out = tempfile.mkdtemp(dir=folder); r = File(n, ["read", *device, name, "--to", out], disk=disk, **drive); check(r, r.code == 0 and f"records of {length} bytes" in r.text, "read it")
    data = open(os.path.join(out, name.upper() + ".R00"), "rb").read(); rest = data[26 + len(expected):]
    check(r, data[:26] == header(name.upper(), length, b"")[:26] and data[26:26 + len(expected)] == expected, "the contents")
    check(r, len(rest) < 254 + length and all(b == (0 if i % length else 255) for i, b in enumerate(rest)), "nothing but empty records at the end")
@both("REL write and read")
def _(kind, drive, device, n):
    disk = after(n, kind); source = prepared(kind, True)
    for length, data in RECORDS.items():
        r = File(n, ["write", *device, "--record-length", str(length), f"data {length}.rel"], disk=source, save=disk, **drive); check(r, r.code == 0 and "1 file on the disk matches" in r.text, "write")
        records_back(n, drive, device, disk, f"data {length}", length, data)
    r = File(n, ["write", *device, "book.R00", "shifted.P00"], disk=source, save=disk, **drive); check(r, r.code == 0 and "2 files on the disk match" in r.text, "write from .R00 and .P00")
    records_back(n, drive, device, disk, "address book", 100, RECORDS[100])
    r = File(n, ["list", *device], disk=disk, **drive); check(r, '"ADDRESS BOOK"' in r.text and "REL" in r.text and "7 files" in r.text, "list")
    r = File(n, ["delete", *device, "address book", "?name", "? name", "--force"], disk=disk, save=disk, **drive); check(r, "2 files deleted" in r.text, "delete")
    intact(n, kind, drive, device, disk); r = File(n, ["list", *device], disk=disk, **drive); check(r, ("4047" if kind == "sfd" else "578") + " blocks free" in r.text, "all blocks free again")
@both("REL replace")
def _(kind, drive, device, n):
    disk = after(n, kind)
    r = File(n, ["write", *device, "--record-length", "100", "data 100.rel"], disk=prepared(kind, False), save=disk, **drive); check(r, r.code == 0, "write")
    r = File(n, ["write", *device, "--record-length", "100", "--name", "data 100", "book.R00"], disk=disk, save=disk, **drive); check(r, r.code == 3 and "already on the disk" in r.text, "ask")
    r = File(n, ["write", *device, "--record-length", "13", "--name", "data 100", "--force", "data 13.rel"], disk=disk, save=disk, **drive); check(r, r.code == 0, "replace")
    records_back(n, drive, device, disk, "data 100", 13, RECORDS[13])
@both("REL with a jam or Ctrl+C")
def _(kind, drive, device, n):
    disk = after(n, kind); source = prepared(kind, True); words = ["write", *device, "--record-length", "127", "data 127.rel"]
    for when in (7000, 12000, 20000, 45000, 60000):
        r = File(n, words, disk=source, save=disk, freeze_ms=when, **drive); check(r, r.code == 0 and "1 file on the disk matches" in r.text, f"recover from a jam at {when}"); records_back(n, drive, device, disk, "data 127", 127, RECORDS[127])
        r = File(n, words, disk=source, save=disk, cancel_ms=when, **drive)
        if r.code == 4 and "and checked" not in r.text and "but not checked" not in r.text:
            check(r, "removed from the disk" in r.text, f"stop cleanly at {when}"); intact(n, kind, drive, device, disk)
            r = File(n, ["list", *device], disk=disk, **drive); check(r, ("4047" if kind == "sfd" else "578") + " blocks free" in r.text, f"nothing left behind at {when}")
@both("REL after a crash in the middle")
def _(kind, drive, device, n):
    disk = after(n, kind); path = os.path.join(folder, f"leftover{kind}.usr"); open(path, "wb").write(b"x" * 100)
    r = File(n, ["write", *device, "--name", "zoomblaster temp", path], disk=prepared(kind, True), save=disk, **drive); check(r, r.code == 0, "prepare")
    r = File(n, ["write", *device, "book.R00"], disk=disk, save=disk, **drive); check(r, r.code == 0 and "matches" in r.text, "write"); records_back(n, drive, device, disk, "address book", 100, RECORDS[100])
    r = File(n, ["list", *device], disk=disk, **drive); check(r, "TEMP" not in r.text and "6 files" in r.text, "no leftovers")
@both("REL command line")
def _(kind, drive, device, n):
    r = File(n, ["write", *device, "data 13.rel"], disk=prepared(kind, False), **drive); check(r, r.code == 2 and "--record-length" in r.text, "ask for the length")
    r = File(n, ["write", *device, "--record-length", "255", "data 13.rel"], disk=prepared(kind, False), **drive); check(r, r.code == 2, "length")
    open(os.path.join(PC, f"fake{kind}.R00"), "wb").write(b"nonsense"); r = File(n, ["write", *device, f"fake{kind}.R00"], disk=prepared(kind, False), **drive); check(r, r.code == 2 and "heading is missing" in r.text, "heading")
@test("file SFD: REL with the longest index")
def _(n):
    data = generator.randbytes(200000); path = os.path.join(folder, "long.rel"); open(path, "wb").write(data); disk = after(n, "sfd")
    r = File(n, ["write", "--device", "11", "--record-length", "50", path], disk=prepared("sfd", False), save=disk, **SFD); check(r, r.code == 0 and "matches" in r.text, "write")
    records_back(n, SFD, ["--device", "11"], disk, "long", 50, data)
    image = open(disk, "rb").read(); sectors = lambda t: (29, 27, 25, 23)[((t - 1) % 77 >= 39) + ((t - 1) % 77 >= 53) + ((t - 1) % 77 >= 64)]
    def sector(t, s): at = 256 * (sum(sectors(i) for i in range(1, t)) + s); return image[at:at + 256]
    entry = sector(39, 1)[:32]; blocks = -(-200000 // 254); first = sector(entry[21], entry[22]); groups = [first[i:i + 2] for i in range(3, 255, 2) if first[i]]
    check(r, entry[2] == 0x84 and entry[23] == 50 and entry[30] + 256 * entry[31] == blocks + 7 + 1 and first[2] == 254 and first[:2] == first[3:5] and len(groups) == 2, "the index of indexes")
    sixth = sector(*sector(*groups[0])[14:16]); last = sector(*groups[1]); check(r, sixth[:2] == groups[1] and sixth[2] == 5 and last[2] == 0 and last[0] == 0 and last[1] == 15 + 2 * (blocks - 720), "the chain goes on from group to group")

# ---- drive ----
def Drive(n, arguments, **settings): return Run(n, arguments, tool=drive_program, **settings)
def both_drives(name):
    def add(function):
        tests.append(("drive SFD: " + name, False, functools.partial(function, "sfd", SFD, ["--device", "11"])))
        tests.append(("drive 1541: " + name, True, functools.partial(function, "1541", {}, [])))
    return add
@both_drives("status and info")
def _(kind, drive, device, n):
    r = Drive(n, ["status", *device], disk=prepared(kind, True), **drive); check(r, r.code == 0 and "73," in r.text and "just started up" in r.text, "greeting")
    r = Drive(n, ["info", *device], disk=prepared(kind, True), **drive); check(r, r.code == 0 and '"TEST DISK" (ID AB)' in r.text and "blocks free" in r.text, "the disk")
    r = Drive(n, ["info", *device], **drive); check(r, r.code == 0 and "none, or not readable" in r.text, "no disk")
    r = Drive(n, ["status", "--device", "9"], disk=prepared(kind, True), **drive); check(r, r.code == 3 and "No drive answers" in r.text, "nobody there")
@both_drives("commands")
def _(kind, drive, device, n):
    disk = prepared(kind, True); saved_disk = after(n, kind)
    r = Drive(n, ["command", *device, "i0"], disk=disk, **drive); check(r, r.code == 0 and "00, OK" in r.text, "initialize")
    r = Drive(n, ["command", *device, "what"], disk=disk, **drive); check(r, r.code == 1 and "31,SYNTAX" in r.text and "does not know" in r.text, "explain")
    r = Drive(n, ["command", *device, "UJ"], disk=disk, **drive); check(r, r.code == 0 and "73," in r.text, "start again")
    r = Drive(n, ["command", *device, "M-R{fe}{ff}{02}"], disk=disk, **drive); check(r, r.code == 0 and ("FFFE  11 C6" if kind == "sfd" else "FFFE  67 FE") in r.text, "show memory")
    r = Drive(n, ["command", *device, "S0:TINY"], answer="no\n", disk=disk, save=saved_disk, **drive); check(r, r.code == 4 and "Nothing was sent" in r.text, "ask"); intact(n, kind, drive, device, saved_disk)
    r = Drive(n, ["command", *device, "S0:TINY"], answer="yes\n", disk=disk, save=saved_disk, **drive); check(r, r.code == 0 and "01," in r.text, "obey"); intact(n, kind, drive, device, saved_disk, [k for k in CONTENT if k != "tiny.prg"])
@both_drives("validate")
def _(kind, drive, device, n):
    disk = after(n, kind); r = Drive(n, ["validate", *device], answer="yes\n", disk=prepared(kind, True), save=disk, **drive); check(r, r.code == 0 and "Done: " in r.text and "GEOS" in r.text, "do it"); intact(n, kind, drive, device, disk)
    r = Drive(n, ["validate", *device], answer="\n", disk=prepared(kind, True), **drive); check(r, r.code == 4 and "Nothing was changed" in r.text, "ask")
    r = Drive(n, ["validate", *device, "--force"], **drive); check(r, r.code == 3 and "formatted disk" in r.text or "Is there a disk" in r.text, "no disk")
@both_drives("set-device")
def _(kind, drive, device, n):
    r = Drive(n, ["set-device", *device, "13"], disk=prepared(kind, True), **drive); check(r, r.code == 0 and "device 13 now" in r.text, "move")
@both_drives("jam")
def _(kind, drive, device, n):
    r = Drive(n, ["info", *device], disk=prepared(kind, True), freeze_ms=2350 if kind == "1541" else 3300, **drive); check(r, r.code == 3 and "Stopped" in r.text and "zbdrive-info.log" in r.text, "stop, do not hang")
@test("drive SFD: jam while finding out which drive it is")
def _(n): r = Drive(n, ["info"], drive="sfd1001", freeze_ms=2100); check(r, r.code == 0 and "Resetting it" in r.text and "Device 8: SFD-1001" in r.text, "recover")
@test("drive 1541: validate finds a lost block", rom=True)
def _(n):
    # At standard speed, the 1541 DOS takes one block too many for a file of exactly 60 x 254 bytes.
    disk = after(n + "a", "1541"); r = File(n, ["write", "big game.prg", "--speed", "standard"], disk=prepared("1541", False), save=disk); check(r, r.code == 0, "write")
    r = Drive(n, ["validate", "--force"], disk=disk); check(r, r.code == 0 and "604 blocks free (+1)" in r.text, "get it back")
@test("drive 1541: read the ROM", rom=True)
def _(n):
    path = os.path.join(folder, "rom.bin"); r = Drive(n, ["read-memory", "--from", "C000", "--length", "4000", path]); check(r, r.code == 0 and open(path, "rb").read() == open(options.rom, "rb").read(), "exactly")
    r = Drive(n, ["read-memory", "--from", "C000", "--length", "4000", path]); check(r, r.code == 2 and "already exists" in r.text, "do not replace")
@test("drive SFD: read memory one byte at a time")
def _(n):
    for extra in ({}, {"one_byte": 1}):
        path = os.path.join(folder, f"memory{len(extra)}.bin"); r = Drive(n, ["read-memory", "--device", "11", "--from", "FF00", "--length", "100", path], **SFD, **extra); check(r, r.code == 0 and open(path, "rb").read() == b"\xaa" * 254 + b"\x11\xc6", "exactly")
@test("drive: reset leaves no log")
def _(n): r = Drive(n, ["reset"], **SFD); check(r, r.code == 0 and "The log is in" not in r.text, "quiet when all is well")
@test("drive: command line")
def _(n):
    for words, text in (([], "ZoomBlaster zbdrive"), (["explode"], "Unknown command"), (["command"], "which DOS command"), (["command", "$"], "zbfile list"), (["command", "M-R{zz}"], "does not know"), (["command", "N0:X,Y"], "needs your permission"), (["command", "I0" + "X" * 60], "too long"),
            (["set-device"], "new device number"), (["set-device", "99"], "new device number"), (["read-memory", "x"], "which part"), (["read-memory", "--from", "FFFF", "--length", "2", "x"], "ends at FFFF"), (["read-memory", "--from", "G", "x"], "wrong value"), (["status", "x"], "Not understood")):
        r = Drive(n, words, **SFD); check(r, r.code == 2 and text in r.text, f"{words}: say {text}")


# ---- opencbm.dll for VICE ----
vice_program = os.path.join(os.path.dirname(program), os.path.basename(program).replace("zbimage", "vice"))
class ViceRun(Run):
    def __init__(self, n, arguments, kind, **settings):
        self.out = tempfile.mkdtemp(dir=folder); drive = SFD if kind == "sfd" else {}
        ahead = settings.pop("ahead", 64)
        super().__init__(n, [f"ZB_VICE_READ_AHEAD={ahead}", "VICE_DEVICE=" + ("11" if kind == "sfd" else "8"), "ZB_VICE_LOG_FOLDER=" + self.out, vice_program, *arguments], tool="/usr/bin/env", cwd=self.out, **{**drive, **settings})
    def file(self, name): return open(os.path.join(self.out, name), "rb").read()
    def log(self): return open(os.path.join(self.out, "zoomblaster-vice.log")).read()
def both_vice(name):
    def add(function):
        tests.append(("vice SFD: " + name, False, functools.partial(function, "sfd", SFD, ["--device", "11"])))
        tests.append(("vice 1541: " + name, True, functools.partial(function, "1541", {}, [])))
    return add
@both_vice("load")
def _(kind, drive, device, n):
    for ahead in (1, 64, 254):
        r = ViceRun(n, ["status", "load", "BIG GAME", "a", "status", "load", "NOPE", "b", "status", "load", "$", "c", "load", "A_B", "d"], kind, disk=prepared(kind, True), ahead=ahead)
        check(r, r.code == 0 and "73," in r.text and "FILE NOT FOUND\n" in r.text and "62," in r.text, "messages"); check(r, r.file("a") == CONTENT["big game.prg"] and r.file("d") == CONTENT["a_b.prg"] and b"TEST DISK" in r.file("c"), "contents")
@both_vice("read in little pieces")
def _(kind, drive, device, n):
    for size in ("1", "7", "45"):
        r = ViceRun(n, ["command", "I0", "pieces", "0:NOTES" if kind == "sfd" else "0:NOTES,S,R", "a", size], kind, disk=prepared(kind, True)); check(r, r.code == 0 and r.file("a") == CONTENT["notes.seq"], f"nothing lost with pieces of {size}")
@both_vice("save")
def _(kind, drive, device, n):
    disk = after(n, kind); shaky = {"shaky": 100} if kind == "sfd" else {}
    r = ViceRun(n, ["command", "I0", "save", "BIG GAME", os.path.join(PC, "big game.prg"), "status", "save", "A_B", os.path.join(PC, "a_b.prg"), "status"], kind, disk=prepared(kind, False), save=disk, **shaky)
    check(r, r.code == 0 and r.text.count("saved") == 2 and r.text.count("00, OK") == 2, "messages"); intact(n, kind, drive, device, disk, ("big game.prg", "a_b.prg"))
@both_vice("jam")
def _(kind, drive, device, n):
    r = ViceRun(n, ["command", "I0", "load", "BIG GAME", "a", "reset", "load", "A_B", "b"], kind, disk=prepared(kind, True), freeze_ms=8000 if kind == "1541" else 3600); check(r, r.code == 0 and ("ERROR" in r.text or "NOT PRESENT" in r.text) and r.file("b") == CONTENT["a_b.prg"] and "JAM" in r.log(), "go on after it")
@both_vice("light only while working")
def _(kind, drive, device, n):
    r = ViceRun(n, ["light", "command", "I0", "light", "load", "A_B", "a", "light", "reset", "light", "talk", "light", "status", "light"], kind, disk=prepared(kind, True))
    check(r, r.code == 0 and [l for l in r.text.splitlines() if l.startswith("light")] == ["light off"] * 4 + ["light on", "light off"], "dark when idle")
@test("vice: no drive, no ZoomFloppy")
def _(n):
    r = ViceRun(n, ["load", "X", "a", "command", "I0"], "1541", drive="none"); check(r, r.code == 0 and r.text.count("DEVICE NOT PRESENT") == 2, "say so")
    r = ViceRun(n, ["load", "X", "a"], "sfd", device=9); check(r, r.code == 0 and "DEVICE NOT PRESENT" in r.text, "say so")
@test("vice 1541: sector", rom=True)
def _(n): r = ViceRun(n, ["command", "I0", "sector", "17", "3", "a"], "1541", disk=D64); check(r, r.code == 0 and r.file("a") == d64[d64_block(17, 3) * 256:][:256], "read ahead is forgotten after B-P")

@test("vice 1541: the DOS finds records in a REL file", rom=True)
def _(n):
    cards = b"".join(f"CARD {i:03d}".encode().ljust(99) + b"\r" for i in range(1, 301)); path = os.path.join(folder, "cards.rel"); open(path, "wb").write(cards); disk = after(n, "1541")
    r = File(n, ["write", "--record-length", "100", path], disk=prepared("1541", False), save=disk); check(r, r.code == 0, "write")
    r = ViceRun(n, [w for k in (50, 1, 300, 128, 3) for w in ("record", "CARDS", "100", str(k))], "1541", disk=disk); check(r, all(f"CARD {k:03d} " in r.text for k in (50, 1, 300, 128, 3)), "find the right cards")

# ---- leaving out --device ----
@test("no --device: the only drive", rom=True)
def _(n):
    for device in (8, 9, 10):
        r = File(n, ["list"], disk=prepared("1541", True), device=device); check(r, r.code == 0 and f"Device {device}: 1541" in r.text and "5 files" in r.text, "find it")
    r = Run(n, ["read", "--force"], "a.d64", disk=D64, device=11); perfect(r, d64); check(r, "Device 11: 1541" in r.text, "say which one")
    r = Drive(n, ["info"], disk=prepared("1541", True), device=9); check(r, r.code == 0 and "Device 9: 1541" in r.text, "drive program")
@test("no --device: the only drive is an SFD-1001")
def _(n): r = File(n, ["list"], disk=prepared("sfd", True), **SFD); check(r, r.code == 0 and "Device 11: SFD-1001" in r.text and "5 files" in r.text, "find it")
@test("no --device: two drives", rom=True)
def _(n):
    disk = after(n, "1541"); two = dict(disk=prepared("1541", True), device=8, another=9)
    for tool, words in ((File, ["write", "--force", "notes.seq"]), (File, ["delete", "--force", "*"]), (File, ["list"]), (Drive, ["command", "--force", "S:*"]), (Run, ["format", "--force", "--name", "x"])):
        r = tool(n, words, save=disk, **two); check(r, r.code == 2 and "More than one drive" in r.text and "Device  8: 1541" in r.text and "Device  9: 1541" in r.text and "--device 8" in r.text, "ask which one"); intact(n, "1541", {}, [], disk)
    r = File(n, ["list", "--device", "8"], **two); check(r, r.code == 0 and "5 files" in r.text, "use the one that was named")
    r = Drive(n, ["info", "--device", "9"], **two); check(r, "Device 9: 1541" in r.text, "or the other one")
    r = Drive(n, ["detect"], **two); check(r, r.code == 0 and "Device  8" in r.text and "Device  9" in r.text, "detect shows both")
@test("no --device: no drive")
def _(n):
    for words in (["list"], ["write", "tiny.prg"]): r = File(n, words, drive="none"); check(r, r.code == 3 and "No drives found" in r.text and "switched on" in r.text, "explain")
    r = File(n, ["list", "--device", "9"], disk=prepared("sfd", True), **SFD); check(r, r.code == 3 and "No drive answers as device 9" in r.text, "a named one is never replaced by another")
@test("no --device: the drive hangs at first", rom=True)
def _(n):
    for when in (1900, 2005, 2020): r = File(n, ["list"], disk=prepared("1541", True), device=9, freeze_ms=when); check(r, r.code == 0 and "Device 9: 1541" in r.text and "5 files" in r.text, f"recover {when}")
@test("help")
def _(n):
    for tool in (Run, File, Drive):
        for word in ("--help", "-h", "/?"): r = tool(n, [word]); check(r, r.code == 0 and "You can leave it" in r.text and "the default) to 11" not in r.text and max(map(len, r.text.splitlines())) <= 84, "fit the screen")

# ---- 2031, real DOS ROM: one processor, the disk side of a 1541, IEEE-488 ----
def sim2031(**more): return dict(drive="2031", rom=options.rom2031, **more)
@test("2031 detect", rom="2031")
def _(n): r = Run(n, ["detect"], **sim2031()); check(r, r.code == 0 and "Device  8: 2031" in r.text, "find it")
@test("2031 fast read", rom="2031")
def _(n): r = Run(n, ["read"], "a.d64", **sim2031(disk=D64)); perfect(r, d64); is_fast(r, 90); check(r, "best pace" not in r.text, "no tuning")
@test("2031 standard read", rom="2031")
def _(n): r = Run(n, ["read", "--speed", "standard"], "a.d64", **sim2031(disk=D64)); perfect(r, d64); check(r, seconds_taken(r) > 120, "the standard way")
@test("2031 bad sectors, fast", rom="2031")
def _(n): bad_sectors(Run(n, ["read", "--retries", "1"], "a.d64", **sim2031(disk=D64, errors=BAD)))
@test("2031 a dead track, fast", rom="2031")
def _(n):
    r = Run(n, ["read", "--retries", "0"], "a.d64", **sim2031(disk=D64, errors=",".join(f"25:{s}:3" for s in range(18)))); check(r, r.code == 1 and "18 bad sectors" in r.text, "report the track")
    image = r.image(); check(r, image[:d64_block(25, 0) * 256] == d64[:d64_block(25, 0) * 256] and image[d64_block(26, 0) * 256:174848] == d64[d64_block(26, 0) * 256:], "the rest perfect"); is_fast(r, 90)
@test("2031 read, cancelled", rom="2031")
def _(n): r = Run(n, ["read"], "a.d64", **sim2031(disk=D64, cancel_ms=30000)); check(r, r.code == 4 and os.path.exists(r.path + ".partial"), "stop cleanly")
@test("2031 fast write over a used disk", rom="2031")
def _(n): disk = saved(n); r = Run(n, ["write", "--force", G64], **sim2031(disk=D64, save=disk)); wrote(r, 683); is_fast(r, 200); on_disk(n, disk, g64, **sim2031())
# The DOS writes only on a disk whose BAM says it is a 1541/2031 disk (else
# error 73); the fast writer does not ask.
T2031, t2031 = titled("target2031.d64", generator.randbytes(174848), d64_block(18, 0) * 256, b"\x12\x01A\0" + bytes(140) + TITLE)
@test("2031 standard write", rom="2031")
def _(n): disk = saved(n); r = Run(n, ["write", "--force", "--speed", "standard", G64], **sim2031(disk=T2031, save=disk)); wrote(r, 683); on_disk(n, disk, g64, **sim2031())
@test("2031 write protected disk", rom="2031")
def _(n): disk = saved(n); refused(Run(n, ["write", "--force", G64], **sim2031(disk=D64, protected=1, save=disk)), "write protected"); on_disk(n, disk, d64, **sim2031())
@test("2031 write, a spot that cannot be found", rom="2031")
def _(n):
    disk = saved(n); r = Run(n, ["write", "--force", G64], **sim2031(disk=D64, save=disk, errors="12:4:2"))
    check(r, r.code == 1 and "Track 12 sector  4" in r.text, "say which one")

# ---- MSD SD-2 on IEEE-488: an imitation of its DOS, its own programs for whole disks ----
MSD = dict(drive="msd")
@test("MSD on IEEE-488 detect")
def _(n): r = Run(n, ["detect"], **MSD); check(r, r.code == 0 and "Device  8: MSD SD-2" in r.text, "find it")
@test("MSD SD-1 on IEEE-488 detect")
def _(n): r = Run(n, ["detect"], drive="msd1"); check(r, r.code == 0 and "Device  8: MSD SD-1" in r.text, "find it")
@test("MSD on IEEE-488 detect, its DOS stops talking")
def _(n): r = Run(n, ["detect"], msd_race=40, **MSD); check(r, r.code == 0 and "Device  8: MSD SD-2" in r.text, "find it anyway")
@test("MSD on IEEE-488 bus test")
def _(n): r = Run(n, ["ieee-test"], tool=drive_program, disk=D64, **MSD); check(r, r.code == 0 and "The test passed" in r.text and "0 of 256 bytes wrong" in r.text, "both ways")
@test("MSD on IEEE-488 fast read")
def _(n): r = Run(n, ["read"], "a.d64", disk=D64, **MSD); perfect(r, d64); is_fast(r, 90); check(r, "best pace" not in r.text, "no tuning")
@test("MSD on IEEE-488 fast read, its DOS stops talking")
def _(n): r = Run(n, ["read"], "a.d64", disk=D64, msd_race=30, **MSD); perfect(r, d64); is_fast(r, 120)
@test("MSD on IEEE-488 bad sectors, fast")
def _(n): bad_sectors(Run(n, ["read", "--retries", "1"], "a.d64", disk=D64, errors=BAD, **MSD))
@test("MSD on IEEE-488 a dead track, fast")
def _(n):
    r = Run(n, ["read", "--retries", "0"], "a.d64", disk=D64, errors=",".join(f"25:{s}:3" for s in range(18)), **MSD); check(r, r.code == 1 and "18 bad sectors" in r.text, "report the track")
@test("MSD on IEEE-488 read, cancelled")
def _(n): r = Run(n, ["read"], "a.d64", disk=D64, cancel_ms=20000, **MSD); check(r, r.code == 4 and os.path.exists(r.path + ".partial"), "stop cleanly")
@test("MSD on IEEE-488 fast write over a used disk")
def _(n): disk = saved(n); r = Run(n, ["write", "--force", G64], disk=D64, save=disk, **MSD); wrote(r, 683); is_fast(r, 150); check(r, "Writing again" not in r.text and "stopped answering" not in r.text, "every sector right the first time"); on_disk(n, disk, g64, **MSD)
@test("MSD on IEEE-488 fast write, its DOS stops talking")
def _(n): disk = saved(n); r = Run(n, ["write", G64], answer="yes\n", disk=D64, save=disk, msd_race=40, **MSD); wrote(r, 683); check(r, 'called "' in r.text, "read the old name first"); on_disk(n, disk, g64, **MSD)
@test("MSD on IEEE-488 write protected disk")
def _(n): disk = saved(n); refused(Run(n, ["write", "--force", G64], disk=D64, protected=1, save=disk, **MSD), "write protected"); on_disk(n, disk, d64, **MSD)
@test("MSD on IEEE-488 write, a spot that cannot be found")
def _(n):
    disk = saved(n); r = Run(n, ["write", "--force", G64], disk=D64, save=disk, errors="12:4:2", **MSD)
    check(r, r.code == 1 and "Track 12 sector  4" in r.text, "say which one")

def msd_bam_problem(image):
    """What is wrong with a 1541-style disk's BAM, or None: every sector that a
    file or the directory uses is marked used, and only those."""
    spt = [21] * 17 + [19] * 7 + [18] * 6 + [17] * 5
    first = [sum(spt[:t]) for t in range(36)]
    sector = lambda t, s: image[(first[t - 1] + s) * 256:(first[t - 1] + s + 1) * 256]
    used = {(18, 0)}; t, s = 18, 1
    while t:
        if (t, s) in used: return "the directory goes round in a circle"
        used.add((t, s)); d = sector(t, s)
        for i in range(8):
            e = d[32 * i:32 * i + 32]
            if not e[2] & 0x80: continue
            ft, fs, count = e[3], e[4], 0
            while ft:
                if (ft, fs) in used: return f"{ft}/{fs} used twice"
                used.add((ft, fs)); b = sector(ft, fs); count += 1; ft, fs = b[0], b[1]
            if count != e[30] + 256 * e[31]: return f"a file has {count} blocks, its entry says {e[30]}"
        t, s = d[0], d[1]
    bam = sector(18, 0)
    for t in range(1, 36):
        free = 0
        for s in range(spt[t - 1]):
            is_free = bam[4 * t + 1 + s // 8] >> (s % 8) & 1; free += is_free
            if is_free == ((t, s) in used): return f"{t}/{s} is marked {'free' if is_free else 'used'}"
        if free != bam[4 * t]: return f"track {t} says {bam[4 * t]} free, but {free} are"
    return None

def empty_msd_disk(name):
    """A 1541-style disk with an empty directory, as the MSD formats it."""
    spt = [21] * 17 + [19] * 7 + [18] * 6 + [17] * 5
    image = bytearray(174848); bam = sum(spt[:17]) * 256
    image[bam:bam + 4] = bytes([18, 1, 0x41, 0])
    for t in range(1, 36):
        free = [s for s in range(spt[t - 1]) if t != 18 or s > 1]
        bits = sum(1 << s for s in free)
        image[bam + 4 * t:bam + 4 * t + 4] = bytes([len(free), bits & 255, bits >> 8 & 255, bits >> 16])
    image[bam + 0x90:bam + 0xab] = b"MSD TEST".ljust(16, b"\xa0") + b"\xa0\xa0AB\xa02A\xa0\xa0\xa0\xa0"
    image[bam + 256 + 1] = 0xff
    path = os.path.join(folder, name); open(path, "wb").write(image); return path
@test("MSD on IEEE-488 file write and read back, its DOS stops talking")
def _(n):
    text = generator.randbytes(9000)
    source = os.path.join(PC, "msdfile.seq"); open(source, "wb").write(text)
    disk = saved(n); empty = empty_msd_disk("msd_empty.d64")
    r = Run(n, ["write", source], tool=file_program, cwd=PC, disk=empty, save=disk, msd_race=3, **MSD)
    check(r, r.code == 0 and "matches" in r.text, "written and checked")
    is_fast(r, 45)
    # Nine more, so the directory needs a second sector; then the BAM must still be right.
    small = []
    for i in range(9):
        small.append(os.path.join(PC, f"msdsmall{i}.prg")); open(small[-1], "wb").write(generator.randbytes(100 + 600 * i))
    more = saved(n + " more")
    r = Run(n, ["write"] + small, tool=file_program, cwd=PC, disk=disk, save=more, msd_race=3, **MSD)
    check(r, r.code == 0 and "10 files" not in r.text and "9 files on the disk match" in r.text, "nine more written")
    check(r, msd_bam_problem(open(more, "rb").read()) is None, "BAM and directory agree: " + str(msd_bam_problem(open(more, "rb").read())))
    open(small[0], "wb").write(generator.randbytes(3000))
    replaced = saved(n + " replaced")
    r = Run(n, ["write", "--force", small[0]], tool=file_program, cwd=PC, disk=more, save=replaced, msd_race=3, **MSD)
    check(r, r.code == 0 and "matches" in r.text and msd_bam_problem(open(replaced, "rb").read()) is None, "replaced, and the BAM still agrees")
    back = os.path.join(folder, n.replace(" ", "_") + "_back"); os.mkdir(back)
    r = Run(n, ["read", "--to", back, "MSDFILE"], tool=file_program, disk=disk, msd_race=3, **MSD)
    check(r, r.code == 0 and open(os.path.join(back, "MSDFILE.seq"), "rb").read() == text, "read back the same")

def run_one(entry):
    name, rom, function = entry
    if rom == "1571" and not options.rom1571: return name, "skipped (no 1571 ROM)"
    if rom == "1581" and not options.rom1581: return name, "skipped (no 1581 ROM)"
    if rom == "2031" and not options.rom2031: return name, "skipped (no 2031 ROM)"
    if rom is True and not options.rom: return name, "skipped (no 1541 ROM)"
    try: function(name); return name, None
    except (AssertionError, OSError, subprocess.TimeoutExpired) as problem: return name, f"FAILED: {problem}"

failed = skipped = 0
chosen = [t for t in tests if options.only.lower() in t[0].lower()]
with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
    for name, problem in pool.map(run_one, chosen):
        print(f"{'ok  ' if not problem else '--  ' if problem.startswith('skip') else 'BAD '} {name}{'  ' + problem if problem else ''}", flush=True)
        if problem: skipped += problem.startswith("skip"); failed += not problem.startswith("skip")
print(f"\n{len(chosen) - failed - skipped} passed, {failed} failed, {skipped} skipped")
sys.exit(1 if failed else 0)
