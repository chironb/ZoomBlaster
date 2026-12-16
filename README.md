# ZoomBlaster

ZoomBlaster copies whole Commodore disks and single files between your disk drive and your PC, using a [ZoomFloppy](https://store.go4retro.com/zoomfloppy/).

A ZoomFloppy is a small box. One side plugs into your PC's USB port. The other side plugs into a Commodore disk drive.

It has three programs:

- `image` copies **whole disks**.
- `file` copies **single files**.
- `drive` looks after the **drive itself**.

`image` turns a disk into an **image file**: one file on your PC that holds everything on the disk. Emulators such as [VICE](https://vice-emu.sourceforge.io/) can use image files.

> **This is an early version.** So far it can read, write and format disks, copy and delete single files, and look after the drives. It has been tested thoroughly with simulated drives, but it is new to real ones. Keep your usual tools, and check important copies.

## What you need

- A ZoomFloppy with its Windows driver. The driver comes with [OpenCBM](https://github.com/OpenCBM/OpenCBM). If OpenCBM works on your PC, you already have it.
- A Commodore disk drive, switched on and connected.

ZoomBlaster does not change your ZoomFloppy, your driver or OpenCBM. You can keep using them all.

## How to use it

Download the zip from the Releases page and extract it. Open a terminal in that folder.

See which drives are connected:

    .\image detect

Read a disk in drive 8:

    .\image read --device 8 mydisk.d64

Write an image file to a disk. **This erases everything on the disk.** ZoomBlaster shows you the disk's name and asks first:

    .\image write --device 8 mydisk.d64

Format a disk. **This erases everything on it.** ZoomBlaster shows you the disk's name and asks first:

    .\image format --device 8 --name "MY DISK"

If the ZoomFloppy is stuck, free it without unplugging anything:

    .\image reset

See all the options:

    .\image --help

## Single files

Show what is on a disk:

    .\file list --device 8

Copy a file from the disk to your PC:

    .\file read --device 8 "MY GAME"

Copy all files from the disk into a folder that you made:

    .\file read --device 8 "*" --to myfolder

Copy a file from your PC to the disk:

    .\file write --device 8 mygame.prg

Give a file on the disk another name. The old name comes first:

    .\file rename --device 8 "OLD NAME" "NEW NAME"

Delete a file from the disk. ZoomBlaster shows you what it will delete and asks first:

    .\file delete --device 8 "MY GAME"

In a name, `*` stands for anything and `?` stands for one character.

Good to know:

- The end of the file name on your PC is the type: `.prg` for programs, `.seq` and `.usr` for data. The end is not part of the name on the disk.
- A name on a Commodore disk can have up to 16 characters. Use `--name` to choose another one.
- After writing, ZoomBlaster reads the file back and compares it with the one on your PC.
- Files that already exist are never replaced, unless you add `--force`. On a disk, the old file is deleted before the new one is written.
- GEOS files and REL files are special. Copy the whole disk with `image` to keep them complete. `file` can read REL files, but it cannot write them.
- Shifted letters and graphics characters in names cannot be kept exactly. ZoomBlaster tells you when that happens.

## Looking after the drive

Show what the drive last reported, and what that means. Try this when its light blinks:

    .\drive status --device 8

Show which drive it is, and which disk is in it:

    .\drive info --device 8

Send the drive a DOS command and see its answer. Commodore's drive manuals list these commands. ZoomBlaster asks first if a command can change the disk:

    .\drive command --device 8 "I0"

Remove unfinished files and make a new map of the free blocks. **Do not do this with GEOS disks**, or with disks that hold data outside their files. ZoomBlaster asks first:

    .\drive validate --device 8

Give a drive another number, so that two drives can work side by side. This lasts until the drive is reset or switched off. Change the first drive before you switch on the second one:

    .\drive set-device --device 8 9

Save part of the drive's memory to a file. The numbers are hexadecimal. This saves the ROM of a 1541:

    .\drive read-memory --device 8 --from C000 --length 4000 rom.bin

## Using your drives in VICE

[VICE](https://vice-emu.sourceforge.io/) can use a real disk drive instead of an emulated one. This works with the 64-bit Windows version of VICE 3.10:

1. Close VICE.
2. Copy `opencbm.dll` from the `For VICE` folder into VICE's `bin` folder, next to `x64sc.exe`.
3. Start VICE. In the menu, choose **Preferences**, then **Settings...**. In the list on the left, click **Peripheral devices**, then **Drive**.
4. For drive 8, untick **True drive emulation** and tick **Virtual (traps)**.
5. Next to **Virtual backend**, choose **Real device (OpenCBM)**.

To undo this, delete that one file again. Your OpenCBM installation is not changed.

While VICE uses the ZoomFloppy, no other program can use it. Loading runs at the drive's normal speed. Programs with their own fast loader do not work with real drives in VICE.

The ZoomFloppy's light blinks while VICE is using the drive, and goes out when it is done.

If something goes wrong, look at `zoomblaster-vice.log` in your temporary folder (type `%TEMP%` into the address bar of the File Explorer).

## Testing the connection

This sends test data to the drive's memory and reads some of it back. It does not touch the disk:

    .\image bus-test --device 8

## Writing

ZoomBlaster writes the whole image, then reads the whole disk back and compares it with the file. Sectors that do not match are written again. At the end it tells you if the disk matches, or which sectors do not.

A blank disk is formatted first, all by itself. To format a used disk as well, add `--format`. That can help with an old or worn disk.

To save time you can add `--no-compare`. Then the disk is not checked.

Images with more than 35 tracks cannot be written yet.

## Formatting

A new disk needs a full format. A 1541 takes about a minute and a half, an SFD-1001 almost three minutes. The whole disk is written again.

A disk that this kind of drive has formatted before can be emptied in a few seconds:

    .\image format --device 8 --name "MY DISK" --quick

A quick format only makes a new, empty directory. It does not check the disk, so use a full format if the disk may be bad.

When the drive is done, ZoomBlaster reads the new directory back to make sure it is really there.

## Giving a disk another name

This changes the name of the disk itself. Its files stay as they are:

    .\image relabel --device 8 --name "NEW NAME"

## Which file name to use

The end of the file name tells ZoomBlaster what kind of disk it is.

| Ending | Drive |
|--------|-------|
| `.d64` | 1541, 1541-II, 1571 (one side), 2031, 4040 |
| `.d71` | 1571 (both sides) |
| `.d81` | 1581 |
| `.d80` | 8050 |
| `.d82` | SFD-1001, 8250 |
| `.d67` | 2040, 3040 |

The 1541 uses fast reading and writing, in both programs. The other drives use standard speed for now, which is slower.

## Using an SFD-1001 or another IEEE-488 drive

Switch the drive on **first**, then plug in the ZoomFloppy's USB cable. The ZoomFloppy picks its port only once, at that moment.

## If the drive stops answering

ZoomBlaster resets the drive and carries on from the same sector. If that does not help, it stops by itself and keeps what it has read in a file ending in `.partial`. It also saves a `.log` file that shows what happened.

## If some sectors are bad

Bad sectors become zeros in the image file, and they are marked at the end of the file. ZoomBlaster lists them when it finishes.

## Building it yourself

On Linux, with CMake and libusb 1.0:

    cmake -S . -B build
    cmake --build build

To make the Windows version on Linux, run `packaging/build-windows.sh`.

The tests run the real ZoomFloppy firmware against simulated drives:

    python3 tests/run_tests.py build/image-simulated --rom my-1541-rom.bin

The 1541 tests need the drive's own 16 KB ROM. It belongs to Commodore, so it is not included. Without it, those tests are skipped.

## License

GPL version 2 or later. See [LICENSE](LICENSE), and [CREDITS.md](CREDITS.md) for the work ZoomBlaster builds on.

ZoomBlaster is a separate project. It is not affiliated with OpenCBM or with the makers of the ZoomFloppy. Please do not send them questions about it.
