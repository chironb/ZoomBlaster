#!/usr/bin/env python3
"""Runs the finished `image` program against the simulated ZoomFloppy and drives.

Usage: run_tests.py PROGRAM [--rom FILE] [--only TEXT]

The 1541 tests need the drive's original 16 KB DOS ROM, which is not included
because it is Commodore's. Give its name with --rom or in ZB_SIM_ROM. Without
it those tests are skipped and only the IEEE-488 drive tests run.
SPDX-License-Identifier: GPL-2.0-or-later"""
import argparse, concurrent.futures, os, random, subprocess, sys, tempfile

parser = argparse.ArgumentParser()
parser.add_argument("program"); parser.add_argument("--rom", default=os.environ.get("ZB_SIM_ROM")); parser.add_argument("--only", default="")
options = parser.parse_args()
program = os.path.abspath(options.program)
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
    def __init__(self, name, arguments, output=None, answer=None, **settings):
        self.path = os.path.join(folder, "".join(c if c.isalnum() else "_" for c in name) + "_" + output) if output else None
        environment = {k: v for k, v in os.environ.items() if not k.startswith("ZB_SIM")}
        environment.update({"ZB_SIM_STATS": "1", "ZB_SIM_ROM": options.rom or ""})
        environment.update({"ZB_SIM_" + key.upper(): str(value) for key, value in settings.items()})
        if answer is not None: environment["ZB_TEST_ANSWERS"] = "1"
        result = subprocess.run([program] + arguments + ([self.path] if output else []), env=environment, capture_output=True, text=True, input=answer or "", timeout=1500, cwd=folder)
        self.code, self.text = result.returncode, result.stdout + result.stderr
    def image(self): return open(self.path, "rb").read()
    def partial(self): return open(self.path + ".partial", "rb").read()
    def log(self): return open(self.path + ".log").read()

def check(run, condition, what):
    if not condition: raise AssertionError(f"{what}\nexit code {run.code}\n{run.text[-2500:]}")

def perfect(run, expected):
    check(run, run.code == 0, "should succeed"); check(run, run.image() == expected, "the image should be identical")

# ---- 1541, real DOS ROM ----
@test("1541 detect", rom=True)
def _(n): r = Run(n, ["detect"]); check(r, r.code == 0 and "Device  8: 1540 or 1541" in r.text, "find it")
@test("1541 detect as device 10", rom=True)
def _(n): r = Run(n, ["detect"], device=10); check(r, r.code == 0 and "Device 10: 1540 or 1541" in r.text and "Device  8" not in r.text, "find it")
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

for label, when in (("early", 4000), ("in the middle", 60000), ("near the end", 150000)):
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
def _(n): r = Run(n, ["detect"], drive="sfd1001"); check(r, r.code == 0 and "Device  8: SFD-1001" in r.text and r.text.count("Device") == 1, "find it, once")
@test("SFD-1001 detect as device 11")
def _(n): r = Run(n, ["detect"], drive="sfd1001", device=11); check(r, r.code == 0 and "Device 11: SFD-1001" in r.text, "find it")
@test("8050 detect")
def _(n): r = Run(n, ["detect"], drive="8050"); check(r, r.code == 0 and "Device  8: 8050" in r.text, "find it")
@test("SFD-1001 read")
def _(n): perfect(Run(n, ["read"], "a.d82", drive="sfd1001", disk=D82), d82)
# With 190 ms no gap can work, and the shortest one is the best left.
for delay in (5, 60, 90, 120, 190):
    @test(f"SFD-1001 tunes itself, {delay} ms delay")
    def _(n, delay=delay):
        r = Run(n, ["read"], "a.d82", drive="sfd1001", disk=D82, job_ms=delay); perfect(r, d82)
        seconds = float(r.text.split("simulator: ")[1].split()[0])
        check(r, seconds < 4166 * 0.25 or delay == 190, "catch sectors in the same turn")
@test("8050 read")
def _(n): perfect(Run(n, ["read"], "a.d80", drive="8050", disk=D80), d80)
@test("8250 second drive")
def _(n): perfect(Run(n, ["read", "--drive", "1"], "a.d82", drive="8250", disk1=D82), d82)
@test("SFD-1001 bad sectors")
def _(n):
    r = Run(n, ["read"], "a.d82", drive="sfd1001", disk=D82, errors="1:0:5,100:3:2")
    second = 29 * 39 + 27 * 14 + 25 * 11 + 23 * 13 + 29 * 22 + 3
    check(r, r.code == 1 and r.image() == zeroed(d82, 0, second) + error_map(4166, b0=5, **{f"b{second}": 2}), "zero and mark them")
for block in (1, 2, 700, 4166):
    @test(f"SFD-1001 jams at block {block}")
    def _(n, block=block): r = Run(n, ["read"], "a.d82", drive="sfd1001", disk=D82, freeze_block=block); perfect(r, d82); check(r, "got stuck 1 time" in r.text, "recover")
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
def _(n): r = Run(n, ["read"], "a.d64", drive="none"); check(r, r.code == 3 and "No drive answers" in r.text, "explain")
@test("existing file is safe")
def _(n):
    path = os.path.join(folder, "precious.d82"); open(path, "w").write("precious")
    r = Run(n, ["read", "precious.d82"], drive="sfd1001", disk=D82); check(r, r.code == 2 and open(path).read() == "precious", "refuse")
    r = Run(n, ["read", "--force", "precious.d82"], drive="sfd1001", disk=D82); check(r, r.code == 0 and open(path, "rb").read() == d82, "unless forced")
@test("wrong command lines")
def _(n):
    for words in (["read"], ["read", "x.txt"], ["read", "--device", "x", "a.d64"], ["read", "--device"], ["frobnicate"], ["read", "a.d64", "b.d64"], ["read", "--frob", "a.d64"], ["read", "--drive", "8", "a.d64"], ["detect", "a"], []):
        r = Run(n, words, drive="none"); check(r, r.code == 2, f"refuse {words}")
    r = Run(n, ["--help"]); check(r, r.code == 0 and "image read --device 8 mydisk.d64" in r.text, "help")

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
    for arguments, words in (["--name", "A,B"], "may only have"), (["--name", "12345678901234567"], "up to 16"), (["--name", ""], "is empty"), ([], "give the disk a name"), \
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
def _(n): disk = saved(n); r = Run(n, ["write", "--force", G82], disk=D82, save=disk, **IEEE_DRIVE); wrote(r, 4166); on_disk(n, disk, g82, "d82", **IEEE_DRIVE)
@test("SFD-1001 write a blank disk")
def _(n): disk = saved(n); r = Run(n, ["write", "--force", G82], blank=1, save=disk, **IEEE_DRIVE); wrote(r, 4166); check(r, "Formatting" in r.text, "format first"); on_disk(n, disk, g82, "d82", **IEEE_DRIVE)
@test("8050 write")
def _(n): disk = saved(n); wrote(Run(n, ["write", "--force", G80], disk=D80, save=disk, drive="8050"), 2083); on_disk(n, disk, g80, "d80", drive="8050")
for block in (1, 900, 5000):
    @test(f"SFD-1001 write, jams at block {block}")
    def _(n, block=block): disk = saved(n); r = Run(n, ["write", "--force", G82], disk=D82, save=disk, freeze_block=block, **IEEE_DRIVE); wrote(r, 4166); check(r, "got stuck 1 time" in r.text, "recover"); on_disk(n, disk, g82, "d82", **IEEE_DRIVE)
@test("SFD-1001 write to a worn disk")
def _(n):
    r = Run(n, ["write", "--force", G82], disk=D82, errors="81:0:7,3:4:14", **IEEE_DRIVE)
    check(r, r.code == 1 and "2 of 4166 sectors are not right" in r.text, "also notice a sector the drive was happy with")
    check(r, "Track  3 sector  4: write did not verify" in r.text and "Track 81 sector  0" in r.text, "say which")
@test("SFD-1001 write protected disk")
def _(n): disk = saved(n); refused(Run(n, ["write", "--force", G82], disk=D82, protected=1, save=disk, **IEEE_DRIVE), "write protected"); on_disk(n, disk, d82, "d82", **IEEE_DRIVE)
@test("SFD-1001 write sectors that start with 3F")
def _(n):
    # As on a disk with files on track 63. The drive often takes 3F for UNLISTEN.
    path, data = titled("track63.d82", bytes(0x3f if i % 256 == 0 and i // 256 % 3 == 0 else i // 256 * 5 + i & 255 for i in range(1066496)), 38 * 29 * 256, bytes(6) + TITLE)
    for chance in 73, 100:
        disk = saved(n); log = saved(n) + ".log"; r = Run(n, ["write", "--force", "--log", log, path], disk=D82, save=disk, unlisten=chance, **IEEE_DRIVE)
        wrote(r, 4166); check(r, "got stuck" not in r.text and "0 drive resets" in r.text, "ask again instead of resetting the drive")
        check(r, "AGAIN" in open(log).read(), "mention it in the log"); on_disk(n, disk, data, "d82", **IEEE_DRIVE)
@test("SFD-1001 bus test")
def _(n):
    r = Run(n, ["bus-test", "--device", "11"], drive="sfd1001", device=11)
    check(r, r.code == 0 and "0 changed" in r.text and "256 right" in r.text.split("the way ZoomBlaster")[1], "everything arrives in the end")
    check(r, r.text.count("refused,") == 14 and "roundabout way:                 20 right" in r.text, "show each way")
@test("1541 bus test", rom=True)
def _(n): r = Run(n, ["bus-test"], disk=D64); check(r, r.code == 0 and r.text.count("256 right") == 2, "everything arrives")
@test("write keeps the tuning in the log")
def _(n):
    path = saved(n) + ".log"; r = Run(n, ["write", "--force", "--log", path, G82], disk=D82, **IEEE_DRIVE); log = open(path).read()
    check(r, "using a gap of" in log and "only the remarks" in log and log.count("TUNING") >= 5, "keep the remarks"); check(r, float(log.splitlines()[5].split()[0]) < 10, "start at zero")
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


def run_one(entry):
    name, rom, function = entry
    if rom and not options.rom: return name, "skipped (no 1541 ROM)"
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
