# ZoomBlaster

ZoomBlaster copies whole Commodore disks and single files between your disk drive and your PC, using a [ZoomFloppy](https://store.go4retro.com/zoomfloppy/).

A ZoomFloppy is a small box. One side plugs into your PC's USB port. The other side plugs into a Commodore disk drive.

You can buy a ZoomFloppy from [Go4Retro](https://store.go4retro.com/zoomfloppy/). To learn more about it, see its project page, [go4retro/ZoomFloppy](https://github.com/go4retro/ZoomFloppy).

ZoomBlaster has three programs:

- `zbimage` copies **whole disks**.
- `zbfile` copies **single files**.
- `zbdrive` looks after the **drive itself**.

`zbimage` turns a disk into an **image file**: one file on your PC that holds everything on the disk. Emulators such as [VICE](https://vice-emu.sourceforge.io/) can use image files.

**Lessons learned.** Everything learned about the drives while building ZoomBlaster is written up as its own reference: [Commodore Disk Drives over IEC and IEEE-488](https://github.com/chironb/commodore-drive-reference). It covers how the drives really behave on both buses, how to tell them apart, how the fast programs work, and OpenCBM's known bugs with their fixes. It is meant for anybody who wants to do the same things in their own way, in OpenCBM, in a new adapter, or in a program on a Commodore.

> **This is an early version.** So far it can read, write and format disks, copy and delete single files, and look after the drives. It has been tested with simulated drives and with real ones, but not yet by many people. Keep your usual tools, and check important copies.

## Fast with all the common serial drives

Commodore's serial drives (the ones for the C64 and C128) are slow. ZoomBlaster puts a small program into the drive that is much faster. You do not have to choose anything: it uses the fast way when the drive can do it, and the normal way when not.

These times were measured with real drives, for a **whole disk**:

| Drive | Reading, normal speed | Reading with ZoomBlaster | Writing and checking |
|---|---|---|---|
| 1541-II | 8:09 * | **2:47** | 5:36 |
| 1571, both sides | 16:06 | **2:47** | 5:47 |
| 1581 | 35:13 | **5:23** | 12:34 |
| MSD SD-2 | 8:04 | **2:22** | 7:21 |

\* Measured with a simulated drive.

| What is fast | 1541, 1541-II | 1571 | 1581 | MSD SD-1, SD-2 |
|---|---|---|---|---|
| Reading and writing whole disks | yes | yes | yes | yes |
| Reading files | yes | yes | yes | yes |
| Writing files | yes | yes | yes | yes |

It works with JiffyDOS in the drive too: the 1581 was measured with it.

The 8050, 8250, SFD-1001 and the early 4040 (the one with DOS 2.0) have an IEEE-488 connector, and a second processor that does the reading and writing. For them ZoomBlaster puts programs into the drive that keep that processor busy, so it reads and writes the sectors in the order they come round. This is used for reading and writing whole disks:

| Drive | Reading, normal speed | Reading with ZoomBlaster | Writing and checking, normal speed | Writing and checking with ZoomBlaster |
|---|---|---|---|---|
| 8050 | 4:35 | **0:57** | 17:10 | **2:39** |
| 4040 with DOS 2.0 | 1:35 | **0:25** | 5:58 | **1:31** |
| SFD-1001, both sides | 9:06 | **1:55** | about 34:00 (estimated) | **5:00** |
| 2031 | 2:37 | **1:11** | about 7:30 (simulated)\* | **2:09** |
| MSD SD-2 on IEEE-488 | not measured\*\* | **1:03** | not measured\*\* | **1:56** |

\* Measured with a simulated 2031 running its real DOS. The other 2031 times are from a real drive.

\*\* At normal speed the MSD's own DOS keeps stopping on IEEE-488 (see below), so there is no fair time to give.

The 2031 has only one processor, like the 1541 that came after it, and its DOS does the disk work in between, a moment at a time. For the 2031, ZoomBlaster's programs ask for one sector at a time, always the one that will come round next, and send each sector over the bus as fast as the ZoomFloppy takes it.

When writing, the drive's DOS normally reads every sector back straight away, which costs a turn of the disk each time. ZoomBlaster leaves that out and reads the whole disk back at the end instead. Sectors that did not come out right are written again the normal way.

The MSD SD-1 and SD-2 have one processor too, and get programs that work the same way. The MSD's programs also do their own handshake on the bus, which goes around a fault in the MSD's DOS (see below). When writing, they also leave out the drive's own read-back, and the whole disk is checked at the end instead, as with the 2031.

The 8250 uses the same DOS and the same programs as the SFD-1001, but has only been tested with a simulated one. With other IEEE-488 drives, such as the common 4040, ZoomBlaster uses normal speed, and finds the best order for the sectors by itself.

Most of these programs come from OpenCBM. The ones for whole 1581 disks, for the MSD and for the IEEE-488 drives are new. See [CREDITS.md](CREDITS.md).

## What ZoomBlaster does that OpenCBM does not

[OpenCBM](https://github.com/OpenCBM/OpenCBM) is the software that people normally use with a ZoomFloppy. ZoomBlaster was made because some things about it could be better. New features and improvements come first, then problems of OpenCBM that ZoomBlaster does not have.

| | What | In ZoomBlaster | In OpenCBM |
|---|---|---|---|
| **New** | Naming your drive | Says exactly which model it is, if it has one or two drives, and the version of its ROM chips, with Commodore's part numbers. Tells an 8050, an 8250 and an SFD-1001 apart, without a disk | Has one name for several models, such as "1540 or 1541" |
| **New** | Fast copying of whole 8050, 8250, SFD-1001, 4040 and 2031 disks | Reads an 8050 disk in under a minute, and writes and checks one in under 3 minutes | Normal speed only |
| **New** | Fast copying of whole 1581 disks | Works, and reads a disk in 5 and a half minutes | Reported as not working ([#89](https://github.com/OpenCBM/OpenCBM/issues/89)) |
| **New** | Finding your drive | If only one is connected, no device number is needed | Always needs the number |
| **New** | REL files | Reads and writes them, with their record length and index | Does not know them |
| **New** | When a drive stops answering | Resets it and carries on at the same sector | Start again yourself |
| **New** | A stuck ZoomFloppy | `reset` frees it | Unplug it and plug it back in |
| **New** | Checking | Reads back everything it writes and compares it. Writes it again if it is not right | Not while copying |
| **New** | Before something is erased | Shows you the name of the disk and asks | Does not ask |
| **New** | Ctrl+C | Stops cleanly. A half-written file is removed from the disk | Can leave the drive stuck |
| **New** | Quick format | On every drive, in seconds | Only by sending the DOS command yourself |
| **New** | Names | `rename` for files, `relabel` for disks | Only by sending the DOS command yourself, and not for disks |
| **New** | Delete, validate, change the device number | Have their own commands, which check first if it is safe | Only by sending DOS commands yourself |
| **New** | What the drive says | Explained in plain words | Shown as the drive sends it |
| **New** | When something goes wrong | Keeps what it has in a `.partial` file, and saves a log by itself | |
| **New** | Files that do not fit, or exist already | Noticed before anything is written | Noticed by the drive, while writing |
| **New** | Testing the connection | `bus-test` finds out which bytes get lost, and when | |
| **New** | A 1581 disk with a damaged spot | Only the damaged sectors are lost | All 20 sectors on that side of the track are refused, as by the drive's own DOS |
| **New** | In the emulator VICE | One file to copy, for VICE only. The ZoomFloppy's light goes out when VICE is done | Has to be installed |
| **Fixed** | An 8050 is called an 8250 ([#131](https://github.com/OpenCBM/OpenCBM/issues/131)) | The drive is asked how many sides it uses | |
| **Fixed** | A 1541 with an unusual ROM is not recognized ([#42](https://github.com/OpenCBM/OpenCBM/issues/42)) | Goes by the text in the ROM if it does not know the version | |
| **Fixed** | Copying hangs for ever at a sector without a header ([#73](https://github.com/OpenCBM/OpenCBM/issues/73)) | Every wait has an end. The sector is marked as bad | |
| **Fixed** | Image files with wrong data after an error ([#49](https://github.com/OpenCBM/OpenCBM/issues/49)) | Bad sectors are always filled with zeros, never with other data | |
| **Fixed** | Error maps that leave out errors or hold wrong codes ([#46](https://github.com/OpenCBM/OpenCBM/issues/46), [#116](https://github.com/OpenCBM/OpenCBM/issues/116)) | Every sector gets its own, correct code | |
| **Fixed** | Files of 1 or 2 bytes get extra bytes ([#48](https://github.com/OpenCBM/OpenCBM/issues/48)) | Files keep their exact length | |
| **Fixed** | Empty files cannot be copied ([#104](https://github.com/OpenCBM/OpenCBM/issues/104)) | They can | |
| **Fixed** | SEQ files cannot be read from an 8050 ([#107](https://github.com/OpenCBM/OpenCBM/issues/107)) | All types of files work the same way | |
| **Fixed** | Some files in the directory cannot be read ([#93](https://github.com/OpenCBM/OpenCBM/issues/93)) | Files are found by their place in the directory, whatever their name | |
| **Fixed** | No `*` and `?` in the names of files on the disk ([#64](https://github.com/OpenCBM/OpenCBM/issues/64)) | Work in all commands | |
| **Fixed** | No way to choose drive 1 of a dual drive for a whole disk ([#130](https://github.com/OpenCBM/OpenCBM/issues/130)) | `--drive 1` | |

The numbers are entries in OpenCBM's own list of problems. They were still open in December 2026.

OpenCBM can do things that ZoomBlaster cannot. It supports other adapters and parallel cables, and it works with tape drives. If you need those, use OpenCBM. You can have both.

## All commands

Put `.\` in front of each command. If one drive is connected, ZoomBlaster finds it by itself. If there are more, it shows them and asks you to choose one: add `--device 9` and so on to the command. It never guesses, because that could erase the wrong disk.

Add `--help` to see all options, for example `.\zbimage --help`. `/?` works too.

**`zbimage`: whole disks**

| Command | What it does | Good to know |
|---|---|---|
| `zbimage detect` | Shows the drives that are connected, and exactly what they are | Needs no disk |
| `zbimage read mydisk.d64` | Copies a disk to an image file | `.d64`, `.d71`, `.d81`, `.d80`, `.d82` and `.d67` |
| `zbimage write mydisk.d64` | Copies an image file to a disk and checks it | Asks first. Formats a blank disk by itself. Up to 35 tracks for `.d64` |
| `zbimage format --name "MY DISK"` | Formats a disk | Asks first. `--quick` takes seconds |
| `zbimage relabel --name "NEW NAME"` | Gives a disk another name | Keeps the files |
| `zbimage bus-test` | Tests the connection | Does not touch the disk |
| `zbimage reset` | Frees a stuck ZoomFloppy and resets the drives | `--end-stuck` closes hung programs first |

**`zbfile`: single files**

| Command | What it does | Good to know |
|---|---|---|
| `zbfile list` | Shows what is on a disk | |
| `zbfile read "MY GAME"` | Copies files from the disk to your PC | PRG, SEQ, USR and REL. `*` and `?` work |
| `zbfile write mygame.prg` | Copies files from your PC to the disk and checks them | `.prg`, `.seq`, `.usr`, `.rel`, and `.P00`, `.S00`, `.U00`, `.R00` |
| `zbfile rename "OLD" "NEW"` | Gives a file another name | |
| `zbfile delete "MY GAME"` | Deletes files from the disk | Asks first. `*` and `?` work |
| `zbfile detect`, `zbfile reset` | The same as with `zbimage` | |

**`zbdrive`: the drive itself**

| Command | What it does | Good to know |
|---|---|---|
| `zbdrive info` | Shows exactly which drive it is, and which disk is in it | |
| `zbdrive status` | Shows what the drive last reported, and what that means | Try it when the light blinks |
| `zbdrive command "I0"` | Sends a DOS command and shows the answer | Asks first if it can change the disk |
| `zbdrive validate` | Makes a new map of the free blocks | Asks first. Not for GEOS disks |
| `zbdrive set-device 9` | Gives the drive another number | Until it is switched off |
| `zbdrive read-memory --from C000 --length 4000 rom.bin` | Saves part of the drive's memory | |
| `zbdrive detect`, `zbdrive reset` | The same as with `zbimage` | |

**Which drives?** The 1541, 1541-II, 1571, 1581, MSD SD-2 (both of its drives), 2031, 4040 (an early one with DOS 2.0), 8050 and SFD-1001 have been tested with real drives. The 8250 has only been tested with a simulated one. The 1540, 1541C, 1570, MSD SD-1, 2040 and 3040 should work, but nobody has tried them yet.

**The MSD on IEEE-488.** The MSD SD-1 and SD-2 also have an IEEE-488 port. With the ZoomFloppy, the MSD's own DOS now and then stops in the middle of an answer: it checks two handshake lines one after the other, and between the two checks the ZoomFloppy can change them, so the DOS thinks nobody took the byte. ZoomBlaster notices this and asks again, but every stop costs a second or two. Whole disks are read and written by ZoomBlaster's own programs in the drive, which do their own handshake, so those are fast and do not stop: tested with a real MSD SD-2. Files go the same way. For reading, ZoomBlaster's program reads the file's tracks. For writing, ZoomBlaster picks the free sectors the way a 1541's DOS does, writes the file there, and only then writes the BAM (the list of free sectors) and the directory entry. On a real MSD SD-2, a 72-block file was read in 11 seconds, and written in 26 seconds, including reading it back to check it. REL files and disk commands still go through the MSD's own DOS, at its speed. ZoomBlaster reminds you of this when it finds an MSD on IEEE-488.

## What you need

- A ZoomFloppy with its Windows driver. The driver comes with [OpenCBM](https://github.com/OpenCBM/OpenCBM). If OpenCBM works on your PC, you already have it.
- A Commodore disk drive, switched on and connected.

ZoomBlaster does not change your ZoomFloppy, your driver or OpenCBM. You can keep using them all.

## How to use it

Download the zip from the Releases page and extract it. Open a terminal in that folder.

See which drives are connected:

    .\zbimage detect

Read a disk:

    .\zbimage read mydisk.d64

Write an image file to a disk. **This erases everything on the disk.** ZoomBlaster shows you the disk's name and asks first:

    .\zbimage write mydisk.d64

Format a disk. **This erases everything on it.** ZoomBlaster shows you the disk's name and asks first:

    .\zbimage format --name "MY DISK"

If the ZoomFloppy is stuck, free it without unplugging anything:

    .\zbimage reset

See all the options:

    .\zbimage --help

## Single files

Show what is on a disk:

    .\zbfile list

Copy a file from the disk to your PC:

    .\zbfile read "MY GAME"

Copy all files from the disk into a folder that you made:

    .\zbfile read "*" --to myfolder

Copy a file from your PC to the disk:

    .\zbfile write mygame.prg

Give a file on the disk another name. The old name comes first:

    .\zbfile rename "OLD NAME" "NEW NAME"

Delete a file from the disk. ZoomBlaster shows you what it will delete and asks first:

    .\zbfile delete "MY GAME"

In a name, `*` stands for anything and `?` stands for one character.

Good to know:

- The end of the file name on your PC is the type: `.prg` for programs, `.seq` and `.usr` for data. The end is not part of the name on the disk.
- A name on a Commodore disk can have up to 16 characters. Use `--name` to choose another one.
- After writing, ZoomBlaster reads the file back and compares it with the one on your PC.
- Files that already exist are never replaced, unless you add `--force`. On a disk, the old file is deleted before the new one is written.
- GEOS files are special. Copy the whole disk with `zbimage` to keep them complete.
- Shifted letters and graphics characters in names cannot be kept exactly. ZoomBlaster tells you when that happens.

### REL files

A REL file consists of records that all have the same length, like cards in a box. Programs such as databases use them. The length of the records is part of the file, but an ordinary file on your PC has no place for it.

So ZoomBlaster saves a REL file with the ending `.R00`. Such a file also holds the record length and the exact name. VICE can use it too. To copy it to a disk again:

    .\zbfile write "ADDRESS BOOK.R00"

If you have a `.rel` file from somewhere else, you need to know the length of its records:

    .\zbfile write --record-length 100 addresses.rel

The last block of a REL file is always filled up with empty records. The drive does that too.

## Looking after the drive

Show what the drive last reported, and what that means. Try this when its light blinks:

    .\zbdrive status

Show exactly which drive it is, and which disk is in it. If your drive has an "unknown version" of a ROM, please report the number that ZoomBlaster shows:

    .\zbdrive info

Send the drive a DOS command and see its answer. Commodore's drive manuals list these commands. ZoomBlaster asks first if a command can change the disk:

    .\zbdrive command "I0"

Remove unfinished files and make a new map of the free blocks. **Do not do this with GEOS disks**, or with disks that hold data outside their files. ZoomBlaster asks first:

    .\zbdrive validate

Give a drive another number, so that two drives can work side by side. This lasts until the drive is reset or switched off. Change the first drive before you switch on the second one:

    .\zbdrive set-device 9

Save part of the drive's memory to a file. The numbers are hexadecimal. This saves the ROM of a 1541:

    .\zbdrive read-memory --from C000 --length 4000 rom.bin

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

    .\zbimage bus-test

## Writing

ZoomBlaster writes the whole image, then reads the whole disk back and compares it with the file. Sectors that do not match are written again. At the end it tells you if the disk matches, or which sectors do not.

A blank disk is formatted first, all by itself. To format a used disk as well, add `--format`. That can help with an old or worn disk.

To save time you can add `--no-compare`. Then the disk is not checked.

Images with more than 35 tracks cannot be written yet.

## Formatting

A new disk needs a full format. A 1541 takes about a minute and a half, an SFD-1001 almost three minutes. The whole disk is written again.

A disk that this kind of drive has formatted before can be emptied in a few seconds:

    .\zbimage format --name "MY DISK" --quick

A quick format only makes a new, empty directory. It does not check the disk, so use a full format if the disk may be bad.

When the drive is done, ZoomBlaster reads the new directory back to make sure it is really there.

## Giving a disk another name

This changes the name of the disk itself. Its files stay as they are:

    .\zbimage relabel --name "NEW NAME"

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

How fast each drive is, is in [Fast with all the common serial drives](#fast-with-all-the-common-serial-drives).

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

    python3 tests/run_tests.py build/zbimage-simulated --rom my-1541-rom.bin

The 1541 tests need the drive's own 16 KB ROM. It belongs to Commodore, so it is not included. Without it, those tests are skipped.

## Machine Tools Disclosure

<table>
<tr>
<td width="240" valign="top"><a href="https://github.com/chironb/Machine-Generated-Disclosure-Logos"><img src="https://raw.githubusercontent.com/chironb/Machine-Generated-Disclosure-Logos/main/Machine_Logos_Level4_Machine_Assembled_150DPI.png" width="220" alt="HUMAN CRAFTED logo"></a></td>
<td valign="top">

**MACHINE ASSEMBLED**

Created with skilled human oversight and machine tools in which the majority of the final work is generated.

This project is based on a lot of test programs and research I've been doing on the next version of [ChiCLI](https://github.com/chironb/ChiCLI) as well as [Disk Blaster](https://github.com/chironb/ChironsDiskBlaster) as well as the building of a prototype of an IEC to IEEE-488 adapter by Jochen Adler, and all the research and development I did with Disk Blaster using OpenCBM. 

This was the basis for building an alternative tool for using the ZoomFloppy for which I worked closely with Claude. This involved a development cycle where I tested the code at each step on real hardware which directly informed the next step of development. 

This disclosure covers the process of having AI do the heavy lifting with intimate human involvement. This was not a "vibe-coded" or "slop" project where all of the inputs and decisions were rendered with machine tools. 

Speaking further to this, I choose to create a new project, as I did not want to flood the OpenCBM project with AI generated patches and fixes. Instead, this was intended to be a supplementary project to speed-up my human-coded [Disk Blaster](https://github.com/chironb/ChironsDiskBlaster) application until such time as OpenCBM could close out their open issues and possibly port their high-speed IEC drive code to all the other major Commodore drives. 

I have also have repos of documentation that will hopefully be helpful to the OpenCBM team, or anyone else doing work with Commodore drives, in any future development: A [Commodore Drive Reference](https://github.com/chironb/commodore-drive-reference) and a [JiffyDOS Protocol Reference](https://github.com/chironb/commodore-drive-reference) such that many of the hard-earned lessons I've uncovered in ChiCLI, DiskBlaster, and in this project, can benefit future projects in the Commodore community! 

*[What does this logo mean?](https://github.com/chironb/Machine-Generated-Disclosure-Logos)*

</td>
</tr>
</table>

## License

GPL version 2 or later. See [LICENSE](LICENSE), and [CREDITS.md](CREDITS.md) for the work ZoomBlaster builds on.

ZoomBlaster is a separate project. It is not affiliated with OpenCBM or with the makers of the ZoomFloppy. Please do not send them questions about it.
