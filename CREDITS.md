# Credits

ZoomBlaster is by Chiron Bramberger, [Chiron-Studios](https://www.chiron-studios.com/).

It stands on many years of work by other people.

**The ZoomFloppy and its firmware (xum1541)** are by Nate Lawson, with Jim Brain (RETRO Innovations) who makes the ZoomFloppy. IEEE-488 support is by Thomas Winkler, and the fast serial code follows Till Harbaum's xu1541. ZoomBlaster talks to this firmware as it is. An unchanged copy of its source, version 8, is in `tests/firmware/original` for the tests only. License: GPL version 2 or later; see each file.

**The fast readers and writers** are in `drivecode` and come from OpenCBM. `turboread1541.a65`, `turbowrite1541.a65`, `turboread1571.a65` and `turbowrite1571.a65` are by Joe Forster/STA. They are unchanged, except for one corrected instruction in `turbowrite1571.a65`, which is marked there. `filewrite1541.a65`, `filewrite1571.a65` and `filewrite1581.a65` (in OpenCBM: the `turbowrite` files of libcbmcopy) are also by Joe Forster/STA. One instruction was left out of `filewrite1571.a65`, which makes it faster, and is marked there. `s1.a65`, `s1w.a65` and `s1w-1581.a65` are by Michael Klein. `s1-1581.a65` is the 1581's version of it, with its changes marked. The one for whole 1581 disks and for reading its files, `fast1581.a65`, was written for ZoomBlaster. Their licenses are at the top of each file.

**The MSD SD-1 and SD-2.** `s1-msd.a65`, `fastmsd.a65` and `fastmsdw.a65` were written for ZoomBlaster. They move bytes the same way as Michael Klein's `s1.a65`, and talk to the PC like Joe Forster/STA's turboread and turbowrite, but on the MSD's own processor and ports. So was `filewritemsd.a65`, which writes files quickly by handing each byte to the MSD's own ROM routines, and `msdtest.a65`, which tests the connection. What the MSD's memory and ROM routines are for comes from the manual for the MSD SD-2.

**[OpenCBM](https://github.com/OpenCBM/OpenCBM)**, by Michael Klein, Spiro Trikaliotis, Wolfgang Moser and many others, showed how all of this is done. The table that recognizes drives by their ROM signature started with the one from it.

**[libusb](https://libusb.info/)** does the USB work. It is built into the Windows version. License: LGPL version 2.1 or later. To use another version of libusb, change it in `packaging/build-windows.sh` and build again.

**Telling drives apart.** Where each ROM keeps its greeting text comes from Chiron Bramberger's research for [ChiCLI](https://github.com/chironb/ChiCLI). Commodore's own source code shows how the 8050, 8250 and SFD-1001 differ inside, and how REL files are built; Michael Steil and Steve Gray preserved it in [cbmsrc](https://github.com/mist64/cbmsrc). The checksums of the ROM chips come from [MAME](https://github.com/mamedev/mame), where Curt Coder described these drives.
