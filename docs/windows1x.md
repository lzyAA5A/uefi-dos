# Running Microsoft Windows 1.x under UEFI-DOS

## Status at a glance (hand-over summary)

**Where this line of work stands (1.28.2).** The machine UEFI-DOS pretends to be
is now consistent with the machine it emulates: an **80286 AT**, not an 8088 XT
(Round 42).  Windows **1.01** runs its MS-DOS
Executive with a working pointer (Round 35 and earlier).  Windows **1.04** runs
its desktop, and since 1.5.1 its **mouse works**: the pointer appears, follows
the host and a double-click on a CALENDAR.EXE entry starts the application
(Round 36 for the desktop, Round 37 for the mouse).  Windows **2.03** installs
completely and then stops right after its logo, in the kernel's DOS-structure
scan (Round 36; two leads left, both in that section).  1.6.0 is the real-hardware
round: UEFI-DOS plus Windows 1.01 now fit on a plain FAT32 **USB stick** (boot
verified as a USB device under QEMU + OVMF, pointer and all), `AUTOBANC.COM`
measures the machine it runs on, and the 8253 timer counter is emulated so a
guest can read a real 1.19 MHz clock instead of guessing from the 55 ms BIOS tick
(Round 38 -- it also documents what a real machine gets for mouse, colour and
resolution).  Everything below is the lab log in the order the problems were
solved -- the paragraphs immediately following are from the very first 1.01
rounds, when the kernel still died before its first window; they are kept as
history.

**Goal of this line of work:** make a real, unmodified Windows 1.01 reach its desktop
under UEFI-DOS. **State of that first attempt: not achieved.** UEFI-DOS starts `WIN.COM`, the kernel runs,
paints the MICROSOFT splash in CGA graphics (mode 6 / 640x200), and then exits with
`AH=4C AL=1` before it sets any graphics mode of its own or reaches its first window.

**The blocker in one paragraph.** `WIN100.BIN` (177,488 B, NE header at file 0x400,
`ne_heap` at file 0x410) is loaded as an EXE; its MZ stub (file 0x200..0x400) sets
`SS:SP = load:0200h` and jumps to `CS:64E5`, so the kernel computes
`instance = SS + (SP>>4) = load + 0x20` — the NE header itself — and then builds its
private arena with `CS:72D1`, where the only block the allocator accepts (owner word
`0`, see `CS:5A84 cmp %di,%es:0x1(%di)` with `DI=0`) spans `load+2 .. instance-1`, i.e.
**27 paragraphs**. The very first thing the kernel asks for is a 30-paragraph
(435-byte) module database (`CS:2123` builds `DI = 0x19D + lenbyte + 1`, `CS:212B call
0x98A`; the allocator converts it to `DX = (bytes>>4)+2 = 29` and needs
`block_size+1 >= 29`). 28 < 29, so `CS:2165` frees the block and returns the bogus
handle **1**; the caller `CS:664D mov es,ax` installs `ES=0001h` (the IVT), the module
walk `CS:0E71` then reads an empty table and returns 0, and `CS:6681 jmp 675C` runs the
C runtime `exit(1)`. `CS:670F` (the gate that leads to `CS:64B4`/`0x69E8`, the real
startup) is never reached, and `INT 10h` is never called by the kernel (the splash is
painted by the KERNSTUB-era code path before this).

**Why real MS-DOS 5.00 gets further.** On the reference machine the same kernel runs
from a copy near the top of memory (`CS=0x74B9`, image base `0x7480 = 0x9FC0 - 0x2B40`)
while its PSP — and therefore the `load` argument — is still low (`0x0FCA`), so the
owner-0 block spans `0x0FCC .. 0x749E` ≈ 25,809 paragraphs and the module database
lands at `0x0FCD` (`MCB 0FCC M owner=0FCD size=001D`, heap `0FEA M owner=0FCD size=064B`).
Everything else measured is identical between the two runs: DOS version seen by the
kernel, module name length, the request size (`DI=0x1B3`), the other three builder
arguments, and the walk returning 0 in both.

**What is proven, with the tool that proved it**

| finding | how |
| --- | --- |
| instance = `load+0x20` on BOTH machines | entry-stub disassembly + probe 10 (`AX=0x74A0, BX=0x0FCA, CX=0x0200, DX=0x9FC0`) |
| request is 30 paragraphs, strip is 27 | `UEFIDOS_TRACE_WINDOW=5a80-5af0` (`5AA4 AX=001B`, `5AE2 DX=001E`) |
| failure path returns handle 1 | `UEFIDOS_TRACE_WINDOW=6500-6770` (`0DD5:664F AX=0001`) |
| making one block owner-0 makes the alloc succeed | patch `ne_heap` file 0x410 → 0x240 + owner immediate file `0x590+0x7343` → 0 (`CS:212E AX=9F9D`) |
| a big block alone is NOT enough | `CS:737E` patched to `mov $0x9FBE,%ax` → still 77 DOS calls, still `AH=4C AL=1` |
| the walk is not the discriminator | probe 9: real machine also returns `AX=0` at `CS:667A` |
| kernel never calls AH=48/49/4A | complete INT trace of the run |

**How to reproduce (all local, nothing redistributed)**

1. Flatten the 1.01 media plus the SETUP-produced runtime into one tree, e.g.
   `F:\1231\_tmp\win\w101full`; the flat layout is what works on real DOS too.
2. `python tools\make_tree_image.py build\w101flat.img F:\1231\_tmp\win\w101full --size-mb 64`
3. Host harness (does not run AUTOEXEC.BAT, so pass the commands):
   `build\hosttest.exe --shell build\w101flat.img 'SETVER WIN100.BIN 3.30' 'WIN100.BIN'`
   with `UEFIDOS_TRACE_INTS=1`, `UEFIDOS_TRACE_WINDOW=6500-6770` (+`UEFIDOS_TRACE_STEPS`),
   `UEFIDOS_DUMP_AT=0D49:6642`, `UEFIDOS_GFX_DUMP=build\w101.ppm`, `UEFIDOS_HARD_STEPS=20000000`.
4. Reference machine: `python ref_snap.py <tag>` in `F:\1231\_tmp\win` with
   `REF_HD` pointing at the tree; it boots `build\dos5boot.img` as A:, exposes the tree as
   C: through `-drive file=fat:rw:DIR,if=ide,index=0,media=disk,format=raw` (the
   `-hda fat:rw:` form is invalid), types `ret`,`ret`,`c:`,`win`, and dumps 640 KB every
   few seconds to `build\refm_<tag>_<i>.bin`.
5. Screenshots: `tools\gfx_shot.ps1` / `tools\gfx_burst.ps1` (QEMU needs a real display
   backend for `screendump`, `-display none` silently produces nothing).

**What the next person should do.** Reproduce the reference geometry — the kernel
executing from a copy flush against the top of its own block while PSP/`load` stay low —
together with the arena that `CS:72D1` builds and the heap header `CS:73AB` installs, so
that the owner word, the `next`/`self`/`+0xA` links and the heap free list all agree.
The alternative, cheaper line of attack that has not been tried: find what makes the
*loader* (WIN.COM or the stub) place the image where the reference has it, since the
KERNSTUB provably does no copying and `WIN.COM`'s own relocation primitive is gated on a
command tail beginning with `' !'`.

Windows 1.0/1.01 are *real-mode* DOS programs: they need a text screen, the CGA
graphics hardware, a `INT 33h` mouse driver, the timer and keyboard interrupts,
and a DOS version they consider "old enough".  This document records what had
to be added to UEFI-DOS for that, what already works, and where the runtime
still stops.

Versions tested (all original media, nothing redistributed):

| release | media | result |
| --- | --- | --- |
| Windows 1.0 Developer Release 5 (Nov 1984) | 3 x 360K | installs, but `KERNEL.EXE` wrecks its own memory before its first `INT 21h` — **identical hang on real Compaq MS-DOS 2.11** (see the DR5 section) |
| Windows 1.01 (1985) | 5 x 360K | **`SETUP` installs the whole release**; `WIN100.BIN` now passes the entire DOS-internals validation (SFT chain, SDA, InDOS flag, PSP/JFT) and then exits with code 1 before loading a driver — see the 1.01 section |
| Windows 2.03 (1987) | 9 x 360K | not tested yet: it uses the same real-mode core as 1.01, so the same blockers apply |
| Windows/286 2.10 (1988) | 4 x 1.2M | not attempted: needs 286 protected mode + a real EMM |

## What was added for this (0.11.0)

### CGA graphics: INT 10h modes 4/5/6

The CGA bitmap lives at `B8000` in the even/odd **interleaved** layout (even
scan lines from `+0`, odd from `+0x2000`, 80 bytes per row pair) and packs 2 bit
(mode 4/5) or 1 bit (mode 6) per pixel.  `emu_video_flush()` expands it into a
linear 8bpp frame before handing it to the platform layer, so every colour path
in the firmware stays a plain palette lookup.

`INT 10h AH=0Bh` (and the `3D8h`/`3D9h` ports) select the CGA palette and the
background colour; `emu_cga_palette()` rebuilds DAC entries 0..3 from

    palette 0 = green / red / brown,  palette 1 = cyan / magenta / white

each with a low and a high intensity variant.  `AH=0Fh` now reports the real
column count (40 for 320-wide modes) and `0040:0049` holds the active mode, so
programs that sniff the BDA are not lied to.

`CGATEST.COM` (bundled) sets mode 4, selects palette 1 and paints four 80-pixel
stripes straight into VRAM through `ES=B800`/`rep stosb` — the probe the
regression suite asserts.

### INT 33h mouse driver

`src/emu/int33.c` implements the Microsoft-compatible call set: 0000h reset,
0001h/0002h show/hide, 0003h position + buttons, 0004h set position, 0005h/0006h
press/release counters, 0007h/0008h range, 000Bh motion counters, 000Ch event
handler + mask, 000Fh..0024h driver info.  The callback is a real-mode far
procedure, so the emulator pushes a return frame and lets the normal instruction
loop execute it; the loop closes the callback again when `CS:IP:SS:SP` come back
to the interrupted point.

Host side:

* UEFI: `EFI_SIMPLE_POINTER_PROTOCOL` (`Reset`/`GetState`), i.e. the PS/2 or USB
  mouse QEMU/OVMF exposes.  Two device counts are scaled into one DOS mickey, and
  a single count still moves the pointer by one so slow mice feel alive.
* Windows host harness: `UEFIDOS_MOUSE="dx,dy,buttons;..."` scripts the pointer
  so the mouse path is testable without hardware.

The pointer itself is drawn by the emulator into the frame (`g_arrow`, 12x12,
black outline / white body).  In a linear framebuffer the overwritten pixels are
saved and restored on the next flush, so the guest never sees the arrow in its
own video memory.

### Hardware interrupts: IRQ0 (timer) and IRQ1 (keyboard)

Real-mode Windows installs its **own** `INT 8` and `INT 9` handlers and expects
hardware-style delivery: the BIOS-level keyboard buffer is bypassed entirely.
`emu_run()` therefore injects an interrupt into whatever vector the guest put in
the IVT:

* `INT 8` every 55 ms (18.2 Hz) while `IF` is set and no handler is running;
* `INT 9` when a key arrives, with the scan code latched in the keyboard
  controller so `in al,60h` returns it (`0040:0017`-style flags and status port
  `64h` bit 0 follow the same latch).

`0040:006C` (the BIOS tick counter) is refreshed from the host clock every few
thousand instructions, because programs that poll the variable instead of
calling `INT 1Ah` — Windows' idle loop does exactly that — would otherwise wait
forever for time to move.

`HLT` is now an idle step while `IF` is set (`sti; hlt` is how real-mode Windows
sleeps between messages); only a `HLT` with interrupts disabled ends a program.

### SETVER: per-program DOS version

UEFI-DOS reports **MS-DOS 4.00** (0.9.0).  `WIN.COM` and `WIN100.BIN` refuse to
start on anything newer than DOS 3.x, and the Compaq DOS 2.11 `SYS.COM` wants the
old 2.10 quirk — a single global version cannot satisfy both, so the version is
now settable per program:

    SETVER WIN.COM 3.30          (shell)
    SETVER WIN100.BIN 3.30
    SETVER                       lists the entries
    SETVER -WIN.COM              removes one
    CONFIG.SYS:   SETVER=WIN.COM 3.30

`INT 21h AH=30h` compares the running program (`emu_current_program()`, set by
the shell and by `EXEC`) against the table and reports the override.  Lookup is
by file name only, so one entry covers `C:\WINDOWS\WIN.COM` and `WIN.COM`.

## Where Windows 1.01 stands

`SETUP` runs to completion through a scripted run of the five install disks
merged onto one `A:` volume (only "press Continue" keys are needed):

```
graphics adapter: 1          (CGA)
Printer: 1                   (Epson FX-80)
Setup is copying files from the Utilities disk to the C:\WINDOWS\ directory.
Microsoft Windows is set up to operate on your computer.
You are now in the Windows directory.
To start Microsoft Windows:
    - Type WIN
```

Installed: `WIN.COM`, `WIN100.BIN` (177 488), `WIN100.OVL` (214 080), `WIN.INI`,
spooler, WINOLDAP, the font set and the printer driver.

`WIN` then:

1. probes the largest free block (`AH=48h BX=FFFF` → error 8 with BX = max),
2. reads the DOS version (`AH=30h`),
3. `EXEC`s `WIN100.BIN` (an MZ executable) — the kernel loads and runs,
4. with the version check satisfied the kernel no longer prints
   `Incorrect DOS version`, but it never opens a window: it ends up in a polling
   loop (`40:001A`/`40:001C` keyboard head/tail and `40:006C` ticks) with the
   text screen untouched.

Open items, in the order they are likely to matter:

| item | why it blocks |
| --- | --- |
| `INT 21h AH=52h` returns `SFT = 0` | Windows reads the DOS list of lists; a null SFT pointer is not something real DOS would hand out |
| display driver is an installable module | 1.01 loads `CGA.DRV`/`SYSTEM.DRV` through its own loader, which needs the list of lists, `.GRB` grabber and `WIN.CNF` handling to line up |
| no `INT 15h`/XMS/EMS | Windows 1.x asks for expanded memory at startup and scales its heap from the answer |
| 40-column text mode | mode 0/1 are accepted but the mirror stays 80x25 |

None of these are architectural: they are the same class of "one more DOS
service" that made SimEarth (0.10.0) and the CardPuter86 tool set work.

## Reproducing

```
rem one A: volume holding all install disks, mounted as A:
python tools/make_tree_image.py build\win101_src.img <dir-with-all-disks> --size-mb 96
python tools/make_image.py build\w101boot.img --size-mb 128 --noboot ^
    --file build\win101_src.img=W101SRC.IMG

build\hosttest.exe --shell build\w101boot.img "MOUNT A: W101SRC.IMG" "A:SETUP"
build\hosttest.exe --shell build\w101boot.img "SETVER WIN.COM 3.30" ^
    "SETVER WIN100.BIN 3.30" "CD \WINDOWS" "WIN"
```

Set `UEFIDOS_KBD_GUARD=ENTER` so unanswered prompts continue, and
`UEFIDOS_DUMP_VRAM=1` to see the 80x25 screen the installer produced.

DR5 has its own one-shot path (`tools/install_win1x.py`, described below), and
the real-DOS control experiment is rebuilt with the shipped tools:

```
rem 360 KB DOS 2.11 boot floppy that also carries the DR5 runtime
python tools/mkfat12.py build\dr5flop360.img --360k --dir <dr5-flat-dir>
rem  ... or write the system files first so IBMBIO/IBMDOS stay the first
rem  two root entries, then copy DOS 2.11's boot sector over sector 0.

rem a plain MS-DOS 5 boot disk whose AUTOEXEC.BAT no longer starts SETUP
python tools/strip_autoexec.py <msdos5-disk01.img> build\dos5boot.img

rem type into either guest through the QEMU monitor
python tools/qtype.py --log build\serial.log --text "kernel"
```

## Windows 1.0 Developer Release 5 (4 Nov 1984)

DR5 is the release Microsoft handed to developers before Windows 1.0 shipped.
Its runtime is not a DOS program in the usual sense: `KERNEL.EXE` is an MZ stub
that builds its own MCB chain, relocates its stack and then loads the rest of the
system (`WINDOWS.EXE`, `GDI.EXE`, `MSDOS.EXE`, `TIMER.EXE`, `KEYBOARD.EXE`,
`MOUSE.EXE`, `DISPLAY.EXE` = `IBMCOLOR.DIN`, `CURSOR.EXE` = `IBMCOLOR.CIN`).
`MSWIN.BAT` is just `kernel %1 %2 %3`.

### Installing it (tools, no Microsoft files in this repository)

`tools/install_win1x.py` reproduces the layout `INSTALL.BAT` creates — runtime in
`\WINDOWS\TEST`, tools in `\WINDOWS\BIN`, docs in `\WINDOWS\DOC`, libraries in
`\LIB`, the `.DIN`/`.CIN` drivers copied to `DISPLAY.EXE`/`CURSOR.EXE` — on a
fresh UEFI-DOS image, then writes an `AUTOEXEC.BAT` that starts the kernel:

```
powershell -NoProfile -ExecutionPolicy Bypass -File run_win1x.ps1 `
    -Source "<folder with your extracted DR5 files>"
```

`start_win1x.bat` is the double-click version and needs no arguments: it takes a
folder dragged onto it, else looks for `win1x-src` next to itself, else picks up
an already installed tree (see the Windows 1.01 section below).  `-Source` and
`-Installed` force either side; `UEFIDOS_WIN1X_SRC` / `UEFIDOS_WIN1X_INSTALLED`
set them from the environment.  The image it builds, `build\win1x.img`, is
local: `build/` is git-ignored and no Microsoft file is published — and the
script injects the freshly built `BOOTX64.EFI`/`BOOTIA32.EFI` into `EFI\BOOT`,
because an installed `C:\WINDOWS` tree has no boot loader of its own (without it
the firmware silently falls through to its built-in UEFI Shell).

Result: UEFI-DOS boots, `SETVER KERNEL.EXE 3.30` is applied, `KERNEL.EXE` starts
and the machine then sits on a blank screen.

### Why the kernel stops

`KERNEL.EXE` (28 880 bytes) has the header `e_ss = e_sp = 0`, `e_sp = 0x60`,
`e_minalloc = e_maxalloc = 0`, and its entry stub jumps to `0DC5:3904`
(`BOOTSTRAP`, straight from `KERNEL.MAP`).  BOOTSTRAP calls the memory setup at
`0DC5:55B3` with five arguments:

```
3925  mov es,[0x25e]      ; ES = PSP
3929  mov ax,es / add ax,0x10      ; arg3 = load segment
392e  mov bx,ss / sub bx,0x20      ; arg2 = SS - 0x20
3933  mov cx,es:[0x0002]           ; arg1 = PSP top of memory (0xA000)
3938  mov dx,0x80                  ; arg0 = command tail
3940  call 55b3
3943  or ax,ax / je 3963           ; AX = 0 -> skip the stack move
```

`55B3` rounds the two segments (`Align`, `0DC5:3C14`), then builds three MCBs:

| block | segment | size field |
| --- | --- | --- |
| free | `round4(arg3)` = `0x0D10` | `(end-0x100) - start - 1` |
| own (4 KB) | `end-0x100` | `0xFF` |
| last (`'Z'`) | `end = SS-0x20` | `top - end - 1` |

and clears each block (`zero_segments`, `0DC5:4974`).  With `SS = load segment`
(the MZ header says `e_ss = 0`, so that is what every DOS hands out — DOS and
UEFI-DOS alike) the first size comes out `0xFEDB`, i.e. **-293 paragraphs**: the
clear loop then runs 65 243 times, zeroing 16 bytes at the head of every segment
from `0x0D11` upward — including the interrupt vector table and, six iterations
in, the stack frame it is running on.  The step trace ends with

```
0DC5:4999 C2 06 00   ret 6      -> return IP was zeroed -> 0DC5:0000
0DC5:0000 00 00 00   (executing zeros forever)
```

**This is not an emulation artefact.**  The same files were installed on a real
Compaq MS-DOS 2.11 boot floppy (360 KB, built with `tools/mkfat12.py --360k` and
DOS 2.11's own boot sector) and run in QEMU: `A>kernel` hangs on a blank screen
exactly like UEFI-DOS, with no output on the screen or on COM1 — DR5's documented
"external console" — either.  Nothing reaches DOS: the kernel makes **no**
`INT 21h` call at all before it dies, so no DOS service can fix it.

In other words, this DR5 `KERNEL.EXE` destroys its own code and stack on any
standard DOS EXE load.  Windows 1.01 (1985), which is a fixed successor, gets
much further — see the section above.

### "DR5 needs DOS 2.x and an IBM PC" — both tested, neither is the blocker

DR5's own notes do say DOS 2.x on an IBM XT/AT, so both halves of that were
checked experimentally rather than argued:

* **DOS version.**  `SETVER KERNEL.EXE` was driven with **2.00, 2.10, 2.11,
  3.00 and 3.30**; all five runs ended in the same place, and so did a real
  Compaq **MS-DOS 2.11** boot (previous section).  The reason is structural:
  the kernel dies inside `BOOTSTRAP` before its **first** `INT 21h`, so no
  `AH=30h` answer can ever be observed (an `INT` trace of the run is empty,
  while the same trace of `HELLO.COM` shows its three calls).
* **"IBM PC or not".**  Two probes could have mattered and neither exists:
  `KERNEL.EXE` contains no `mov ax,0F000h` and no `1501512 COPR. IBM` string,
  so it never reads a ROM signature; the one ROM-adjacent call in `BOOTSTRAP`
  (`0DC5:4A8F`, made before the memory setup and with its result discarded)
  compares six bytes at `F000:0100` against `DGROUP:0x234`, which holds
  **`SEGDEB`** — the signature of DR5's own resident kernel debugger, not a
  machine test.  As a belt-and-braces check the emulator now publishes an IBM
  XT identity anyway (see below) and DR5 died identically; the crash *address*
  moves between runs only because the 55 ms timer interrupt lands in the
  already-corrupted code at different points.

Machine identity is now part of `install_ivt()` in `src/emu/emu.c`: the ROM
date `11/08/82` at `F000:FFF5` and the model byte `FEh` (IBM XT) at
`F000:FFFE`, alongside the BDA bytes filled in for SimEarth.  Programs of this
era read those two places to pick machine-specific patches, and an all-zero
ROM reads as "unknown machine".

The algebra also rules out any load-time rescue.  `BOOTSTRAP` passes `SS-0x20`
as the top of memory and the load segment as the bottom, and `55B3` computes

```
size = (SS - 0x20 - 0x100) - load_seg - 1 = e_ss - 0x121        (paragraphs)
```

which is independent of where the program is loaded — so `e_ss = 0` always
yields the observed `0xFEDB`.  A non-zero `e_ss` cannot help either: to make the
size positive it would have to be at least `0x122`, but the loader must place
`SS:SP` inside the relocated image (`e_ss*16 + 0x60 >= 0x7092` for the 28 802
byte file), which forces `e_ss >= 0x703` — and with any `e_ss` in that range the
4 KB block that `55B3` clears next (`[load+e_ss-0x100, load+e_ss)`) sits on top
of the code at `load+0xB5…load+0x7082`.  Free block positive and code intact
are mutually exclusive, so this `KERNEL.EXE` cannot start on any DOS.

Evidence kept in `build/` (not published): `f_kernel.png` (real DOS 2.11),
`g_dr5.png` (UEFI-DOS), `step_trace.txt`/`limit_dump.txt` (emulator trace).

### The patched arena crashes on real MS-DOS 5: the patch route is refuted

The two-byte experiment (`ne_heap` 0x0200 -> 0x9000 at file 0x410 plus the heap block's owner
immediate at `CS:7343`) makes the module database allocate inside UEFI-DOS, so it looked like
a candidate fix. The same patched `WIN100.BIN` was therefore run on the reference machine -
real MS-DOS 5.00, Windows tree exposed as a vvfat hard disk, `win` typed through the QEMU
monitor (`ref_dos5_hd.py`, screenshot `build/ref_own.png`) - and it dies during boot:

```
Microsoft Windows
Version 1.01
Copyright (c) Microsoft Corporation, 1985. All Rights Reserved.
Microsoft is a registered trademark of Microsoft Corp. Incorrect DOS version
...
FatalExit code = 8
stack overflow
```

Two independent conclusions:

1. **The patched values are wrong, not merely different.** A bigger `ne_heap` with a free-owned
   heap block makes the kernel overrun its own stack on the machine where it normally works, so
   `ne_heap = 0x0200` and `owner = FFFF` on the pool blocks are both correct.
2. **The arena is not where we diverge.** On real MS-DOS 5 the kernel's arena shows the module
   database at `0FCC M owner=0FCD size=001D` (29 paragraphs = 464 bytes, i.e. the 435-byte
   request) and a heap of `0FEA M owner=0FCD size=064B` (1611 paragraphs = 25 KB) owned by the
   same segment. A 25 KB heap cannot come from the NE header's 0x0200 field, so on the real
   machine `[instance+0x10]` was **overwritten with available memory before the heap was built**
   - which is exactly what the `CS:66F8..6705` block does:

   ```
   66f8 les %ss:0x2,%bx
   66fd mov %bp,%es:0x10(%bx)      ; available memory -> [instance+0x10]
   6702 mov %bp,%es:0x0e(%bx)      ; and -> [instance+0x0E]
   6705 ...                        ; then the 670F gate / 6745 -> 64B4
   ```

   Our run never executes `0x66E0..0x675B` (proved with `UEFIDOS_TRACE_WINDOW=66e0-6760`: only
   the exit path `0x675C mov $1,%al / call 0x38DD` is logged). We arrive at the module
   instantiation with the pristine `ne_heap`, the 428-byte heap, and the database request that
   cannot fit - and the walk that would have patched the field is exactly what the failed
   allocation prevents. It is a deadlock in the boot *path*, not a DOS service difference.

So the remaining question changed shape: not "how do we make the allocator accept the block",
but **why does the real kernel execute `CS:66F8` before the instantiation while we reach
`CS:6642` directly**. On real MS-DOS 5 the recorded translation-block order starts with
`670F -> 6713 -> 6745 -> 64B4 -> 64BB (lcall *CS:006Eh) -> 64C6 -> 64CA`, i.e. the gate runs
before the inner block; in our run the same code is entered from `CS:63AD` via a `ret` and the
gate is skipped entirely. That entry difference is the next thing to chase, with the
instrumented-kernel-on-real-DOS route (a COM1 logger patched into `CS:73AB`) as the way to see
the reference values at the exact instant.

### Ground truth from the real machine: the boot path is the same, the load address is not

Instead of guessing which branch the reference run takes, the kernel itself was instrumented:
each of ten boot-path instructions was replaced by a `jmp` to a stub in the image's zero
padding that ORs a bit into a word in the BIOS data area tail (`linear 0x04E2`) and increments
a hit counter, replays the relocated instruction and jumps back. One `pmemsave 0 0xa0000`
after `win` then says exactly which points ran.

Sites and the resulting mask (real MS-DOS 5.00, `build/refm_tr_*.bin`, mask `0x0237`):

| CS offset | instruction | bit | hit |
|---|---|---|---|
| 0x64E5 | NE entry (`mov cs:[0x10],es`) | 0x0001 | yes |
| 0x653E | `mov ax,es:[0xFE]` - the XW/GW command-tail check | 0x0002 | yes |
| 0x6551 | `incw cs:0x1c` (XW/GW path taken) | 0x0004 | yes |
| 0x655C | rebuild-command-line fallback | 0x0008 | **no** |
| 0x658B | heap prep (`mov cs:0x10 -> ES`, then the 73AB arguments) | 0x0010 | yes |
| 0x6642 | `call 0x2085` module instantiate | 0x0020 | yes |
| 0x6664 | `call 0x0BAA` | 0x0040 | **no** |
| 0x66FC | `les ss:2,bx` - the `[instance+0x10] = BP` patch | 0x0080 | **no** |
| 0x670F | the gate (`push ss` + `call 0x3398`) | 0x0100 | **no** |
| 0x73AB | the private arena/heap builder | 0x0200 | (mask bit set) |

Two conclusions that change the picture:

1. **The boot path is not the difference.** Real MS-DOS 5 executes exactly the sequence our
   emulator executes - entry, XW check, heap prep, module instantiate - and it too never
   reaches the `0x66FC` field patch or the `0x670F` gate. So our run is not taking a "wrong
   branch"; both take the same one, and both are refused by the module-database allocation.
2. **The load address is the difference.** In that reference run the kernel ran with
   `CS = 0x74B9`, which (the stub's own arithmetic `dest = CS - 0x20 + seg_sector`) makes the
   MZ image base `0x7480` and, with the image being `0x2B40` paragraphs, exactly
   `0x9FC0 = top of memory`. Our emulator runs the same kernel at `CS = 0x0D49`, i.e. image
   base `0x0D10`, right above `COMMAND.COM`. The *code offsets* are identical (CS:0x64E5 is
   image `0x6875` in both runs, since `image = CSoff + 0x390`), so everything up to and
   including the allocation is executing the same bytes at the same relative addresses.

What this buys: the `instance` computation `instance = SS + (SP>>4)` with `SS = load` and
`SP = 0x200` (set by the KERNSTUB at `0x13..0x1A`) yields `load + 0x20` in both runs, so
`[instance+0x10]` reads image `0x210` = `NE+0x10` = the `ne_heap` field (`0x0200`) in both.
Either the reference run's heap really is 428 bytes as well - and the database request must
then be smaller there - or the kernel rewrites that field somewhere not covered by these ten
sites. That is the next measurement, and it needs the builder's frame arguments rather than
the caller's addresses.

#### Instrumentation channels: what works and what does not

* **Works**: patching code with a 5-byte `jmp` into the image's zero padding (`CS:7454`;
  image `0x77E4..0x7A80` is unused), replaying the relocated bytes, and writing results
  either to BDA bits (`0x04E0`/`0x04E2`) or into image padding; read back with QEMU
  `pmemsave 0 0xa0000`. The channel was proven by instrumenting the NE entry, where the
  recorded `CS` came back as `0x74B9`.
* **Fails**: COM1 logging (the port ends up carrying binary fragments of the kernel image, so
  the guest was executing data - the write goes out while the display driver is live);
  `INT 10h AH=0Eh` logging (Windows installs its own INT 10h for graphics mode, and the
  teletype calls shred the splash screen into CP437 garbage); BDA cells at `0x04E0`/`0x04F0`
  are rewritten by the BIOS/Windows within seconds, so single-cell results are unreliable -
  prefer image padding plus a signature scan of the whole dump.

### Instrumenting the reference run: what the channels cost, and the one number still missing

Getting numbers out of a kernel that has already switched the display to graphics is the hard
part of this investigation, so the working recipe is worth recording:

* **Works**: `jmp` from the instrumented instruction into the image's zero padding
  (`CS:7454`, image `0x77E4..0x7A80`), replay the relocated bytes, `jmp` back; store results
  in the BIOS "inter-application communication area" `linear 0x04F0..0x04FF` with `DS = 0` or
  `ES = 0` (absolute addressing) and read them back with `pmemsave 0 0xa0000`.
  That area survived a complete boot (the marker signature `55 A5` written there at the NE
  entry was still intact 25 s later), and it proved the reference run's kernel executes with
  **`CS = 0x74B9`** - image base `0x7480`, flush against the top of memory.
* **Fails**: `CS`-relative stores (a stub that does `mov ds,cs` and writes `CS:0x04F0`
  actually writes image `0x880`, which the kernel's own arena initialisation zeroes later);
  the BIOS data area at `0x04E0..0x04EF` (the BIOS and Windows rewrite it, which is why the
  first marker run reported a mask of `0xE47F` with 18 thousand hits - noise);
  COM1 (the port ended up carrying fragments of the kernel image, i.e. the guest was
  executing data); `INT 10h AH=0Eh` (Windows hooks INT 10h for graphics mode and the
  teletype calls shred the splash).
* **Reached on the real machine**: the arena/heap builder at `CS:73AB` *is* called - a stub
  there logged its first call - which finally proves the reference kernel goes through the
  same private-arena path we do. The first call passes **all-zero arguments** (an early
  probe), so the logged frame must target a later call, not the first.

So the single number still missing is the argument set of the *real* builder call (top / load /
instance / heap term). Logging every call and reading the last one closes that gap, and it is
the next thing to run: with it we either learn that the reference heap term really is
`0x0200` - in which case the divergence is the *request* size, not the heap - or we get the
larger number the 25 KB reference heap implies.

### A trap worth writing down: relocating a relative `call` breaks it

The second marker run gave per-site counters in the BIOS inter-application area
(`0x04F0..0x04F7`, one byte per site). It reported

```
64E5 entry=1   658B heap-prep=0   65AC call73AB=1   6642 instantiate=0
66FC patch=0   670F gate=0        73AB builder=0    65AF after-builder=0
```

which is impossible - `0x65AC` is `call 0x73AB`, so reaching it must reach the callee's first
instruction and then the return point. The reason is a bug in the instrumentation, not in the
kernel: the stub **replays the relocated instruction**, and a relative `call`/`jmp` replayed
from a different address jumps somewhere else. `E8 FC 0D` executed at `CS:0x7454` instead of
`CS:0x65AC` calls `0x8253`, not `0x73AB` - so the callee and everything after it never ran.

Rule for the next round: any instrumented site whose first instruction is a relative branch
must be replayed by *emulating* it (push the original return address and jump to the absolute
target), or the site must be moved to a point whose first instruction is absolute (a `mov`,
`les`, `push`). All the sites that only test "did we get here" should point at non-branch
instructions.

The two other facts from that run are still valid and useful: the kernel reaches
`CS:0x64E5` exactly once, and the placement experiment (`UEFIDOS_EXEC_HIGH=1`) now really puts
the child flush against the top of memory - `psp=0x744B`, `CS=0x7494`, `DS(instance)=0x747B`,
`SS=0x7BDA` - which is what the reference machine looks like (`CS=0x74B9`), and the module
database allocation still returns `AX=1` there. So the load address is *not* the lever either.

### The heap term is identical on the real machine - so the difference is elsewhere

Reading the reference dump directly settles the question this round was chasing. With the
kernel running from its copy at image base `0x7480` (so `cs = 0x74B9`), the kernel's own cells
in `build/refm_c1_*.bin` hold:

```
cs:6498 (instance) = 0x74A0        == 0x7480 + 0x20, exactly the value our emulator computes
cs:6496            = 0x0000
cs:649A            = 0x0040
cs:64B2            = 0x0746
[instance+0x10]    = 0x0200        == the file's ne_heap field, unpatched
NE@load+0x200      = 'NE' 0x0004
```

and the file itself also says `0x0200`. So on the working reference machine:

* `instance = load + 0x20` - **the same** as ours (`0x0D30` with `load = 0x0D10`, `0x747B`/`0x749B`
  with the high placement),
* `[instance+0x10]` - **the same** `0x0200` heap term, which the builder turns into the same
  428-byte block (`'M' owner=0000 size=001B` at `load+2`).

The whole "the reference machine must be getting a bigger heap term" line is therefore dead:
the reference machine builds the same tiny heap we do, and the module-database request
(`0x19D + lenbyte + 1` = 435 bytes = 29 paragraphs) cannot fit it either. What differs is what
happens *next*: the 25 KB heap and the 29-paragraph database block that the reference arena
shows at `0x0FEA` / `0x0FCC` four seconds into the boot must be the product of a **second**
build - the `CS:66F8..0x6705` block that writes available memory into `[instance+0x10]` and
`[instance+0x0E]` - i.e. the reference kernel *recovers* from the failed allocation and rebuilds
its arena bigger, while ours falls into the `ES = 0001h` path and exits.

That reframes the remaining work: not "give the kernel a bigger heap up front" (that is what
the patched-image experiment did, and it crashes the real kernel with `FatalExit 8 / stack
overflow`), but "find what makes the reference kernel take the recovery path after the first
allocation fails". The 0x2085 failure branch at `0x2165..0x216B` and the loop at `0x6632` are
where to look, and the marker instrumentation for it must avoid relocating relative branches
(see the previous section).

### The allocation failure path, and the kernel heap bootstrap

Disassembly of the failed branch (file offset = CS offset + 0x590):

```
2123 b8 07 00     mov $0x7,%ax          ; flags
2126 33 db        xor %bx,%bx           ; size hint = 0
2128 50 57 53     push ax; push di; push bx
212b e8 5c e8     call 0x98a            ; GlobalAlloc(shift=0, size=DI, flags=7)
212e 0b c0        or  %ax,%ax
2130 74 33        je  0x2165            ; failure -> return 1, no retry
...
2156 8b d7        mov %di,%dx           ; SUCCESS path only: read the module header
2158 b4 3f        mov $0x3f,%ah
215a cd 21        int $0x21             ; DOS read of 0x40 bytes into the new block
215c 72 07        jb  0x2165
215e 8d 75 c0     lea -0x40(%di),%si
2161 3b c1        cmp %cx,%ax           ; must read the whole header
2163 74 0c        je  0x2171
2165 ff 76 fc     push -0x4(%bp)
2168 e8 88 e8     call 0x9f3            ; release the just-allocated block
216b 33 c0 40     xor %ax,%ax; inc %ax ; return 1  (bogus "segment")
216e e9 5f 02     jmp 0x23d0
```

Two consequences: (a) the failure path performs **no retry and no grow** — it frees the block and returns the bogus handle 1, which the caller (`CS:664D mov es,ax`) installs as a segment, so the kernel writes its module database into segment `0001` (the IVT); (b) although the module database is a *heap* allocation, its content is filled by a plain `INT 21h AH=3F` read of the file — which is why our INT trace never shows an `AH=3F` for `WIN100.BIN`: the read lives only on the success path.

The heap bootstrap (`CS:73AB`, `inc bp` prologue, args at `[bp+6..0xC]`):

```
73b2..73bb  ax=load  bx=instance  cx=top  dx=[instance+0x10]
73be        call 0x72d1           ; build the private MCB arena, returns the heap segment in BX
73c1        mov %ds,%cs:0x2       ; heap anchor cell (0x9FE1 in the stock layout)
73c8..73d9  heap+0x06=BX  heap+0x08=DX  heap+0x04=5  heap+0x18=0x1A=0x1E=0
73dc        heap+0x12 = 0x20     ; first block offset
73e1        heap+0x14 = 0x6163   ; grow callback (far pointer into the kernel)
73e6..73f5  bx = (0x23)&~3 = 0x20;  cx = ((cx-3)&~3) - 0x20;  cx >>= 1; cx >>= 1
73fb        mov %cx,(%bx)         ; first block header: unit count (4-byte units)
73ff        heap+0x10 = 0x22      ; free-list head
7404        call 0x53b6           ; initialise the free-list descriptor table
740e..7427  call 0x5389 (twice)   ; allocate size-class descriptors
741a        mov %bx,%cs:0x0       ; publish the heap header offset
```

Unit-count arithmetic confirms the usable-size formula measured earlier (a stock `ne_heap = 0x200` yields 428 bytes), and the arena block that the module database has to come out of is the one whose owner word is **0** — the block at `load+2`, whose paragraph count is `(ne_heap >> 4) - 5` (27 paragraphs for `ne_heap = 0x200`, 31 paragraphs for `0x240`).

That last relation explains both experiments at once: raising `ne_heap` to `0x240` alone makes the block 31 paragraphs and the 29-paragraph request fits; raising it to `0x1000` does **not** help (measured again with a clean patch at file offset `0x410`: `0x212E AX=0000`, `ES=0D12`, still 77 DOS calls and `AH=4C AL=1`), because the allocator's split path refuses to carve a block out of that arena entry once the heap sits elsewhere. So the kernel needs both a larger `ne_heap` **and** a heap/anchor layout that matches, which is exactly what the real machine had before it produced the 25 KB heap seen in the reference dump.

### The strip is the only allocatable block, and the request is 30 paragraphs

Allocator arithmetic, now measured with registers (`UEFIDOS_TRACE_WINDOW=5a80-5af0`,
image `build/w101h.img`, `ne_heap = 0x240`):

```
2079 0D49:5AA0 AX=0D12 ... DX=001E SI=0D12 DI=0000 ES=0D12   ; candidate block = the 27-paragraph strip
2080 0D49:5AA4 AX=001B ... DX=001E                          ; AX = block size (0x1B)
2081 0D49:5AA5 AX=001C ... DX=001E                          ; AX = size + 1
2083 0D49:5AE2 AX=001C ... DX=001E                          ; cmp %dx,%ax  ->  0x1C < 0x1E
2084 0D49:5AE4 ...                                          ; ret, caller takes `jb` -> block skipped
```

so the module database needs **DX = 0x1E = 30 paragraphs** (444 bytes rounded up plus the MCB
overhead) while the strip offers `size + 1 = 0x1C = 28`. The request is 30 for every plausible
name length (a 6-char name still asks for 29), so *which* module name is used cannot save it.

The reason the strip is the only candidate is in the arena builder itself (`CS:72D1`, complete):

```
72d1  lea 0x1(%bx),%si ; and $0xfffe,%si    ; si = load        (block 1)
72d8  lea 0x2(%si),%di ; and $0xfffe,%di    ; di = load + 2    (block 2 = the strip)
72ea  sub %dx,%cx ; neg %cx ; and $0xfe,%cl ; cx = top - heap paragraphs  (heap block)
72f1  dec %dx ; and $0xfe,%dl               ; dx = top - 1     ('Z' block)
72f5  dec %ax ; and $0xfe,%al               ; ax = instance - 1 (block 4, the big middle one)
...
7304  movw $0xffff,0x1(%bx)  ; block 1 owner = FFFF
7320  movw $0xffff,0x1(%bx)  ; 'Z' block owner = FFFF
7340  movw $0xffff,0x1(%bx)  ; heap block owner = FFFF
7365  movw $0xffff,0x1(%bx)  ; big middle block owner = FFFF
7384  mov    %bx,0x1(%bx)    ; strip owner = BX = 0   <- the only owner-0 block
```

and since the allocator's acceptance test is `cmp %di,%es:0x1(%di)` with `DI = 0`
(`CS:5A84`), **only the strip can ever satisfy an allocation**. Its size is
`instance - load - 5 = 0x1B` (27) for every `ne_heap`, because both ends of the strip
are fixed by `load` and `instance` — which is why raising `ne_heap` from `0x200` to `0x240`
grew the *middle* block (`0D2E`, size `0x926D`) and the heap block (`9F9C`, size `0x21`),
but left the strip at `0x1B` (measured in `build/a240.bin`).

### The reference dumps show the same strip, so the contradiction is now precise

Locating the kernel by its NE header (`4e45 0400 5200 3001 c707 ...`) in the real MS-DOS 5
dumps gives image base `0x74800` (= `0x9FC0 - 0x2B40`, flush against the top of memory) and

```
[instance+0x10] = 0x0200     [instance+0] = 'NE'     (build/refm_c1_0.bin)
```

so the reference machine runs with exactly our numbers: instance = `load + 0x20`, module
database request 30 paragraphs, strip 27 paragraphs. On our side the allocation therefore
fails, `CS:216B` returns 1, the caller installs `ES = 0001`, the walk reads `es:001C` out of
the IVT and the kernel exits with `AH=4C AL=1`.

Two candidate explanations remain, and they are now the only two:
1. the reference machine reaches `CS:212B` with a *different* `DX` (e.g. it re-entered through
   the module instantiate twice and the second call passes a size hint), or
2. the reference machine survives the failed allocation because on a real IVT the word at
   `0001:001C` (the INT 7 vector) makes `CS:0E8A cmp %si,%es:0x1C; jbe` take the *other*
   branch (`0EDC`) instead of the "return 0" path we take, so the kernel keeps going.

Both are decided by a single real-machine probe: store `DI` at `CS:2123`, store `AX`/`DX` at
`CS:5AE2`, and mark whether `CS:2130 je` is taken, all into the BIOS scratch area at
`linear 0x04F0` with `DS = 0` (the technique already proven for the NE-entry site). That probe
is the next step.

### Decisive real-machine probes: the allocation SUCCEEDS, and it is called with a different `load`

Five instrumented boots of real MS-DOS 5 / Windows 1.01 settled the questions left open above.
The technique: patch `WIN100.BIN` (file offset = CS offset + 0x590) so a 3-byte instruction site
jumps to a stub placed in the image's zero padding at `CS:5AE5`, the stub records registers into
`CS:5B48`, replays the replaced instruction and jumps back. Results are located in the 640 KB
`pmemsave` dump by searching for the marker words.

| probe | site | what it recorded | result |
|---|---|---|---|
| 6 | `CS:212B` (call to `0x98A`) | `DI` = requested size | **`DI = 0x1B3` = 435 bytes — identical to ours** |
| 7, 8 | `CS:2132` (after the call) | `AX` = returned segment | **`AX = 0x0FCD`, a real segment — the allocation SUCCEEDS** |
| 9 | `CS:667A` (call to `0x0E71`) | arg `SI`, returned `AX` | `SI = 1`, `AX = 0` — **the walk returns 0 on the real machine too** |
| 10 | `CS:73BE` (call to `0x72D1`) | `AX`,`BX`,`CX`,`DX` | **`instance = 0x74A0`, `load = 0x0FCA`, `top = 0x9FC0`, heap term = `0x0200`** |

Probe 10 is the answer to the whole puzzle. The arguments the kernel hands to its arena builder are

```
instance    = 0x74A0   (DGROUP of the copy that runs, flush against the top of memory)
load        = 0x0FCA   (PSP + 0x10 = 0x0FBA + 0x10 — the ORIGINAL load segment)
top         = 0x9FC0
heap term   = 0x0200   (the plain NE field, unpatched)
```

so the only allocatable block — the strip between `load + 2` and `instance - 2` — spans
`0x0FCC .. 0x749E` = **25 809 paragraphs**, which is why a 30-paragraph request succeeds there and
lands at `0x0FCD` (exactly the MCB seen in the earlier reference dumps: `0FCC M owner=0FCD size=001D`).
Our emulator instead runs the image in place, so `instance = load + 0x20` and the same strip is
27 paragraphs — one third of the request.

The kernel therefore relocates itself to the top of memory while keeping its PSP (and hence `load`)
at the low address DOS gave it. `WIN.COM` carries the primitive for exactly this at file `0x4A1`:

```
4a1 push %es ; push %ds
4a3 mov 0x27c,%bx        ; paragraph count
4a7 mov %bx,%cx
4a9 mov $0x48,%ah ; int 21h      ; allocate the destination block
4ad mov %ax,%es ; xchg %ax,0x27a ; mov %ax,%ds
4b5 xor %si,%si ; xor %di,%di ; shl cx x3 ; rep movsw
4c2 pop %ds ; pop %es ; ret
```

and the size gate just before the exec:

```
5e3 add $0x89f,%ax
5e6 mov $0x4,%cl ; shr %cl,%ax ; mov %ax,%bx
5ec push %ss ; pop %es
5ee mov $0x4a,%ah ; int 21h      ; shrink WIN.COM's own block to BX paragraphs
5f2 mov $0xffff,%bx
5f5 mov $0x48,%ah ; int 21h      ; ask for the largest free block (fails, returns it in BX)
5f9 cmp %cs:0x103,%bx
5fe jae 0x609                    ; enough memory -> continue
600 call 0x645 ; call 0x2de ; jmp 0x2bf   ; otherwise complain and quit
609 cmpw $0x2120,%cs:0x81
610 jne 0x644
612 sub %cs:0x103,%bx
...
```

So the next thing to establish is which of these two branches our run takes and what
`[cs:0x103]` holds — our emulator does answer `AH=48 BX=FFFFh` with a largest-block value, but the
comparison at `CS:5F9` and the `0x4A1` copy are the two places where the relocation can be skipped.

### The KERNSTUB decoded: `instance = load + 0x20` is by design, and the entry already runs high

The 512-byte DOS stub at image `0x000..0x200` (file `0x200..0x400`) is short and now fully read:

```
0000 push %cs ; pop %ds            ; DS = CS = load
0002 mov $0x130,%si ; add $0x1ff,%si ; and $0xfe00,%si   ; si = 0x200 -> the NE header
000d cmpw $0x454e,(%si) ; jne error                      ; 'NE'
0013 mov %ds,%ax ; cli ; mov %ax,%ss ; mov %si,%sp ; sti ; SS:SP = load:0x0200
001b mov 0xe(%si),%bx ; dec %bx ; jl 0x46                 ; number of auto-data segments - 1
0021 shl x3 ; add 0x22(%si),%bx ; mov (%bx,%si),%ax       ; segment-table entry -> sector
002c cmpw $0,0x32(%si) ; jne ; movw $9,0x32(%si)          ; default align shift
0037 mov 0x32(%si),%cx ; sub $4,%cx ; shl %cl,%ax
003f mov %cs,%di ; sub $0x20,%di ; add %ax,%di            ; DI = load - 0x20 + sector<<(align-4)
0046 ... same computation for the movable-entry segment into DX
0066 push %dx ; push 0x14(%si) ; mov %di,%ds ; lret       ; far-return to ne_csip with DS = DGROUP
```

With `align = 4` and `seg[0].sector = 0x40` the destination is `load - 0x20 + 0x40 = load + 0x20`
paragraphs, i.e. the NE header itself: **`instance` is the module's DGROUP by construction**, not an
artefact. `SS:SP` is forced to `load:0x0200`, so `instance = SS + (SP >> 4) = load + 0x20` follows
from the stub, and the 27-paragraph strip is what DOS gives anybody who loads this file at `load`.

The stub itself performs no copy: the only memory move is `rep movs` at CS `0x6827`, which is part of
the MCB shrink helper, not a relocation.

An entry probe (patch at `CS:64E5`, the NE entry, recording `CS`) reports `CS = 0x74B9`, the same
value the arena-builder probe sees (`CS = 0x74B9`, `instance = 0x74A0`). So on the real machine the
kernel **already executes at the top of memory when its first NE instruction runs** — the copy, if
there is one, happens before the entry point, i.e. on the loader side (`WIN.COM`/DOS placement),
not inside the kernel. That reopens the question as a *placement* question rather than a kernel-code
question, and it is the next thing to pin down: `WIN.COM` shrinks itself with `AH=4A` to
`0x8B` paragraphs (`CS:5EE`) and then `EXEC`s `C:\WIN100.BIN` (`AH=4B`); what block DOS hands the
child in each case is measurable by recording the child's `PSP+2` and its real `CS` at the entry.

### The startup sequence decoded (`CS:64E5 .. 65AC`)

```
64e5 mov %es,%cs:0x10          ; cs:0x10 = PSP (ES at entry) — the value the arena later calls "load"
64ef movw $0,es:0x42
64f6 mov %cx,%ax ; shr $4,%ax ; mov %ax,cs:0x649a
6500 mov %sp,%bx ; shr $4,%bx
6506 mov %ss,%ax ; add %bx,%ax ; mov %ax,cs:0x6498      ; instance = SS + (SP>>4)
650e mov %cs,%ax ; mov $0x7460,%bx ; mov $0x76e0,%si ; sub %bx,%si
6518 shr $4,%bx ; add %bx,%ax ; mov %bx,cs:0x64b2     ; switch the stack to CS+0x746 / SP=0x280
6529 xor %bp,%bp
652b mov %si,%ss:0x0e ; mov %sp,%ss:0x0c ; sub $0x200,%si ; mov %si,%ss:0x0a
653e mov %es:0xfe,%ax           ; WIN.COM wrote 'XW' or 'GW' into the tail
6542 cmp $0x5758,%ax ; je 0x6551 ; cmp $0x5747,%ax ; jne 0x655c
654c/6551 incw %cs:0x1c         ; count the marker
6556 jmp 0x658a                 ; -> heap prep
6559 jmp 0x675c                 ; exit(1)  (reached with CX==0 after the arena build)
655c ... rebuild the PSP tail with "C:WIN100.BIN" (AH=19h for the drive) -> 0x658a
658b mov %cs:0x10,%es           ; heap prep: ES = PSP ...
```

There is **no relocation in this path**: the entry stores the PSP in `cs:0x10`, derives `instance` from
`SS:SP`, switches to its own stack and goes straight to the heap prep. Combining that with the probes
(the entry `CS` and the arena-builder `CS` are both `0x74B9`, i.e. the copy that runs is the high one)
means the image that the builder sees high up is a copy created **before** the entry point executes —
so the remaining question is on the loader side: which block `WIN.COM`'s `EXEC` actually gives
`WIN100.BIN`, and what `PSP+2` (top of memory) and the child's initial `CS` are in each case. That is
the measurement the next round starts from, and it is the last structural unknown between our run
(strip = 27 paragraphs, `GlobalAlloc` fails, `AH=4C AL=1`) and the reference run (strip spanning the
whole lower memory, `GlobalAlloc` returns `0x0FCD`).

## The reference geometry, measured at the kernel's entry point

A probe stub was patched into the window: `CS:64E5h` (`2E 8C 06 10 00`, the first
instruction of the NE entry) is redirected with `E9` to the zero cave at `CS:5AE5h`, which
records `CS`, `SS`, `SP` and the `ES` the program was entered with into the BIOS
inter-application area at linear `04F0h`, replays the original instruction and jumps back to
`CS:64EAh`.  Run on the reference machine (real MS-DOS 5.00, `REF_HD` = the working tree),
every 640 KB dump taken 2..25 s after `win` shows the same values:

```
count=0001  CS=74B9  SS=7480  SP=0200  ES(child PSP)=0FBA
      -> instance = SS + (SP>>4) = 74A0      load = ES + 0x10 = 0FCA
```

That settles the question the previous rounds could not: the kernel is entered **once**, and
on the reference machine it is already at the top of memory at its very first instruction —
`SS = 7480h`, i.e. the image sits flush against the top (`7480h + 2B40h = 9FC0h`) — while the
PSP that the program inherits is still the **low** `0FBAh`.  The KERNSTUB then sets
`SS:SP = 7480h:0200h`, so `instance = 74A0h`, and the arena `CS:72D1h` builds spans
`0FCC..749E` — tens of thousands of paragraphs, which is why the reference kernel's first
`GlobalAlloc` (30 paragraphs) succeeds and its module database lands at `0FCDh`.

A single DOS `EXEC` in our emulator cannot produce that geometry (the image goes right after
the PSP), so the emulator grew an opt-in switch for the experiment: `g_exec_image_high`
(`src/emu/emu.c`, host knob `UEFIDOS_EXEC_HIGH_IMAGE=1`), which loads an EXE image at
`0x9FC0 - image_paragraphs` and leaves the PSP at the bottom of the block — exactly the
reference layout.

**Result of the experiment (big step forward).** With the switch on, the same `WIN` run goes
from 129 DOS calls to **250**, and the failure moves:

| | image right after the PSP (today) | image flush at the top (`EXECHIGH`) |
| --- | --- | --- |
| module database alloc | fails, returns handle 1 | **succeeds** |
| `INT 21h AH=3Fh` reads | none at all | `AH=3F BX=0005 CX=FFFF` into `ES:DI=9F04` |
| graphics mode set by the kernel | never | `INT 10h AH=00 AX=0006` from the kernel's own code |
| how the run ends | `AH=4Ch AL=1` right after the splash | `Divide overflow in 16-bit program` at `CS:IP=0DBD:90B4` |

So `CS:212Bh` now hands out a real segment, the kernel starts loading modules from
`WIN100.OVL` and even programmes the video mode — and then executes into a divide fault with
nonsense registers (`AX=BX=FFFF, CX=867C, DX=E24C, DS=09EC, ES=E24C` at `CS:0DBD`), which is
the signature of running data rather than code.  The next thing to look at is that fault
(the `[div]` line the host build now prints gives its address).

The switch is **off by default** — it is a deliberate deviation from the DOS load convention
(`PSP+0x10` is what programs read as their own segment), so it has to become a documented
compatibility option rather than the default, once the divide fault is understood.

### Where the divide fault comes from

The host build can now dump the last 4096 executed instructions at the fault
(`UEFIDOS_TRACE_DIV=1` writes `build/div_ring.txt`) and print where an EXE image
landed (`UEFIDOS_EXEC_HIGH_IMAGE=1` prints `[exe] psp=... load=... paras=...`).
With the switch on, the placement is exactly the reference one:

```
[exe] psp=0D8C load=748B paras=2B35 cs=748B ss=7496 env=0B00
```

`0x748B + 0x2B35 = 0x9FC0` — the image is flush against the top of memory, the PSP
stays at `0D8Ch`, so the arena the kernel builds spans `0D9Eh .. 74AAh`.

The ring at the fault shows the kernel already running **far away from every one of
those addresses**:

```
0DBD:0025 ... SS=6500  00 05 9F FF
0DBD:0027 ...          9F FF FF 88
0DBD:0028 ...          FF FF 88 00
...
0DBD:90B1 ... SS=AA00  F0 D4 00 86       <- divide traps somewhere in here
```

From `CS:0DBD` it walks monotonically up through zeroed memory (`00 86 E0 00`,
`F0 46 00 86` — `add %al,0xE0(%bp)` / `std` style byte pairs that are just whatever the
uninitialised block contained) for 4096+ instructions until a `DIV` with a zero divisor
lands. `CS:0DBDh` is the child's own block (`PSP = 0D8Ch`) but *below* the relocated
image, i.e. memory the kernel never wrote — so something computed a code pointer into
the empty middle of its arena and jumped there. That pointer almost certainly comes
from the module database, which is now built out of that same empty region.

So the remaining defect is concrete: either the module loader writes the module image
somewhere other than where the database says it is, or a DOS service returns a value
the loader turns into `0DBDh`. The next measurement is the module load itself — the
`AH=3Fh` read into `ES:DI=9F04h` seen in the trace, and the segment values the
database records (`[DB+0x08]`, `[DB+0x0E]`, and the per-record `+0x0E`).

## WIN.COM's own memory sizing, decoded (and the contradiction it exposes)

`WIN.COM` (4,867 bytes) was disassembled end to end, because the remaining hope was that it
places the kernel high on the reference machine (which would explain why the reference kernel
runs at the top of memory with a low PSP). It does not.

The wrapper's whole decision table, with `cs:0x103` = the word at file offset 0x103 = `0x3500`:

```
2c1  start: call 0x74a ; call 0x6e3        ; memory sizing, then ...
6e3  add $0x89f,%ax ; shr $4,%ax ; bx=ax   ; needed = (size+0x89F)>>4 paragraphs
6ec  push ss / pop es
6ee  mov ah,4Ah / int 21h                  ; shrink itself to that size
6f2  bx=0FFFFh ; mov ah,48h / int 21h      ; largest free block (returns error 8 + BX)
6f9  cmp %cs:0x103,%bx                     ; >= 0x3500 paragraphs (~216 KB)?
6fe  jae 0x709                             ; yes -> continue
700  call 0x745 ; call 0x3de ; jmp 0x3bf   ; no  -> plain EXEC, then exit
709  cmpw $0x2120,%cs:0x81                 ; command tail starts with " !" ?
710  jne 0x744                             ; no  -> just `ret` (no allocation at all)
712  ...                                   ; yes -> the scratch-exchange path:
740  mov ah,48h / int 21h                  ;     allocate the remainder
2d7  call 0x6a6                            ; build "C:\WIN100.BIN" at cs:0x206
2e5  call 0x41a                            ; build the PSP tail: 'XW' at 0xFE, count, path
2ea  call 0x745                            ; EXEC it (AX=4B00h at 0x58f)
31a  movb $1,0x269                         ; second-pass flag
     cmpb $0,0x281 / jne 0x329             ; scratch path taken?
     jmp 0x3bf                             ; else: delete \xchg.$$$, AH=4Dh, exit
```

So for a plain `win` — which is what both machines run — `WIN.COM` measures memory, passes
the 0x3500 test, finds the tail does **not** start with `' !'`, and falls straight through to
`mov $0x4B00,%ax / int 21h` with the interposed tail `00 0D 0D "C:WIN100.BIN"` and `'XW'` at
`PSP:0FEh`. Nothing in that path allocates a high block, copies the image, or touches the load
segment. The high/scratch machinery is gated behind the `' !'` invocation, which ordinary
`win` does not produce.

Measured on our side with the new `UEFIDOS_TRACE_MEM=1` knob (which dumps the MCB chain), the
sizing sequence is DOS-identical: after `AH=4Ah` the arena reads

```
0CFF: M owner=0D00 size=008B   data 0D00..0D8A   <- WIN.COM's own shrunken block (PSP 0D00)
0D8B: Z owner=0000 size=9233   data 0D8C..9FBE   <- one free block to the end of the arena
```

`0x9233` paragraphs >= `0x3500`, so `jae` is taken exactly as on real DOS, the `' !'` test fails
exactly as on real DOS, and the child is EXECed with `PSP = 0D8Ch`, `load = 0D9Ch`,
`instance = 0DBCh` — the low geometry the whole analysis has been about.

**The contradiction, stated exactly.** Two reference measurements cannot both be true of the
first instance:

* the kernel's builder receives `load = PSP+0x10 = 0x0FCA` (probe 10), i.e. a **low** PSP
  (`0x0FBA`, the same PSP that owns the big `Z` block in the reference MCB walk), and
* the kernel's NE entry and its arena builder both execute at `CS = 0x74B9`
  (probe 11), i.e. the image sits at `0x7480`, flush against the top of memory.

A single DOS `EXEC` cannot produce both: the child would execute at `load+0x39 = 0x1003`.
The only ways to reconcile them are that the kernel **relocates itself and re-enters its own
NE entry point** (`CS:64E5`) after some earlier stage, or that the probes caught a *second*
instance at the top while the first one was the low one that fails. Both remain unproven; the
first would have to happen before `CS:212Bh` for the arena to come out right, and every path
between `CS:64E5h` and `CS:212Bh` has now been decoded and contains no copy and no `AH=48h`.

That is the single open question left, and it is now narrow enough to attack directly: find
the code that re-enters `CS:64E5h` (or the DOS call sequence that produces a high `PSP+0x10`
while the image is high), and everything else in the startup is already accounted for.

### Follow-up: what the `' !'` invocation actually does, and WIN.COM's embedded LOGO module

Driving WIN.COM with a command tail that starts with `' !'` (`WIN !`) satisfies
`cmpw $0x2120,%cs:0x81` and reaches the code at `CS:712h..742h`. Traced on our side
(104 DOS calls versus 89 for plain `win`):

```
 1  AH=4Ah BX=0089  -> ok            ; shrink itself
 2  AH=48h BX=FFFF  -> error 8       ; largest free block = 9233h
 3  AH=48h BX=5D35  -> ok            ; reserve (max - 3500h) paragraphs = 381 KB
 4  AH=30h ...                       ; then straight to
10  AH=4Bh  "C:\WIN100.BIN"          ; ... the ordinary EXEC
```

So the `' !'` path is a **memory reservation**, not a high load: it parks `max-0x3500`
paragraphs so that the child's block is smaller, and the child is still EXECed at the
normal `PSP+0x10`. The kernel then starts (AH=52h SFT, AH=5Dh SDA, AH=34h all present in
the trace) and exits `AH=4Ch AL=1` exactly as before. Note also that no `INT 10h` mode set
happens in this run, so no splash is drawn — the `' !'` route is a different display path.

While reading the loader it turned out that WIN.COM is itself a stub: the call at `CS:745h`
(and `CS:74Ah`) does

```
74a: mov $4,%di / jmp 757      ; 745: mov $7,%di
757: push ds ; si = cs ; ax = (0x89F)>>4 ; si += ax ; ds = si
     cmpw $0x4F4C,(%si) ; cmpw $0x4F47,0x2(%si)   ; "LOGO"
     push cs / push 77E / push ds / push di / lret
77e: pop ds ; ret
```

i.e. it checks for the signature `"LOGO"` at `CS+0x89` paragraphs and far-jumps to entry 4
or 7 of that embedded module, returning to `CS:77Eh`. The signature is really there, at
**file offset 1936 = 0x790** (exactly `CS+0x890`):

```
0x790: 4C 4F 47 4F            "LOGO"
0x794: E9 C0 00               jmp +0C0h          <- entry 4 (used when the tail is empty)
0x797: 33 C0                  xor %ax,%ax        <- entry 7 (used by the normal path)
0x799: 8E C0                  mov %ax,%es
0x79B: A0 19 00               mov 0x19,%al
0x79E: 26 A2 10 04            mov %al,%es:0x410
0x7A2: A0 18 00               mov 0x18,%al
0x7A5: CD 10                  int $0x10          ; set the video mode from the module's data
0x7A7: CB                     lret
```

So entry 7 (`CS:745h`) is a *video mode* request, not a loader: it issues `INT 10h` with
the mode byte stored in the LOGO module, which is why the plain path leaves the mode set to
the kernel itself and the traced run shows no `INT 10h` at all when the mode byte means
text. Entry 4 (`jmp +0C0h`) is the empty-tail initialisation route.

None of this places the image high, so the contradiction above stands unchanged: on the
reference machine the kernel executes at `CS=74B9h` while the PSP that the builder is told
about is still `0FBAh`, and no code in WIN.COM or in the kernel up to `CS:212Bh` produces
that. The next experiment has to observe the reference machine **at the NE entry**
(`CS:64E5h`), recording `CS`, `SS:SP`, `ES` (the child PSP) and a sequence counter, so that
"low instance first, then a high copy" and "only ever a high instance entered in-process"
can be told apart in one run.

### Negative result: a big strip alone is not enough

To test whether the reference geometry is the whole story, the arena builder was nudged so that the
owner-0 block spans the whole lower memory (patch at `CS:737E`: `sub %di,%ax ; dec %ax` ->
`mov $0x9FBE,%ax`, so the strip becomes `load+2 .. 0x9FBE` instead of 27 paragraphs). The run still
ends with `AH=4C AL=1` after exactly the same 77 DOS calls, so a large allocatable block by itself
does not unlock the startup: the block's own links (`next`, `self`, the `+0xA` free-list pointer) and
the heap header that `CS:73AB` installs have to be mutually consistent as well. The reference run's
geometry is therefore necessary but not sufficient, and reproducing it faithfully means reproducing
`CS:72D1` + `CS:73AB` *together* with the image actually sitting where `instance` claims it is.

Status of the whole Windows 1.01 objective after these rounds, stated plainly: the kernel still exits
with `AH=4C AL=1` under UEFI-DOS right after drawing the MICROSOFT splash, because its first
`GlobalAlloc` (30 paragraphs for the module database) fails against the 27-paragraph strip that its
own KERNSTUB geometry produces, and the failure path frees the block and returns the bogus handle 1,
which the caller installs as a segment. On real MS-DOS 5 the same call succeeds because the kernel is
running from a copy at the top of memory with its PSP (and hence `load`) still low, so the strip spans
tens of thousands of paragraphs. Everything else about the two runs — DOS version, module name length,
the request size, the arena builder arguments except that one pair, the walk's return value — is
identical and measured.

## Windows 1.01: what the kernel asks DOS for

`WIN.COM` is a small launcher: it saves `INT 21h`, checks the DOS version, works
out how much memory it has and `EXEC`s `WIN100.BIN` (177 488 bytes, MZ with
`e_cparhdr=0x20`, `e_ss=0x0B`, `e_sp=0x80`).  `WIN100.BIN` is the real-mode
kernel, and before it loads anything it validates the DOS internals it intends
to swap per task.  That validation is where it used to die, and every step of it
needed a structure UEFI-DOS had not published yet.

Disassembly anchor: for `WIN100.BIN`, `CS:0000` is file offset `0x590`.  That is
proved twice over — the string `"Incorrect DOS version"`, which the kernel
prints with `CS:6E7Ch` in DX, sits at file offset `0x740Ch`, and the `INT 22h`
stub the kernel installs at `CS:6E95h` matches file `0x7425h`.  The
"grab the DOS internals" routine spans `CS:6FF1h..72D0h`:

| kernel code | what it needs from DOS |
| --- | --- |
| `CS:7004h..7010h` | `AH=30h` must report a **2.x or 3.x** major version (`AL >= 2 && AL < 4`), so `SETVER WIN.COM 3.30` plus `SETVER WIN100.BIN 3.30` is required while UEFI-DOS reports 4.00 |
| `CS:7034h..704Ch` | `AH=52h` list of lists: `+4` must be a **dword far pointer** to the SFT chain, which the kernel walks by following each block's first dword until the first word reads `FFFFh` |
| `CS:7054h..708Fh` | `AH=25h`/`AH=35h` on `INT 22h`, then it **reads the vector back** through the slot it expects (`[CS:002Ah]` = `0x88`) |
| `CS:70AEh..70E4h` | `AH=5D06h` swappable data area: `+0Ch` current DTA, `+10h` current PSP, `+16h` current drive, `+17h` extended break flag |
| `CS:716Eh..7176h` | `AH=34h` pointer to the InDOS byte |
| `CS:727Bh..72A8h` | compares `SDA+10h` with its own PSP, `SDA+0` (critical error flag) with 0, and `SDA+16h` with the drive `AH=19h` reports |

Everything below was added to UEFI-DOS for that (`src/emu/int21.c`):

* `sft_build()` — one SFT block at `MAGIC_SEG:DOS_SFT_OFF` (`0xC800`) whose
  first dword is `FFFFh:0000h`, entry count at `+4`, then 59-byte entries
  (`+00` next entry, `+04` handle count, `+06` open mode, `+08` attribute,
  `+09` device info word, `+0B` starting cluster, `+0D` time, `+0F` date,
  `+11` position, `+2E` 8.3 name).  `AH=52h` publishes it at `+4` of the list of
  lists.  Windows keeps its private `INT 22h` inside the unused terminator
  entry, exactly as it does on real DOS, so that block has to stay writable RAM.
* `sda_build()` — swappable data area at `MAGIC_SEG:DOS_SDA_OFF` (`0xDC00`)
  following the documented DOS 3.10-3.30/4.x layout.  `AH=5D06h` returns
  `DS:SI`, `CX=0x100`, `DX=0x20`; `AH=5D0Bh` returns the DOS 4.0 style list of
  areas; `AH=1Ah` mirrors a new DTA into `SDA+0Ch`.
* `AH=34h` returns `ES:BX = MAGIC_SEG:(DOS_SDA_OFF+1)`, the InDOS byte.
* `AH=50h` sets the current PSP (it used to fall through to "success, do
  nothing"), `AH=51h` reads it; `g_dos.psp_seg` and the emulator copy move
  together and `load_com_at`/`load_exe_at` fill `g_dos.psp_seg` for the child.
* `dos_jft_sync()` — the job file table at `PSP:18h`: each slot holds the SFT
  index of the open handle (`0FFh` when free), refreshed on every `INT 21h` and
  right after each open, create and close.
* All of it writes by **linear address** (`mag_wb`/`mag_ww`/`mag_wd`/`psp_wb`)
  because `INT 21h` can be reflected from a DPMI client, where
  `emu_wb(e, MAGIC_SEG, ...)` would treat `0F000h` as a selector and latch a
  protection fault.  That mistake cost `DPMITEST` its 32-bit half until the
  regression suite caught it.

Current status: `WIN100.BIN` now walks the whole validation chain (no more
"Incorrect DOS version"), reads `WIN100.OVL`, sets the PSP to its own segment,
closes every handle and exits with code 1 — silently, with nothing painted and
no driver opened.  The last DOS call before the exit is `AH=50h`; the decision is
taken inside the instance walk at `CS:667Ah -> 0E71h`, which returns 0, and
`CS:6681h` is the `jmp 0x675Ch` exit path.  The next thing to work out is what
that instance walk expects (`ES:1Ch` count, `ES:22h` table) and whether the
kernel gives up because it never loaded a module.

Reproducing — quickest path, double-click `start_win1x.bat` (it auto-detects the
media / installed tree, writes the `SETVER` + `WIN` AUTOEXEC.BAT, drops the UEFI
loaders into the image and boots QEMU).  Or hand-run the same steps:

```powershell
python tools/fat_extract.py extract "<disk>.IMG" F:\1231\_tmp\win\w101
python F:\1231\_tmp\win\mk_w101run.py          # hand-built C:\WINDOWS (see below)
powershell -NoProfile -ExecutionPolicy Bypass -File run_win1x.ps1 -Installed F:\1231\_tmp\win\w101run
build\hosttest.exe --shell build\w101run.img "SETVER WIN.COM 3.30" "SETVER WIN100.BIN 3.30" "CD \WINDOWS" "WIN"
```

`run_win1x.ps1` looks for `-Source` (win1x-src, or a folder dragged onto the
.bat), then for an installed tree (`win1x-src\installed`, else the scratch
`_tmp\win\w101run`).  `UEFIDOS_WIN1X_SRC` / `UEFIDOS_WIN1X_INSTALLED` override
both.  The image it builds is `build\win1x.img`, and the ISO-free boot is the
firmware's own `EFI\BOOT` path — the tree gets the freshly built
`BOOTX64.EFI`/`BOOTIA32.EFI` injected because an installed `C:\WINDOWS` tree does
not carry them.

`SETUP` copies the startup files and the fonts but skips `WIN.CNF` and every
driver, so the image is laid out by hand: `WIN.COM`, `WIN100.BIN`,
`WIN100.OVL` and `WIN.INI` from the install; `MSDOS.EXE`, `WIN.CNF`,
`SYSTEM.DRV`, `CGA.DRV`, `KEYBUS.DRV`, `NOMOUSE.DRV`, `MOUSE.DRV`, `COMM.DRV`,
`EPSON.DRV`, `SPOOLER.EXE`, `WINOLDAP.MOD`, `CGA.GRB`, `CGA.LGO` and the font
files from the media.

## Reference run: Windows 1.01 on real MS-DOS 5.00 (and where UEFI-DOS still diverges)

To tell "our DOS is wrong" apart from "the installed tree is wrong", the same
files were booted under a real MS-DOS 5.00 in QEMU, with the tree exposed as a
hard disk by QEMU's `vvfat` driver:

    python _tmp\win\ref_dos5_hd.py 22 "c:;win" 25

(`-fda build\dos5boot.img -hda fat:rw:<dir>`; the tree directory must contain
the *whole* media set plus the installed runtime files, i.e. 153 files.)

**Result: Windows 1.01 runs.** `C:\> win` paints the MS-DOS Executive window
with its `File View Special` menu bar, the drive/document panel and the
directory listing, in CGA graphics.  Two things follow from that:

* the media, `WIN100.BIN`/`WIN100.OVL` (both produced by SETUP) and the whole
  file set are fine — the black screen seen earlier came from an *incomplete*
  tree (a `C:\WINDOWS` holding only the 24 files SETUP copied), not from bad
  binaries;
* UEFI-DOS is what diverges: on the very same input it never reaches `INT 10h`.

### Bug fixed: the EXEC command tail carried a stray CR (INT 21h AH=4Bh)

`INT 21h AH=4Bh` reads the count-prefixed command line from the parameter
block.  That string **ends with CR (0Dh)**, and the old handler copied the CR
through into the child's argument string, so `build_psp()` wrote the child's
tail as `" \r\r"` instead of `" \r"`.  Real-mode Windows 1.x derives the name of
its overlay from that tail — it rewrites the last three characters to `OVL` and
opens the result — so the stray CR made it open the wrong file, fall into the
"try the next name" path (`incb %es:(%si)` at `CS:661Dh` bumps a byte of the
name) and carry on with a garbage module segment.

`src/emu/int21.c` (case 0x4B) now stops at CR/NUL:

    u8 len = 0;
    for (u16 i = 0; i < n; i++) {
        u8 c = emu_rb(e, seg, (u16)(cmd_off + 1 + i));
        if (c == '\r' || c == 0) break;
        args[len++] = (char)c;
    }
    args[len] = 0;

Verified with the host probe `UEFIDOS_TRACE_PSP=1` (new, see the harness table):
the child PSP tail went from `len=3 " \r\r"` to `len=1 "\r"`, and the first open
in `WIN100.BIN`'s startup went from `AX=FFFFh` (failure, retry path) to
`AX=0005h` (handle 5, straight through `CS:6635h`).

### What still stops it inside UEFI-DOS

With the tail fixed, `WIN100.BIN` gets one step further and then aborts inside
its own memory setup — no DOS call is involved, so nothing in the trace looks
wrong:

1. `CS:65ACh` calls `73ABh`, which calls `72D1h`; that routine **rebuilds the
   MCB chain itself** from `(load_seg=2010h, instance=2030h, top=0A000h)` and
   returns the heap anchor segment, stored at `CS:0002h` (`= 9FE1h` in our run).
2. The anchor is fine, but `73ABh` sizes the first free heap block from
   `instance+10h`, and in our run `[2030h:0010h] = 0200h`, i.e. 512 bytes ⇒
   `((0x200+0Fh)>>4 - 3) & ~3 - 0x20` gives a **428-byte** heap.
3. The kernel's first `GlobalAlloc` asks for `1BCh` (444 bytes) — larger than
   428 — so `53 89h` finds no block, `54 FAh` returns 0, and `98 Ah` returns 0.
4. The loader's failure path (`CS:216Bh`: `xor ax,ax; inc ax`) then returns
   **1**, which the caller accepts as a segment (`CS:6649h` only rejects 0), so
   `ES` becomes `0001h` and the module walk at `0E71h` sees `es:001Ch = 0` and
   fails ⇒ `CS:675Ch` ⇒ `exit(1)`.

So the remaining question is precise: **what should `[instance+10h]` be?** On
real DOS the same instruction sequence ends up with a multi-hundred-kilobyte
arena (the reference dump of the low 640 KB shows dozens of MCBs owned by
Windows PSPs, i.e. Windows allocating its segments through `INT 21h AH=48h`;
our run makes *no* `AH=48h` call at all).  `AH=48h BX=FFFFh` answers correctly
here (`BX=9275h`), so the free-block reporting is not the difference — the
value is computed inside the kernel from its own instance header, which means
the divergence is either the address/size of the block our EXEC hands the child
(`emu_exec_program()` uses a fixed `PSP = 2000h + 1000h*depth` instead of the
first free block above the parent) or an instruction the kernel uses while
building that header.

New host probes used for this (both `#ifdef UEFIDOS_HOST`, env-gated):
`UEFIDOS_TRACE_PSP=1` prints each PSP's command tail plus the 16 bytes after it;
`UEFIDOS_TRACE_EXEC=1` prints every `INT 21h AH=4Bh` (path, env seg, command-line
far pointer, first bytes, caller PSP, caller DS) and every failing `AH=48h`
(requested and largest-free paragraphs).

### Also changed: the EXEC'd child gets the first free block above its caller

`emu_exec_program()` used to put every child at the fixed address
`PSP = 2000h + 1000h*depth`.  Real DOS hands the child the first free block
above the caller (that is why `WIN.COM` shrinks its own block with
`INT 21h AH=4Ah BX=0089h` before it EXECs `WIN100.BIN`), so the child PSP is now
`caller_psp + caller_block_paragraphs + 1`, rounded up to even, as long as the
image still fits below `A000h`; otherwise the old fixed address is used.

With this, `WIN.COM`'s child PSP moved from `2000h` to `0D8Ah` — exactly the
address DOS would pick, and the "bytes after the tail" the probe prints now come
from the program's own data instead of the space Windows had just zeroed.  It
did **not** by itself unblock the kernel (see the section above: the heap is
still sized from the same image word), but the arena layout a program sees now
matches a real DOS, and all 30 regression checks stay green.

## Reference dump analysis: what the real MS-DOS 5 run does that we do not

Method: boot real MS-DOS 5.00 with the Windows 1.01 tree as a `vvfat` hard disk,
type `c:` and `win`, and `pmemsave 0 655360` five times at one-second intervals
(`_tmp/win/ref_memdump2.py`, analysis in `_tmp/win/an_mem*.py`).  UEFI-DOS is
dumped with the new host knob `UEFIDOS_DUMP_MEM=<file>`, which writes the low
640 KB as `emu_run()` returns, i.e. exactly at the moment the program stops.

Facts established from the real dump (all reproducible):

| item | real MS-DOS 5.00 | UEFI-DOS |
| --- | --- | --- |
| `WIN100.BIN` load segment | `0FB2h` (CS base linear `0FEB0h`) | `0D10h` |
| PSP top-of-memory (`PSP+2`) | `9FC0h` (DOS 5 keeps 64 paragraphs) | `9FC0h` (since `DOS_MEM_TOP`) |
| first `mov ss` in the stub | `SS=load_seg, SP=0200h` | same |
| kernel's arena MCB signature | not at `load_seg:0` | `'M'` at `0D10h:0` |
| kernel's own "Z" block | not at `9FFEh` | `'Z'` at `9FFEh` |
| kernel's `CS:[6498]` (instance) | `749Fh` | `0D30h` = `load+20h` |
| `[instance+10h]` (module heap) | `F88Bh` (a large word) | `0200h` (`ne_heap` of the image) |
| module heap placed at | top of conventional memory | `9FE1h` (same place) |
| heap bytes available / wanted | enough / `1BCh` | `428` / `444` |

The chain that stops the kernel in UEFI-DOS (every step from
`UEFIDOS_TRACE_WINDOW`):

1. `CS:6506h..650Eh` computes the instance as `SS + (SP>>4)` and stores it in
   `CS:[6498h]`.  Both runs arrive here with `SS = load_seg`, `SP = 0200h`, so
   the instance is `load+20h` — which is **inside the loaded image**.
2. `CS:6590h..65ACh` calls the arena builder `CS:73ABh -> CS:72D1h` with
   (top=`A000h`, load_seg, instance, `ES:[instance+10h]`).  The last value is
   the module's heap size: `0200h` from the image, because in our run the
   instance points at the image's own `NE` header (`image+200h`).
3. `CS:72D1h` builds the kernel's private MCB chain and puts the module heap at
   the top of conventional memory (`9FE1h`, 464 bytes derived from `0200h`),
   leaving `428` usable bytes.
4. `CS:6642h -> CS:2085h` wants `1BCh` = 444 bytes for the first `GlobalAlloc`
   of the module database.  428 < 444 by 16 bytes, so `CS:212Bh -> 98Ah ->
   54FAh` returns 0, `CS:216Bh` turns that into `AX=1`, the caller only rejects
   zero, `ES` becomes `0001h`, the module walk `CS:0E71h` finds `es:001Ch = 0`
   and `CS:675Ch` calls the C runtime `exit(1)` — no `INT 10h` ever happens.

In the real run the instance is `749Fh`, a segment that is **not** inside the
loaded image: a relocated copy of the image lives at `7480h` (its first bytes
are the image's first bytes) and `7480h + 2B40h = 9FC0h` is exactly the top of
memory, i.e. the copy is placed flush against the top.  `SS` is `747Fh`, one
paragraph below that copy, so `SS + (SP>>4) = 749Fh` — the instance points into
free/relocated memory, and the word at `+10h` (`F88Bh`) is large, so the first
allocation succeeds.  In other words: **the kernel relocates itself before it
sizes its heap, and in our run that relocation does not happen.**

The relocation is not an `INT 21h AH=48h/4Ah` call — the code image contains no
`B4 48 CD 21` / `B4 4A CD 21` sequence at all.  The stub at `load_seg:0` that
runs before the far jump only sets `SS:SP = load:0200h`, scans for the `NE`
signature at `image+200h` and returns through `load:0080h`.  So the relocation
lives in the `CS` image and is skipped because of something it reads — the
remaining candidates are `PSP+2` (`9FC0h` vs `A000h`, the one value that is
known to differ) or a value derived from the DOS data area.

Next step: make the reported top-of-memory `9FC0h` and, if that alone does not
move the instance, trace the `CS` window `0x0000..0x64E5` with
`UEFIDOS_TRACE_WINDOW=0D49:0000-64E5` (a large but bounded trace) to find the
branch that decides whether to relocate.

## Startup path comparison and three targeted probes

Top-of-memory was the first suspect and is now matched (`PSP+2 = 9FC0h` in both
runs).  It changed nothing, so this round went after the exact divergence with
better references:

### The entry stub is identical on both DOSes

Disassembling `WIN100.BIN` at file `0x200..0x590` (that is `load_seg:0`, while
the `CS` code segment starts `0x390` bytes later at `load_seg+39h`) gives:

```
0000: push cs / pop ds                 ; DS = CS = load_seg
0002: mov si,0x130 / add si,0x1ff / and si,0xfe00    ; si = 0200h
000D: cmp word [si],0x454e             ; 'NE' at image+200h
0013: mov ax,ds / cli / mov ss,ax / mov sp,si / sti  ; SS = load_seg, SP = 0200h
```

So `SS:SP = load_seg:0200h` on **both** systems, and the instance formula
`CS:6506h: mov ax,ss / add ax,sp>>4` therefore yields `load+20h` on both — which
means the real run cannot have been at `CS:6506h` with the stub's stack either.
It got there after switching stacks, which is exactly the step we skip.

### Real run reaches `CS:670Fh` first; ours jumps straight to `CS:64E5h`

`-d exec -dfilter` (see below) over the real run shows the order
`670Fh → 6713h → 6745h → 64B4h → 64BBh (lcall *CS:006Eh) → 64C6h → 64CAh`.
`CS:670Fh` is the routine that

* saves the current `SS` into `CS:0018h` and `CS:0016h`,
* installs `INT 3Fh` (`CS:1369h`, old vector saved in `CS:0086h/0088h`),
* and then gates on the instance: `CS:673Dh: mov es,CS:[6498h] ; cmp word es:000Ah,0`
  — **non-zero exits with `mov ax,4C01h / int 21h`**, zero continues through
  `CS:6745h: mov ax,64B4h / push ax / jmp 69E8h`.

UEFI-DOS never executes `670Fh` at all: a window trace on `6730h-6765h` shows
only the *other* exit (`CS:675Ch: mov al,1 / push / call 38DDh`, i.e. the MS C
runtime `exit(1)`), reached from `CS:6681h`.  Our kernel reaches the
`CS:64E5h` block directly through a `ret` from `CS:63ADh`, i.e. before the
relocation/stack switch that the real run performs first.

### Probe 1 — enlarge `ne_heap` (scratch image, not shipped)

`WIN100.BIN` file `0x410` is the `NE` header's heap field (`0200h`).  Raising it
to `4000h` moved the run from 53 to **77** `INT 21h` calls and let it get past
the first allocation in some paths, but it still ended in `AH=4Ch AL=1`.

### Probe 2 — make the instance read the `NE` signature (the decisive one)

If the stack segment is one paragraph below the image, `SS + (SP>>4)` computes
`load+1Fh`, so `[instance+10h]` lands exactly on the `NE` signature
(`454Eh` = 17742) instead of `ne_heap`.  Done by patching the stub's `cli`
(file `0x215`) into `dec ax`:

```
instance  = 0D2Fh  (was 0D30h)
heap word = 454Eh  -> 17712 bytes
heap area = 9B6Bh .. 9FBE0h  (0x9FC0h - 0x9B6Bh = 455h paragraphs, verified in a
           memory dump: the initialiser at CS:53B6h writes 1143 free-list slots)
```

Result: **the first `GlobalAlloc(0x1BCh)` still returns 0** (`CS:212Eh: or ax,ax /
je 2165h`), and the run still ends with `AH=4Ch AL=1`.  So the heap *size* is not
the blocker: the kernel is handed 17 KB of free heap and its own allocator
(`CS:212Bh -> 98Ah -> 61EEh -> 54FAh -> 5389h` search) still finds nothing.

The three DOS-version branches were also tried through `SETVER` (major 2 ->
`CS:7677h`, major 3 minor<10 -> `CS:76B3h`, 3.1+ -> `AH=5D06h` SDA): all three
end in `AH=4Ch AL=1` (79 / 79 / 77 INT calls respectively).

### Host knob added: `UEFIDOS_EXEC_HIGH=1`

Places an `EXEC`'d child flush against the top of memory
(`psp = DOS_MEM_TOP - image_paras - 0x20`, the layout the real kernel ends up
running in).  Behaviour was bit-for-bit unchanged (77 INT calls, same exit), so
the kernel does not depend on where DOS put it — it does its own placement.

### Tooling notes from this round

* QEMU's gdb stub is usable in principle (`-gdb tcp::1234`, standard RSP), but a
  hand-written client that interrupts the target leaves the vCPU frozen while
  the "continue" packet is outstanding, and the run then looks like "Windows
  never started".  Treat `-d exec -dfilter` + `pmemsave` as the reliable path.
* `-d exec -dfilter 0x16300+0x300` prints translated-block starts with
  `[cs_base/linear_rip]`, which is enough to prove *whether* a kernel offset was
  executed; it cannot tell which program owns a linear address during boot, so
  never read early entries as "the kernel did this".
* `-d int` only logs hardware interrupts (no `INT 21h`), so it cannot replace the
  UEFI-DOS `UEFIDOS_TRACE_INTS` trace.

### Where the next attempt should look

The failure is inside the kernel's own heap after a successful arena build:
trace `CS:5389h` (the free-list search) on the Probe-2 image and compare the
list head it reads against what `CS:72D1h`/`CS:73ABh` wrote, plus the heap
anchor cell `CS:0002h`.  The arena the kernel hand-writes in our run is
`'M' owner=FFFFh size=0100h` at `0D10h:0`, another `'M'` at `0D12h:0` and
`'Z' owner=FFFFh size=0001h` at `9FBEh:0` — note that `9FBEh` is *not*
`9FFEh`, so the kernel's own `'Z'` block ends 32 paragraphs below the reported
top of memory, which is one structural difference from the real run worth
checking against the search's block walk.


## Windows 1.01 renders its splash screen (post-1.1.0)

Status: **`WIN` switches to CGA 640x200 and draws the "MICROSOFT" logo**, then the
kernel still exits with code 1.  Before the two fixes below it never reached a
single `INT 10h`.

### Bug 1 — EXEC must copy the whole 128-byte command tail

`INT 21h AH=4Bh` used to copy only the count-prefixed string and to stop at the
first CR (`src/emu/int21.c`, case `0x4B`).  Real DOS copies the caller's entire
`PSP:0080h..00FFh` tail buffer into the child PSP, and pre-3.0 software hides
data there: `WIN.COM` runs `mov word ptr [00FEh],'XW'` (`a3 fe 00`, file offset
`0x321`) before it EXECs `WIN100.BIN`, and the kernel checks that word at
`CS:653Eh`:

```
653E: mov ax,es:[0xFE]       ; ES = own PSP
6542: cmp ax,0x5758 ('XW') ; je 0x6551   -> mark "started by WIN.COM", skip the
6547: cmp ax,0x5747 ('GW') ; jne 0x655C     command-line rebuild at 0x655C
```

Without the marker the kernel rebuilt its own command line, and every later step
worked from that longer name.  `emu_exec_program_ex()` now takes the caller's
raw tail (`build_psp_ex(..., const u8 *tail128)`), so the 128 bytes go across
verbatim.

### Bug 2 — the tail count byte excludes the terminating CR

DOS puts the character count at `PSP:0080h` **without** the trailing CR, so a
bare command line is `count=0` with the CR at `0081h`; UEFI-DOS wrote `count=1`
(the CR counted).  `WIN.COM` appends the overlay path at `0081h+count` and never
updates the count:

```
WIN.COM 0x43E: mov di,0x80
        0x443: mov al,[di]        ; existing count
        0x445: add al,cl          ; + 13 (path length)
        0x44D: jle 0x451          ; clamp to keep count+13 <= 126
        0x453: mov al,[di]
        0x455: inc di
        0x456: add di,ax          ; <-- append point = 0081h + count
        0x458: mov al,0x0D / stosb
        0x45B: mov ax,cx   / stosb
        0x465: AH=19h, 'A'+drive, ':'     ; "C:"
        0x471: rep movsb                  ; "WIN100.BIN"
```

With `count=1` everything moved two bytes and the kernel's own reader
(`CS:0x65E5..0x6603`, which walks `count`, string, string and rewrites the last
three characters of the second string to `OVL`) picked up a 29-30 character
expanded path instead of `C:WIN100.BIN`.

Verification: `tools/make_tailtest.py` assembles `TAILCHK.COM`, which prints the
three interesting cells; `run_tests.ps1` asserts both forms:

```
C:\> TAILCHK
COUNT=00 C81=0D FE=0000
C:\> TAILCHK ABC
COUNT=04 C81=20 FE=0000
```

For Windows itself the dump of the child PSP now reads
`00 | 0D 0D "C:WIN100.OVL"` with `'XW'` at `00FEh` — the same layout a real
MS-DOS 5.00 child gets (see the reference dump below).

### What is still missing: 16 bytes of local heap

With the tail right, the kernel's module-database allocation
(`CS:2123h`, `call 0x98A` -> `GlobalAlloc`) asks for `DI = 0x1BB..0x1BC` (443-444)
bytes and fails.  The heap it carves for itself is `ne_heap` from the image's own
NE header (`[instance+0x10]` = `0x0200`), which leaves 428 usable bytes at
`0D12h:0` (`'M' owner=0000h size=001Bh`), followed by a 582 KB free block
(`'M' owner=FFFFh size=8E3Bh`) that the kernel's own allocator refuses because it
only re-uses blocks it owns (`CS:5A84h`: `cmp di,[es:di+1]`).

Under real MS-DOS 5.00 the same call asks for **425** bytes, because there the
module name is the short tail name `C:WIN100.BIN` (13 characters) instead of the
expanded path.  So the remaining gap is the kernel's name expansion, not the
arena: the arena, the SFT, the SDA and the EXEC contract are now all correct.

Reference arena under real MS-DOS 5.00 (`pmemsave` of a running Windows, MCB walk
of the dump; `rd4.bin`):

```
0B57 M owner=0008 size=02A4    COMMAND.COM
0DFC M owner=0DFD size=0116    WIN.COM
0F13 M owner=0F2A size=0003
0F17 M owner=0000 size=0000
0F18 M owner=0DFD size=0010
0F29 M owner=0F2A size=008B
0FB5 M owner=0FBA size=0003
0FB9 Z owner=0FBA size=9006    WIN100.BIN owns everything up to 9FC0h
```

and the reference child PSP (`0FBAh`): `0080h` = `00`, then `0D 0D "C:WIN100.OVL"`,
`00FEh` = `'XW'`.

### Reproducing

```powershell
# host harness, no firmware needed
$env:UEFIDOS_HARD_STEPS='80000000'
build\hosttest.exe --shell build\w101dbg.img 'SETVER WIN.COM 3.30' `
    'SETVER WIN100.BIN 3.30' 'CD \WINDOWS' 'WIN'
# -> "gfx: mode set 640x200x8", the logo, then back to text

# real firmware: boot the install and burst-screenshot the window
powershell -File run_win1x.ps1 -Installed F:\1231\_tmp\win\w101run -Rebuild -Headless -TimeoutSec 55
powershell -File tools\gfx_burst.ps1 -StartSec 22 -Count 50 -IntervalMs 350
python tools\ppm2png.py build\burst\shot002.ppm build\shot_w101_qemu.png
```

`tools/gfx_burst.ps1` + `tools/qburst.py` exist because the splash is on screen
for well under a second: a single timed `screendump` misses it, so the tools keep
one monitor connection open and fire 40-60 dumps.  `tools/gfx_burst.ps1` quotes
the *path* inside `-drive`/`-serial` values (`file:"C:\x.img"`); quoting the whole
`file=...` token makes QEMU read `file=C:\x` as a character-device driver name.

### Screen hand-back (1.1.2)

The splash is on screen for well under a second and then the kernel exits, so
`WIN.COM` resets the video mode.  That reset used to leave the logo behind: the
scaled frame only covers the middle of the screen, the console repaints just its
own grid, and the leftover pixels stayed until something overwrote them.  Two
calls now fix it — `gfx_clear()` wipes the whole linear framebuffer (called from
both `plat_video_gfx_begin()` and `plat_video_text()`), and `plat_video_text()`
also blanks the 25x80 console grid, since the text mirror only sends rows that
are not blank and the firmware would otherwise keep (and redraw) stale cells.

## The two INT 21h calls Windows 1.x uses to size its module database (1.1.2 .. 1.1.3)

The kernel now gets all the way past module instantiation in a *flat* install
layout, and the two bugs that got it there were both in calls whose answers we
had invented rather than measured.

### AH=47h "get current directory" was formatted wrong

The old handler prepended a backslash (`\WINDOWS`) and returned `AX=0000` for
the root.  RBIL 2147 says the path "does not include a drive or the initial
backslash", and a reference run of real MS-DOS 5.00 (`ref_cwd2.png`) confirms
`AX=0100h` on success — including in the root, where the string is empty.

Why it mattered: `WIN100.BIN` builds its overlay name at `CS:1D2Bh` by writing
`C:`, then `\`, then letting DOS drop the cwd straight into the same buffer
(`AH=47h` with `DS:SI` pointing just past the backslash).  With the leading
backslash we added, the name became `C:\\WINDOWS\WIN100.OVL` — 30 bytes with a
duplicated separator instead of the correct 20.

The name length then feeds the module-database `GlobalAlloc` request at
`CS:2123h`: `DI = 0x19D + lenbyte + 1`, where `lenbyte` is `strlen(path) + 8`
computed by the `repnz scas` at `CS:1C04h`.  The kernel's own local heap comes
from `[instance+0x10]` — the NE `ne_heap` field, 0x200 — which yields 428 usable
bytes.  A 30-byte name asked for 0x1BC (444) and failed, so `CS:212Bh` returned
0, `CS:216Bh` turned that into segment `0001h`, and the kernel wrote its module
header into the IVT and quit (`CS:675Ch` → `exit(1)`).

The fix (`src/emu/int21.c`, `case 0x47`) honours DL, writes
`g_dos.drives[d].cwd` with no leading backslash, NUL-terminates, and sets
`AX=0100h`.  Measured with the new `CWDCHK.COM` probe against real MS-DOS 5.00
and UEFI-DOS:

```
cd CF=0 rc=3B00
SUB    CF=0 AX=0100 [CWDTMP]      <- real DOS and UEFI-DOS agree
cd CF=0 rc=3B00
ROOT   CF=0 AX=0100 []
cd CF=0 rc=3B00
SUB-C:  CF=0 AX=0100 [CWDTMP]
```

### AH=57h "get file date and time" was a stub returning zeros

Windows opens `C:\WIN100.OVL`, calls `AH=57h` once, closes it again **without
reading a byte** (`docs`/serial traces show `AH=3D`, `AH=57`, `AH=3E` and no
`AH=3F` at all).  A zero timestamp is not a harmless placeholder for that
sequence — it is the value the staleness check compares against.

`dos_handle` now carries `u16 time, date` filled from the directory entry
(`raw[22..25]`) at both handle-creation sites in `src/kernel/dos.c`, `AH=57h`
returns them (and stores on `AL=1`), and `sft_entry_write()` publishes them at
`+0Dh`/`+0Fh` instead of zeros.  `src/host/dual_test.c` round-trips the values
through a real file (`[4.1b]`, part of `hosttest.exe --phase46`).

### What the two fixes changed, measured

| layout | module-name request | DOS calls before it quit |
| --- | --- | --- |
| `C:\WINDOWS\WIN` (installed tree) | `DI=0x1BB` (443 B) → fails | 53 |
| `C:\WINDOWS\WIN` after AH=47h | `DI=0x1BB` (443 B) → fails | 53 |
| flat root (`WIN` with everything in `C:\`) | `DI=0x1B3` (435 B) | 129, reaches graphics |

The flat layout mirrors what the real-DOS reference run does (its `C:` is a
flat copy of the media, so its cwd is empty and the joined name is short).  In
that layout UEFI-DOS now issues 129 DOS calls, sets a CGA mode and draws the
splash (`build/w101flat.png`, 640x200) before it still exits with code 1 right
after opening and timestamping `WIN100.OVL`.

Remaining divergence, in one line: the overlay is opened but never read, so the
kernel still bails between `AH=57h` and the module load; the heap it computes
(`[instance+0x10]` = `ne_heap` 0x200 → 428 usable) is also still smaller than
the 435 bytes it asks for in that layout.

## Where the kernel stops after 1.1.3: its own allocator, not DOS (1.1.4)

The splash now draws, and every DOS service the kernel asks for comes back with the
right answer. It still exits with code 1 before painting the first window frame.
This round pinned down exactly which instruction decides that, and ruled out three
plausible explanations. All numbers below are measured, not guessed.

### The decision point

`WIN100.BIN` at `CS:6642h` calls `CS:2085h` ("instantiate a module"). Inside, at
`CS:2123h`, it computes a byte count and calls `CS:98Ah` (GlobalAlloc):

| step | value | meaning |
| --- | --- | --- |
| `CS:209A` `mov al,[si]` | `0x15` = 21 | length byte of the module path = 13-char name + 8 |
| `CS:209C` `inc ax` | `0x16` = 22 | |
| `CS:2123` `DI` | `0x1B3` = 435 | bytes wanted: `0x19D + (lenbyte + 1)` |
| `CS:212B` `call 98Ah` | `AX = 0000` | **allocation fails**, after ~440 steps inside the allocator |
| `CS:2130` `je 2165` | taken | |
| `CS:216B` `xor ax,ax / inc ax` | `AX = 1` | "failure" marker returned to the caller |
| `CS:6649` `or ax,ax / je` | not taken | the caller only rejects 0, so it accepts the marker |
| `CS:664F` `mov es,ax` | `ES = 0001` | segment 0001 = the interrupt vector table |
| `CS:6653..665E` | | writes into segment 0001 |
| `CS:667A` `call 0E71h` | `AX = 0000` | module walk fails |
| `CS:6681` `jmp 675Ch` | | `mov al,1 / call 38DDh` = MS C `exit(1)` |
| `CS:394E` | | `mov ah,4Ch / int 21h` -> exit code 1, **zero `INT 10h` calls** |

So the whole abort hangs off one failed 435-byte allocation inside the kernel's own
memory manager. DOS is not consulted: the complete call trace contains **no
`AH=48h`/`AH=49h`/`AH=4Ah`** after the `EXEC`.

### Where the 428-byte wall came from, and why raising it did not help

`CS:65ACh` calls `CS:73ABh` with four arguments, visible in the register trace:

| arg | value | source |
| --- | --- | --- |
| `[bp+0Ah]` -> `AX` | `0D9Ch` | load segment (`PSP+0x10`) |
| `[bp+08h]` -> `BX` | `0DBCh` | instance = `SS + (SP>>4)` = load + `0x20` |
| `[bp+0Ch]` -> `CX` | `9FC0h` | top of memory from `ES:[0002h]` = `PSP+2` |
| `[bp+06h]` -> `DX` | `0200h` | `[instance+10h]` = the NE header's `heap` field |

`CS:72D1h` turns that heap field into an MCB chain, and `CS:73EFh`
(`sub 3,cx / and 0FCh,cl / sub bx,cx / shr 1,shr 1`) turns 0x200 bytes = 32
paragraphs into a **428-byte** user area — one byte less than the 435 the kernel
wants, so the very first allocation fails.

Two experiments were run to confirm that this is a symptom rather than the cause:

1. Patching the NE `heap` field at **file offset 0x410** (image `0x210`, `NE+0x10`)
   from `0x0200` to `0x1000` really does reach the kernel: the call trace then shows
   `DX = 1000h` at `CS:65ACh` and the heap is built much larger. **The 435-byte
   allocation still returns 0.**
2. Loading the kernel at the top of memory instead of below `COMMAND.COM`
   (`UEFIDOS_EXEC_HIGH=1`, host knob) puts `CS` at `7494h`, `DS` at `747Bh`,
   `SS` at `7BDAh` — the layout the real MS-DOS 5 run ends up with. **Identical
   failure at `CS:664Fh`.**
3. Raising the reported DOS version from 2.11 to 3.30 via `SETVER` only changes
   which validation branch the kernel takes (79 vs 77 DOS calls); the same abort.

### What the real MS-DOS 5 run shows

- The overlay name it builds is `C:WIN100.OVL` (12 characters, **no** leading
  backslash when the current directory is the root), and a second copy
  `C:\WIN100.OVL` exists at linear `0x00FE68h` — both found in the reference dumps
  `build/rd1.bin`..`build/rd4.bin`.
- The kernel image sits at segment `0F92h`..`0FB2h` (linear `0x0FB20h` for the
  segment that carries the code — established by matching a 32-byte needle from
  file offset `0x6990h`, which lands at linear `0x162B0h`), and by one second into
  the run the original MZ and NE headers are **no longer in memory at all**: the
  kernel has moved its module header into a private block.
- Its own MCB chain is built by the same `CS:72D1h` code and ends with
  `Z FF FF 01 00 00 9E 9F` at `0x9FBEh`, byte-for-byte what ours builds.

### What this leaves

The remaining difference is inside the segment-chain search at `CS:594Fh`, whose
accept condition is `cmp %bh,0x3(%si)` (`CS:597Fh`) followed by
`mov ax,es:[di+3] / inc ax / cmp ax,dx / jb` (`CS:598Ah`): a candidate block is only
usable when its type byte matches the high byte of the request *and* it is large
enough. Our chain visits `ES = 0D9Ch, 0D9Eh, 0DBAh, ...` (the blocks the kernel
itself just built from `load`, `instance`, `top`) and rejects every one, which means
the kernel expects a block layout that real DOS produces by *moving itself to the
top of memory first*. Reproducing that move - or finding the DOS call that makes the
real kernel do it - is the next concrete step; the probes needed are already in the
tree (`UEFIDOS_TRACE_WINDOW`, `UEFIDOS_WATCH`, `UEFIDOS_TRACE_PSP`,
`UEFIDOS_DUMP_MEM`, `UEFIDOS_EXEC_HIGH`).

Reproduction commands used for every number above:

```
python tools\make_tree_image.py build\w101flat.img F:\1231\_tmp\win\w101full --size-mb 64
$env:UEFIDOS_TRACE_WINDOW='6500-6770'; $env:UEFIDOS_TRACE_STEPS='6000000'
build\hosttest.exe --shell build\w101flat.img 'SETVER WIN.COM 3.30' 'SETVER WIN100.BIN 3.30' 'WIN'
```

### Second round on the same wall: the allocator's split/absorb logic (1.1.4)

Three more measurements, all with the arena snapshot probe from this release
(`UEFIDOS_DUMP_AT=0DD5:212B` -> `build/mem_at.bin`):

| experiment | result |
| --- | --- |
| NE `heap` swept through `0x4000`, `0x8000`, `0xC000`, `0xF000` | the allocation at `CS:212Bh` returns `0` for every value (52 DOS calls, `exit(1)`) |
| memory snapshot at the failing call | DOS-side MCB walk from `PSP-1` finds no MCB at all (`0D89` holds `0x4C`); the kernel's own chain is `0D9Ch size 0001` -> `0D9Eh size 001Bh` -> `0DBAh size 91E5h` (free) -> heap header `9FA1h` -> `Z FF FF 01 00 ...` at `9FBEh` |
| free-list inspection in the same snapshot | the bucket test *passes*: the node at `9FA1h:0026h` is `bb 0d 00 00 2e 00 ff ff` (block segment `0DBBh`, size `002Eh`, end marker `FFFFh`), and `[node+3]` is `00`, exactly the value `CS:597Fh` compares `BH` against |
| trace of the allocator's chain-end path (`CS:59D0h..5B40h`) | the search does reach the split for the 591 KB block (`DX = AX = 91E6h` at `CS:5A82h`), but `CS:5A82h` walks only 3 chain blocks (`0DBAh -> 9FA0h -> 9FBEh`), calls the grow helper `CS:5AA0h` on each, and when `CX` reaches 0 it does `xor ax,ax` -> return 0 |

The accept rule, read from the disassembly:

```
594f: push cx; push ax
5951: add $0x1,%bx                 ; requested paragraphs + 1
5954: call 0x542c
5957: mov 0x4(%di),%cx ; mov 0x6(%di),%es     ; head of the block chain
5972: mov 0xa(%di),%si                        ; free-list node
597f: cmp %bh,0x3(%si)              ; size bucket (high byte of the request) must match
598a: mov %es:0x3(%di),%ax ; inc %ax ; cmp %dx,%ax ; jb skip
5996: call 0x5a82                   ; split / absorb neighbours
```

`CS:5A82h` walks the chain and calls `CS:5AA0h` on each block, which refuses to extend
when the *next* block is not `Z` and does not carry flag bit 3
(`testb $0x8,0x5(%di)`), nor has `[block+0x1Eh] == 0`. In our run the block after the
591 KB free block is the kernel's own local-heap header at `9FA0h/9FA1h`, so every
extension attempt fails and the chain simply runs out.

That is the same shape of answer as before, one level lower: the kernel builds an arena
in which **the region above `instance-1` is advertised as free while its own 177 KB
image still lives there**. On real MS-DOS 5 the kernel is executing from a copy that sits
flush against the top of memory (segment `7480h`..`9FC0h`), i.e. the image is *outside*
the free region it advertises. Our runs never produce that copy, whether the image is
loaded low (`CS=0DD5h`) or flush against the top (`UEFIDOS_EXEC_HIGH=1`, `CS=7494h`) -
both fail at exactly `CS:664Fh`. Reproducing whatever makes the real kernel relocate
itself is now the single remaining unknown; the snapshot probe from this release is what
the real-DOS side needs so that the two arenas can be compared field by field.

## Kernel heap sizing: measured, and why it is not the blocker (1.1.4+)

Everything below was measured, not inferred. The point of the round was to stop
guessing which memory value the Windows 1.01 kernel wants.

### The child image layout (WIN100.BIN, 177,488 bytes)

* `e_cparhdr = 0x20` **paragraphs** = 0x200 bytes, so DOS loads the module starting
  at **file offset 0x200**. The in-memory image is therefore `file - 0x200`:
  * image `0x000` = file `0x200` = **KERNSTUB** (`push cs / pop ds / mov si,0x130 /
    add si,0x1ff / and si,0xfe00` -> `si = 0x200`; `cmpw [si],'NE'`; on failure it
    prints `KERNSTUB: Error during boot` from `CS:0x286` and `mov ax,4C01h / int 21h`).
  * image `0x200` = file `0x400` = **NE header** (rev 0x0052, `ne_cseg = 1`,
    `ne_csip = 0x64E5` -> segment index 1, `ne_heap` at NE+0x10 = **file 0x410**,
    segment table at NE+0x22, align shift at NE+0x32 = 4, entry 0 sector = 0x40).
  * image `0x590` = file `0x790` = the code of **segment 0**, i.e. `CS offset + 0x590
    = file offset` was wrong; the correct relation is `CS = load + 0x390 bytes`
    (`0x39` paragraphs) for this file, because `di = CS - 0x20 + (sector << (alignshift-4))`
    with `sector = 0x40`, `alignshift = 4` gives `di = load + 0x20` (the NE header,
    which is DGROUP) while the code segment stays where the loader put it.
* Real MS-DOS 5.00 loads it at `load = 0x0FB2`, code at `CS = 0x0FEB`
  (linear `0x0FEB0`), and that *is* `load + 0x39` - the same relation our emulator
  produces. The earlier "real DOS puts the code at +0x210" note was an arithmetic
  slip from assuming the child PSP was 0x0FBA.

### The heap-init call and the exact sizing formula

`CS:658B` (file `0x7B1B`) prepares the kernel's private heap:

```
658b  mov %cs:0x10,%es        ; ES = PSP
6590  mov %es,%ax  / add $0x10,%ax    ; AX = PSP+0x10 = load segment
6595  mov %cs:0x6498,%bx              ; BX = instance
659a  mov %es:0x2,%cx                 ; CX = [PSP+2] = top of memory
659f  mov %bx,%es / mov %es:0x10,%dx  ; DX = [instance+0x10]
65a6..65a9  push dx, bx, ax, cx ; push cs ; call 0x73ab
```

`CS:73AB` reads the four arguments back (`[bp+0xA]` = instance, `[bp+8]` = load,
`[bp+0xC]` = `[instance+0x10]`, `[bp+6]` = top of memory), calls `CS:72D1` to build
the kernel's MCB chain, and uses the value `CS:72D1` returns in `CX`:

```
73ef  sub $0x3,%cx ; and $0xfc,%cl ; sub %bx,%cx ; shr $1,%cx ; shr $1,%cx
      mov %cx,(%bx)          ; free units, 4 bytes each
```

So the free space of the kernel's local heap is `((CX-3) & ~3) - 0x20` bytes, and
`CS:72D1` returns `CX = [instance+0x10] - 0x30`.

Because the bootstrap left `SS = load_seg`, `SP = 0x0200`, the instance the kernel
computes at `CS:6506` (`mov %ss,%ax / add %bx,%ax`) is `load + 0x20` paragraphs =
exactly the NE header, so `[instance+0x10]` is `ne_heap` and the first heap is
`0x200 - 0x30 = 0x1D0` -> **428 usable bytes**. The module database wants
`DI = 0x19D + lenbyte + 1` = **435 bytes** (`lenbyte = 21` for the 13-character
`C:\WIN100.OVL` it builds), so the allocation fails by 7 bytes.

### The decisive experiment: a bigger heap does NOT help

`F:\1231\_tmp\win\mk_heap_img.py <hex> <img>` copies the tree, patches
`ne_heap` at **file 0x410** and rebuilds the image. With `ne_heap = 0x1000` the
kernel really does use it - `UEFIDOS_TRACE_WINDOW=73a8-7420` shows

```
0D49:73AB AX=0D10 BX=0D30 CX=9FC0 DX=1000 ...      ; load, instance, top, ne_heap
0D49:73BB AX=0D30 BX=0D10 CX=1000 DX=1000 ...      ; [bp+0xC] = heap arg
0D49:73C1 AX=0D2E BX=0D10 CX=0FD0 DX=9FBE ...      ; 0x72D1 returned CX = 0x1000-0x30
0D49:73EF AX=0D2E BX=0020 CX=0FD0 DX=9FBE ...      ; free = ((0xFD0-3)&~3)-0x20 = 4012 bytes
```

4012 bytes is nine times what the module database asks for, yet the program still
ends at `CS:675C -> exit(1)` with the same DOS call count. **The heap size is not
the blocker.** The rejection happens inside the allocator's split path
(`CS:5A82` -> `CS:5AA0`), which only accepts a block whose chain is structurally
what the kernel itself built:

```
5aa0  mov %es:0x3(%di),%ax   ; block size
5aa4  inc %ax
5aa5  cmp %di,0x1e(%di)      ; 0 = last block -> size is final
5aa8  je 0x5ae2
5aaa  testb $0x8,0xb(%di)    ; growable?
5aae  jne 0x5ae2
5ab0  mov %es:0x8(%di),%es   ; next block
5ab5  cmpb $0x5a,%es:(%di)   ; next block is 'Z'?
...
5ae2  cmp %dx,%ax ; ret      ; caller: jae success
```

So the remaining work is to make the kernel's own arena/block chain consistent -
the MCB chain our DOS hands back and the one the kernel rebuilds at `CS:72D1` have
to agree about which region is the kernel's image and which is free.

### Reference: real MS-DOS 5.00, measured with the monitor only

`F:\1231\_tmp\win\ref_snap.py <tag>` boots the DOS 5 floppy, answers the date
and time prompts, types `c:` and `win`, and then takes `info registers` plus
`pmemsave 0 0xa0000` snapshots (`build/refm_<tag>_<i>.bin`) one, two, four and
eight seconds in. Do not use the QEMU gdbstub for this: attaching stops the vCPU
and a `c` packet without a pending reply desynchronises the script.

What the reference shows:

* `CS = 0x0FEB` from one second on -> code at linear `0x0FEB0`, the code needle
  (`WIN100.BIN` file `0x590 + 0x212B`) found at linear `0x11FDB` confirms it.
* MCB chain around the child: `0FCA M owner=FFFF size=0001` (the kernel's own
  bootstrap MCB, exactly like ours), `0FCC M owner=0FCD size=001D`,
  `0FEA M owner=0FCD size=064B`, and the child's `Z` block ending at `0x9FC0`.
* `cs:6498` (the instance cell) reads `0x749F` and `[instance+0x10]` reads
  `0xF88B` - but both are *stale* by then (the kernel keeps running and reuses
  those cells), so post-hoc cell reads cannot be compared with our pre-crash
  state. That is why the numbers above come from the call site, not from memory.

## The module-database request, measured to the byte

Two numbers decide whether Windows 1.01 gets past its own bootstrap, and both are now
measured rather than guessed:

| quantity | value | where it comes from |
|---|---|---|
| module-database request | **0x1B3 = 435 bytes = 28 paragraphs** | `CS:211D..2123` sums `ne_rev(0x52) + ne_enttab(0x130) + 2*ne_cseg + 8 + 16 + lenbyte(0x15)` |
| arena block the kernel gives itself | **0x1B = 27 paragraphs = 464 bytes, 428 usable** | block at `load+0x2`, owner word 0, built by `CS:72D1` |

`lenbyte` (0x15 = 21) is `strlen("C:\\WIN100.OVL") + 8`; the path is assembled at
`CS:6560..6589` from the PSP command tail, `AH=19h` and the 11-byte literal at `CS:6751`,
so the name is *not* derived from the program's own file name: renaming `WIN100.BIN` to
`W.EXE` changes nothing (verified: same 77 DOS calls, same `AH=4C AL=1`).

The block size is `(instance-1)&~1 - (load+2) - 1` with `instance = SS + (SP>>4)`.
`CS:6500..650A` computes it from the live stack pointer, and the MZ stub forces
`SS = load, SP = 0200h`, so `instance = load+0x20` and the block is 27 paragraphs -
one short of the request's 28. `GlobalAlloc` therefore returns 0, `CS:216B` turns that
into 1, the caller only rejects 0 (`CS:6649 or ax,ax / je`), `mov es,ax` puts **ES = 0001h
(the IVT)** into play, and the module walk at `CS:0E71` then fails, ending in `exit(1)`.

### Diagnostic: shrink the request by 4 bytes

Patching one immediate - `CS:211D add $0x10,%di` -> `add $0x0C,%di` (file offset
`0x590+0x211F = 0x26AF` in `WIN100.BIN`) makes the request 431 bytes = 27 paragraphs,
which fits the 27-paragraph block. Result, from `UEFIDOS_TRACE_WINDOW=211d-2170` and
`6640-6700`:

```
0D49:2123 AX=0016 BX=0D30 CX=0000 DX=5D6C SI=0000 DI=01AF ...  ; request 431 bytes
0D49:212E AX=0D13 BX=0008 CX=0D13 DX=0D13 ...                  ; allocator SUCCEEDS
0D49:664F AX=0D13 ... ES=0D13                                  ; ES = the new DB segment
0D49:667D AX=0000 ...                                          ; but the module walk still returns 0
```

So the size wall is real and it is exactly two bytes of headroom (`434` needed vs `432`
available when the path keeps its drive prefix). It is *not* the only wall: with the
allocation satisfied the kernel still gets `0` back from `CS:0E71` (the module walk,
`mov es,[bp+0Ah] / mov si,[bp+8] / dec si / cmp %si,%es:0x1C / jbe`) - the freshly
created database at `0D13h` reports `[es:0x1C] = 0` modules - and exits with code 1 the
same way. Both blockers are therefore open; the second one has never been reached before
in our runs.

### Where the reference run differs (still unresolved)

On real MS-DOS 5.00 the equivalent block in the MCB chain is
`0FCC M owner=0FCD size=001D` - **29 paragraphs**, i.e. two more than ours, which is
exactly enough for a 28-paragraph request. A 29-paragraph block requires
`instance = load+0x21` or `load+0x22`, i.e. `SP` between `0210h` and `022Fh` at
`CS:6506`; our emulator (and, on paper, the stub) produce `SP = 0200h`. Reproducing the
real value means finding what puts 16..47 bytes more on the kernel's stack before that
instruction. Everything needed is in place to keep digging: `UEFIDOS_DUMP_AT=CS:IP`
writes the low 640 KB at an exact instruction, and the QEMU reference runs can be
dumped with `pmemsave 0 655360`.

### The instantiate path, and why "instance = load+0x21" is dead

Disassembly of `CS:6604..6684` (the block that reaches the module database) and a
window trace of `CS:2085` settle what the kernel is actually doing:

```
6609: mov %sp,%di                 ; 0x80-byte scratch buffer on the kernel stack
660b: mov $0x4000,%bx
6616: call 0x1A2C                 ; open the overlay (C:WIN100.OVL, handle 5)
661b: jne 0x6635                  ; open succeeded -> skip the retry path
663a: push cs:6498 / push 0xFFFF / push %ss / push %di
6642: call 0x2085                 ; instantiate the module -> AX = database segment
6645: add $0x80,%sp
664d: mov %ax,%es
667a: call 0x0E71                 ; module walk
667f: jne 0x6684                  ; *** only a NON-ZERO walk reaches the rest ***
6681: jmp 0x675C                  ; exit(1)
```

So `CS:6684` - and therefore the block at `CS:66F8..6705` that stores `BP` into
`[instance+0x10]` and `[instance+0x0E]`, and the `CS:670F` gate behind it - is reachable
**only after the first module instantiate and the module walk both succeed**. The heap
field is patched *after* the very allocation that needs it, so the first instantiate has
to fit the initial 428-byte heap.

`CS:2085` was traced from its entry: `CS:2097 lds si,[bp+4]` loads `DS:SI` from the
caller's `(ss, di)` pair, `CS:209A mov al,[si]` reads the length byte `0x15` there, and
`CS:20A0..20A3` compare `[bp+0Ah]` with `[bp+8]`; when they match (they do: both
`0x0D30`) `DS` stays at the **instance segment**, `SI` is zeroed and the code jumps to
the size computation at `CS:20F9`. The "module header" it sizes is therefore
`instance:0000` - the DGROUP/node base, which is the NE header inside the loaded image.
No `AH=3Fh` read happens anywhere in the run (the trace has `AH=3Dh`, `AH=57h`, `AH=3Eh`
and nothing else on that handle).

The overlay-name literal at `CS:6751` is `WIN100.BIN\0` (10 characters + NUL); the
assembler at `CS:6560..6589` prepends the drive (`AH=19h`) and a colon, so the path is
`C:WIN100.BIN` and the length byte becomes 13, with `lenbyte = 22` (13 + 9) feeding
`DI = 0x19D + 22 = 435`.

#### Experiment: force the next instance value

`instance = SS + (SP>>4)` with the stack the MZ stub sets, so an odd/extra value can be
forced by patching the stub itself: image `0x18` holds `8B E6 FB` (`mov %si,%sp; sti`);
replacing it with `8D 64 10` (`lea 0x10(%si),%sp`) makes `SP = 0x210`, hence
`instance = load+0x21`, hence a 29-paragraph block (29 >= 28) **and** a heap of
`0x05D8 = 1496` bytes - exactly the combination that "ought" to work.

It does not, and the reason is decisive: **`instance` is the kernel's DGROUP base.** Shifting
it by one paragraph moves every kernel variable by 16 bytes, so `DS` then points 16 bytes
into the NE header. The size computation at `CS:20F9` reads `[DS+4]`, `[DS+6]`, `[DS+0Ch]`…
from shifted bytes and asks for `DI = 0x66DB` = **26,331 bytes (1645 paragraphs)**, which
fails far harder than the original. The hypothesis "real DOS has `instance = load+0x21`"
is therefore refuted: with `instance = load+0x20` fixed, the arena block at `load+0x2` is
always 27 paragraphs, and the request is always 435 bytes.

Two smaller experiments close the neighbouring questions:

* an **odd child load segment** (`UEFIDOS_PSP_SEG=0x0D01`) changes nothing - the block size
  is invariant under the load segment's parity, because both `(load+1)&~1` and
  `(instance-1)&~1` shift together (`block = 0x1B` for even and odd loads alike);
* the kernel never asks DOS for memory (`AH=48h/49h/4Ah` do not appear after the `EXEC`),
  so a larger DOS block would not help either.

Where that leaves the bring-up: the first `GlobalAlloc` wants 435 bytes, the only block the
kernel's own allocator will consider is 27 paragraphs (432 bytes, ~428 usable), and every
lever outside `instance` (heap field, top of memory, load segment, stack size, DOS version)
has now been tested and rejected. The next question is internal to the kernel's allocator:
`CS:5A82` refuses to split/absorb the neighbouring FFFF-owned block because
`testb $0x8,0x5(%es:di)` is clear on it, and on a real MS-DOS 5 the same region ends up
owned by the module segment (`0FCC M owner=0FCD size=001D`). Reproducing *that* ownership
transfer - not the block size - is what remains.

### The allocator's predicate, and a second wall behind it

Tracing `CS:5A84..5AE4` with full registers during the failing request gives the exact
rule the kernel's own allocator applies, and it is not a size test first:

```
5a84: cmp %di,%es:0x1(%di)      ; is the block's owner word equal to DI ?
5a88: jne 0x5A96                ;   no  -> skip to the next block (mov %es:(%bx),%es)
5a8a: call 0x5AA0               ;   yes -> try to satisfy (size compare at 0x5AE2)
5ae2: cmp %dx,%ax / ret         ; AX = size+1, DX = request, caller uses jae
```

with `DI = 0000h` throughout, so a block is only even considered when its owner word is
**0**. The observed walk on our arena:

| block | owner | size (paras) | flags | verdict |
|---|---|---|---|---|
| `0D12` (instance block, `load+0x2`) | `0000` | `001B` = 27 | `D1` | considered, too small |
| `0D2E` (free tail) | `FFFF` | `9271` | `00` | skipped (owner) |
| `9FA0` (**the kernel's own heap**) | `FFFF` | `001D` = 29 | `00` | skipped (owner) |
| `9FBE` (`Z`) | `FFFF` | `0001` | `00` | skipped |

The request is converted as `DX = (bytes >> 4) + 2`: 435 bytes -> 29 paragraphs, and the
comparison at `0x5AE2` needs `size+1 >= 29`, i.e. a **29-paragraph** block. The instance
block offers 27, the heap block offers exactly the 29 that is needed - but its owner is
`FFFF`, so the walk never looks at it. That is the whole wall: one word.

Two-byte experiment that proves it: in a scratch image set `ne_heap` = `0x0240`
(file `0x410`) **and** change the heap block's owner immediate at `CS:7343`
(`movw $0xFFFF,0x1(%di)`) to `0x0000`. The allocation then succeeds:

```
0D49:2123 DI=01B3 ...                      ; request 435 bytes
0D49:212E AX=9F9D BX=0008 ES=9FBA ...      ; allocator returns the heap block
0D49:6645 AX=9F9D ES=9F9D DS=9F9C ...      ; instantiate returns a real segment
```

…and the run **still** exits with code 1, because the next check fails: `CS:667A call
0E71h` - the module walk - returns `AX=0000` after ~23,000 steps even with the database
segment present (`ES=9F9D`), and `CS:667F jne 0x6684` is not taken, so control falls into
`CS:6681 jmp 675Ch` (exit). So the allocation was never the only wall; the walk is a
second, independent one, and this is the first time our runs have been able to reach it.

#### What the real MS-DOS 5 arena shows

The reference MCB walk (`build/rd4.bin`) puts the same two blocks in a different state:

```
0FCC  M  owner=0FCD  size=001D     ; the module database, 29 paragraphs, owned by 0FCD
0FEA  M  owner=0FCD  size=064B     ; 1611 paragraphs (25 KB) owned by the same segment
```

`0FCD = load+3` for `load = 0FCAh`, i.e. the database landed exactly in the `load+0x2`
block and got the 29 paragraphs the request needs; the block behind it is a 25 KB heap,
not the 464-byte one our run builds. A 25 KB heap can only come from `[instance+0x10]`
having been written with the *available memory* before the heap was built - which is what
`CS:66F8..6705` does (`mov %bp,%es:0x10(%bx)`). So on real DOS that patch runs **before**
the heap init at `CS:658B`, while our run reaches `CS:658B` first and builds a heap from
the raw NE field `0x0200`.

That ordering, plus the owner word, is the remaining difference. Next: make the walk at
`CS:0E71` succeed (it is now reachable) and find which DOS-observable state it depends on.

#### The walk, once the database finally exists

With the module database allocated (scratch patch above) the walk gets past its first gate:
`0E8A cmp %si,%es:0x1C` compares the requested module index with the database's count field,
and the database is now properly filled - `[DB+0x1C] = 1`, `[DB+0x22] = 0x40`, and the first
0x40 bytes of the block are a copy of the module's NE header. The walk then:

```
0E91..0E9B  si = [DB+0x22] + (index-1)*10 = 0x40        ; the module record
0EA0        testw $0x400,%es:0x4(%si)                   ; [DB:0x44] = 0x0040 -> clear
0EA6        je 0x0EC8
0EC8        bx = %es:0x4(%si)  = 0x0040                 ; flags word
0ECC        test $0x2,%bl -> clear
0ED1        push bx / push es / push si / call 0x0B1F
0ED7        or ax,ax -> AX = 0                          ; module lookup returns 0
```

so it returns 0 and the bootstrap still exits with code 1. That is the third wall, and it is
the first one that the real DOS run and this one would also share if the arena matched - it
means the module lookup at `CS:0B1F` does not accept the record our instantiate produced
(flags `0x0040`, no segment loaded yet). The next round starts there.

#### The next wall: the first module segment needs 32 KB

With the database allocated, the walk calls `CS:0B1F` with the record at `DB:0x40`
(`flags = 0x0040`, and `+0x46` bumped to `0x0840` by the caller's `addw $0x800,es:0x6(si)`).
That routine is the module-segment loader:

```
b26  bx = %es:0x4(%si)        ; record flags
b2a  ax = %es:0x6(%si)        ; record size field (0x0840)
b2e  cmp %si,%es:0x8          ; is this the "self" record?
b5c  test $0x2,%bl / jne ...  ; already loaded?
b63..b67  push es / push bx / push ax / push cx=0 / call 0x98A   ; GlobalAlloc
b6a  or ax,ax / je  -> return 0
```

With a 36 KB heap it still returns 0. The request it passes to the allocator is

```
0D49:0B67 AX=7EE0 BX=0040 CX=0000 ... call 0x98A     ; 32,480 bytes
0D49:0B6A AX=0000 ...                                ; failed
```

32,480 bytes is more than the whole `ne_heap` window the arena gives the kernel even when
the NE field is raised to `0x9000`, so the module segment is meant to come out of the big
free pool - the one our arena marks `owner=FFFF`. The reference dump shows exactly that
shape: the loaded module segments sit in blocks owned by module segments
(`1636 M owner=9100`, `1732 M owner=2A75`), i.e. on real DOS the allocator did see the pool
as available. So the owner word on the pool blocks, not their size, is the whole
remaining difference - the same word that stops the module database one screen earlier.

Two more facts measured here and worth keeping:

* The kernel never calls `INT 15h`: adding a real `INT 15h` (AH=88h -> 0 KB, AH=86h wait,
  AH=84h no joystick, everything else `AH=86h`/CF=1, hooked like the other BIOS vectors)
  changes the INT trace not at all - 77 calls before and after. It is still the right thing
  to have (extenders and games probe it), it just is not what stops Windows.
* `CS:0x0B1F` and `CS:0x0E71` are the pair to watch: the walk decides *which* record, the
  loader is what actually asks for memory, and both end in the private allocator at
  `CS:0x98A -> CS:0x54FA -> CS:0x594F`.

### Windows 2.03 (1987/88): Setup runs, the copy stage stops on WIN.CNF

The 2.03 media (nine 360 KB disks) flattens to 172 files and its `SETUP.EXE` is a much
more demanding DOS client than 1.01's, so it is a useful compatibility probe on its own.
Under UEFI-DOS it starts, paints and drives its whole question-and-answer flow:

```
SETUP PROGRAM for Microsoft Windows Version 2
 ...
           WHEN YOU'RE READY TO                            PRESS
           Continue Setup                                  ENTER
           Exit without completing Setup               CONTROL+X
 ...
           Install on 1 high capacity disk (1.2MB or more)   1
           Install on 2 5.25" disks (360KB)                  2
           Install on 2 3.5" disks (720KB)                   3
           Install on a hard disk                            H
 ...
 Windows will now be set up on your hard disk in the directory shown below.
   C:\WINDOWS
```

That is three screens further than any earlier Windows build we tried, so text-mode
console, keyboard, `SETUP.INF` parsing and the directory prompts all work. The copy stage
then stops immediately:

```
[open-fail] C:\WINDOWS\WIN.OLD  (abs WINDOWS\WIN.OLD)
[open-fail] C:\WINDOWS\WIN.COM  (abs WINDOWS\WIN.COM)
Error: Can't open WIN.CNF (FILES= may be too small or disk full).
```

The error text is SETUP's own guess at the cause; the trace shows the two `WIN.OLD` /
`WIN.COM` opens failing with "file not found" as expected (they are the "does an old
install exist" probes), and then no `INT 21h` open at all for `WIN.CNF` - SETUP reaches
for it through a path that our DOS does not complete, which is the next thing to chase.
Raising `FILES=` to 60 and pre-copying the media into `C:\WINDOWS` both leave the message
unchanged, so it is neither the handle table nor a relative-path problem.

Reproducing:

```
python tools\fat_extract.py extract "D1_Setup.img"  w203     # ... D2..D9 as well
python tools\make_tree_image.py build\w203.img  w203 --size-mb 64
build\hosttest.exe --shell build\w203.img 'SETUP'          # keys: ENTER, H, ENTER...
```

#### Arena state at the 32 KB allocation, and where the walk actually goes

With the heap term raised and the heap block's owner byte cleared (`exp_own2.py`), the module
database lands and the arena at the moment `CS:0B1F` asks for 32,480 bytes looks like this
(`UEFIDOS_DUMP_AT=0D49:0B63`, walking the descriptor chain from `load`):

```
seg 0D10 M own=FFFF size=0001 fl=00 self=0D10 next=0D12
seg 0D12 M own=0000 size=001B fl=D1 self=0D10 next=0D2E    ; the instance/header block, free
seg 0D2E M own=FFFF size=8991 fl=00 self=0D12 next=96C0    ; the pool (system-owned, correct)
seg 96C0 M own=96C1 size=001D fl=00 self=0D2E next=96DE    ; heap head, now owned by the DB segment
seg 96DE M own=0000 size=08DF fl=FF self=96C0 next=9FBE    ; 2271 paragraphs = 36 KB, FREE
seg 9FBE Z own=FFFF size=0001 fl=00 self=96DE next=9FBE
```

So space is not the problem: a 2271-paragraph block with `owner = 0` exists and the request
needs 2032 paragraphs. Tracing the walk for exactly that request (`CS:5A84..5AE4`,
`DX=07F0` = 2032) shows what really happens:

```
... 0D49:5AA0 ... ES=FFE0  DX=07F0     ; the walk is following a "next" link into segment FFE0h
... 0D49:5AA0 ... ES=F000  DX=07F0     ; and then into F000h - outside the arena entirely
```

i.e. for requests that need the *big* block the allocator follows the heap's internal
free-list (the node pointer at `[heap+0x0A]`, and the merge arithmetic at `0x5AC2..0x5AD9`
subtracts the word at `[block+0x1E]`), and those links in our arena point at `FFE0h`/`F000h`
instead of at the free block. The free-list is installed by `CS:73AB` from the heap size we
compute, so a mismatch there sends the search off the end of the arena while the *small*
allocations (the database, 435 bytes) still succeed through the block chain.

That is a much sharper statement of the remaining problem than "the owner word":

* small allocations: block chain + `owner == 0` test -> works once the heap block is free-owned;
* large allocations: the heap free list -> our list head points outside the arena;
* the kernel marks its pool blocks `FFFF` on purpose (freeing them makes it allocate over its
  own image and crash into zeroed memory at `0DC5:1E80`, `SS=0D10 SP=000A`), so the only
  legal way forward is to make `CS:73AB`'s heap bookkeeping match what the kernel expects.

## The kernel's private arena, decoded instruction by instruction

This section records what `CS:670F` and `CS:72D1` actually do, because the
module-database allocation is rejected by *their* data structures, not by DOS.

### The gate at CS:670F

```
6709  push %ax / mov $0x670f,%ax / push %ax / lret   ; the jump trick (true lret)
670f  push %ss / call 0x3398
6713  mov %ss,%cs:0x18 / mov %ss,%cs:0x16            ; remember the stack segment
671d..6734  install INT 3Fh (handler 0x1369, old vector kept in cs:0x86/0x88)
6738  mov %cs:0x6498,%es                             ; ES = instance (set at 0x6506/0x650a)
673d  cmpw $0x0,%es:0x0a                             ; [instance+0x0A] is NE+0x0A = ne_crc
6743  jne 0x674c                                     ; non-zero -> mov ax,4C01h / int 21h
6745  mov $0x64b4,%ax / push %ax / jmp 0x69e8        ; the real startup continues
```

So the kernel refuses to start when the 32-bit checksum field of the in-memory NE
header is non-zero, and it decides that from `[instance+0x0A]` - i.e. it really does
believe `instance` points at the module header. This is the same test we can see
failing at `CS:675C` in our runs only if the values below are wrong.

### CS:72D1 rebuilds the arena from three numbers

Inputs (pushed by `CS:658B`): `AX = load segment`, `BX = instance`,
`CX = [instance+0x10]` (= `ne_heap`), `DX = [PSP+2]` (= top of memory).
With our measured values `load = 0x0D10`, `instance = 0x0D30`, `ne_heap = 0x0200`,
`top = 0x9FC0` the routine computes

```
72d1  si = (load + 1) & ~1              = 0x0D10     ; bootstrap block
72d8  di = (si + 2) & ~1                = 0x0D12     ; header/heap block
72df  cx = (ne_heap + 0x0F) >> 4        = 0x0020     ; heap paragraphs
72ea  cx = -(cx - top) & 0xFFFE         = 0x9FA0     ; heap segment = top - heap_paras
72f1  dx = (top - 1) & 0xFFFE           = 0x9FBE     ; last block
72f5  ax = (instance - 1) & 0xFFFE      = 0x0D2E     ; end of the header block
```

and then writes five blocks (`[0]` type, `[1]` owner, `[3]` size, `[6]`/`[8]` links):

| segment | type | owner | size | [+6] | [+8] next |
| --- | --- | --- | --- | --- | --- |
| 0x0D10 | `M` | FFFF | 0001 | 0x0D10 | 0x0D12 |
| 0x0D12 | `M` | **0000** | **001B** | 0x0D10 | 0x0D2E |
| 0x0D2E | `M` | FFFF | `(heap_seg - 0x0D2E - 1)` = 0x9271 | 0x0D2E | 0x9FA0 |
| 0x9FA0 | `M` | FFFF | `(0x9FBE - 0x9FA0 - 1)` = 0x1D | 0x9FA0 | 0x9FBE |
| 0x9FBE | `Z` | FFFF | 0001 | - | itself |

The `0x0D12` block is the one the kernel later uses as its **local heap**
(`DS = 0x9FA0` in the trace is the *top* block; the heap header ends up in the
`0x0D12` block when `ne_heap` is small, and in the top block when it is large).

Note the owner field of the `0x0D12` block is written by `7384 mov %bx,0x1(%bx)`
with `BX = 0`, so it is **0**. In the real MS-DOS reference dump the equivalent
block carries a *self segment* (`0FCC M owner=0FCD size=001D`), which means the
kernel (or a later pass of its allocator) rewrites that field with the block's own
data segment. That difference is the most likely reason the allocator walk below
never accepts a block under UEFI-DOS.

### Why the allocation is rejected (trace, not guesswork)

`UEFIDOS_TRACE_WINDOW=5300-5c00` on the flat installation with a 640 KB-visible
arena shows the module-database request and the whole search:

```
#1757 0D49:54FA BX=001C            ; 28 paragraphs = the 444-byte module database
#1759 0D49:551F                    ; or bx,bx -> search
#1760 0D49:594F                    ; walk: es=[di+6], then repeat es=[es+8]
#1779 0D49:5AA0 ES=0D12            ; grow attempt on the header block
#1810 0D49:5A82 ES=0D2E AX=DX=9272 ; split attempt on the 599 KB free block
#1857 0D49:5A82 ES=9FA0 AX=DX=001E ; split attempt on the top block (29 paragraphs!)
#1999 0D49:5AA0 ES=0D12            ; grow again
#2424 0D49:54FA BX=0000            ; second pass: BX=0 -> xchg ax,cx / test 2,cl -> fail
#2429 0D49:5519                    ; xor dx,dx / xor ax,ax  ==  allocation failed
```

The split helper only accepts a block whose header satisfies

```
5a84  cmp %di,%es:0x1(%di)     ; the block's owner word must equal DI (the heap base)
5a88  jne 0x5a96               ; otherwise: es = [es+8] and keep walking
5a8a  call 0x5aa0              ; owner matched -> size test / grow
5a8f  jae 0x5a9d               ; success only if size+1 >= request
```

With every block owned by `FFFF` or `0000` and `[es+8]` pointing at the *next
block segment*, the walk burns its `CX` counter and returns the failure path. The
29-paragraph top block would have been big enough (`0x1E >= 0x1C`), so the
rejection really is the owner/link convention, not the size.

### What is left to change

Make the arena the kernel builds agree with what its allocator walks: the block at
`load+2` has to carry its own data segment in the owner field (and the heap has to
be big enough for the 435-byte module database). Our DOS cannot write that field -
the kernel does - so the remaining question is which value the kernel *expects* and
why it computes `owner = 0` here while the reference run ends up with
`owner = block+1`. The next probe is `UEFIDOS_WATCH=0D130-0D16F` to catch every
write to that header between `CS:72D1` and the first `GlobalAlloc`.

## Round 13: an undocumented opcode was aborting the kernel, and the banner appears

The kernel's first module (loaded from `WIN100.OVL` into the 32 KB block that
`CS:0B1Fh` allocates) executes the undocumented 8086 opcode `D6h` — SALC, "set AL
from carry".  Our decoder had `D4h` (AAM), `D5h` (AAD) and `D7h` (XLAT) but not
`D6h`, so the emulator stopped the program with

```
UEFI-DOS: unsupported 8086 opcode 0xD6
```

`src/emu/emu.c` now implements it (`w8(e, 0, getf(e, F_CF) ? 0xFF : 0x00);`, no
flags affected) and `src/emu/itest.c` gained two vectors (`stc; salc` ->
`AX=12FFh`, `clc; salc` -> `AX=1200h`) for 66 instruction tests.

What that changed, with `UEFIDOS_EXEC_HIGH_IMAGE=1` on the flat tree image:

| | before SALC | after SALC |
| --- | --- | --- |
| how the run ends | `unsupported 8086 opcode 0xD6` | runs to the instruction limit |
| INT 21h calls | 250 | 250 |
| INT 10h text output | none | **147 x `AH=0Eh`** |
| graphics mode | `AH=00h` mode 6, then mode 3 | same |

The 147 teletype characters spell, in order,

```
Microsoft WindowsVersion 1.01Copyright (c) Microsoft Corporation, 1985.
All Rights Reserved.Microsoft is a registered trademark of Microsoft Corp.
```

i.e. **the real Windows 1.01 startup banner** — the kernel is now past the
module-database build, past loading its first module and into its display
start-up.  The characters go through `INT 10h AH=0Eh` in a CGA graphics mode,
which UEFI-DOS still draws into the text buffer only, so nothing appears on
screen yet (see the limitation below).

The new wall: after the banner the kernel spins forever in a three-byte-stride
table scan inside the module at `0DBDh`:

```
0DBD:39B3  83 ED 03      sub  bp,3
0DBD:39B6  83 C5 03      add  bp,3
0DBD:39B9  2E 3A 66 00   cmp  ah,cs:[bp]
0DBD:39BD  75 F7         jne  0DBD:39B6
```

with `AX=3508h` and `BP` marching `371Dh, 3720h, 3723h, ...` — a linear search
for the byte `35h` over the module's own 3-byte-entry table that never matches
and never bounds-checks (`build/limit_dump.txt`).  No `INT 16h`, `INT 9` or
`INT 8` call happens in the whole run (`build/int_trace.txt` has 250 entries,
none of them keyboard related), so the value being looked up does not come from
our keyboard layer.

Still missing for a visible desktop, in the order they will bite:

1. ~~CGA text output~~ — DONE in the same round: the text services now render
   8x8 glyphs into the interleaved `B800h` bitmap when `gfx_kind != 0`
   (`cga_glyph`/`cga_set` in `src/emu/int21.c`, font in
   `src/common/font8x8.c`, 40 columns in modes 4/5, 80 in mode 6, scrolling
   shifts the bitmap).  `CGATEXT.COM` (from `tools/make_cgatext.py`) proves it:
   `CGA TEXT OK` / `ASCII 8X8 FONT` appear in the dumped frame.  The Windows
   banner still ends up invisible because the kernel paints a *whole-screen*
   mode-6 bitmap of its own afterwards, so the frame is uniformly one colour.
2. Whatever the `0DBDh:39B6h` scan is really for — the table it walks is inside
   the module we just loaded, and the value it wants (`35h`) is absent from it.

## Round 14: every DOS call now carries CS:IP, and the splash's owner is known

Change in the tooling first, because it is what made the rest visible:
`UEFIDOS_TRACE_INTS` used to print registers only, so a call could not be
attributed to a program or a module.  Each line now starts with the call site:

```
    202 INT10 at 16CD:016E AH=0F AX=0FCD BX=2732 CX=0000 DX=28D9 SI=00F2 DI=0020 ES=28D9
    203 INT10 at 16CD:0175 AH=00 AX=0006 BX=2700 CX=0000 DX=28D9 SI=00F2 DI=0021 ES=28D9
    204 INT10 at 16CD:0179 AH=0F AX=0F06 BX=2700 CX=0000 DX=28D9 SI=00F2 DI=0021 ES=28D9
    205 INT10 at 0D89:0017 AH=00 AX=0003 BX=026A CX=0004 DX=0206 SI=0000 DI=0007 ES=0000
```

### Who prints the MICROSOFT banner

147 of the 148 `INT 10h AH=0Eh` calls come from **`0D89:012C`**.  Segment 0x0D89
is inside *WIN.COM*, not inside the kernel: WIN.COM is a .COM, so a module at
image offset 0x890 sits at `PSP + 0x10 + 0x89` = 0x0D00 + 0x89 = **0x0D89** for a
PSP of 0x0D00, and WIN.COM really does carry a `LOGO` module at file offset 0x790
(image 0x890):

```
WIN.COM 0x790:  4C 4F 47 4F   E9 C0 00   ...        "LOGO", jmp +0xC0
         0x7A5:  A0 18 00 CD 10 CB                     mov al,[0x18] / int 10h / retf   (entry 7)
         0x7A3:  A0 19 00 26 A2 10 04                   mov al,[0x19] / mov es:[0x410],al
```

`[0x18]` holds 0x03 and `[0x19]` holds 0x21: the module remembers the *boot*
video mode and the equipment byte and restores both.  So the splash is WIN.COM's
own, and the final `INT 10h AX=0003` from `0D89:0017` is WIN.COM's exit path
restoring text mode after the kernel returned — not the kernel switching back.

### The kernel really does reach its display driver

With the image flush against the top (`CONFIG.SYS EXECHIGH=ON`, see below) the
kernel is loaded at 0x748B with 0x2B35 paragraphs, i.e. 0x748B + 0x2B35 = 0x9FC0,
the top of its block.  In that geometry it gets past the module-database
allocation and does this, in order:

| # | Call | Site | Meaning |
| --- | --- | --- | --- |
| 177 | `AH=3D` `"C:\WIN100.OVL"` | kernel 1B05h | open the overlay |
| 185 | `AH=3D` `"C:\WIN.INI"` | overlay 1B05h | open WIN.INI |
| 187-189 | `AH=42`/`AH=42`/`AH=3F` | overlay 481Ah/474Bh | size it, rewind, read it whole (2353 B) into `9F04:0000` |
| 191-194 | `AH=35` | overlay 6ECFh | save vectors for INT 20h/21h/24h/27h (we return the trampolines) |
| 195-200 | `AH=52`,`AH=50`,`AH=06`,`AH=50`,`AH=52`,`AH=35` | 37A8h..37DDh | its INT 21h front end re-entering DOS while it sets itself up |
| 201 | `AH=25` vector 24h = `CS:4072` | 37F2h | install its own critical-error handler |
| 202-204 | `INT 10h 0Fh / 00h=06h / 0Fh` | **driver 16CDh** | the CGA driver reads the mode, sets 640x200 mono, reads it back |

A display driver that sets mode 6 is a driver that ran.  Immediately after that
the trace stops: no further DOS call, no further `INT 10h`, and the kernel hands
control back to WIN.COM (which restores mode 3 and exits).  So the wall is
between "display driver initialised" and "shell/desktop module created".

### The interrupt dispatcher, decoded (and why it looked like an endless loop)

Windows' INT 21h front end dispatches on `AH` through a 3-byte `{AH, handler}`
table pointed at by `cs:[3716]` (= 0x3720).  A dump taken at the dispatcher entry
(`UEFIDOS_DUMP_AT=0DBD:39AE`) shows it in memory:

```
cs:[3716] = 3720
3720: 02 3CAD   3723: 09 3C93   3726: 40 3B9E   3729: 3E 3CFD   372C: 42 3CFD
3735: 57 3CFD   373B: 06 3C1E   373E: 0B 3C61   3741: 44 3B7D   3747: 08 3CC1
3750: 01 3C61   3753: 3F 3BB1   3759: 3B 3CDB   375C: 25 3CF0   375F: 48 3D52
3768: 4B 3D89   376B: 00 3E65   376E: 4C 3E76   3771: 31 39F8   3774: 35 3A90
3777: 56 20BE
```

The scan is `39AE`/`39B3`/`39B6`:

```
39ae: 2E 8B 2E 16 37   mov  cs:[3716],bp     ; bp = table base
39b3: 83 ED 03         sub  $3,bp
39b6: 83 C5 03         add  $3,bp
39b9: 2E 3A 66 00      cmp  cs:[bp],ah
39bd: 75 F7            jne  39b6              ; no bound check: a missing AH loops
39bf: 2E FF 76 01      push cs:[bp+1]        ; return into the handler
```

Entry `0x35` lands on 0x3A90, which for `AH` in 0x29..0x30 chains straight to the
previous INT 21h vector and otherwise swaps INT 24h to `CS:4072`, chains
`AH=0Eh` and `AH=3Bh`, then restores it.  That explains the earlier "3-byte
stride table walk" observation: it is the dispatcher looking for `AH`, not a
crash — and it does terminate (the ring shows the match at `BP=3774`).

One caveat about that cell: `0x3774` is both the table entry for `AH=35` *and*
the byte the dispatcher stores the searched value into at `39A9`
(`mov cs:[3774],ah`), so a dump taken at that moment always shows 0x35 there.

### The late wild jump

In the flush-at-top geometry the run does not always end cleanly: at roughly step
1.4 M the guest executes **data** at `0DBD:6603` (bytes `F0 46 00`, `00 86 E0 00`,
`SI` walking a byte table one per instruction) with an impossible frame
(`SS=0D00 SP=4E3B`) and dies with `Divide overflow in 16-bit program`.  That is a
return into memory the kernel had already given up on, i.e. a stale vector or a
stale return address, and it happens *after* the point where the desktop should
have appeared.

## New in 1.1.6: `CONFIG.SYS EXECHIGH=ON`

The geometry the kernel needs (image flush against the top of the block, PSP
low) is now selectable instead of host-only:

* `CONFIG.SYS`: `EXECHIGH=ON` (or `=Y`, `=1`; `OFF` restores the default).
  `CONFIG` prints `EXE placement: high (flush at top of block)` or `low
  (right after the PSP)`.
* Host harness: `UEFIDOS_EXEC_HIGH_IMAGE=1` does the same, and prints
  `[exe] psp=… load=… paras=… cs=… ss=…` so the arithmetic can be checked:
  `load + paras` must equal 0x9FC0.
* Implementation: `int g_exec_image_high` in `src/emu/emu.c`, used by
  `load_exe_at()` (`load_seg = 0x9FC0 - modparas` when it is set and still above
  `psp+0x10`); declared in `src/emu/emu.h`, set by `dos_read_config_sys()`.

Default stays OFF, because DOS itself loads an EXE right after the PSP and
nothing else we have tested benefits from moving it.  The Windows launcher
(`run_win1x.ps1`) writes `CONFIG.SYS` with `FILES=40`, `LASTDRIVE=D` and
`EXECHIGH=ON`, since that is the configuration in which the kernel gets furthest.

## Where the Windows 1.01 work stands after this round

* WIN.COM, the splash, the DOS-internals validation, the module database, the
  overlay open, WIN.INI, its own INT 21h front end, its critical-error handler
  and the CGA display driver all work.
* The kernel then returns to WIN.COM without creating the shell, in both EXE
  geometries (low: after the module-database allocation fails; high: right after
  the display driver initialised).
* Next instrument if this is picked up again: log the overlay *reads* (the
  reference run pages modules in from WIN100.OVL after the driver starts) and
  diff the module segments against the reference dump (`build\rd*.bin`), which
  showed modules at 0x17DB, 0x1829, 0x189F, 0x18AF, 0x1AD7, 0x1C3F.

## Round 15: an interrupt-delivery bug, and Windows' own timer-ISR installer

### The bug: the guest got exactly one hardware interrupt per run

`UEFIDOS_TRACE_IRQ=1` (new) prints every INT 8h/9h frame the emulator pushes into
a guest handler.  A full Windows 1.01 run printed **one** line:

```
[irq] vec=08 depth=0 from 0DBD:0089 to F000:23E0
```

One timer tick for a run of millions of instructions.  Two causes, both in
`emu_run()` (`src/emu/emu.c`):

1. **`irq_depth` latched at 1.**  The "handler finished" test required landing
   back exactly on the interrupted `CS:IP`/`SS:SP`, but it was only evaluated
   once every 0x1000 steps, so a handler that returned in a few hundred
   instructions was never seen returning.  Fixed by decrementing `irq_depth` in
   the `IRET` case of `step_8086()` (`case 0xCF`), which is where the frame is
   actually popped.
2. **Sampling was far too coarse.**  Interrupts were delivered only when
   `(steps & 0xFFF) == 0` and the guest happened to have `IF` set at that exact
   instruction boundary.  A kernel that runs most of its work with interrupts
   disabled (DOS kernels do) opens windows of a few instructions, so the sample
   almost always missed.  Delivery is now sampled every 0x40 steps, and a
   watchdog clears `irq_depth` after 0x30000 steps inside a handler that never
   returns (a stub that ends with `RETF 2`, or one that hangs).

`[irqdbg]` (same knob) prints the delivery conditions periodically:

```
[irqdbg] step=524288 IF=1 depth=0 ours8=1 ivt8=FFE0:F000 pe=0
[irqdbg] step=1048576 IF=0 depth=0 ours8=1 ivt8=FFE0:F000 pe=0
```

That second line is the next interesting fact: for most of the run the Windows
kernel keeps **`IF` clear**, and `INT 08h`/`09h`/`1Ch` still point at our own ROM
stub (`F000:FFE0`), i.e. Windows has not made those vectors its own.

### What the kernel is actually doing in that loop

A memory dump taken at the dispatcher entry (`UEFIDOS_DUMP_AT=0DBD:39AE`) shows
its interrupt state:

```
cs:[007A]:[007C] saved INT 21h = F000:E084        (our hooked vector, not itself)
cs:[0086]:[0088]               = F000:FFE0        (our ROM stub)
IVT 08 -> F000:FFE0   09 -> F000:FFE0   1C -> F000:FFE0   22 -> F000:FFE0
IVT 20 -> 0DBD:39A4   21 -> 0DBD:39A6   24 -> 0DBD:4072   27 -> 0DBD:399F
dispatcher table base cs:[3716] = 3720:
  02->3CAD 09->3C93 40->3B9E 3E->3CFD 42->3CFD 45->3CFD 46->3CFD 57->3CFD
  5C->3CFD 06->3C1E 0B->3C61 44->3B7D 07->3C59 08->3CC1 0A->3C6F 0C->3BEF
  01->3C61 3F->3BB1 0E->3CCB 3B->3CDB 25->3CF0 48->3D52 49->3D6E 4A->3D17
  4B->3D89 00->3E65 4C->3E76 31->39F8 35->3A90 56->20BE
```

The stack at that dump pointed at `15B7:02DC`, and the code there (module segment
0x15B7, the second module the loader allocated) is Windows' **timer-ISR
installer**:

```
15B7:02CE   cmp  byte cs:[023C],0     ; "we are inside DOS" nesting counter
15B7:02D4   jne  02F9                 ; if in DOS, skip
15B7:02D6   mov  ah,35h               ; INT 21h AH=35h = get vector
15B7:02D8   mov  al,08h               ; ...of INT 08h  -> AX=3508h
15B7:02DA   int  21h
15B7:02DC   mov  cs:[0230],bx         ; save the returned offset/segment,
15B7:02E0   mov  cs:[0232],es         ; then hook INT 08h to itself
```

So `AX=3508h` in the ring is not a random DOS call storm: the kernel is
re-entering its own "install my timer ISR" prologue, asking DOS for the INT 08h
vector each time.  Because the vector it gets back is still our ROM stub and
because the guest keeps interrupts disabled between those calls, the loop never
converges into the pass that would let the timer run the Windows scheduler.

Open leads for the next round, in order of expected value:

1. Find who calls `15B7:02CE` in a loop and why: trace `UEFIDOS_TRACE_WINDOW`
   on the *module* copy (the module segments move between runs: 0x0DBD was one,
   0x15B7 another) and log the return address of the `int 21h` chain.
2. Check whether the `cs:[023C]` "in DOS" counter is stuck: a nested
   `INT 21h` from inside the ISR prologue would leave it non-zero and the
   prologue would take the `jne 02F9` branch forever.
3. Compare the same code path on the reference MS-DOS 5.00 run
   (`python ref_snap.py <tag>`), where these vectors do get updated.

## Round 16 — the DOS-call deadlock: a chained vector must not re-read the IVT

### Symptom that started it

Every earlier round ended with the guest spinning inside Windows' own INT 21h
front end while asking DOS for the INT 8h vector (`AX=3508`) thousands of times,
and the timer ISR (`cs:[023C]`-guarded prologue at `15B7:02CE`) never actually
installed: `INT 21h AH=25h` for vector 8 was never executed.

### Root cause (a real emulator bug, not a Windows quirk)

`INT 21h AH=35h` returns the address we placed in the IVT for that vector: the
trampoline cell `TRAMP_SEG:TRAMP_SLOT(n)` (`F000:E000 + n*4`) which holds
`INT n; IRET`.  That is fine while the program has not replaced the vector.  As
soon as a program installs its own handler and then **chains** to the saved one
(the standard TSR / Windows pattern: `pushf; call far [saved]`), the CPU executes
the `INT n` *inside our own trampoline*, the emulator re-read the IVT, the IVT
now pointed at the program's hook, and the call bounced straight back into that
hook — an endless chain.  Windows' front end does exactly this:
`0DBD:3B04 pop ds / pop bp / dec bp / cli / ljmp *cs:[007A]`, where
`cs:[007A]` is the vector it saved with `AH=35h`.

Fix: `do_int` remembers the address of the `INT` instruction (`int_site_cs`,
`int_site_ip`, set in `case 0xCD:` of `step_8086()`); when that address *is* the
trampoline cell for the same vector, it enters `dos_service_call(e, intn)`
directly instead of following the IVT.  `dos_service_call()` also learned
`INT 33h`, so chaining the old mouse vector cannot terminate a program.

Evidence after the fix (host harness, `EXECHIGH`, `UEFIDOS_TRACE_IVT=1`):

```
[ivt] set 22 = 74C4:6E95 by 74C4:7063
[ivt] set 24 = 0DBD:4072 by 0DBD:37F2
[ivt] set 08 = 15B7:0244 by F000:E086     <- the timer ISR, at last
[ivt] set 09 = 1607:0199 by F000:E086     <- keyboard ISR
[ivt] set 1B = 1607:02CD by F000:E086     <- ctrl-break ISR
[ivt] set 00 = 1FA5:6437 by F000:E086
```

and the traced prologue now continues past the `AH=35h` call into the install:

```
977425 15B7:02DA AX=3508  CD 21 2E        int 21h   (get INT 8 vector)
977540 15B7:02DC AX=3508 BX=2300 ES=F000  2E 89 1E  mov cs:[0230],bx
977543 15B7:02E8 AX=2508 BX=2300           B0 08 1E
977548 15B7:02F0 AX=2508 DX=0244           CD 21 1F  int 21h (set INT 8 -> 0244)
```

### Reference cross-check (real MS-DOS 5.00 + Windows 1.01, desktop up)

`python ref_snap.py r16` in `F:\1231\_tmp\win` (6 snapshots, `build/refm_r16_*.bin`),
IVT read straight out of the 640 KB dump:

| vector | real DOS 5.00 | UEFI-DOS now |
|---|---|---|
| INT 08h | `17E5:0244` | `15B7:0244` (module base differs, offset identical) |
| INT 09h | `1835:0199` | `1607:0199` |
| INT 1Bh | `1835:02CD` | `1607:02CD` |
| INT 20h | `0FEB:39A4` | `0DBD:39A4` |
| INT 21h | `0FEB:39A6` | `0DBD:39A6` |
| INT 24h | `0FEB:4072` | `0DBD:4072` |
| INT 16h | `F000:E82E` | our trampoline |
| INT 1Ch | `F000:FF53` | `F000:FFE0` (IRET stub) |

The two module bases differ by 0x22E, which is the difference between the loaded
geometry and real DOS's; every offset matches.  Windows now hooks exactly the
same three vectors it hooks on real hardware.

### The BIOS side of the timer chain

Delivery used to be suppressed whenever the vector still pointed at us, so a
guest executing `int 8` hit the do-nothing `F000:FFE0` IRET stub and no INT 1Ch
chain existed anywhere in the machine.  `install_ivt()` now emits two real
handlers into the ROM window:

* `F000:2300` (INT 08h): `push ax / push ds / mov ax,40h / mov ds,ax /
  inc word [006C] / (carry) inc word [006E] / int 1Ch / mov al,20h /
  out 20h,al / pop ds / pop ax / iret`
* `F000:2340` (INT 09h): `push ax / in al,60h / mov al,20h / out 20h,al /
  pop ax / iret`

`vector_is_bios_irq()` tells the delivery path that "the vector is ours" no
longer means "do not deliver": a real handler is exactly what should run.
`UEFIDOS_NO_BIOS_IRQ=1` (host only) restores the old wiring for A/B runs.

Lesson learned the hard way: the EOI `mov al,20h` must come **before** `pop ax`.
Writing it after the pop clobbers the interrupted program's AL on every tick —
which showed up as the arrow-key check failing with `S=48 A=20` instead of
`S=48 A=00` (`run_tests.ps1`, "keyboard: arrow keys arrive as BIOS scan codes").

### Where Windows 1.01 stands now

* Splash → desktop dither (`1503:0760`, `AX=AAAA`, `ES=B800`, 3900 byte writes,
  full-screen 50% grey) — unchanged.
* The `AX=3508` storm is gone; the kernel installs its timer, keyboard and
  ctrl-break ISRs, and the ring no longer shows the dispatcher scan loop.
* The guest then **returns from the kernel** (`INT 10h AH=00 AX=0003` at
  `0D89:0017` = WIN.COM's LOGO entry restoring text mode), prints
  `FatalExit code =  stack overflow` on stdout, closes handles 13h..0 and
  terminates with `INT 21h AH=4Ch AL=01`.
* The fatal exit is raised by Microsoft C's stack probe in the module loader
  stub, module `1FA5`:

```
8830: pop  bx            ; bx = return address
8831: sub  ax,sp         ; ax = frame size - sp
8833: jae  884d          ; frame >= sp  -> overflow
8835: neg  ax
8837: cmp  ax,ss:000A
883c: ja   884d          ; sp-frame > [ss:000A] -> overflow
883e: cmp  ax,ss:000C
8843: jbe  8849
8845: mov  ss:000C,ax    ; remember the deepest sp seen
8849: mov  sp,ax
884b: jmp  *bx
884d: mov  al,FFh / cbw / push ax / lcall 0DBD:6429   ; FatalExit(-1)
```

  Traced: `1FA5:88B9 neg ax` (AX=F7A6) → `88BB cmp ax,ss:[000A]` →
  `88C0 ja 889B` taken → `889B jmp 884D` → `884D` prints the fatal.  At that
  moment `SS=0D00 SP=085A` and `SS:000A = FFE0`, `SS:000C = F000` — i.e. the
  "stack limit" cell the probe compares against is the PSP's saved INT 22h
  vector, because `SS` is WIN.COM's **PSP segment** at that point, not a task
  stack segment.  `AX = SP - frame size` came out as 0x085A with a requested
  frame size of 0 (the stub's stack-size table byte at `[bx]` was 0), so the
  probe fired purely on the garbage "limit".

  `0DBD:6429` is the FatalExit printer: `mov dx,014A` (= "FatalExit code = ",
  0x14 bytes) / `AH=40h` on handle 1, then either the hex code or, when the
  code is 0FFFFh, `mov dx,015F` (= " stack overflow", 0x11 bytes), then
  `mov ax,1 / call 0DBD:38DD` (FatalExit proper).

Next targets, in order:

1. Find out why `SS` is the PSP segment (`0D00`, `SP=0x085A`, a 63 KB-deep
   stack whose contents at `0890h` are a copy of WIN.COM's own code) when the
   module-loader stub runs its stack probe — this looks like the same
   "control ran into the wrong segment" failure seen earlier as
   `0DBD:D579` / `0DBD:0025` garbage video writes, not a stack problem per se.
2. Check what a Windows task's stack segment *should* look like: on real DOS
   the probe must find a small limit at `SS:000A` (only the deepest `SP` seen,
   see `8845: mov ss:000C,ax`), so on real hardware `SS` cannot be the PSP.
3. Trace who sets `SS` before the stub call (`1FA5:87F5` loads the module with
   `lcall 0DBD:1944` / `lcall 0DBD:14AD` and then `ljmp 1EBB:07CF`).


## Round 17 — the desktop is on screen (only a modal "not enough memory" box is left)

Round 17 was supposed to answer the three questions above.  It answered them,
and then the whole picture changed: **Windows 1.01 now paints the MS-DOS
Executive desktop.**  `build/win_frame3.ppm` (host harness,
`UEFIDOS_EXEC_HIGH_IMAGE=1`, ~30 M steps) shows the shell window with its title
bar ("MS-DOS Executive"), the menu bar (`File  View  Special`), the drive
buttons `A`/`B`/`C`/`D` with `C` selected, the path line `C: \`, and a modal
MS-DOS box on top of the (still empty) file area:

    MS-DOS
    Not enough memory to display entire directory.
                          [ Ok ]

The user's two screenshots (`屏幕截图 2026-11-13 101456.png`, the CGA splash,
and `...101601.png`, the same box filled with the 50 % grey desktop dither)
were taken on 1.1.6/1.1.7 and are now well behind the current state.

### 1. `UEFIDOS_TRACE_SS=1` — who changes `SS`, and to what

New host-only knob (in `step()` in `src/emu/emu.c`): every instruction that
changes `SS` prints the old/new value and the frame it left behind, compared
against the *last value seen* (so a change that happens between instructions is
reported too):

    [ss] #2455284 1409->0D00 sp=0826->0826 after 0D00:0592 next=0D00:0594 ax=00FF bx=026A ...

A full Windows start yields **13** changes:

    0D00->7496  by 748B:0000     WIN100.BIN entry, own stack
    7496->748B  by 748B:0016
    748B->7C0A  by 74C4:6524     kernel picks a task stack
    7C0A->1503  by 74C4:66A3
    1503->8B97  by 0DBD:3594
    8B97->1409  by 8FC3:002E
    1409<->15B7 (15B7:026B / 15B7:02C3)   timer ISR stack switch, six times
    1409->0D00  by 0D00:0592    the EXEC child returns to WIN.COM

That last line settles the earlier "why is `SS` the PSP" question: `0D00` is
**WIN.COM's own stack** and it appears when the EXEC'd child (the kernel)
*terminates* and `emu_exec_program_ex()` restores the parent context.  The
"FatalExit code = stack overflow" seen in round 16 is a **post-mortem**: the
kernel had already been killed, WIN.COM resumed at `0D00:0594`, and the leftover
Windows timer ISR / module code then ran on WIN.COM's stack, where the module's
stack probe reads `SS:000A` — the PSP's saved INT 22h vector (`F000:FFE0`) —
and declares an overflow.  Nothing is actually out of stack, and on real DOS the
same probe compares against a *small* value (see §3).  `UEFIDOS_HARD_STEPS` (or
the 200 M instruction budget) was what "killed the kernel" in every one of those
runs.

### 2. Two more emulator-side facts nailed down this round

* **IRQ1 really arrives.**  With `UEFIDOS_TRACE_IRQ=1` and
  `UEFIDOS_KBD='ENTER,ENTER,ENTER'`: 17 × `[irq] vec=08` (Windows' timer ISR at
  `15B7:0244`) and 3 × `[irq] vec=09` to the guest's keyboard ISR
  (`1607:0199`), all delivered while the kernel sat in its idle loop
  (`0DBD:350C` / `0DBD:3519`).  `[irqdbg]` shows `IF=1 depth=0 pe=0` and
  `ivt8=0244:15B7`, i.e. delivery conditions are healthy for hours of runtime.
* **The PIC is not emulated.**  `emu_in_port()` (`src/emu/emu.c:36`) has no case
  for 0x20/0x21, so `in al,0x20` always reads 0 and EOI writes are dropped.  The
  Windows timer ISR does `mov al,0Bh / out 20h,al / in al,20h` (OCW3 "read ISR")
  and skips its callback walk when the result is non-zero — today we always take
  the "ISR == 0" path, which happens to be what a real machine shows as well
  (the BIOS stub has already sent EOI), so this is a *correctness* gap rather
  than the current blocker.  Worth implementing anyway (ISR/IRR bits, OCW2 EOI
  forms, IMR at 0x21).
* **The kernel's idle state matches the reference.**  At 30 M steps the kernel
  is in `0DBD:3508` (`mov ax,cs:[0016] / or ax,ax / int 28h / jmp`), waiting for
  `word [28EB:0006]`; the real-DOS reference sits at `0FEB:3510` — the same
  instruction — while its desktop is up.  So the idle loop is normal; what
  differs is only what the shell managed to draw.

### 3. `FINDTEST.COM`: our find API measured against real MS-DOS 5.00

`tools/make_find_test.py` builds `FINDTEST.COM`, which calls `INT 21h AH=4Eh`
then `AH=1Ah`+`AH=4Fh` in a loop exactly the way Windows' KERNEL wrapper does
(`0x91DD:090D` / `0x91DD:095D`: re-point the DTA at the same stack buffer before
every call, `mov ah,4Fh / int 21h`, `jb` = error, `xor ax,ax` = success), and
prints the entry count, the failing `AX`, and the 43 DTA bytes after the end.

Run under real MS-DOS 5.00 in QEMU (`_tmp/win/ref_find.py`, vvfat, same two
files) the report is:

    entries=2
    first failure AX=0012
    dta=03 3F 3F 3F 3F 3F 3F 3F 3F 3F 3F 3F 30 04 00 00 00 00 00 00 00 20 A4 5E 6D 5D 62 02 00 00 46 49 4E 44 54 45 53 54 2E 43 4F 4D 00
    after-end call 1 0012      (DTA unchanged)
    after-end call 2 0012      (DTA unchanged)

and under UEFI-DOS the same, except that the **first 21 DTA bytes (DOS' private
search state) stay zero** — we keep the find state in the emulator instead of in
the DTA.  Entry count, error code and the 22-byte result area are identical.
This is now a regression check (`run_tests.ps1`: "DOS: find-next ends with error
18 and keeps the last entry (MS-DOS 5 reference)").

Conclusion: **the find API is not the bug.**

### 4. The directory-cache routine, and why the dialog is *not* its OOM path

The single `AH=4Eh` in a whole run comes from `0x91DD:0923`; the 1480 `AH=4Fh`
calls come from `0x91DD:096F`.  The caller is a directory-cache builder at
`0x91DD:27A0`:

    mov ax,0x14 / mov [0x00BE],ax        ; capacity = 20 entries
    mov bx,0x16 / mul bx                 ; 20 * 22 = 440 bytes
    push 0x40 / push dx,ax / lcall 0DBD:61EE   ; GlobalAlloc(flags 0x40, 440)
    ...                                  ; 0DBD:4FDA  = index array (20*2 bytes)
    0x280F: if count >= capacity -> 0x283F (grow by 20: GlobalReAlloc + realloc)
    0x2818: al = ss:[si+0x1E] ; if '.' skip (dot entries)
    0x282D: rep movsb 22 bytes into the cache at es:di
    0x283A: call 0x95D                   ; find-next
    0x2898: or ax,ax / je 0x2895          ; 0 = "one more", non-zero = done
    0x287B: (any of the three allocations returned 0) message box id 0x1D, then
            give up  -> "Not enough memory to display entire directory."

`UEFIDOS_DUMP_AT=91DD:287B` **never fires**, so this routine's OOM branch is not
what we see.  The dialog we get is independent of the directory contents:
4 files, 34 files and the full 154-file tree all produce a byte-identical frame
(`build/win_min2.ppm` with 4 files hashes exactly like `build/win_frame3.ppm`
with 154 files).  So the shell fails to allocate *something else* up front.

What the keyboard *does* prove: `build/win_min.ppm` (34-file tree, `ENTER,ENTER`
injected) differs from the no-key frame in exactly one 56×10-pixel rectangle at
x 292..347, y 112..121 — the `Ok` button.  So IRQ1 → Windows' INT 9 handler →
dialog work all function; the dialog either redraws the button or comes straight
back because the allocation still fails.

Open lead inside this routine: the trace shows 154 successful find-nexts (the
number of files) followed by **1326 consecutive error-18 calls** that the loop
should have stopped at.  Either a second caller repeats the same 1Ah/4Fh pair, or
the wrapper's `AX` is being clobbered between `int 21h` and the `or ax,ax` — the
next step is a window trace on `0x91DD:0960-0980` combined with a ring dump
(`build/limit_dump.txt`) taken while the failures stream.

### 5. Next targets, in order

1. Identify the allocation the shell fails: `UEFIDOS_WATCH` on the KERNEL
   module's heap heads plus a window trace over `0x0DBD:4C11-4CDD` (local heap
   allocator) and `0x0DBD:61EE/6219` (GlobalAlloc/ReAlloc), keeping the *last*
   calls rather than the first (extend `TRACE_STEPS` sampling to "first N then
   every Nth").
2. Explain the 1326 post-EOF find-next calls (see above) — if the kernel really
   does loop there, its directory cache grows by 20 entries per pass and *that*
   is what reports "not enough memory".
3. Implement the 8259 PIC subset (ISR/IRR read via OCW3, OCW2 EOI, IMR at 0x21)
   so `in al,20h` answers like hardware.
4. Re-take the reference snapshots (`_tmp/win/ref_snap.py`) and compare the
   Windows arena / heap heads with ours at the same idle point.

### Round 17b — the find state belongs in the DTA (DOS semantics), not in the emulator

`INT 21h AH=4Eh/4Fh` kept the search state in a single static `dos_find` inside
the emulator.  DOS keeps it in the **DTA** (`DTA+00h` drive, `01h..0Bh`
template, `0Ch` attribute, `0Dh..14h` resume position), which is what makes a
program able to save a DTA, run a second search, restore the first DTA and
continue where it left off — Windows 1.x' KERNEL wrapper re-points the DTA at the
same buffer before every find-next and multiplexes the shell's scans through it.

`src/emu/int21.c` now stores/loads the state in the DTA
(`find_state_store()` / `find_state_load()`, guarded by "template byte 0 is
non-zero" so a fresh DTA reports "no search" = error 18).  `FINDTEST.COM` now
shows a DOS-shaped DTA prefix (`02 3F 3F .. 30 03 00 00 00 02 00 00 00`) instead
of zeros, and the regression stays green (35/35).

It did **not** change the Windows symptom: the shell still shows the modal
`Not enough memory to display entire directory.` box (host harness) or an empty
file area with no box (real QEMU/OVMF run, `build/win1x_q1.ppm` /
`build/win1x_q2.ppm`), with exactly one `AH=4Eh` and 1480 `AH=4Fh` calls
(154 entries, then 1326 consecutive error-18s) in both cases.  Keep the fix —
it is plain DOS behaviour — but the remaining failure is elsewhere.

**Screenshot evidence now on file:** booting `UEFI-DOS 1.1.9` under OVMF with
`CONFIG.SYS` `EXECHIGH=ON` and `AUTOEXEC.BAT` = `SETVER WIN.COM/WIN100.BIN 3.30`
+ `WIN` gives the real desktop: title bar "MS-DOS Executive", the
`File View Special` menu, the drive buttons A/B/C/D with C selected, `C: \`,
the mouse cursor, the 50 % grey desktop, and no DOS box at all.


---

## Round 18 — the desktop lists its files, and the picture fills the screen

Two user-visible complaints drove this round: the desktop was letterboxed with
black bars and squeezed text, and it never showed a single file ("一直卡在这").
Both were real emulator bugs, not Windows misconfiguration.

### 1. Aspect: one integer scale for both axes letterboxed every 200-line mode

`plat_video_gfx_begin()` (`src/uefi/efi_plat.c`) picked a GOP mode at least as
big as the guest and then computed *one* integer upscale for both axes:

```c
UINTN sc = gw / (UINTN)w;
UINTN sc2 = gh / (UINTN)h;
if (sc2 < sc) sc = sc2;
```

For CGA 640x200 in a 1280x800 GOP mode that is `sc = 2` horizontally but
`gh/h = 4` vertically, so the clamp chose 2 and centred the picture with
`g_gfx_dy = (gh - h*sc)/2` — 200 rows doubled to 400 inside an 800-row panel,
i.e. black bars above and below and text at two thirds of its proper height.
A real card never did that: a 200-line mode covered the whole 4:3 screen, which
is why its pixels are about 1:2.4 tall.

The fix separates the axes. Horizontal stays an integer repeat of each source
column (`g_gfx_scale`); vertical becomes the fraction `g_gfx_vy_num / g_gfx_vy_den`
with the picture sized to 4:3:

```c
UINTN out_w = (UINTN)w * sc;
UINTN out_h = out_w * 3u / 4u;          /* 4:3 picture */
if (out_h > gh) out_h = gh;
if (out_h < (UINTN)h) out_h = (UINTN)h; /* never squeeze the guest */
g_gfx_vy_num = out_h;
g_gfx_vy_den = (UINTN)h;
```

and `plat_video_gfx_show()` maps row `y` to the destination rows
`[y*num/den, (y+1)*num/den)`, guaranteeing at least one row so nothing is
dropped. 640x200 in 1280x800 now becomes 1280x800 (2x horizontally, an
alternating 4:4:4:4 vertical step), and a 320x200 game still fills the width at
2x. Screenshot: `build/win1x_fix2.png` (before: `build/win1x_scale2.png`, black
bands, squashed text).

### 2. THE stall: a chained DOS call returned the *caller's* flags, not the result

`AH=4Eh/4Fh` is the whole file listing, and Windows' INT 21h front end does not
handle it itself — it falls through to the vector it saved at boot
(`0DBD:3B04 pop ds / pop bp / dec bp / cli / ljmp *cs:[007A]`). The vector
`AH=35h` handed out is our trampoline `TRAMP_SEG:TRAMP_SLOT(0x21)`, whose body is
`INT 21 ; IRET`. Round 16 taught `do_int()` to dispatch that inner `INT 21`
straight to the service handler instead of re-reading the IVT (otherwise the
call bounced back into Windows' hook forever). What it still got wrong is the
return: the handler sets `CF`/`AX`, then the *trampoline's* `IRET` popped the
flags that the inner `INT` had pushed — the caller's original flags — so **CF was
always cleared by the time Windows looked at it**.

The KERNEL find-next wrapper makes the consequence visible
(`0x91DD:096D` = `AH=1Ah`, `0x91DD:0971` = `AH=4Fh`):

```
95d: mov ax,ds / ... / 96b mov ah,1A / 96d int 21
96f: mov ah,4F / 971 int 21
973: jb 977          ; error -> keep AX (18h)
975: xor ax,ax       ; success -> 0
```

With CF lost, every find-next looked successful, so the directory-cache routine
at `0x91DD:27A0` never took its stop path (`2898 or ax,ax / je 2895`) and looped:
copy 22 bytes (`282D rep movsb`), `inc word [bp-4]` (`282F`), and when the count
reached `[0x00BE]` grow the array by 20 entries (`283F`: `mov ax,[0x00BE] / add
ax,0x14 / mul 0x16 / GlobalReAlloc`). `UEFIDOS_TRACE_WINDOW=91DD:2790-28C0`
showed 1480 iterations with the counter at 1479 and a 0x80E8-byte realloc
request, which is exactly the "Not enough memory to display entire directory"
box (host harness) or a busy cursor that never paints the list (UEFI run).

**Fix** (`src/emu/emu.c`, `src/emu/emu.h`): the trampoline dispatch path records
the flags the service produced together with the stack position of the frame the
upcoming `IRET` will pop; `case 0xCF` applies them when `SS:SP` still match:

```c
dos_service_call(e, intn);
e->iret_fl_ok = 1;
e->iret_fl_ss = e->ss;
e->iret_fl_sp = e->sp;
e->iret_fl_val = e->flags;
```

```c
if (e->iret_fl_ok && ss_before == e->iret_fl_ss && sp_before == e->iret_fl_sp)
    e->flags = (u16)((e->flags & ~0x0FD5) | (e->iret_fl_val & 0x0FD5));
e->iret_fl_ok = 0;
```

That is precisely what the real DOS kernel does — it writes the result flags
into the caller's saved frame, so `CF` survives the `iret` of a handler that was
entered by a `pushf; call far` chain.

### Evidence

New host-only knob `UEFIDOS_TRACE_FIND=1` writes `build/find_trace.txt`, one line
per `AH=4Eh/AH=4Fh` with the state recovered from the DTA and the result
(`[find] 4F pat=??????????? attr=30 dir=2 idx=155 rc=1 name=`).

- before the fix: **1481 lines**, `idx` stuck at 155 with `rc=1` and the caller
  looping anyway; the KERNEL cache reached 1479 entries.
- after the fix: **156 lines**, the last one `idx=155 rc=1`, and Windows paints
  the listing.

The regression `AH=4Eh/4Fh` check passed both before and after this bug, because
it asserts `AX=0012` and the DTA contents — the DOS *answers* were right all
along; only the flag delivery through a chained call was wrong. That is worth
remembering when a compatibility suite is green but a real program still fails.

Real MS-DOS 5.00 renders the same tree for comparison: `python
F:\1231\_tmp\win\ref_winshot.py r19` boots the DOS 5 floppy with the Windows
tree as a vvfat IDE disk, types `c:` + `win`, dumps `pmemsave 0xb8000 16384`
after 25/40/60 s and decodes the CGA bitmap (`(y&1)*0x2000 + (y>>1)*80`, two
bank-interleaved 8 KB halves) into `build/refwin_r19_2.png` — five columns of
files, no dialog, permanent. Our UEFI run (`build/win1x_fix2.png`) now shows six
columns plus a scroll bar for the same directory; the difference is layout, not
contents.

### Timing note for reproducing this under QEMU

`_tmp/win/win1x_shot.py` takes `--wait=<seconds>` **with an equals sign**; a bare
`--wait 400` leaves the flag unparsed and the number becomes the screenshot tag,
so the shot is taken after the default 40 s. Forty seconds is *not* enough: the
emulated guest needs roughly 20 M instructions before the desktop is complete, so
the first screenshot still shows the pre-paint screen with the busy cursor. Use
`--rebuild --wait=420` (the window then shows the full listing, exactly like
`build/win1x_fix2.png`).

### 3. `AH=3Eh` on a bad handle returned error 15, MS-DOS 3.3+ returns 6

Windows 1.x closes every handle it believes it owns on the way out
(`0DBD:391E AH=3E BX=0013..0000`) and prints the code, so the difference is
visible in its cleanup trace: five handles said "DOS error 15" where a real
DOS says 6. `case 0x3E` now maps any close failure to error 6 instead of the
shared `dos_error_code()` table.

### Still open

- **The mouse never moves.** A full run makes **zero** `INT 33h` calls, which
  means Windows never even asks for a mouse: the boxed icon in the middle of the
  screen is the CGA busy/hourglass pointer at its home position, not a live
  arrow. Windows 1.x does not pick drivers from `WIN.INI` — the tree has
  `MOUSE.DRV`, `MSMOUSE1/2.DRV`, `LMOUSE.DRV`, `JOYMOUSE.DRV`, `NOMOUSE.DRV` and
  even `SYSTEM.DRV`, but no `SYSTEM.INI`, and the only DOS-opened files during
  startup are the overlay and `WIN.INI` (four `AH=3Dh` opens in total), so the
  display/keyboard/mouse configuration comes from inside `WIN100.OVL`, i.e. it
  is baked in by SETUP. Getting a pointer therefore means running Windows 1.01
  `SETUP` and answering "Microsoft Mouse (Bus/Serial)". Our `INT 33h` side is
  fine (`MOUSETST.COM` passes) and the firmware simple-pointer protocol feeds it
  (`plat_mouse_poll()`), so that experiment is cheap once SETUP is driven.
- The kernel still returns to WIN.COM when the harness kills it
  (`UEFIDOS_HARD_STEPS`/step budget) and the module stub then reports a bogus
  `FatalExit code = stack overflow` because it probes `SS:000A` on WIN.COM's PSP
  stack, where that word is the saved `INT 22h` vector — a post-mortem artefact,
  not a real overflow, and unchanged by this round.

## Round 19 -- the "Change Disk" dialog, the aspect ratio and the mouse

### A missing font blocks the run, and the dialog cannot be answered

The user's QEMU run stopped on `Change Disk / Insert COURD.FON disk in drive A:`
and then exited by itself.  That tree is an incomplete SETUP output: of the 17
`*.FON` files on the media it has only 14, and the three it lacks are exactly
the `Set #5` trio its CGA driver asks for -- `COURD.FON`, `HELVD.FON`,
`TMSRD.FON`.  Copying those three in (`F:\1231\_tmp\win\w101run\WINDOWS`,
now 31 files) makes the very same installed tree paint the desktop with the
`C:\WINDOWS` listing (`build\win_run2.png`), no dialog.  Reproduced
deliberately by deleting only `COURD.FON` from a good tree: byte-identical
dialog (`build\win_nofont.png`), so the message names the first missing file,
not the whole set.

`run_win1x.ps1 -Installed` now checks 23 runtime files (`WIN.COM`, `WIN100.BIN`,
`WIN100.OVL`, `WIN.INI`, `MSDOS.EXE`, `CGA.DRV`, `SYSTEM.DRV`, `KEYBUS.DRV`,
`COMM.DRV` and the font set `COURA/HELVA/TMSRA/COURC/HELVC/TMSRC/COURD/HELVD/
TMSRD/HIFONTS/LOFONTS/ROMAN/SCRIPT/MODERN`) before it writes `AUTOEXEC.BAT` and
prints a `WARNING: N file(s) missing from <dir>` block naming them.

### CGA aspect ratio

`plat_video_gfx_begin()` used one integer upscale for both axes, so 640x200 in a
1280x800 GOP mode became 1280x400 centred (`dy=200`) -- black bars above and
below plus squashed text.  It now scales horizontally (`g_gfx_scale`) and maps
rows through a rational `g_gfx_vy_num/g_gfx_vy_den` so the picture is always
4:3 (`out_h = out_w*3/4`), which is what a 200-line CGA frame actually looks
like on a 4:3 monitor.  Verified full-screen in QEMU (`build\win1x_fix2.png`).

### Mouse: this install has no pointing device

`UEFIDOS_TRACE_MOUSE=1` (new knob, `src/emu/int33.c`) proves what the INT 21h
trace could not: with the desktop up, a scripted
`UEFIDOS_MOUSE='20,10,0; 20,10,1; -20,-10,0'` injection and several runs, the
guest makes **zero `INT 33h` calls** -- and it never opens a `*.DRV` either (the
only `AH=3Dh` opens are `WIN100.OVL`, `WIN.INI` and the `.FON` files).  Adding
`mouse=MSMOUSE1.DRV` or
`device=Microsoft Mouse (Bus/Serial),MSMOUSE1.DRV,COM1:` to `WIN.INI` changes
nothing: Windows 1.01 has no `mouse` key/string at all in `WIN100.BIN` (the only
`MOUSE` hits there are the driver-module name table `SYSTEM/KEYBOARD/MOUSE/
DISPLAY/SOUND/COMM/KERNEL/GDI`), and `SETUP.EXE`'s string pool
(`MSMOUSE1.DRV` / `MSMOUSE2.DRV` / `NOMOUSE.DRV` / `MOUSE.DRV`) shows the choice
is compiled into `WIN100.BIN`/`WIN100.OVL` by SETUP.  So the pointer needs a
SETUP run with a pointing device selected -- our `INT 33h`
(`src/emu/int33.c`, `MOUSETST` check passes) and the firmware simple-pointer
path (`plat_mouse_poll()`) are both ready for it.


## Round 20 -- the mouse: Windows 1.x never calls INT 33h

### Why the pointer never moved

A full Windows 1.01 run makes **zero** `INT 33h` calls (`UEFIDOS_TRACE_MOUSE`,
`build/mouse_trace.txt` is empty), and the only files it opens are `WIN100.OVL`,
`WIN.INI` and the fonts -- no `*.DRV` is loaded at run time.  The pointing
device is *linked into the kernel by SETUP*:

| SETUP choice | driver | what it talks to |
| --- | --- | --- |
| 1 `NOMOUSE.DRV` | none | nothing (the desktop still runs, no pointer) |
| 2 `MOUSE.DRV` | Microsoft Mouse (Bus/Serial) | the InPort card at ports `23Ch`-`23Fh`, IRQ 5 |
| 3 `MSMOUSE1.DRV` | Mouse Systems / VisiOn (COM1) | the serial port (its single `CD 33` is in the *uninstall* path) |
| 4/5/6 | `MSMOUSE2.DRV` / `LMOUSE.DRV` / `JOYMOUSE.DRV` | COM2, Logitech serial, joystick port |

So a tree installed with "no pointing device" cannot be given a pointer at all:
its `WIN100.OVL` contains no driver to drive.  An option-2 install links the
InPort driver (`WIN100.OVL` then holds `Microsoft Mouse` and `Bus/Serial`, and
`[ivt] set 0D = 167D:0020` shows Windows arming IRQ 5).

### The emulated InPort card

`src/emu/emu.c` now answers the card's four registers:

* `23Fh` control -- writing `0x91` (or `Ctrl+0`, `0xA5` in 1.04) latches `5Ah`
  into `23Dh`, which is what the driver's presence probe reads back;
* `23Eh` command -- the nibble selector the driver writes before each read; a
  read returns the register with its low four bits set (Round 37 -- Windows 1.04
  needs those reads to differ, and echoing the written byte made it reject the
  card);
* `23Dh` latch -- `5Ah` after a reset;
* `23Ch` data -- `90h` X low, `B0h` X high, `D0h` Y low, `F0h` Y high, `00h`
  ends the packet and restarts the counters.

The values are **movement counters, not a position**: the driver assembles
`shl ax,4 / or al,ch / cbtw`, i.e. a signed 8-bit delta since the last packet.
Two details cost real debugging time:

* the buttons may only ride on the `00h` read, because the driver shifts the
  motion nibbles left by four **without masking** -- extra bits in the high
  nibble corrupt the delta (that bug parked the pointer in a corner);
* Windows' CGA pointer advances about 11 pixels per X count and 20 per Y count,
  so the card reports `1/11` and `1/20` of the host delta and carries the
  remainders (measured with `UEFIDOS_MOUSE='20,10,0; ...'` on the host build:
  a (16,0) event lands the pointer 43 pixels to the right).

### The UEFI side: a Simple Pointer protocol that never speaks

Under QEMU/OVMF the firmware *does* expose `EFI_SIMPLE_POINTER_PROTOCOL`
(`mouse: EFI simple pointer protocol present`) but never reported a single
state, even though QMP `input-send-event rel` demonstrably reaches the firmware
(the same channel types `dir` into the UEFI shell).  `plat_mouse_poll()` now
falls back to the controller itself: after five polls of silence it sends `0xA8`
(enable aux), clears the aux-interrupt bit in the 8042 command byte, then
`0xF6`/`0xF4` and reads 3-byte packets straight from port `60h` whenever port
`64h` reports "output buffer full, data from aux".  The first packet arrives as
soon as QEMU injects motion, so the firmware path is bypassed, not repaired.

Three PS/2 packet traps, all of them hit here:

* byte 0 always has bit 3 set -- use it to resync after a stray byte;
* `0xFA`/`0xAA` (controller ACKs) have bit 3 set too and are **not** packets;
  treating one as the first byte desynchronises the stream into huge deltas;
* the signs live in bits 4 (X) and 5 (Y); bits 6/7 are the overflow flags.
  Reading bit 7 as a Y sign turned a five-count move into 251 and slammed the
  pointer into the bottom of the screen.

`plat_pump_events()` (a 1 ms `gBS->Stall()` every 8 ms of emulated time) gives
the firmware's own input drivers a chance to run their callbacks -- a tight
emulation loop otherwise keeps them parked.

### Verification

`F:\1231\_tmp\win\qmp_mouse.py` boots `build\w101m.img` (the option-2 install
tree), waits for the desktop, injects `rel` motion through QMP and screendumps
before/after.  After the fixes the pointer is drawn and follows the input:
`build\qmp_q11_b.png` shows it at (363,119) after `(64,40)` of injected motion
from the centre, and clicks reach Windows (the file list scrolls).  On the host
build the same path is proven with `UEFIDOS_MOUSE`/`UEFIDOS_MOUSE_WAIT`.

### What a user has to do

The install must contain the bus-mouse driver: run SETUP and answer the
pointing-device question with `2` (Microsoft Mouse (Bus/Serial)).  There is no
runtime way to add it afterwards -- the driver lives inside the kernel image
that SETUP builds.

### Still open

* the 1.04 install dies in a font renderer (`idiv cx` with a zeroed
  `DS:05A6`) before it can paint anything but the title bar;
* the pointer speed above is calibrated to roughly 0.7 px per host count in X
  and 0.5 in Y -- correct in direction, still a bit slow;
* the PIC is still not emulated (`in al,20h` always reads 0), so the Windows
  timer ISR's IRQ-in-service probe never sees its own bit.

## Round 22 -- a ready-to-run tree with a working mouse

Windows 1.x has no runtime mouse driver: SETUP links the chosen pointing device
into WIN100.OVL, and a tree installed with "No pointing device" can never show a
pointer. No WIN.INI key changes that -- a bus-mouse install and a no-mouse
install differ only by the ``device=Epson FX-80,EPSON,LPT1:`` printer line. The
two cures are (a) re-run SETUP and answer 2 "Microsoft Mouse (Bus/Serial)", or
(b) use a tree that was installed that way.

``_tmp\win\mk_busmouse_tree.py`` builds (b) from the 5.25" 1.01 SETUP output in
``_tmp\win101f\c2`` (its install directory came out as ``WINDOWSH`` through a
duplicated keystroke; it is renamed to ``WINDOWS``), adds the three "Set #5"
fonts (COURD.FON / HELVD.FON / TMSRD.FON without which the desktop dies asking
for "Insert COURD.FON disk in drive A:"), drops in the real 41,904-byte
``MSDOS.EXE`` shell (SETUP only writes a one-byte placeholder), and writes
CONFIG.SYS (``FILES=40`` / ``LASTDRIVE=D`` / ``EXECHIGH=ON``) plus AUTOEXEC.BAT
(``SETVER WIN.COM 3.30`` / ``SETVER WIN100.BIN 3.30`` / ``SETVER MSDOS.EXE 3.30``
/ ``CD \WINDOWS`` / ``WIN``). The tree's ``WIN100.OVL`` (214,080 B) contains the
``Bus/Serial`` driver, so Windows probes the InPort card at 23Ch-23Fh, installs
INT 0Dh and draws a pointer.

``_tmp\win\mkmouse_img2.py <tree>`` images such a tree into
``build\w101m.img`` with the current ``build\BOOT*.EFI``;
``_tmp\win\qmp_mouse.py --wait=70 <tag>`` boots it under QEMU with ``-qmp``,
injects relative motion plus clicks and screendumps
``build\qmp_<tag>_a.ppm`` / ``_b.ppm``. Verified with the 1.1.13 binary: the
pointer follows the injected motion (frame diff bbox x 10..739 y 176..507).

Also fixed in this round: ``plat_mouse_present()`` in ``src/uefi/efi_plat.c``
still printed ``mouse: EFI simple pointer protocol present`` to the serial
console on every boot -- a leftover diagnostic from Round 21 that split the
console mirror and could make the QEMU smoke test miss its
``Hello UEFI-DOS!.`` marker. The print is gone.

## Round 23 -- the bus mouse: buttons, packet reset and speed

The pointer moved but nothing could be clicked.  Three separate defects, all in
the emulated card (`src/emu/emu.c`), found by tracing the driver at the register
level (`UEFIDOS_TRACE_PORT=1`) and disassembling `MOUSE.DRV`:

1. **The button bits live in the Y-high read, in its *upper* nibble.**
   `MOUSE.DRV` file 0xB12 (in the kernel at `167D:0054`) does

   ```
   b1d mov al,90 / out dx,al (0x23E) / in al,dx (0x23C) / and al,0F / mov ch,al
   b2b mov al,B0 / out / in / shl ax,4 / or al,ch / cbw        -> X delta
   b3e mov al,D0 / out / in / and al,0F / mov ch,al
   b4c mov al,F0 / out / in / shl ax,4 / mov di,ax / or al,ch  -> Y delta
   b60 xor ax,ax / out dx,al                                    (packet end)
   b66 mov ax,di / not ax / mov dl,ah / shr dl,3 / and dx,1     -> LEFT  (active low)
   b98 mov al,ah / and ax,2                                     -> RIGHT (active high)
   ```

   Only the 0xF0 read is taken without `and al,0F`, so the byte there is
   `(switches << 4) | y_high`, and all three switches are **active low**:
   bit 7 = left *released*, bit 6 = middle *released*, bit 5 = right
   *released*, i.e. an idle card reads `0xE0` and a left press reads `0x60`.
   We returned `0x00`, so the driver computed "left button held down" on every
   packet and Windows never saw a fresh press.

2. **The movement counters were reset on a read the driver never performs.**
   Selecting `00h` on `0x23E` closes the packet; the reset was written into the
   `0x23C` read path instead, which `MOUSE.DRV` only enters for the four nibble
   reads.  Every later interrupt therefore re-reported the same delta, and
   Windows saw a permanent drag -- which is why a menu title highlighted but its
   menu never opened.  The reset now happens on the `0x23E = 00h` write.

3. **The speed was 5-10x too slow.**  Measured with a single scripted event:
   60 host counts moved the CGA pointer +122 px, 40 counts moved it +80 px, so
   Windows' pointer advances 2 pixels per reported count in both axes.  The card
   used to report `host/11` (X) and `host/20` (Y) -- about 20 counts of hand
   movement per pixel, i.e. the "huge lag".  It now reports **every** host count,
   so one PS/2 count (about 1/100 inch of hand travel) moves the pointer 2
   pixels and the whole 640-pixel screen is ~8 cm of hand movement away.
   `CONFIG.SYS MOUSESPEED=n` overrides it (n = host counts per reported count:
   2 is half as fast, 4 needs very fine control) and the host harness can use
   `UEFIDOS_MOUSE_SCALE=n` (or `nx,ny`).

Verified in the host harness with `UEFIDOS_MOUSE='-254,0,0; -56,20,0; 0,0,0;
0,0,1; 0,0,0; 0,0,1; 0,0,0'`: the pointer travels from the middle of the list to
the left column and the double-click raises Windows' own
`MS-DOS / Cannot run COURD.FON / Ok` box -- a press/release pair Windows acted
on.  Pointer displacement matches the injected counts 1:1 after the scale
change (`build\cm3.png`, `build\cd1.png`).

The packet sequence after the fix, straight out of the port trace
(`UEFIDOS_TRACE_PORT=1`, `UEFIDOS_MOUSE='30,10,0; 30,10,0; 0,0,1; 0,0,0;
0,0,2; 0,0,0'`): four reads per packet (`0x23C` values `0F 00 05 E0` = X low,
X high, Y low, Y high-of-an-idle-packet), then the button bytes `60` (left
down), `E0` (released), `C0` (right down), `E0` (released) -- exactly the
active-low encoding the driver expects, and 24 `in 23C` reads for 6 packets
proves the counters restart per packet.

## Round 24 -- the timer interrupt no longer runs on the host clock

Windows 1.01 would sometimes start, show the desktop and then die with
``FatalExit code = stack overflow`` -- the false "stack overflow" the module
stubs report when they are entered on the wrong stack (Round 16).  It happened
in one QEMU boot and not the next, while the host harness reached the desktop
every single time, which pointed at something that is *not* part of the guest
state: the timer interrupt was timed with ``plat_ticks_ms()``, i.e. off the host
clock.

That makes the interrupt rate depend on how fast the emulator happens to run.
The host harness executes ~6M instructions/s, so a 55 ms tick is one interrupt
per ~330000 instructions.  A UEFI session under OVMF is far slower (the input
pump calls ``gBS->Stall`` every 8 ms), so the same 55 ms is one interrupt per a
few thousand instructions -- tens of times more timer interrupts per instruction
than the host harness, and far more than the 18.2 Hz of a real PC.  Windows 1.x
is very sensitive to a timer interrupt landing inside one of its critical
sections (its own ISR keeps its saved ``SS:SP`` in a single word at
``cs:[0238]``/``cs:[023a]`` and guards the DOS front end with the counter at
``cs:[023c]``), and the visible result was the "stack overflow" FatalExit.

The tick is now counted in **emulated instructions**: one timer interrupt (and
one bump of the BIOS tick counter at ``0040:006C``) every 16384 steps, which is
18.2 Hz on an original PC (300k instructions/s).  Host harness and UEFI now see
the same interrupt pattern for the same guest code, so a failure reproduces in
the fast harness instead of only in QEMU.  ``UEFIDOS_TICK_STEPS=<n>`` overrides
the period in the host harness for experiments.

## Round 25 -- the timer interrupt nested inside Windows' own handler

### Symptom

Under a UEFI session Windows 1.01 comes up, draws the MS-DOS Executive with the
directory listing, answers the mouse and clicks -- and then, minutes later, prints

```
FatalExit code =  stack overflow
```

and drops back to `C:\WINDOWS>`.  It happens with the mouse being moved, with
clicks and with **no input at all**, and it never happens in the host harness
(which happily runs 400M instructions idle).  Because it is intermittent
(deaths were observed 137 s, 164 s, 169 s, 228 s, 364 s and 612 s after the
desktop appeared) it looked like a timing fault from the start.

### Instrumenting a UEFI-only failure

The guest RAM of the emulator is a firmware `AllocatePool` buffer, so the QEMU
monitor's `pmemsave 0 ...` reads firmware leftovers, not the guest (655360 zero
bytes -- an easy trap).  It can be located in one full RAM dump by looking for
the two vectors Windows installs back to back at guest offset 0x80:

```
INT 20h -> 0DBD:39A4     bytes A4 39 BD 0D
INT 21h -> 0DBD:39A6     bytes A6 39 BD 0D
```

`F:\1231\_tmp\win\qmp_memfind.py` / `qmp_ffind.py` dump the whole 256 MB of RAM
once, find the base (here `0xCE9D018`), then `pmemsave` 640 KB / 1 MB around it
every few seconds while watching the serial log for `FatalExit`.  Findings:

* the BIOS tick counter at `0040:006C` grows by ~174 per 10 s of wall clock, i.e.
  17.4 Hz, exactly the step-based 1:16384 tick -- the guest's clock is correct;
* only ~170 bytes of guest memory change between samples, and they are the timer
  ring at `2933:0004` (10-byte records), the seconds counter at `292F:0008` and
  the BDA tick -- there is **no** slow leak that could exhaust a stack;
* phantom input is not the cause either: with a temporary log in
  `plat_kbd_poll()` / `plat_mouse_poll()` a 15-minute idle run produced **zero**
  key or mouse events from the UEFI side.

So the corruption had to be something the emulator does to the guest, rarely and
at an arbitrary moment.

### Root cause

The emulator delivers a hardware interrupt by pushing FLAGS:CS:IP and jumping to
the guest's vector, and it kept a single flag, `irq_depth`, to stop a second
interrupt from landing inside a handler:

```c
case 0xCF:                     /* IRET */
    ...
    if (e->irq_depth > 0) e->irq_depth--;
```

Windows chains itself to the vector it saved, so its timer ISR at `15B7:0244`
runs `lcall *cs:[0230]` -- and the vector it saved is the BIOS stub at
`F000:2300`, which ends in its own `IRET`.  That inner IRET cleared `irq_depth`
**in the middle of the Windows ISR**, and from then on the guard was gone for the
rest of the handler.  The Windows ISR is the one piece of code in the system that
switches stacks while it holds interrupts open:

```
17E5:025x  cmpb $0x0,%cs:0x23d / je -13   ; another instance inside?
           cmpb $0x1,%cs:0x23c / jne     ; nesting counter
           incb %cs:0x23c
           pushf
           lcall *%cs:0x230              ; chain to the BIOS INT 8 stub  <-- IRET here
           cli
           mov %ss,%cs:0x23a             ; save the interrupted SS
           mov %sp,%cs:0x238             ; save the interrupted SP
           push %cs ; pop %ss
           mov $0x230,%sp                ; ... and run on cs:0230
           sti
```

A timer tick delivered right after the chained call lands *inside* that switch:
it pushes its frame on the old stack, the nested entry overwrites
`cs:[0238]/[023A]` (the outer instance's return SS:SP) and the nesting counter
`cs:[023C]`, and when the frames unwind the guest returns to a stack pointer that
no task owns any more.  The damage is not immediate -- the kernel keeps running
on corrupted bookkeeping until a stack-space probe fires and prints
`FatalExit code = stack overflow`.

### Fix

`inject_irq()` now records where its frame sits (`irq_frame_ss`/`irq_frame_sp`
in `Emu`) and only the IRET that pops **that** frame ends the interrupt:

```c
if (e->irq_depth > 0 && ss_before == e->irq_frame_ss && sp_before == e->irq_frame_sp)
    e->irq_depth--;
```

A chained handler's IRET (different SS:SP) no longer releases the guard, so no
interrupt can be injected while a guest handler is still open -- which is also
what the real 8259 does by keeping IRQ0 in service until EOI.  The step watchdog
(`irq_steps > 0x30000`) still frees a handler that never returns through IRET.

Host-side A/B switch for future work: `UEFIDOS_IRQ_OLDGUARD=1` restores the old
"any IRET ends the interrupt" rule, and under `UEFIDOS_TRACE_IRQ=1` the emulator
prints how often a tick has to wait:

```
[irq] tick held back: guest handler still open at 1607:0267 depth=1 (count 12)
```

That counter reaches ~130 per 200M host instructions, i.e. without the fix about
one timer tick in twenty was injected on top of a running handler.

### Seeing a fatal exit inside a UEFI session

The guest's own fatal message used to be the only symptom: no registers, no
stack, no serial.  The step ring (previously host-only) is now built into every
binary, and when the guest writes the text `FatalExit` (INT 21h AH=40h, either to
the console or to a file) the emulator dumps to the serial console:

* `[ring] guest reported a fatal exit: last steps` -- the last 200 instructions
  with CS:IP, AX/BX, SP/SS, DS/ES, BP, SI, DI and the first six bytes at IP;
* `[ring] stack at SS:SP` -- the 24 words at the stack pointer, each annotated
  with the far pointer it looks like (`seg:off`), which is what identifies the
  caller of the fatal path.

It is harmless (a few lines on serial, once per session) and it is the only tool
that works when the failure cannot be reproduced in the fast harness.

### Measured result, and what is still open

| build | idle | with mouse |
| --- | --- | --- |
| 1.1.16 (guard released by any IRET) | died at 137 s, 164 s, 228 s, 612 s | died at 228 s, 364 s |
| 1.1.17 (frame-accurate guard) | 792 s, 950 s alive; one death at 612 s | 720 s alive; deaths at 182 s (twice) |

The frame-accurate guard removes a real emulator defect, but it does **not** end
the intermittent exit: the same `FatalExit code =  stack overflow` still shows up
in roughly half of the runs.  The step ring now says exactly where it comes from.

### The fatal exit is a false stack probe inside a module

The ring catches two things that repeat in every run that dies:

```
[ring] last INT 21h calls (AH at caller)
0DBD:4A0C AH=1A       ; kernel: set DTA ...
0DBD:4A0C AH=50       ; ... get PSP          (a find/list storm)
0D00:03C4 AH=41       ; delete the swap file
0D00:04E4 AH=19       ; get drive
0D00:04E4 AH=0E       ; set drive
0D00:03D0 AH=3B       ; chdir
0D00:03D4 AH=4D       ; get return code
0DBD:643E AH=40       ; "FatalExit code = "
```

i.e. the message is the *last* thing the kernel does, after it has already
restored the DOS environment -- so nothing in that sequence is the cause, it is
the post-mortem.  The cause is in the stack:

```
SP+0014 885C     (return address inside module 1FF7)
SP+0016 1FF7     (module segment)
SP+0018 FFFF     (the code passed to FatalExit)
```

so a module's stack-probe thunk decided there was no stack.  That thunk
(`1FF7:88A2`) is the 1.01 module entry stub:

```
88A2: 5B              pop  bx              ; return address
88A3: 2E 8B 17        mov  dx,cs:[bx]      ; frame size
88A6: 43 43           inc bx / inc bx
88A9: 55              push bp
88AA: 8B EC           mov  bp,sp
88AC: 1E              push ds
88AD: 8E D8           mov  ds,ax          ; ax = the module's data segment
88AF: 33 C0           xor  ax,ax
88B1: 8A C2           mov  al,dl
88B3: D1 E0           shl  ax,1           ; ax = frame * 2
88B5: 2B C4           sub  ax,sp
88B7: 73 E2           jae  889B
88B9: F7 D8           neg  ax             ; ax = sp - frame  (0x085A here)
88BB: 36 39 06 0A 00  cmp  ss:[000A],ax   ; <-- reads the limit from SS
88C0: 77 ...          ja   884D           ; limit >= new sp  =>  "no stack"
```

The limit is read from **SS**, not from DS, because a Windows module runs with
SS == its own segment.  In the dying run SS was `0D00` -- **WIN.COM's PSP** -- so
`ss:[000A]` was the PSP's saved INT 22h vector, `F000:FFE0` = 0xFFE0, and every
stack pointer looks like an overflow (`0xFFE0 >= 0x085A`).

The `SS` ring (also printed by the fatal trace) shows what the segment normally
looks like, and that the module's own entry thunk switches it correctly:

```
SS 3137->1FF7 at 1FF7:5BE3 SP=1A8A     ; module entry: switch to its own stack
SS 1FF7->3137 at 1FF7:5CF8 SP=5BBC     ; ... and restore the caller's
SS 0D00->1FF7 at 1FF7:5BE3 SP=0858     ; same entry, but called from WIN.COM's PSP stack
```

so the remaining defect is *why a module is entered from WIN.COM's stack* at all
(and why the probe then reads the limit through SS).  Both `UEFIDOS_TRACE_*` and
the two rings are shipped so the next report can be decoded the same way; the
open question is which guest path enters module 1FF7 from the parent's stack.

## Round 26 -- double-click did nothing: guest time was not real time

Symptom: the desktop was up and a click selected a row, but double-clicking a program or a
directory never opened it -- neither in QEMU nor in the host harness, and `Enter` on the selected
row did nothing either (Windows 1.01's Executive has no keyboard "open", so that was a red
herring).

Two independent causes, both in the emulator:

1. **The timer tick ran on emulated steps, so guest time ran at the emulator's speed.**  One tick
   was a fixed `0x4000` (16384) steps, which is 18.2 Hz only for a machine executing ~300k
   instructions/s.  The UEFI build gets through the guest about four times faster, so Windows'
   time (which it takes from the timer interrupt) advanced ~4x faster than the wall clock:
   `DoubleClickSpeed=500` was over between two presses a human makes 160 ms apart, so the second
   click was a fresh single click and nothing opened.
2. **A pending keyboard/mouse packet could be dropped.**  `emu_run()` consumes the pending flags
   inside one 1-in-64-step sample and only delivers *one* interrupt per sample (a second one would
   land inside the first handler's prologue).  The old code cleared `kbd_irq_pending` /
   `bus_irq_pending` first and then skipped the injection when that sample had already delivered
   the timer -- and a lost mouse packet is not just a lost movement: the button state is read out
   of the card when the driver acknowledges the packet, so a dropped press/release packet means
   Windows never sees the click at all.

Fixes:

- `timer_pace(u64 total, u32 now_ms)` in `src/emu/emu.c` (called from the same 1-in-1024-step
  sample that already asks the platform for the time) measures the real steps/ms and resizes
  `g_tick_period` with `per = (dsteps * 55) / elapsed` so that 18.2 ticks fit into one wall second;
  the trigger stays step-based, so the interrupt still lands between two instructions.
  `UEFIDOS_TICK_STEPS=n` (host only) still forces a fixed period for reproducible runs.
- `Emu.bios_ticks` (`src/emu/emu.h`) counts the ticks and is what gets written into `0040:006C`;
  the previous `total / period` expression would drift now that the period moves.
- Pending `kbd_irq_pending` / `bus_irq_pending` are only consumed when the injection really
  happens (a flag stays pending for the next sample instead of being thrown away); the "no guest
  handler hooked" case still drops it, because nobody could ever read it.

Verification:

- Host harness (`UEFIDOS_MOUSE` press/release pairs 150 ms apart, tree `F:\1231\_tmp\win\w101mouse`):
  `build\hm1.png` -- the CALENDAR window opens with `WIN.INI` untouched (`DoubleClickSpeed=500`).
- QEMU/OVMF, QMP injection (`_tmp\win\qmp_mouse2.py m2e --gap=0.08 --preclick=0`): the 160 ms
  double-click now raises Windows' own `MS-DOS / Cannot run SCRIPT.FON / [Ok]` dialog
  (`build\m2_m2e_3.png`); before the fix the same run only repainted the selection.
- `run_tests.ps1`: 35 passed, 0 failed; itest 66/66.

Menus: Windows 1.0 opens a menu bar title only **while the button is held** (press on `File`,
drag to the command, release) -- a click-and-release just flashes the title.  Evidence:
`build\hmenu.png` (click) versus `build\hmenu2.png` (press held: the `View` menu is open).  This
is documented in the new usage guide `docs/windows1x-guide.md`.

Still open: the soak run (`_tmp\win\qmp_soak.py`) still ends with `FatalExit code = stack overflow`
after ~182 s of mouse activity; the module-1FF7 stack-probe/SS evidence in Round 25 applies.

## Round 27 -- the 8259A PIC answers like hardware, and the stack probe goes on record

The intermittent `FatalExit code =  stack overflow` (a few minutes into a session,
always with the desktop up and healthy) is still **not** fixed.  This round adds
two things that make it visible instead of mysterious, plus one genuine hardware
fidelity gap.

### The PIC had no registers

`emu_in_port()` had no case for ports 20h/21h, so `in al,20h` always answered 0.
Windows 1.x's timer ISR starts with

```
push ax / mov al,0Bh / out 20h,al / in al,20h      ; OCW3 -> read the in-service register
```

and real hardware always answers with at least the interrupt being serviced (the
timer's own bit).  Our zero made the ISR take the "nothing is in service" branch,
which is a path the hardware never lets it run.  `src/emu/emu.c` now keeps

* `g_pic_irr` -- interrupt request register,
* `g_pic_isr` -- in-service register (set by `inject_irq()` for the vector it
  delivers, cleared by a non-specific EOI `out 20h,20h`),
* `g_pic_imr` -- mask register, 0xB8 after reset (IRQ0/1/2/6 open, as a PC BIOS
  leaves it),
* `g_pic_ocw3` -- the last OCW3, whose bit 0 selects ISR (1) or IRR (0) for the
  next read of port 20h.

`in al,20h` / `in al,21h` answer from those registers, `out 20h` handles OCW1
(mask), OCW3 (read select) and the non-specific EOI, `out 21h` writes the mask.
Delivered interrupts are deliberately **not** gated on the mask register: our own
timer / keyboard / mouse sources already decide that, and one stale mask bit would
silently stop the input devices.

The Soak still dies (see below), so this was not the root cause -- but it removes
a real difference from hardware, and the in-service bit is now correct while an
ISR runs.

### Why the crash is invisible: `mov ss` was the only thing on record

`emu_fatal_trace()` prints a ring of SS loads, and that ring only saw the
instruction that writes SS (`set_seg_reg()`, i.e. `mov ss` / `pop ss`).  A crash
whose bad SS arrives through an IRET frame, an EXEC (`load_exe_at()` sets
`e->ss = load_seg + e_ss`) or a context switch is therefore *invisible*: the ring
shows the module thunks restoring a segment that was never recorded being loaded.
The ring is now

* 96 entries instead of 16 (the timer ISR alone burns two per tick, so 16 entries
  were under three seconds of history),
* each entry carries the return address found on the stack at the moment SS was
  loaded (`call=CS:IP`) and the caller's `BP`, so an entry thunk that was reached
  from the wrong stack names its call site.

A throwaway build can also mirror every SS load to the serial console
(`-DUEFIDOS_SS_LOG=1`, off by default because it floods the console the boot smoke
test reads).

The return address is only read when the CPU is in real mode (`!(e->cr0 & 1)`).
Reading guest memory from `set_seg_reg()` while CR0.PE is set walks the segment
cache with real-mode addressing and derails the protected-mode regression: the
DPMI self test died with `UEFI-DOS: protected-mode interrupt 3 with no IDT gate`
and the markers `PM32-DOS-OK` / `RMREFLECT-OK` / `DOSMEM-OK` / `REFLECTED-21H-OK`
went missing until the read was skipped in protected mode -- a register-write hook
must not touch memory.

### What the ring says about the fatal exit

A four-minute QEMU soak with the mouse clicking ends with (log
`build\serial-soak-pic2.log`):

```
SS 1409->1FF7 at 1FF7:5BE3 SP=0F44 call=023E:167D BP=0F6C   <-- normal module entry
SS 1FF7->1409 at 1FF7:5CF8 SP=5BBC call=090F:4400 BP=0F6C
SS 1409->15B7 at 15B7:026C SP=0F5E call=0DBD:3508 BP=0F6C   <-- normal timer tick
SS 15B7->1409 at 15B7:02C8 SP=0230 call=F000:2300 BP=0F6C   <-- chain to the BIOS stub
SS 0D00->1FF7 at 1FF7:5BE3 SP=0866 call=023E:167D BP=374D   <-- SS is WIN.COM's PSP!
SS 1FF7->0D00 at 1FF7:5CF8 SP=5BBC call=0008:6600 BP=374D
FatalExit code =  stack overflow
```

Module 1FF7's entry thunk is being called with `SS=0D00`, and 0D00 is **WIN.COM's
PSP segment** -- the real-mode parent of the whole session (that is also why the
DOS prompt after the crash reads `C:\WINDOWS>`: the prompt is 0D00's).  The
module's `_chkstk`-style probe then compares the requested frame against
`SS:000A`, and at 0D00:000A sits the saved INT 22h vector (`F000:FFE0`), so every
request "overflows" and Windows takes its fatal path.  When SS is a module's own
segment the same probe passes (`2FD5:000A = 0x0000`).

So the question left is not "what overflows" but **who calls a Windows module with
SS pointing at WIN.COM's PSP**.  Two leads from the data:

* the SS value arrives through a path the old ring could not see (IRET frame or
  EXEC), which is why the new `call=`/`BP` fields and the serial mirror exist;
* `qmp_idle.py` (no clicking) keeps a session alive for 15 minutes, while every
  `qmp_soak.py` run (which clicks every eighth iteration, i.e. launches and closes
  applications) dies within minutes -- so the trigger is an application start/stop
  and not idle time.  That matches the user-visible symptom ("closed Paint, said
  don't save, and it crashed").

Next step on this thread: reproduce the same sequence in the host harness (where a
run is 30 seconds instead of 4 minutes) by closing a Paint window through its own
system menu, then log the SS mirror around the transition to 0D00.

## Round 29 -- "after a while it quits by itself": two timers, neither of them Windows'

The desktop came up, the mouse worked, and then -- a few minutes later, every time
-- the session was simply gone.  Two different clocks were responsible and both of
them were ours.

### 1. The firmware watchdog (5 minutes) -- the real "it quits by itself"

The symptom is unmistakable once you know what to look for: the guest never prints
`FatalExit`, never returns to `C:\WINDOWS>`, the step ring has nothing to say, and
yet the serial log shows the firmware booting the option again:

```
BdsDxe: starting Boot0001 "UEFI QEMU HARDDISK QM00001 " ...
UEFI-DOS v1.1.19 -- UEFI-native DOS shell (boot OK)
```

That is a *machine reset*, not a program exit.  To prove it, the soak was rerun with
`-no-reboot -d int,cpu_reset,guest_errors` (`F:\1231\_tmp\win\qmp_dbg3.py`): QEMU
exits at **t = 298 s** with an empty stderr, no logged exception, no `Triple fault`
and no `CPU Reset` entry -- i.e. the guest asked for a reset and `-no-reboot` turned
that into an exit.

The request comes from the firmware.  EDK2's boot manager arms the **boot watchdog**
before it starts a boot option (`MdeModulePkg/BdsDxe`: 5 minutes), and when it
expires the platform resets.  Five minutes is a fine budget for a loader that hands
over to an OS; it is not a budget a DOS session -- let alone a Windows 1.x desktop --
can live with.

Fix (`src/uefi/efi_plat.c`, `plat_init()`):

```c
    /* Turn off the boot watchdog. ... */
    if (gBS->SetWatchdogTimer) gBS->SetWatchdogTimer(0, 0x0000, 0x00, NULL);
```

Every real loader does this (Windows, the Linux EFI stub, GRUB).  Measured effect:
a 13-minute mouse soak (continuous motion plus a click every eight moves) keeps the
`UEFI-DOS v1` counter at 1 and the desktop up, where the same soak used to reset at
298 s.

### 2. The instruction quota (200M steps)

Independently of the watchdog, `step_budget()` returned a flat `200000000` for
firmware builds, and the counter only refilled on a **keystroke**
(`if (g_kbd_seq != kbd_seen) { ... steps = 0; }`).  A Windows session driven by the
mouse never sends one, so at the ~1.1M instr/s the UEFI build manages, the session
was killed after ~3 minutes with

```
UEFI-DOS: program exceeded instruction limit; terminating
```

two minutes before the watchdog would have done it anyway.  Now:

* `#define UEFIDOS_UEFI_STEP_LIMIT 20000000000ull` -- about five hours at the measured
  speed, i.e. no quota for a user session, still finite so a runaway guest stops;
* the budget refills on **any input**: `static u32 g_input_seq` is bumped in
  `kbd_push()` and in `emu_mouse_pump()` (motion and button transitions), and
  `emu_run()` watches that instead of `g_kbd_seq`.

The host harness keeps its own knobs (`UEFIDOS_MAX_STEPS`, `UEFIDOS_HARD_STEPS`)
because a bounded budget is exactly what an automated test wants.

### 3. The diagnostics that made it visible

Because "the session vanished" left no trace anywhere, every way a DOS program can
end now says so on the serial console (`emu_halt_note()` in `src/emu/emu.c`):

```
[halt] AH=4Ch terminate at_cs_ip=... ss_sp=... ax=... exit_code=...
[halt] INT 20h terminate ...
[halt] no handler for INT 21 ...
[halt] divide overflow / unsupported 8086 opcode / segment trap / instruction limit reached
```

and, when the exit code is not zero, the last ten INT 21h calls with their callers.
`gfx: linear framebuffer BGR guest=... panel=...` likewise names the geometry of
every graphics mode we take over, and `[show] n=` ticks every 1000 presented frames.

The lesson is the same one as Round 28's: the machine around the emulator has
timers of its own.  A DOS session is not a boot option, and an emulator that runs
for hours needs the platform's limits lifted explicitly -- the watchdog first.

## Round 30 -- the mouse was too fast: half the default speed

**Fixed (default changed).**  The report was "鼠标太快了" (the pointer overshoots
every menu and button).  The cause is a measurement, not a bug: Windows 1.x's CGA
driver moves the pointer **two** pixels per count the bus-mouse card reports
(measured twice: 60 counts -> +122 px, 40 counts -> +80 px), and a PS/2 count is
about 1/100 inch, so reporting one count per host count crossed the whole 640-pixel
screen in roughly 320 counts -- 8 cm of hand travel, far faster than the InPort
card plus Windows 1.x felt on real hardware.

`bus_scale()` in `src/emu/emu.c` therefore now defaults to `sx = sy = 2`: the card
reports one count per **two** host counts, i.e. about one CGA pixel of pointer
travel per PS/2 count, with the remainder carried across packets so slow movement
is not lost.  `CONFIG.SYS MOUSESPEED=n` keeps its meaning (host counts per reported
count): `1` is the old twice-as-fast behaviour, `4` gives fine control for small
buttons, and the host-only `UEFIDOS_MOUSE_SCALE=n` overrides it in the harness.

Measured in QEMU with QMP injected motion (`_tmp\win\qmp_flow.py`, one rel unit =
2 CGA px at the old default): after the change the same hand movement travels half
as far, and the pointer still tracks 1:1 with the guest's own scaling at
`MOUSESPEED=1`.

**How to verify which build you run.**  The serial mirror prints
`UEFI-DOS v1.1.21` at boot, and `VER` at the DOS prompt prints the same number.
Closing a window crashing (`FatalExit code =  stack overflow`) was the Round 28
bug -- it is fixed from 1.1.20 on, so a machine still showing that text is running
1.1.19 or older.

## Round 31 -- closing an application still ends the session (open)

Round 30 shipped 1.1.21 (mouse speed).  The user then confirmed the remaining
behaviour on 1.1.21: double clicking the Calculator's control box (or choosing
`Close` from its control menu) does **not** print `FatalExit` any more, but it
still drops straight back to `C:\WINDOWS>`.

Reproduced in QEMU/OVMF with `_tmp\win\qmp_close.py` / `qmp_steps.py`:

* one button press on the window's control box opens the Control menu
  (`Size / Move / Icon / Zoom / Close` + `About...`, hosted at CGA x 0..100,
  y 1..72, `Close` on y 48..53); a press+release without dragging opens and
  immediately cancels it, which is why a single click looked inert;
* dragging onto `Close` and releasing (screenshot `build\cl1_item.png` shows the
  highlighted item) closes the window **and** ends the session
  (`build\cl1_after.png` = `C:\WINDOWS>`);
* the serial log shows a *clean* shutdown, not a crash:
  `[halt] AH=4Ch terminate at F000:E086 ss:sp=312F:1AF0 ax=4C2F exit=002F`,
  preceded by `i21 AH=3E` x5 and `i21 AH=25` -- i.e. the kernel closed its five
  DOS handles, restored a vector and exited, exactly the `Special -> End
  Session` path, with no `FatalExit` text and no step-ring anomaly;
* the shell is **not** gone: double clicking the `MS-DOS` icon restores the
  Executive *while Calculator keeps running* (`build\ic1_after.png`), so this is
  not Windows' "no windows left" logic.

The same mouse script in the host harness keeps the session alive and restores
the Executive (`build\clf.ppm.00014.ppm`), so the difference is specific to the
UEFI build (timing/IRQ/pacing, not the DOS answers).  Next: dump the kernel's
window-table bookkeeping after a close in both builds, and compare the timer
tick / IRQ nesting around the close.

Workaround shipped in the guide: leave the app running as an icon
(double click the `MS-DOS` icon in the bottom left) instead of closing it.

## Round 32 -- LAHF/SAHF were swapped (found while verifying Turbo C++ 1.01)

The 8086 core implemented `LAHF` (`9Fh`) as *"AH into FLAGS"* and `SAHF` (`9Eh`) as
*"FLAGS into AH"*, i.e. the two instructions the wrong way round. Any program that
tested a flag after a `LAHF` therefore saw the value in AH instead. Turbo Link
3.01's command-line scanner is exactly that shape (`call get_char; lahf; je ...`),
which is why it always reported "no input files"; with the pair fixed TLINK links
and Turbo C++ 1.01 compiles, links and runs end to end (`docs/compat.md`). Two
instruction vectors now guard it in `src/emu/itest.c`
(`sahf loads the low flags from ah`, `lahf copies the low flags into ah`).

Re-checked after the fix, because Windows 1.x uses `LAHF`/`SAHF` in its own
interrupt code:

* the MS-DOS Executive desktop under the host harness is unchanged (title bar,
  menu, drive buttons, `C:\WINDOWS` listing, pointer) and still idles in
  `0DBD:3510`;
* **closing a Calculator window still ends the whole Windows session** -- the
  serial log shows the orderly kernel shutdown path, not a crash:
  `[halt] AH=4Ch terminate at F000:E086 ss:sp=312F:1AF0 ax=4C2F exit=002F`
  preceded by `i21 AH=4C at 8D15:400B`, `AH=25 at 8D15:3FF6` and five
  `AH=3E at 8D15:4107`. So the `LAHF` fix is not the cause and not the cure for
  that one; the open item of Round 31 stands (workaround: leave the app running,
  double click the `MS-DOS` icon at the bottom left, or `Special -> End Session`
  to quit Windows on purpose).

## Round 33 -- performance: repaint only what changed (1.2.2)

The user's report was "跑 win1.01 实在太卡了" (Windows 1.01 is far too sluggish).
The desktop was up and the mouse worked, so this was purely a speed question,
and the numbers said the emulator was spending most of its time *not* executing
guest instructions.

### Measurement first

`CONFIG.SYS PERFLOG=ON` (new) prints to the serial port every ~2M guest
instructions:

```
[perf] steps=0000000012a00000
 ms=00000000000287b9
 ips=00000000001cc12c
 frames=0000000000000104
```

(steps, elapsed milliseconds since `emu_run` started, instructions per second,
frames presented). One QEMU + OVMF run of the Windows 1.01 tree, idle desktop:

| quantity | 1.2.1 | 1.2.2 |
| --- | --- | --- |
| guest instructions/s | 1.88M | 2.29M (+22%) |
| frames/s while the mouse moves | <= 7.2 (hard cap, see below) | 19 (measured) |

The 7.2 fps is arithmetic, not a measurement: the old gate allowed one frame per
262144 instructions and the guest ran 1.88M instructions/s, so no input could be
shown faster than once per 140 ms. The 19 fps is measured over a 5 s mouse phase
(543 -> 640 frames, `[perf] frames=`), and `[perf]` did not exist before 1.2.2,
which is exactly why the old build could not be compared frame for frame.

Windows 1.x never halts (its idle loop is `mov ax,cs:[0016] / or ax,ax /
int 28h`), so "instructions per second" is the whole story for how quickly it
reacts, and "frames per second" is the whole story for how quickly the user
sees it.

### 1. One flush repainted the entire screen

`emu_video_flush()` expanded the whole 16 KB CGA bitmap into `g_expand`
(`cga_expand`, 640x200 pixels) and then `plat_video_gfx_show()` pushed all
640x200 guest pixels into the GOP framebuffer, `g_gfx_scale` times each, 4 bytes
per pixel with three DAC lookups per pixel. On a 1280x800 panel that is 4 MB of
framebuffer writes per frame, for a pointer move that changed 144 pixels.

Now `emu_wb`/`emu_wb32` call `video_mark_addr(e, a)`, which converts the written
linear address into a guest row plus a pixel span and records it:

* CGA (`gfx_kind != 0`, `B8000h..BBFFFh`): two 8 KB fields of 80 bytes per row,
  `y = 2 * ((b & 0x1FFF) / 80) + ((b >> 13) & 1)`, `x0 = ((b & 0x1FFF) % 80) * ppb`
  where `ppb` is 8 pixels per byte in mode 6 and 4 in modes 4/5;
* linear framebuffer (`A0000h + w*h`): `y = off / w`, `x0 = off % w`, span 1.

`g_row_dirty[800]` + `g_row_lo[]`/`g_row_hi[]` hold the union; `g_dirty_all`
forces a whole frame (set by `video_flush_force`, i.e. every mode change).
`emu_video_flush()` then expands only those rows/spans into `g_expand` and calls
the new `plat_video_gfx_show_dirty(fb, w, h, dac, rows, lo, hi, all)`, which
blits only those spans. The UEFI blit also pre-expands the DAC into
`static u32 gfx_pal[256]`, so the inner loop is one 32-bit store per output
pixel instead of three component lookups.

The software pointer (INT 33h path) is marked on both its old and its new
rectangle (`pointer_mark`), so the pixels under the old arrow come back from
VRAM while both rectangles are blitted.

### 2. Frames were paced on an instruction count

`emu_run()` used to call `video_flush(e)` only when `(steps & 0x3FFFF) == 0`,
i.e. once per 262144 instructions. At 1.9M instructions/s that is one frame
every 140 ms no matter what the user does; the pointer visibly trailed the hand.
`video_flush()` already throttles itself (30 ms) and skips clean frames, so the
gate is now `(steps & 0x3FF) == 0`: ~33 fps ceiling, and a clean screen costs
nothing. `plat_pump_events()` (firmware input, a 1 ms `gBS->Stall`) also moved
from every 8 ms to every 16 ms, halving a ~12% wall-clock tax.

### 3. An interrupt into our own IRET stub is a no-op

Every vector we do not service points at `MAGIC_SEG:STUB_OFF` (`F000:0100`,
`CF 90`). An `INT` there pushed a frame, jumped to the stub and `IRET`ed back:
twelve byte writes through the memory helpers and two extra interpreter steps for
nothing. Windows 1.x's idle loop calls `INT 28h` hundreds of thousands of times
per second, so `do_int` now returns immediately:

```c
if (!hooked_int(intn) && vec_seg == MAGIC_SEG && vec_off == STUB_OFF)
    return 0;
```

(Semantically the same interrupt: the frame is pushed and popped unchanged; the
only difference is the IF=0 window, which the emulator does not model at
sub-instruction granularity anyway.)

### 4. Real-mode address translation lost a call

`lin_of()` called `seg_resolve()` (a six-entry descriptor cache and an LDT walk)
for *every* byte of every fetch and operand access. In real mode the answer is
always `sel << 4`, so that case is now handled first:

```c
if (!(e->cr0 & CR0_PE)) {
    u32 rlin = ((u32)sel << 4) + off;
    if (!e->a20_on) rlin &= 0xFFFFFu;
    return rlin & MEM_MASK;
}
```

### 5. The instruction ring became opt-in

`ring_note()` records 13 registers per instruction into a 4096-entry ring. It is
what makes a fatal trace readable, but it is pure overhead while a program runs.
It is now gated by `g_ring_trace`: on by default in the host harness (every
forensic script depends on it), off under UEFI unless `CONFIG.SYS RINGLOG=ON`.

### Verification: the incremental frame is compared with a full one

A repaint bug here shows up as stale pixels, not as a crash, so
`UEFIDOS_GFX_VERIFY=1` (host only) rebuilds the whole CGA frame after every
flush and compares it with `g_expand`:

```
[gfx-verify] frames=450 ok (bad frames 0)
```

450 incremental repaints of a live Windows 1.01 desktop (window redraws, pointer
moves under `UEFIDOS_MOUSE_AUTO=35`, listing scrolls) produced zero mismatched
pixels. `run_tests.ps1` gained `graphics: incremental repaint matches a full
frame` (CGATEST with the verifier on) as a permanent guard; the suite is 36/36.

`-O3` instead of `-O2` was measured on the host harness and made no difference
(22-24M steps/s both ways), so the build flags are unchanged, and the whole
optimisation is in the emulator, not in the compiler.

### What is still slow, and what it would take

The desktop is now limited by guest throughput: ~2.3M instructions/s is an AT
286-class machine, and Windows 1.x on a real AT felt exactly like this. The
remaining known costs are (a) `rep movs/stos` still walk byte by byte through the
memory helpers (a bulk `memmove` fast path for real-mode RAM would speed up
scrolling and full-screen fills), (b) the instruction decoder re-fetches and
re-decodes every byte (no decode cache), and (c) `emu_ww`/`emu_wd` translate the
address once per byte instead of once per word. None of them is worth the risk
before the next real-compatibility bug.


## Round 35 -- Windows 1.04 runs, Windows 2.03 gets through its copy stage (1.4.0)

### 1.04: DOS told it that CON is a block device

Windows 1.04 asks `INT 21h AH=44h` with `AL=08h` ("is this handle a character
device?") for handles 0..4 and with `AL=0Eh` (logical drive map) right after --
1.01 never touches `AH=44h` at all, which is why only 1.04 broke.  Our handler
answered `AX=0` ("block device") for every handle, including CON and PRN, so the
kernel classified its console handles as files.  Its console/window setup then
produced a zero-width window, and the text renderer divided by zero:

```
[halt] divide overflow at 9197:1D8A ss:sp=1433:0F28 ax=0046
```

Two watches pinned that down.  `UEFIDOS_WATCH=2A700-2A7FF` (the module's data
segment) showed `[0560]` (the client width) being set to 4 by `9197:0208` and then
to 0 by `9197:26F8`; the metric routine at `9197:0Bxx` takes the "the window is
too narrow" branch and stores `[0560]` into `[05A6]` (characters per row), and
`9197:1D88 idiv %cx` with `cx=[05A6]=0` faults.

`AH=44h` now answers properly (`AL=08h`: `AX=1` for a character device, `0` plus
the drive in `DX` for a file; `AL=0Eh`: last drive in `AL`; `AL=0/1` returns the
real device-info word, `0x80D3` for CON).  After that fix 1.04's DOS surface grows
from 584 calls with no find and no reads to 80x `AH=1Ah` + 76x `AH=4Fh` + 24x
`AH=3Fh` + 8x `AH=3Dh`, i.e. it enumerates the directory and reads its files, and
the screen shows the MS-DOS Executive menu bar (`File  View  Special`) and the
path `C:\WINDOWS` instead of dying after the title bar.

### 2.03: why SETUP could not create WIN.COM

The trace of the copy stage was unambiguous:

```
5961 AH=3D AX=3D00 ... "WIN.CNF"            -> ok
5964 AH=3D AX=3D02 ... "C:\WINDOWS\WIN.COM"   -> DOS error 2   (expected: does not exist yet)
5965 AH=3C AX=3C80 ... "C:\WINDOWS\WIN.COM"   -> DOS error 39  <- the failure
```

Error 39 is "insufficient space / directory full", so SETUP printed its own guess
(`Can't open WIN.CNF (FILES= may be too small or disk full)`) and exited with code
2.  The real cause is our `resolve_entry()`: when a *directory* component is
missing it used to pass the inner `fat_find()` result (`FAT_ENOENT`, "file not
found") straight out, and `dos_creat_ex()` reads `ENOENT` as "only the last name
is missing" -- so it tried to create `WIN.COM` in the *root* of the drive, where
the create then failed as "disk full".  DOS reports error 3 ("path not found")
there; `resolve_entry()` now does too.

With `C:\WINDOWS` present SETUP walks past the copy probe and into its
question-and-answer flow; the run above stops on the "choose your computer" screen
only because the keyboard script ran out of answers.  Driving that flow to
completion (and then loading 2.03's KERNEL/GDI/USER) is the next step, but the
blocker that looked like a DOS file-system bug is understood and the error code
now matches DOS.

## Round 34 -- closing an application no longer ends the Windows session (1.3.0)

Closing a window in Windows 1.01 used to leave the kernel's orderly "end session"
path: `Close` on the Calculator's control menu printed nothing, closed the DOS
handles and returned to `C:\WINDOWS>`.  The window manager itself was fine -- the
kernel was told to end the session, and it had been told by DOS.

Three gaps in our DOS answers combined into that, and each one is now a real
implementation instead of a stub:

1. **INT 21h AH=55h (create a child PSP) was a no-op.**  Windows 1.x gives every
   Windows application its own PSP through this call: the segment in `DX`, the
   block size in `SI`, and the parent is whatever PSP is current.  `[psp55]`
   tracing showed the kernel asking for PSPs at 0x2999 and 0x2A2F with
   256-paragraph blocks while the call did nothing, so its task records were
   uninitialised memory (`PSP:0x00` was 0, not the `CD 20` stub, and the link at
   `PSP:0x42` pointed into the command tail).  Our AH=55h now lays the block out
   the way DOS does: `INT 20h` at +0, block top at +2, the parent's
   terminate/^C/critical-error addresses at +0x0A..+0x14, the parent at +0x16,
   the parent's 20-byte job-file table at +0x18, the parent's environment at
   +0x2C and the `CD 21 CB` far-call entry at +0x50.

2. **AH=50h did not update the current PSP in the SDA.**  Windows 1.x does not
   ask AH=51h: it finds DOS's swappable data area once (AH=5Dh) and reads
   `SDA+10h` directly -- that cell is how its INT 21h front end decides which
   task a terminate belongs to.  Our SDA lives at `F000:DC00` and the cell
   therefore stayed at the session's PSP (`0D8A`).  `[term]` showed it:

       [term] psp=0D8A exit=2F int22=F000:0100 parent=0D00     (before)
       [term] psp=2A2F exit=2F int22=0DBB:3F1F parent=0D8A     (after)

   The second line is the healthy state: the PSP belongs to the application's
   task and its terminate address points back into the kernel (`0DBB:3F1F`).

3. **AH=4Ch halted the machine.**  With a task PSP in place the kernel points
   the task's `PSP:0x0A` terminate address at its own resume stub and lets the
   application exit with `INT 21h AH=4Ch` -- real DOS closes the process's files,
   restores the parent PSP and *continues at that address*.  We marked the whole
   emulator halted, so the kernel never got control back.  AH=4Ch now jumps to
   the terminate address (exit code in `AX`) unless it is our own ROM stub.

Evidence for the mechanism, using the real MS-DOS 5.00 reference dump
(`refmm_rsm0.bin`, full 1 MB, desktop up, kernel at CS=0FED):

* the reference task list head is a PSP (`cs:[0012]` -> 0x2BA7, first word
  `CD 20`, link at +0x42 to 0x0FBB), matching what AH=55h must have created;
* the kernel stub scans DOS's internals for the signature at kernel offset
  0x6E61 (`C8 A6 C8 A5 C8 A5 C8 A5 1F`, then 10 more bytes one byte later) and
  that exact pattern is present in the reference at linear 0x1E74;
* `UEFIDOS_TRACE_TERM=1`, `UEFIDOS_TRACE_PSP55=1` and `UEFIDOS_DUMP_HALT=1`
  were added for this round and are documented in both READMEs.

Verification:

* host harness (image built from `F:\1231\_tmp\win\w101calc`, commands
  `WIN CALC.EXE`, mouse script that opens the Calculator's control menu and
  picks `Close`): before the fix `[halt] AH=4Ch terminate` ended the run, after
  it the run continues to the instruction budget with the kernel alive;
* QEMU/OVMF (`_tmp\win\qmp_close.py fixc1 --wait=95`): double-click CALC.EXE in
  the Executive's listing, then `Close` from the window's control menu -- the
  Executive comes back **with its full listing** (`build\fixc1_after.png`,
  `build\fixc1_final.png`) instead of `C:\WINDOWS>`;
* `run_tests.ps1` 36 passed / 0 failed.

## Round 36 -- Windows 1.04 reaches its desktop, Windows 2.03 installs (1.5.0)

### 1.04: the last blocker was the reported DOS version, not a DOS bug

The 1.04 tree `F:\1231\_tmp\win104\tree` (76 files, installed by SETUP with the
CGA driver and the bus mouse) reaches the full MS-DOS Executive when the DOS
version it sees is 3.30:

```
& build\hosttest.exe --shell build\w104q.img `
    'SETVER WIN.COM 3.30' 'SETVER WIN100.BIN 3.30' 'SETVER MSDOS.EXE 3.30' `
    'CD \WINDOWS' 'WIN'
```

Frame history (`UEFIDOS_GFX_DUMP_EVERY=1`, 60 M steps): the logo, then a grey
dither fill, then 33 frames alternating between two states -- the Executive with
its insert caret blinking.  `build\w104_desktop.png` is that frame.  Without the
three SETVER lines the same run prints "Incorrect DOS version" (seen through the
guest's own `INT 21h AH=09h` writes) and leaves `WIN100.BIN` before it paints
anything.  QEMU + OVMF confirms it end to end (`build\w104q_1.png`, 1280x800,
full screen 4:3, drive buttons A B C D with C selected, `C: \ WINDOWS`, five
listing columns, dither at the bottom).

The tree's own `AUTOEXEC.BAT` already carries those SETVER lines because
`run_win1x.ps1` writes them; a hand-made tree has to do the same.

### Device names are DOS devices now (`src/kernel/dos.c`)

`dos_open_ex()` and `dos_creat_ex()` used to look for a file called `CON`, so a
program that opens the console by *name* got DOS error 2.  Windows 2.03 does
exactly that, five times, while it initialises -- visible in a 25 M-step trace as

```
INT21 at 6A6E:A39A AH=3D ... "CON"
[open-fail] CON  (abs WINDOWS\CON)      (x5)
```

DOS resolves device names **before** the directory and in **every** directory
(`C:\WINDOWS\CON` is the console, and `CON.TXT` is `CON` too), so the DOS layer
now does the same for `CON`, `AUX`, `COM1..4` (console class), `PRN`, `LPT1..3`,
`CLOCK$` (printer class, which the emulator routes to the screen) and `NUL`.  A
`NUL` handle is a new `dos_handle.null_dev` flag: reads return zero bytes at
once, writes are swallowed.  After the change the five `[open-fail] CON` lines
are gone from the 2.03 trace.

### 2.03: SETUP completes with a CGA machine profile

SETUP preselects the display driver from the `[machine]` entry it is given, and
the stock `IBM PC, XT, AT (or 100% compatible)` profile names `egahires.drv`.  That
install links an EGA kernel and the resulting `WIN200.BIN` asks for video mode
10h, which this emulator does not provide -- Windows then quits.  The profile can
be pointed at CGA instead (`F:\1231\_tmp\win\patch203inf.py`):

```
("IBM PC, XT, AT (or 100% compatible)",
        system.drv, usa.drv, "Microsoft Mouse (Bus or Serial)",
        cga.drv,           ; was egahires.drv
        ... fonthi.fon -> fontlo.fon, fonthius.fon -> fontlous.fon ...)
```

With that tree (`F:\1231\_tmp\win203c`, imaged as `build\w203c.img`) SETUP runs
its whole dialogue under UEFI-DOS -- continue, hard disk, `C:\WINDOWS`, machine,
CGA, US keyboard, Microsoft Mouse (Bus or Serial), confirm -- copies every app,
writes `WIN200.BIN` (220,160 bytes), `WIN.COM` (6,990) and `WIN200.OVL` (267,856)
and reaches its printer menu.  The sums differ from the EGA install
(226,048 / 272,528), which is how the linked driver can be told apart.

### 2.03 at runtime: the kernel's DOS-structure scan fails

With the CGA install reconstructed as a tree (`F:\1231\_tmp\win203i2`, plus
`WIN.INI` and the fonts, since SETUP writes those in the stages after the printer
menu) the run reaches the "Microsoft Windows / Version 2.03" logo and then exits
with code 1.  What the kernel prints is "Incorrect DOS version: 3.30" -- and the
3.30 is exactly what DOS answered to `INT 21h AH=30h` (`[ver] C:\WINDOWS\WIN200.BIN ->
3.30`), so the message is not about the version number.  The instruction trace of
the kernel's decision (`UEFIDOS_TRACE_WINDOW=9F00-A3B0`) shows the shape:

```
6A6E:A3A5  call A428              ; memory scan, ES walks 2FF7, 3FF4, 4FF1, 5FEE, 6FEB, 84A3
6A6E:A3A8  cmp ax,-1
6A6E:A3AB  je   ...
6A6E:A286  mov bx,ax              ; bx = FFFF  (the scan failed)
6A6E:A288  pop ax                 ; ax = 1E03  (DOS 3.30, the value it prints)
6A6E:A289  cmp bx,-1
6A6E:A28C  jnz  A2xx              ; not taken -> falls into the error path
6A6E:A34A  push ax / mov ax,A32E  ; "Incorrect DOS version: "
6A6E:A368  ... AH=09h print, then AH=09h again with the version string
```

so `A428` is a scan over memory segments that returns -1 on our machine.  1.01 has
the same class of probe (the byte signature at `KERNELSTUB` offset 0x6E61) and our
DOS satisfies it; 2.03 is looking for something else -- the next two leads are
(a) what `A428` compares (disassemble from `WIN200.BIN` with the 6A20 load base) and
(b) whether the same probe also looks at the BIOS data area / EBDA, where our
emulator still advertises "EGA present, VGA" at `0040:0087`.

### Known limitation: no pointer in 1.04  (fixed in 1.5.1, see Round 37)

1.04's mouse driver probes the InPort card correctly (`UEFIDOS_TRACE_PORT=1`:
`out 23F = 91`, `out 23D = A5`, `in 23D = A5`, then 10,000 `in 23E` samples) but
after that it never reads a packet (`in 23C` = 0 for the whole run) and Windows
installs no IRQ handler for either vector (`UEFIDOS_TRACE_IVT=1` lists 08/09/1B/00
only; no `set 0A`, no `set 0D`), so the pointer never appears.  Windows 1.01 links
a driver that does install IRQ 5 and its pointer works, so this is 1.04's variant
of the probe deciding that the card is not usable -- most likely because our data
port 0x23E never changes.  Mouse-driven use of 1.04 needs a keyboard/investigation,
not a DOS change.

## Round 37 -- The control port reads back, Windows 1.04 gets its pointer (1.5.1)

Round 36 left one thing open: 1.04 accepted the card's signature, then gave up.
The instruction trace of the driver's probe (MOUSE.DRV, loaded at cs 9ED7 with
`ip = file offset - 600h`) says why -- the 10,000-sample loop is a *stability*
test, not a signature test:

```
9ED7:0122  mov [ ],0A5h / out 23Dh,al     ; latch the signature
9ED7:0125  in  al,23Dh / cmp al,ah        ; == 0A5h?  (we passed this in 1.5.0)
9ED7:0137  in  al,23Eh / mov ah,al        ; prime
9ED7:013E  in  al,23Eh / xor al,ah        ; loop 2710h (10,000) times:
9ED7:0141  or  ah,bh                        bh != 0 as soon as two reads differ
9ED7:0143  mov ah,al
9ED7:0145  loop 013Eh
           or  bh,bh / jz reject          ; bh == 0 -> "card not there"
```

So the driver needs the control port (23Eh) to return **two different values**
across consecutive reads.  Our emulation echoed the last byte the driver had
written there -- constant by definition -- so 1.04 rejected the card, loaded no
IRQ handler and painted the desktop without a pointer.  Real hardware does not
behave that way: on the Logitech/Microsoft bus-mouse card 23Eh is a control
register whose low four bits the card itself sets as it answers (bit 0 is the
interrupt latch), which is visible in 86Box's `src/device/mouse_bus.c`
(`lt_read`, the `BUSM_PORT_CONTROL` case: `value = dev->control_val;
dev->control_val |= 0x0F;`, plus a deliberately flaky IRQ bit when interrupts
are enabled).

`src/emu/emu.c` now models that: the config write (`out 23Fh,91h`, "device
active") seeds the read-back with `0Eh` (interrupt latch clear, IRQ 5), every
read of 23Eh returns the register and then sets its low four bits, and a control
write stores it with `| 0Fh`.  Reads therefore run `0Eh, 0Fh, 0Fh, ...` -- two
different values, which is all the probe wants.  The nibble selector keeps its
own copy, so the data-port protocol (`out 23Eh,90h/0B0h/0D0h/0F0h` then
`in 23Ch`) is untouched, and so is the signature latch on 23Dh.

Verification, all from host-harness runs (`build\run104.ps1`, which is
`build\hosttest.exe --shell build\w104q.img` with the three SETVER lines):

**1. The probe passes and the driver arms IRQ 5** (`UEFIDOS_TRACE_PORT=1`):

```
[port] in  23E = 0E at 9ED7:0137        ; the primed read
[port] in  23E = 0F at 9ED7:013F        ; ... and 10,000 more, all 0F
[port] irq 23D = 0D at 2017:24AE        ; IRQ 5 is hooked and delivered
[port] out 23E = 90 at 16BD:005C        ; X low
[port] in  23C = 04 at 16BD:0061
[port] out 23E = B0 at 16BD:006A        ; X high
[port] out 23E = D0 at 16BD:007D        ; Y low
[port] out 23E = F0 at 16BD:008B        ; Y high + buttons
[port] in  23C = E0 at 16BD:0090        ; both buttons released
[port] out 23E = 00 at 16BD:009F        ; packet closed
```

**2. The pointer appears and follows the host.**  `build\w104q_now.png` (the frame
dump of one run) is the Executive with the arrow drawn over the listing;
`build\w104_ptr4x.png` is that arrow at 4x, taken from a frame in which a
scripted `UEFIDOS_MOUSE` run had just driven it from its default centre position
down to `(24,55)`.  (The pointer is XOR-drawn, so it blinks with the caret timer:
one frame shows the arrow, the next shows the text underneath.)

**3. Clicks reach Windows, applications start.**  A script that slams the pointer
into the top-left corner, moves it `+25/+55` onto the CALENDAR.EXE entry and
double-clicks it 150 ms apart (inside the `DoubleClickSpeed=500` window) launches
the program: `build\w104x_00089.png` is **Calendar (untitled)** with its title
bar, the File/Edit/View/Show/Alarm/Options menu, the
`10:53 PM <-> Saturday, November 21, 2026` header, the hour list and the
scrollbar.  The launch also leaves `[open-fail] C:\~CAL0901.TMP` in the log --
Windows probes that temp name on the way in, does not need it, and the
application starts regardless.

Windows 1.01 is unchanged by this: its driver (cs 16A9) runs the same 10,000-read
probe and now sees the same `0Eh/0Fh` sequence, hooks IRQ 5 (`irq 23D = 0D`) and
reads its packets from 167D:0054 -- `build\w101_now.png` is its desktop with the
pointer.  A 1.01 run under the old echo behaviour produced the same packets, so
the change is behaviour-preserving for it; what it fixes is 1.04.

Note on the two card personalities 1.04 probes for: before this test it reads
23Eh *once* and compares against `0DEh` (the InPort signature port, which
alternates `0DEh`/`012h` on the real InPort card).  Our card is the
Logitech/Microsoft "standard bus mouse", so that first probe must fail (`0Eh` !=
`0DEh`) and the driver falls through to the bus-mouse path above -- which is
exactly the path its packet reader implements (`90h/0B0h/0D0h/0F0h` into 23Eh,
data out of 23Ch).


## Round 38 -- a bootable stick, autobanch, and a guest-readable clock (1.6.0)

**The ask.** Put UEFI-DOS and Windows 1.01 on a USB stick (the stick's previous
life was a Hackintosh -- OpenCore, kexts and all -- and it was declared
disposable), write a benchmark called *autobanch* to measure the machine it runs
on, and answer three questions about real hardware: mouse, colour, resolution.

### 1. The stick

Contents (all of it plain FAT32 on the volume the firmware already boots from --
UEFI-DOS mounts the boot volume itself as C: and needs nothing else):

```
EFI\BOOT\BOOTX64.EFI, BOOTIA32.EFI    the whole OS, 217 KB / 205 KB
WINDOWS\                               Windows 1.01 (WIN100.OVL carries the bus-mouse driver)
TOOLS\AUTOBANC.COM                     autobanch (the file name is 8.3: AUTOBANC, not AUTOBANCH)
TOOLS\MOUSETST.COM CGATEST.COM CGATEXT.COM VRAM.COM VESATEST.COM GFXTEST.COM
TOOLS\KEYTEST.COM INFO.COM CAL.COM SUM.COM HEX.COM CLOCK.COM HELLO.COM DOS4TEST.COM
AUTOEXEC.BAT                           banner, the three SETVER lines, PATH \TOOLS
CONFIG.SYS                             FILES=40 / LASTDRIVE=D / EXECHIGH=ON / MOUSESPEED=2
BENCH.BAT, WIN1.BAT                    one-word commands
README.TXT                             what the stick is, in DOS-friendly text
```

54 files, 1.48 MB.  The three `SETVER ... 3.30` lines are not optional: both
1.01 and 1.04 check the DOS version and refuse to start under the 4.00 that
UEFI-DOS reports (`docs/windows1x.md`, Round 36).

**Batch files run from the prompt now.** Until this round the shell only ever ran
one batch file, `AUTOEXEC.BAT` (`shell_run()` calls `run_batch_file()` once);
typing `BENCH` fell through to the program loader, which tried `BENCH`,
`BENCH.COM`, `BENCH.EXE`, and then ran `BENCH.BAT` *as a binary*, which of course
died on its first `ECHO` ("no handler for INT 20").  `dispatch()` in
`src/shell/shell.c` now probes `NAME.BAT` (appending `.BAT` when the typed name
has no extension) before the external-program path, with a nesting guard so a
batch that calls itself stops at depth 8.  `BENCH` and `WIN1` therefore work as
one-word commands, which is the difference between a usable stick and one that
needs a README next to the keyboard.

**Verified twice, in two different ways.**

* Host harness, same FAT32 image, same tree: `WIN1` reaches the MS-DOS Executive
  with the pointer on screen -- `build\usb101.png` (640x200, menus File/View/
  Special, drives A: C: D:, `C:\WINDOWS`, the whole file list, arrow at the
  centre).
* **As a genuine USB stick**: QEMU + OVMF with `-device qemu-xhci` and a
  `usb-storage` device holding that image, no other disk, so the firmware's only
  boot option is `PciRoot(0x0)/Pci(0x3,0x0)/USB(0x0,0x0)`.  OVMF booted it,
  UEFI-DOS mounted it as C:, `AUTOEXEC.BAT` ran, `WIN1` started 1.01, and
  `build\win_shot1.png` is the desktop as the *firmware's* framebuffer shows it
  (1280x800).  Then one QMP `input-send-event` moved the virtual USB mouse by
  +140/+40 mickeys and `build\win_shot2.png` shows the arrow at its new position:
  **firmware mouse -> EFI_SIMPLE_POINTER_PROTOCOL -> emulated bus mouse ->
  Windows 1.01's MOUSE.DRV** is a working chain on the real UEFI path, not just in
  the host harness.

The stick itself was written by deleting everything on the volume (the OpenCore
tree had to be removed with `[System.IO.Directory]::Delete(..., $true)` after
`Remove-Item -Recurse` gave up on a nested `.kext` directory) and copying the
54 files; 0 size mismatches on read-back.

### 2. autobanch, and the clock problem behind it

`tools/autobanch.asm` -> `build\AUTOBANC.COM` (5,324 bytes, 8086-only, a .COM).
Eight workloads, each timed to a fixed window, printing operations per second:

| line | what it does | host harness | QEMU+OVMF (nested) |
| --- | --- | ---: | ---: |
| ALU chain (8 ops) | `add/xor/mov` ring in registers | 14,908,416 | 1,629,184 |
| MUL r/m16 x2 | two `mul` per unit | 9,712,128 | 952,192 |
| DIV r/m16 | `div` by 7 | 8,708,032 | 451,520 |
| REP MOVSW copy KB | 1 KB block copy | 119,568 | 5,740 |
| REP STOSW fill KB | 1 KB block fill | 179,144 | 8,044 |
| REP LODSW read KB | 1 KB block read | 361,236 | 13,008 |
| INT 21h call | `AH=30h`, i.e. the DOS dispatch path | 486,384 | 220,968 |
| Disk read KB | 64 KB re-read through `AH=3Fh` | 144,512 | 3,968 |

plus DOS version, video mode/columns, conventional memory, and the BIOS tick rate
measured against the PIT.

**Why the first version was useless.** It timed with the BIOS tick at `0040:006C`
-- the only clock UEFI-DOS offered.  That clock has 55 ms of resolution *and* its
rate is whatever the wall-clock pacer negotiated for the current instruction mix,
so the same binary reported `MUL 2,080,000 /s` in one run and `MUL 90,240 /s` in
the next, and `DIV` swung by 20x the same way.  The pacer (`timer_pace()` in
`src/emu/emu.c`) re-measures the emulator's speed every 125 ms and moves the
steps-per-tick figure with a 3/4 weight, which is exactly right for keeping
Windows' double-click window honest and exactly wrong as a measuring stick: the
window ends up being measured in a unit that is itself being re-calibrated.

**The fix: emulate the readable half of the 8253.** Channel 0 is a free-running
1.193182 MHz down counter that reloads every 65536 counts, latches on
`out 43h,0`, and is read as low byte then high byte on `in 40h`.  UEFI-DOS now
answers those reads (`pit_sample()` / `pit_count_now()`), deriving the counter
from `plat_ticks_ms()` so one 65536-count reload is 54.9 ms -- the same period the
emulated timer interrupt fires at, which is what a guest expects.  Only the read
side exists: a programmed reload value or mode is accepted and ignored, and
channel 2 (the speaker) is still silent.

autobanch now runs each test for **exactly 1,193,182 counts = 1.000 s**, so the
raw iteration count *is* the per-second figure (no scaling, no rounding), and
each test is preceded by a 0.25 s warm-up that is thrown away, because the pacer
needs a moment to settle after the previous test changed the instruction mix.
Repeat runs of the host harness now agree to within ~15% (ALU 14.9M / 14.0M /
16.1M in three runs) instead of a factor of 20, and the totals line is a single
comparable index.

### 3. Three bugs the benchmark found on the way

* **The BIOS data area claimed 128 KB of memory.**  `emu_init()` wrote 640 to
  `0040:0013` and then a line commented "equipment byte 2: no serial/parallel
  ports" wrote `0` to `0040:0014` -- which is the *high byte* of that same word.
  Every program that reads the BDA directly therefore saw 128 KB; autobanch
  printed `Conventional RAM .... 128 KB` and made it obvious.  The stray write is
  gone (`src/emu/emu.c`), and autobanch now prints 640.
* **`INT 11h` and `INT 12h` were not dispatched at all.**  They fell through to
  the "unknown vector" path, which *halts the machine*; a program asking the BIOS
  how much memory there is got a leftover register instead of an answer.  Both are
  now answered from the BDA (`AX = [0040:0010]` / `[0040:0013]`) in both the
  real-mode and the protected-mode dispatch chains.
* **The host harness clock was 15.6 ms coarse.**  `plat_ticks_ms()` used
  `GetTickCount64()`, whose granularity is the scheduler tick; the pacer
  re-measures over 125 ms, so its estimate was ~30% off and *guest time itself*
  ran fast.  autobanch's tick-rate line showed `23 /s` where 18.2 was correct.
  `src/host/host_plat.c` now uses `QueryPerformanceCounter()`: the same line reads
  `19 /s` (18.2 plus counter quantisation), and the UEFI build was already using
  the TSC.

That tick-rate line is not decoration: it is how you find out whether the
emulated machine keeps real time, which is what makes a 500 ms double-click
window feel like 500 ms.

### 4. Real hardware: mouse, colour, resolution

* **Mouse -- works, if the firmware lets it.**  `src/uefi/efi_plat.c` looks for
  `EFI_SIMPLE_POINTER_PROTOCOL` and polls it (`plat_mouse_poll()`); UEFI-DOS then
  feeds the resulting mickeys to the emulated Microsoft bus mouse, whose driver
  in `WIN100.OVL` (1.01) and `MOUSE.DRV` (1.04) reads them through ports
  `23Ch..23Fh`.  Verified end to end above (QMP moved the USB mouse, the Windows
  arrow followed).  If a machine's pointer does not move, the firmware kept the
  mouse for itself -- that is a firmware setting, not a UEFI-DOS one.
* **Colour -- CGA, so four colours in graphics and two in 640-wide.**  The
  emulated adapter is CGA-compatible: text mode 3, `320x200x4` (modes 4/5) with
  the two CGA palettes and the intensity bit (`out 3D8h/3D9h`), and
  `640x200x2` (mode 6).  `CGATEST.COM` draws the 320x200 stripes, `CGATEXT.COM`
  the graphics-mode text, `VRAM.COM` writes page 0 directly.  Windows 1.01/1.04
  run their own CGA driver, so the desktop is 640x200 in two colours -- correct
  for the period, and the reason the screenshots look the way they do.
* **Resolution -- the guest's is 640x200; the picture is upscaled to the panel.**
  `plat_video_gfx_begin()` picks the smallest GOP mode at least as large as the
  requested picture and integer-upscales horizontally (up to 4x) with a
  fractional vertical step to 4:3, so a 1280x800 panel shows the 640x200 desktop
  at 2x/4x -- `build\win_shot1.png` is that scaling.  Making *Windows* sharper
  would need a completely different emulated adapter: 1.01/1.04 media ship
  `EGAHIRES.DRV` (640x350x16), `EGALORES.DRV`, `HERCULES.DRV` and friends, but
  UEFI-DOS has no EGA emulation (no planar A0000, no 3C0h-3CFh sequencer/CRTC/
  graphics registers), so a 640x350 desktop is not reachable yet.  VGA is out of
  reach for a different reason: 1.04 predates it and ships no VGA driver.

### 5. Release 1.6.0

Version 1.6.0 (feature round: new clock, new tool, new shell command path, plus
the three fixes above).  `AUTOBANC.COM` is built by `build.ps1` from
`tools/autobanch.asm` with the mingw binutils and ships inside the release
image and the zip; `make_release.ps1` gained `-SkipBuild` so a CI that already
built the artifacts does not build them twice.

## Round 39 -- an 8087 in software, and Windows 2.03's first real fault (1.8.0)

Windows 1.x never touches the coprocessor, so the machine could get away with
`step_fpu()` being a modrm decoder that did nothing.  2.03 is a different
proposition (Windows/286 probes the hardware properly, and WIN87EM only exists
so that *no*-FPU machines can still run), so this round built the FPU and then
used it as a lens on 2.03.

### The x87

`src/emu/emu.c` now carries a complete software 8087/80287/80387 (see
`docs/itest.md`, section "1.8.0 -- the 8087 (x87) sweep" for the instruction
table).  The design points worth remembering:

* registers live in the coprocessor's own 80-bit image, `long double` is the
  same format on x86, so an add is `a + b` on the host FPU at full precision;
* the eight stack registers are addressed through the status word's TOP field,
  and the tag word is reclassified on every store (`valid/zero/special/empty`);
* the EFI build has no libm, so sqrt (Newton), 2^x and log2 (series after
  reduction to [1,2) resp. |r| <= ln2/2), atan (half-angle reduction then
  Taylor) and sin/cos (quadrant reduction by pi/2) are implemented in emu.c;
* the FPU is announced in the INT 11h equipment word (bit 1), CPUID leaf 1 EDX
  bit 0 and CR0.ET, and `UEFIDOS_NOFPU=1` hides it again for testing.

`--itest` grew from 90 to 96 checks, six of them x87, with exact IEEE bit
patterns as expected memory (a rounding mistake is a byte difference, not a
"close enough").

### Windows 2.03: what actually happens now

The workspace copy of the 2.03 media is the **installer** set: it contains
`WIN.CNF` (the loader template), `SETUP.EXE`/`SETUP.INF`, `KERNEL/GDI/USER`,
`WIN200.BIN` (226048 B) and `WIN200.OVL` (272528 B) -- and no `WIN.COM` and no
`SYSTEM.INI`, because `SETUP` creates both.  The images from the earlier rounds
(`build/w203c.img`) were a *partial* install: `WIN` had nothing to run.

This round assembled a runnable tree by hand (`build/mk203.ps1`): every media
file into `\WINDOWS`, the `[machine]` profile's drivers copied to their
canonical names (`cga.drv` -> `display.drv`, `usa.drv` -> `keyboard.drv`), a
`SYSTEM.INI` with the `[boot]` section that profile implies, and the media's own
built `WIN.COM`.  `WIN.COM` now starts, loads `WIN200.BIN`, and the real-mode
init reaches its DOS/IVT setup -- then executes

```text
0E68:8730  2b 7e fe     sub  di,[bp-2]
0E68:8733  8e c0        mov  es,ax        ; AX == 0
0E68:8735  33 ff        xor  di,di
0E68:8737  fc           cld
0E68:8738  b9 40 00     mov  cx,0040h
0E68:873B  f3 a4        rep movsb         ; 64 bytes of NE header -> 0000:0000
```

i.e. it copies the "NE" header of `WIN200.BIN` (source buffer `0E3A:0000`, which
holds `4e 45 05 01 ...`) **into segment 0**, wiping the interrupt vector table;
the next `int 21h` vectors into the garbage (`FF01:28C3`) and the segment trap
ends the run.  AX came back 0 from the helper at `0E68:5CC7`, called as
`push ax (0) / push ax (0) / push di (0x3D3) / push cs / call`, which is the
shape of a "map this block" query -- the value is the segment the caller then
uses as the destination.

Two host-side debug aids came out of the hunt and stay in the tree:

* `UEFIDOS_TRACE_LOWMEM=1` -- every DOS read/write and every AH=48h/4Ah whose
  buffer or block lands in the first 4 KB is printed with the caller's CS:IP;
* `UEFIDOS_WATCH_LOWMEM=1` -- halt the moment the IVT stops looking like a
  vector table, then dump the 4096-step ring (`build/cs_trap.txt`), which is how
  the instruction above was found.  `UEFIDOS_RINGLOG=1` fills that ring.

Neither DOS-side guard fired for 2.03, which by itself is the finding: the
loader never calls AH=48h/4Ah (nothing to allocate wrongly) and never hands DOS
a low buffer -- it destroys memory **itself**, with a `rep movsb` to a segment
it computed from both a returned 0 and its own arithmetic.  The next lead is the
helper at `0E68:5CC7` in `WIN200.BIN` and the three arguments it is handed;
`build/mk203.ps1` plus `build/w203full.img` make that reproducible in one
command.

Windows 1.04 and 1.01 were re-run with the FPU announced: both still reach their
desktops (1.04: `build/fpu104b.ppm.00012.ppm` shows the Executive with the
pointer), so claiming a coprocessor costs the 1.x line nothing.

## Round 40 -- the stick gets all three Windows, and Windows 2.03's fault moves (1.8.1)

### The USB stick

`build/stage_usb.ps1` now stages a tree with **three** Windows installations side
by side and `build/write_usb.ps1` writes it to the stick (label `1401`, FAT32,
15.99 GB, `Removable`, the old OpenCore/Hackintosh content is gone):

    EFI\BOOT\BOOTX64.EFI   259303 B   1.8.1, 64-bit firmware
    EFI\BOOT\BOOTIA32.EFI  251100 B   1.8.1, 32-bit firmware
    W101\  Windows 1.01    desktop + pointer
    W104\  Windows 1.04    desktop + pointer (SETVER 3.30 already in AUTOEXEC)
    W203\  Windows 2.03    the 286 build, still stops in its loader
    TOOLS\ AUTOBANC.COM + MOUSETST/CGATEST/CGATEXT/VRAM/VESATEST/GFXTEST/...
    CONFIG.SYS   FILES=40 / LASTDRIVE=D / EXECHIGH=ON / MOUSESPEED=2
    AUTOEXEC.BAT banner, then SETVER WIN.COM, WIN100.BIN, MSDOS.EXE = 3.30
    WIN101.BAT / WIN104.BAT / WIN203.BAT / BENCH.BAT / README.TXT

312 files, 6.41 MB, verified size-for-size after the copy.  The `.BAT` files are
straight-line (`CD \W101` then `WIN`) on purpose: the shell's batch runner has no
`IF` and skips `GOTO` lines (see `run_batch_text` in `src/shell/shell.c`), so a
conditional version of these would print "Bad command" for every line of it.

Verified in the harness on the same tree the stick carries (so this is the
stick's own content, not a copy of it):

    python tools\make_tree_image.py build\usbtest.img build\usb --size-mb 256
    hosttest.exe --shell build\usbtest.img "SETVER WIN.COM 3.30" ... "WIN101"

1.01 comes up on its Executive and then sits in its idle loop -- the log ends in
a repeating `i21 AH=4F` / `AH=1A` pair from `91DD:0971` / `91DD:096D`, which is
the desktop polling, not a fault.  Without the three `SETVER` lines the same
tree prints `Incorrect DOS version` and quits, which is why they are in
`AUTOEXEC.BAT` rather than in each `.BAT`.

### Why a firmware may not offer the stick

Nothing in the stick's content is ambiguous: the same tree booted as a *real USB
device* under QEMU+OVMF (`-device qemu-xhci` + `usb-storage`, no other disk) in
the previous round, and the harness runs it above.  So a machine that will not
boot it is a firmware-setting problem, and `README.TXT` on the stick lists the
six that actually happen, in order of likelihood: **Secure Boot** (an unsigned
`BOOTX64.EFI` is simply refused), **CSM/Legacy-only** (there is no boot sector
to run), picking the legacy entry instead of the `UEFI: 1401` one, Fast Boot
skipping USB enumeration, a front-panel USB3 port, and finally the rare firmware
that insists the partition type byte is `EFh` (EFI System) instead of `0Ch`
(FAT32 LBA).  The MBR could not be inspected from here -- `\\.\PhysicalDriveN`
is denied in this sandbox -- so that last one is left as the "if everything else
fails" step.

### Windows 2.03: the earlier reading of the fault was wrong

The previous round recorded the stop as `mov es,ax` with `AX=0` followed by a
`rep movsb` of the NE header into segment 0.  That disassembly was misaligned.
`WIN200.BIN` is `MZ`, `cblp=0100 cp=01BA hdr_paras=0020 minalloc=0 maxalloc=0
ss=000B sp=0080 cs=0000 ip=0000 lfarlc=0040` with `crlc=0040` (64 relocations)
and an image of 225536 bytes, and the module **relocates itself in 0x6D-byte
blocks** between `cs:0x0034` and `cs:0x9848` (`rep movsb` at ip 0x8436 and
0x8444), so a captured `CS:IP` does not map onto the file as `512 + ip`.

The real instructions at the stop are

    8731  2e 8e 06 c4 7c     mov es, cs:[7CC4]      ; not "mov es, ax"
    8736  26 83 3e 0a 00 00  cmpw $0x0000, es:[0x000A]
    873E  26 8b 1e 08 00     mov  bx, es:[0x0008]
    8748  2e 2b 06 c8 7c     sub  ax, cs:[7CC8]

i.e. a **module/PSP-style traversal** through a segment the kernel computed
itself a few dozen instructions earlier:

    845E  8c d0              mov ax, ss
    8460  03 c3              add ax, bx          ; bx = sp >> 4
    8462  2e a3 c4 7c        mov cs:[7CC4], ax   ; segment just above its stack

So the fault is not "DOS handed Windows a zero".  `cs:[7CC4]` is derived from
`SS:SP` alone.

### ... and it is not deterministic

The same image stops at 2824, 3938 or 3950 steps depending on the run, and with
**any** tracing enabled (`UEFIDOS_TRACE_STEPS`, `UEFIDOS_WATCH_LOWMEM`,
`UEFIDOS_TRACE_INTS`/`MEM`/`EXEC`/`READ`) it does not stop at all: it runs on
into the splash-logo drawing loop (segment `0E07`, `ES=B800`, `DS=0E07`, the
bit-expansion loop at `0E07:0035`-`0E07:0045`) until the step limit:

    [halt] instruction limit reached at 0E07:0035 ss:sp=0D00:103C ax=FFFF exit=00FF

`UEFIDOS_TICK_STEPS=1000000` (no guest timer tick before a million steps) does
not prevent the earlier stop either, so it is not the timer interrupt.  What is
left is a wall-clock-dependent path -- the emulator paces its timer against
`plat_ticks_ms()`, and Windows 2.x branches on how much time its own init took.
That is the next thing to measure: a knob that freezes the guest-visible clock
(a fixed tick count per instruction) and a run with the mouse/keyboard status
reads pinned, so the same 2.03 image takes the same path twice.

### The picture got bigger: a real bug in the GOP mode choice

`plat_video_gfx_begin()` in `src/uefi/efi_plat.c` searched the firmware's mode
list for the best mode for the guest's picture -- and then **threw the result
away**: the chosen index sat in a local `best` that nothing read (the compiler
said so: `variable 'best' set but not used`), so the guest was painted in
whatever mode the firmware happened to be in for its boot logo.  The search also
ranked modes by pixel count, which is the wrong question.

It now ranks by **how many whole guest pixels fit across the panel** (capped at
4x, because past that the picture gains nothing and the fill rate falls), takes
the smallest mode at that scale, and actually calls `SetMode()`, refreshing the
cached `Mode->Info` afterwards.  Measured on the same QEMU + OVMF USB boot with
Windows 1.01's CGA driver (`guest=640x200`):

    1.8.0:  gfx: linear framebuffer BGR guest=00000280000000c8 panel=0000050000000320
            1280x800 -- the firmware's own mode, 640x200 picture stretched 1x wide
    1.8.1:  gfx: linear framebuffer BGR guest=00000280000000c8 panel=00000a00000005a0
            2560x1440 -- 4x horizontal, the full panel width

`build/gfx_shot1.png` is the 1.01 Executive at that size: File/View/Special menu
bar, drives A/C/D, the C:\W101 listing in two columns, the pointer.  On a
1920-wide panel the same rule lands 640x200 at 1920x1080 (3x); it never picks a
mode smaller than the guest picture, and a 320x200 game stops at 4x instead of
being blown up to 6x.

Two more build-quality fixes came with it, because the firmware build had
started printing warnings: the unused `wait_ms`/`guard_key` in the keyboard
guard, a pointer-to-`unsigned long long` cast in `src/api/native.c` that is
wrong on IA32 (`uintptr_t` now), a sign-compare in the console 80x25 setup loop,
a stray `/*` inside a comment, and the `ring_dump` stub.  `build/build_efi.ps1`
and the host build are both **warning-free** now, and `--itest` still reports
96 passed / 0 failed.

### The first real machine: a Secure Boot rejection (1.8.2)

The stick was tried on an ASUS TUF Gaming F16 ("TianXuan 6 Pro", i9-14900HX,
16 GB DDR5, firmware in UEFI mode) and the machine answered with a red panel:

    Secure Boot Violation
    Invalid signature detected. Check Secure Boot Policy in Setup

That is a *completed* boot attempt, not a failure to find the loader: the
firmware read `\EFI\BOOT\BOOTX64.EFI` off the stick, accepted the FAT32 volume
and the boot entry, and then refused to execute the image because it carries no
Microsoft signature.  In other words the six firmware causes listed above are
resolved for this machine -- filesystem, partition, path, `UEFI:` entry and mode
are all correct -- and what is left is one policy switch.

So the answer for this laptop is: F2 on power-up, F7 for Advanced Mode,
`Security -> Secure Boot -> Secure Boot Control = Disabled`, F10, then `UEFI:
1401` in the F8 boot menu.  If that switch is greyed out, disable Fast Boot
first, or `Key Management -> Delete all Secure Boot Keys`, which drops the
firmware into Setup Mode where unsigned loaders run.  `README.TXT` on the stick
now carries exactly this text, with the error string it answers, so the stick
explains its own refusal on a machine that has no other way to read it.

Signing the loader instead is possible in principle (`openssl` is on the build
machine, `sbsign` is not, and the Authenticode/PKCS#7 blob plus the enrollment
step in Setup Mode is a project of its own), but enrolling a key and turning the
policy off amount to the same trust decision, so the switch is the honest path.
One caveat for a modern laptop: if Windows uses BitLocker / device encryption,
have the recovery key at hand before changing Secure Boot settings.

## Round 41 -- the second real machine: Secure Boot solved, the touchpad is not a mouse (1.9.0)

The same ASUS TUF Gaming F16 (i9-14900HX, 16 GB DDR5) came back with **Secure
Boot disabled** and the stick booted: UEFI-DOS reached its `C:\>` prompt,
Windows 1.01 came up with its MS-DOS Executive, the picture filled the panel --
and **the pointer did not move**.  So the red `Secure Boot Violation` panel of
the previous round was never a content problem, exactly as the error string
said, and with the policy off everything else on the stick works on real
silicon.

That leaves the pointing device, and one line of new code answers it.  At boot
the loader now prints what the firmware actually published:

    mouse: simple-pointer=1 (in use)  absolute-pointer=1 (in use)

on QEMU + OVMF (which offers a USB mouse as both protocols), and

    mouse: simple-pointer=0 (none)  absolute-pointer=0 (none)

on a laptop whose touchpad the firmware never exposed -- which is the usual
answer for an **I2C HID touchpad**: it is not routed to the i8042, and firmware
rarely publishes it as `EFI_SIMPLE_POINTER_PROTOCOL` for anyone else to use.
Nothing in the loader can invent a pointer that the firmware does not hand it;
a USB mouse plugged into the machine does appear there (the firmware has to make
it usable for its own setup screens), and that is the case `MOUSETST` and
Windows' bus-mouse driver have always worked with.

What this round changed, so that "no mouse" turns into a diagnosis instead of a
guess:

* `plat_mouse_present()` used `LocateProtocol()`, which takes whichever handle
  the firmware lists first.  It now walks **every** handle with
  `LocateHandleBuffer(ByProtocol)` for both pointer protocols, resets the ones
  it finds, and remembers how many there were.
* **`EFI_ABSOLUTE_POINTER_PROTOCOL` support** (`src/efi/efi.h` gains the GUID,
  the mode and state structures, `src/uefi/main.c` defines the GUID): a touchpad
  or tablet published in absolute coordinates is polled next to SimplePointer,
  and the position is turned into deltas scaled so the pad's own range spans the
  guest's 640-pixel width.  The first sample only records the origin -- the
  finger is already somewhere when a program starts, and reporting that as a
  movement would slam the pointer into a corner.
* `plat_mouse_report()` prints the one-line summary before any program can take
  the screen (`mouse:` above), so a machine without a pointer now says so at
  boot instead of looking like a broken driver.

The i8042 fallback from earlier rounds is unchanged: if a protocol exists but
never reports a state, the loader arms the 8046 [sic] controller by hand and
reads 3-byte packets itself.  That path only helps when the firmware *does*
route the device to the controller.

## Round 42 -- the machine we claim to be, and Windows 2.03's zero segment (1.9.1)

Two questions ran through this round: *which machine does the ROM say it is*, and
*what exactly happens in the 1150 instructions before Windows 2.03 dies*.

### The ROM was describing an 8088 XT while the emulator ran a 286

Three bytes describe the machine to a program that predates CPUID, and UEFI-DOS
published a consistent lie:

| what | where | old value | meant |
| --- | --- | --- | --- |
| model byte | F000:FFFE | `FEh` | IBM PC/XT |
| ROM date | F000:FFF5 | `11/08/82` | original IBM PC BIOS |
| equipment word bits 14-15 | 0040:0010 | `00b` | "8086/8088 based" |

Meanwhile the emulator executes 80286 protected mode, the 386 instruction set,
DPMI and a software x87.  Windows 2.x reads the model byte and the ROM date
during its real-mode init, and DOS-era installers read them to decide whether
286-only paths are allowed at all.

`machine_kind()` (src/emu/emu.c, next to `fpu_reported()`) now picks the
identity and the three places are generated from it, so they cannot disagree:
an **80286 AT** by default (`FCh`, `11/15/85`, bits 14-15 = `01b`),
`UEFIDOS_MACHINE=xt` for the old 8088 XT identity and `UEFIDOS_MACHINE=386` for a
386 box (`F8h`, AT ROM date, bits 14-15 = `10b`).  The equipment word is now
`0x4023` (286 based, floppy, coprocessor, 80x25 colour) instead of `0x0023`, and
INT 11h/INT 12h read it back out of the BDA, so the reported CPU family follows
automatically.

Verified with the AT identity in place:

- Windows **1.01**: MS-DOS Executive, file list, and the **pointer** drawn in the
  middle of the client area (frame `build/at101_last.png`).
- Windows **1.04**: full Executive desktop, `C:\WINDOWS` listing, menu bar
  (frame `build/at104_12.png`).
- `hosttest --itest`: 96 passed, 0 failed.
- Windows 2.03: **unchanged** -- the fault below is not a machine-identity
  problem, so it is not fixed by this.

### Windows 2.03: the exact instruction that destroys the interrupt table

The old note said the fault was nondeterministic ("2824 / 3938 / 3950 steps").
It is not.  Nine runs -- three on their own pristine copies of `w203full.img`,
three more fresh copies, and the same image twice in a row -- printed the same
line every time:

```
[halt] segment trap at FF01:28C3 ss:sp=0E68:6574 ax=0C00 exit=00FE
```

and forcing a fixed timer period changes nothing (`UEFIDOS_TICK_STEPS` =
1000000 / 200000 / 16384 all trap identically), so this is a logic difference,
not a race.  The earlier variation came from comparing runs made with tracing and
the low-memory watch switched on, and from images that previous runs had already
written to.

`UEFIDOS_WATCH_LOWMEM=1` names the culprit in one line:

```
[lowmem-hit] IVT[0]=4E450501 after step 2831 at 0E68:873E
```

`4E 45 05 01` is `N E 05 01` -- the first four bytes of WIN200.BIN's NE header.
The instruction ring (`UEFIDOS_RINGLOG=1`) shows how it got to linear address
zero:

```
0E68:8730  2B 7E FE     sub  di, [bp-2]
0E68:8733  8E C0        mov  es, ax          ; AX = 0000
0E68:8735  33 FF        xor  di, di
0E68:8737  FC           cld
0E68:8738  B9 40 00     mov  cx, 0040h
0E68:873B  F3 A4        rep  movsb           ; DS:0E3A:0000 -> 0000:0000, 64 bytes
```

64 bytes of module header land on top of the interrupt vector table.  Everything
after that is fallout: WIN.COM's teardown stub looks for the `LOGO` signature at
`0E07:0000`, calls the hook at `0E07:0007`, the hook sets `ES=0`, copies the
equipment word from `DS:0019` into `0000:0410`, then executes `int 10h` with
`AX=0003` (restore text mode) -- and the vector it lands on is whatever the copies
left behind.  `cs_trap` now dumps the table, which is how the fallout looks:

```
IVT: 00=0000:454E 01=0000:007B ... 10=A8D2:006E 11=A8D2:C140 ... 21=FF01:28C3 ...
```

`INT 10h` = `A8D2:006E`, `INT 21h` = `FF01:28C3`, and the "segment trap" is simply
the first jump into that garbage.

### Where the zero comes from

The code at `0E68:8729` pushes three words and far-calls the routine at
`0E68:5CB2`:

```
push ax      ; 0000
push ax      ; 0000
push di      ; 03D3
push cs
call 5CB2
; returns to 0E68:8730 -- which immediately does "mov es, ax"
```

so the callee is expected to hand back a *segment* in AX.  Inside it
(`UEFIDOS_TRACE_WINDOW=0E68:5CA0-5CE0`):

```
0E68:5CB9  33 D2        xor  dx, dx
0E68:5CBB  8B 46 0A     mov  ax, [bp+0A]     ; AX = 0000, the argument itself
0E68:5CBE  8D 5E 06     lea  bx, [bp+06]
0E68:5CC1  E8 1E FF     call 5BE2
0E68:5CC4  E8 D7 EE     call 4B9E
0E68:5CC7  E8 D5 FC     call 599F            ; dec word [di+18h] -- a refcount
0E68:5CCA  5F           pop  di
0E68:5CCB  5E           pop  si
0E68:5CCC  8D 66 FE     lea  sp, [bp-2]
0E68:5CCF  1F           pop  ds
0E68:5CD0  5D           pop  bp
0E68:5CD1  4D           dec  bp
0E68:5CD2  CA 06 00     retf 6
```

AX is never written on the way out, so the caller gets back the zero it passed in
and stores the NE header at segment zero.  WIN200.BIN made only these DOS calls
before that point (`i21` ring: `AH=30, 52, 35, 25, 25, 43, 3D, 57, 3E`, plus
`AH=4B` from WIN.COM at `0D00:070E`), i.e. **no AH=48/4A allocation and no AH=3F
read** -- it asked for the list of lists (AH=52) and walks the arena itself.  So
the three remaining candidates are the list-of-lists contents we publish, the MCB
chain the walk sees, and the 286-specific branch this routine takes; all three
are reachable from here, and none of them is a wild jump any more.

### Tooling added

`cs_trap` (host builds) now writes an `IVT:` line with vectors `00`-`2F` before
the instruction ring, so a jump into nowhere names the handler that sent it there
instead of only the address it arrived at.

## Round 43 -- the pointer on a real laptop, and a command that answers the question (1.9.2)

Round 42 ended with a report from the first real machine (ASUS TUF Gaming F16,
i9-14900HX): Secure Boot off, the stick boots, Windows 1.01 reaches its MS
-DOS Executive -- and **the pointer does not move**, with the built-in
touchpad *and* with a wired USB mouse.  Everything below is what 1.9.2 does
about that, and what it now asks the firmware to prove.

### What was already known, and why it was not enough

1.9.0 published two protocols (`EFI_SIMPLE_POINTER_PROTOCOL` and
`EFI_ABSOLUTE_POINTER_PROTOCOL`) and printed a single line naming them, and it
added an i8042 fallback (`ps2_mouse_arm` / `ps2_mouse_read`) for a firmware
that exposes the protocol and never reports a state.  That covers the two
common failures.  It does not cover the third one, which is what a laptop
actually does:

* an **I2C HID touchpad** is not routed through the PS/2 controller at all, so
  `ps2_mouse_arm` finds nothing no matter how long it polls, and the firmware
  usually does not publish it as a pointer either -- the handle is simply not
  there;
* a **USB mouse plugged in after POST** has no driver bound to it on a firmware
  with Fast Boot on, because BDS skips the full USB scan.  No handle again.

Both look identical from inside the application: no protocol.  The difference
matters, because one is "get a USB mouse in before power-on" and the other is
"this machine will never work this way".

### 1.9.2: the sweep, the button edge, and the MOUSE command

**A driver sweep, once, only when nothing was found.**  `plat_mouse_present()`
now calls `mouse_connect_sweep()` when the protocol enumeration comes back
empty: `LocateHandleBuffer(AllHandles)` then `ConnectController(h, NULL, NULL,
TRUE)` for up to 512 handles.  That is exactly what `connect -r` does in the
UEFI shell, and on a firmware that never bound `UsbMouseDxe` during BDS it is
what makes a plugged-in mouse appear.  It runs **only** while the protocol list
is empty, before any graphics mode exists -- re-binding every controller in a
system that is already painting a framebuffer could reset the display.

**Button transitions are reported.**  The old `plat_mouse_poll()` returned 1
only when something moved or a button was *held*, so a **release was never
delivered**: a guest that had seen the press kept the button down for ever, and
in the Windows 1.x world a stuck left button turns every later movement into a
drag.  The poll path now remembers the previous button state and returns on any
transition, release included.

**`MOUSE`, a built-in that asks the firmware directly.**  This is the answer to
"is the machine or the guest at fault".  It prints the enumeration line, then
polls `plat_mouse_poll()` **without** the emulated machine in between for ten
seconds (ESC stops early), one line per second:

```
C:\>MOUSE
mouse: simple-pointer=1 (in use)  absolute-pointer=0 (none)
mouse: move the mouse and click for 10 seconds (ESC stops early).
  143 events / 141 moving, total 812,-96 buttons 0
  ...
mouse: 4200 polls
```

Reading it:

| What it prints | What it means |
| --- | --- |
| counts appear | the firmware side works; the guest side (INT 33h, the display driver) is where to look |
| `simple-pointer=0 absolute-pointer=0` | the firmware published nothing: Fast Boot off, mouse plugged in before power-on, no hub/dock |
| protocol present, **0 events** | a driver is bound to something that is not the mouse, typically the built-in touchpad; a USB mouse plus a reboot is the fix |

The command is reachable from the boot banner as well: `AUTOEXEC.BAT` on the
stick lists it, and `README.TXT` gained a whole section on it, because a
photograph of those four lines is a complete bug report.

### Verified

* host harness: `MOUSE` in a scripted run prints `5 events / 3 moving, total
  18,8 buttons 0` for the script `12,0;0,12;0,0,1;0,0,0;6,-4` -- two moves,
  a press, a release, one more move -- which is the button-edge fix working;
* `--itest` 96 passed / 0 failed (no instruction-set change this round);
* QEMU + OVMF, the stick booted as a real USB device with `-device usb-mouse`:
  `mouse: simple-pointer=1 (in use)  absolute-pointer=1 (in use)`, Windows 1.01
  reaches its desktop and the pointer follows the injected motion
  (`build/gfx_shot2.png`, 2560x1440 panel, 4x integer upscale of the 640x200
  picture);
* the stick itself: 312 files / 6.42 MB, `verify: 0 problem(s)`,
  `EFI\BOOT\BOOTX64.EFI` 264026 bytes containing the string `1.9.2`.

### What this does not promise

A machine whose only pointing device is an I2C touchpad and whose firmware
publishes no pointer protocol still has no pointer: the sweep cannot invent a
device, and the PS/2 fallback cannot see an I2C bus.  What 1.9.2 promises is
that the machine *says which of those cases it is in*, in one command, instead
of showing an arrow that never moves.

### 1.9.3: poll every device, not the first one

The first version of this round still held exactly **one** protocol pointer
(`g_mouse`, the first handle `LocateHandleBuffer` returned) and only counted the
others.  On a laptop that is the wrong one surprisingly often: the built-in
touchpad is published first -- usually as a handle whose `GetState` always
returns `EFI_NOT_READY`, because the real touchpad is on I2C and the firmware
exposes a stub -- and the USB mouse that works sits one handle further along.
Holding only the first is then a pointer that does not move while a perfectly
good device is attached.

1.9.3 keeps them all (`g_mouse_list[MOUSE_MAX_DEV]`, `g_abs_list[...]`, up to
eight each) and **sums** what they report: movement adds, buttons OR together,
so a silent stub contributes nothing and cannot cancel a working mouse.  The
absolute-pointer branch keeps per-device sample history (`g_abs_last_x[i]`,
`g_abs_have_last[i]`) for the same reason -- two absolute devices must not share
one "last position".  `plat_mouse_report()` now prints `(polling)` rather than
`(in use)` because that is what actually happens: `simple-pointer=2 (polling)`
on a laptop with a stub touchpad plus a USB mouse is the expected reading, and
is exactly the case 1.9.2 got wrong.

## Round 44 -- one device per poll, and a benchmark that writes its own report (1.10.0)

**The pointer that flew across the screen.** 1.9.3 kept every pointing device
the firmware published and *added their movements together*.  On the real
laptop the answer to "the pointer is recognised but it flails the moment it
moves" was therefore arithmetic: a firmware that publishes the same physical
mouse -- or a touchpad handle that keeps repeating a stale count -- as two or
three handles, and a guest that receives two or three times the motion the hand
made.  1.10.0 changes the rule in `plat_mouse_poll()` (`src/uefi/efi_plat.c`):

* **winner-take-one.** Every device is still asked, but only the one that moved
  most in this poll gets to move the pointer (`best`/`bestmag`); the others
  contribute buttons only.  Absolute pointers are consulted only when *no*
  relative device moved -- an absolute device and a relative device are the same
  hand far more often than they are two hands.
* **stuck detection.** A handle that answers with the very same `dx,dy` for
  `DEV_STUCK_REPEATS` (128) polls in a row is not a hand moving, it is a device
  repeating a constant; it is ignored until it changes.  The counters reset as
  soon as the device reports zero movement.
* **clamp.** One wild sample (a touchpad wake-up, a resume glitch) moves the
  pointer `MOUSE_POLL_CLAMP` (96) counts at most instead of throwing it into a
  corner.
* **absolute range sanity.** A `Mode` block with `max <= min`, or a span below
  64 counts, is not believed -- that is how a bogus range turns into a scale
  factor of thousands and a pointer that teleports.
* **`MOUSE` grew a device table.** `plat_mouse_detail()` (new, declared in
  `src/plat.h`, stubbed in `src/host/host_plat.c`) prints one line per held
  device: `dev N: simple-pointer moves=... last=dx,dy`, plus the absolute
  device's range and a `[stuck, ignored]` marker.  Which handle is moving is
  the one fact a misbehaving pointer cannot be diagnosed without.

**The pointer cost a third of the machine.** `emu_mouse_pump()` used to be
called every 1024 instructions, which on a fast host is ~40 000 firmware calls a
second; each one walks the USB stack.  It is now gated on wall-clock time
(`g_mouse_pump_ms`, one poll every 2 ms) inside the same `(steps & 0x3FF) == 0`
block.  The keyboard keeps its step-count cadence.

**AUTOBANCH 2.0** (`tools/autobanch.asm`, 16 tests, one second each, still
8086-only): the eight original tests plus

| test | unit |
| --- | --- |
| x87 chain (FLD/FADD/FMUL/FSUB/FDIV/FSTP) | 6 FP ops |
| FSQRT | 1 sqrt |
| 640x200x256 frame written into A000 by hand (INT 10h mode 13h) | 64000 B |
| CGA text fill (2000 words at B800:0000) | one screen |
| sieve of Eratosthenes to 4096 | one sieve |
| insertion sort, 256 words, refilled from a 16-bit LCG | one sort |
| CRC16-CCITT over 1 KB | 1 KB |
| 8x8 int16 matrix multiply | 512 mul+add |

and it **writes its own report**: `B<yymmdd>.TXT` (`B261128.TXT` for 28 Nov
2026), created from the DOS date (`INT 21h AH=2Ah`) at start-up and appended to
(`AH=3Dh` open read/write, fall back to `AH=3Ch` create, then `AH=42h AL=02`
seek to end), so the 16-bit, 32-bit and 64-bit probes land in one file.  Every
character that reaches the console is mirrored into it: `puts` had to be changed
from `AH=9` to a character loop through `put_ch`, because `AH=9` bypasses the
mirroring hook and left the file with holes where the label text had been.
Output to the file is buffered in 512-byte chunks (`flush_file`).

Two assembler lessons, both worth the paragraph:

* `mov cx, SORT_N` with `SORT_N = 256` assembled to `mov cx, [0x0100]` -- a
  **memory load from the PSP** -- because in GNU as a bare symbol operand is a
  memory reference, not an immediate.  It has to be `mov cx, offset SORT_N`.
  The symptom was a sieve that never terminated and a halt inside the buffer
  area.
* `[si+di]` is not an 8086 addressing mode.  The sieve keeps one base register
  and adds the offset into it.

**Native 32- and 64-bit probes**: `sdk/examples/bench.c` builds
`TOOLS\BENCH64.EXE` (and `BENCH32.EXE`), freestanding, no libm -- so sqrt is a
Newton loop and number printing is hand-written.  Timing is RDTSC calibrated
against the 55 ms BIOS tick (`get_ticks`, 30 ticks = 1.65 s, error under 2%),
then every window runs until it has spent exactly one TSC second.  Eleven
tests: ALU, MUL, DIV, 4 KB copy, 4 KB fill, double FPU chain, Newton sqrt,
sieve to 65536, insertion sort 1024, CRC32, 32x32 matrix multiply.
`RUN64 TOOLS\BENCH64.EXE` starts it and it appends its section to the same
`B<yymmdd>.TXT`.

* **A 64-bit kernel only runs 64-bit images.**  `native loader: image bitness
  does not match this UEFI-DOS build` is what `RUN64 BENCH32.EXE` answers on the
  x64 build; the 32-bit twin needs `BOOTIA32.EFI`.  `BENCH.BAT` says so.
* **No 32-bit libgcc in this toolchain**, so `__udivdi3` does not exist for
  `-m32` and 64-bit `/ 10` failed to link.  `bench.c` now divides with
  `udiv_small()`, which does the long division bit by bit over the low half --
  no compiler helper needed.

**`TYPE` accepts wildcards** (`cmd_type` in `src/shell/shell.c`): `TYPE B*.TXT`
prints every match with a `----- name -----` header, because a batch file has no
way to know today's date.  `BENCH.BAT` ends with exactly that line.

**The stick** (316 files, 6.46 MB, verified byte-for-byte): `W101`, `W104`,
`W203`, `TOOLS` with 17 programs (AUTOBANC, BENCH64, BENCH32, MOUSETST,
CGATEST, CGATEXT, VRAM, VESATEST, GFXTEST, KEYTEST, INFO, CAL, SUM, HEX, CLOCK,
HELLO, DOS4TEST), `BENCH.BAT`, `WIN101.BAT`, `WIN104.BAT`, `WIN203.BAT`, and a
README that now carries the benchmark section and the one-device-per-poll note.
`BENCH.BAT` calls `TOOLS\AUTOBANC` and `RUN64 TOOLS\BENCH64.EXE` with explicit
paths: `RUN64` does not search `PATH`.

Harness figures from this round (i9-14900HX host, 120 M-step runs): 1.01 still
reaches its Executive with the pointer drawn (`build\w101n3_last.png`, frame 39
of 42), `--itest` 96 passed / 0 failed, and one `BENCH` run produced
ALU 6.7 M/s, MUL 0.93 M/s, DIV 0.48 M/s, copy 19 MB/s, x87 chain 47 k/s,
FSQRT 252 k/s, 640x200 frame 715 frames/s, sieve 57/s, sort 28/s, matmul 308/s
for the 16-bit side, and ALU 6.8 G/s, copy 12.5 GB/s, DSQRT 2.5 M/s,
sieve 3.4 k/s, CRC32 28 MB/s, matmul 0.97 G MAC/s for the native 64-bit side.
## Round 45 -- one line, no clicks: a structure the firmware fills (1.10.1)

The report from the machine was precise and, read carefully, diagnostic:

> 现在鼠标没有乱飘了，但是只能在同一行移动，也点击不了

No flailing any more (Round 44's winner-take-one did its job), but the pointer
only travels along one horizontal line, and clicking does nothing at all.  Those
two symptoms together are not a scaling problem; they are what happens when the
buffer we hand the firmware is not the buffer the firmware thinks it is.

`src/efi/efi.h` declared

```c
typedef struct {
    INT64   RelativeMovementX;
    INT64   RelativeMovementY;
    INT64   RelativeMovementZ;
    BOOLEAN LeftButton;
    BOOLEAN RightButton;
} EFI_SIMPLE_POINTER_STATE;
```

but EDK2's definition -- the one every firmware actually fills -- uses **32-bit**
fields: `INT32 RelativeMovementX, RelativeMovementY, RelativeMovementZ` followed
by two `UINT8` flags, 14 bytes of payload in a 16-byte struct.  `GetState()`
memcpy's that into our buffer without knowing its size, so with `INT64` fields
every reading landed at the wrong offset:

| what we read | what the firmware had written there | result |
|---|---|---|
| `RelativeMovementX` (offset 0, 8 bytes) | X (4 bytes) + Y (4 bytes) | `X \| Y<<32` -- the 1.9.x "pointer flies across the screen" |
| `RelativeMovementY` (offset 8) | Z, which is always 0 | **0 for ever -- the pointer can only move along one line** |
| `LeftButton` (offset 24) | nothing: the firmware stopped at byte 14 | stale stack, normally 0 -- **clicks never arrive** |

One wrong field width explained all three reports in sequence: Round 44's
flailing (garbage X), Round 45's single-axis travel (Y stuck at Z), and the dead
buttons (flags read past the end).  A type declaration is not a detail.

The fix is the definition itself, plus a guard so it cannot come back:

```c
/* 3 x INT32 + 2 x UINT8, sizeof == 16 */
typedef char mouse_simple_state_layout_ok[(sizeof(EFI_SIMPLE_POINTER_STATE) == 16) ? 1 : -1];
typedef char mouse_abs_state_layout_ok[(sizeof(EFI_ABSOLUTE_POINTER_STATE) == 32) ? 1 : -1];
```

A wrong width now fails the build instead of quietly misplacing every reading.

Two smaller things went in with it:

* **Per-axis fill.**  The winner-take-one rule of Round 44 is still right (adding
  devices up doubles the motion), but it is now applied per axis: if the winning
  device reports nothing on one axis, that axis is taken from whichever device
  does report it.  A handle that speaks only X can no longer freeze Y.
* **Diagnostics that answer the question.**  `plat_mouse_detail()` prints, per
  device, `moves=`, `last=` (what we hand the guest after halving and clamping)
  and now also `raw=` -- the last numbers the *firmware* reported, before any of
  our arithmetic.  `MOUSE` prints that table **both** before and after its ten
  seconds, adds a `ps/2 aux:` line (whether the i8042 fallback decoded any
  packet), and ends with a verdict: silence, "buttons answer but no counts", or
  "counts arrive on one axis only".  The last one is exactly this round's bug,
  named in the output so the next report needs no guesswork.

### What could and could not be verified from here

The QEMU/OVMF rig cannot stand in for this bug, and it is worth recording why.
With OVMF, `MOUSE` reports `simple-pointer=1 (polling)  absolute-pointer=1
(polling)` and then ten seconds of `0 events / 0 moving` no matter how much
motion is injected, and the Windows 1.01 desktop's pointer stays on exactly the
same pixel before and after a `rel(+120,+50)` injection.  Measured, not guessed:
`build\ppmdiff.py` on the two screenshots reports 1728 differing pixels in
`(20,316)-(447,323)`, which is the Executive's blinking caret -- the pointer did
not move.  OVMF's USB mouse driver delivers nothing to a UEFI application that
never idles, so the *real* firmware path is the only place this can be tested,
and there the user's firmware does deliver counts (the pointer moved, just on one
axis).

What could be tested here is the guest half: the host harness drives
`plat_mouse_poll()` from a script instead of from firmware, and with the script
`-500,-300` x4 (slam to a corner), then `40,18` x3, then a click, the MS-DOS
Executive's selection moved from column 1 row 1 to **column 2 row 5** in the
frame dump (`build\wm.ppm.*.ppm`, diff bbox `(4,36)-(223,69)`) -- both axes and
a click, through the emulated bus-mouse card.  `--itest` still 96 passed /
0 failed.

The stick was rewritten with this build (316 files, `verify: 0 problem(s)`,
`D:\EFI\BOOT\BOOTX64.EFI` = 268748 bytes containing `1.10.1`), and the stick's
README now explains the `raw=` column and the "one axis only" verdict.

## Round 46 -- the packet Windows never looks at (1.10.2)

The report was one sentence: "鼠标运动没问题了，但是无法点击" -- movement fine, clicks
dead.  Not "clicks are unreliable": nothing at all.  No selection in the file
list, no menu, no double-click, in Windows 1.01, on the laptop and in the host
harness alike.

### What the emulation was doing

The card (`src/emu/emu.c`, `case 0x23C`) answers the four nibble reads and puts
the button state into the Y-high read, active low, exactly as the
driver disassembly of the 1.04 `MOUSE.DRV` asked:

```c
case 0xF0:
    v = (u8)(((y >> 4) & 0x0F) | 0xE0);
    if (e->mouse_buttons & 0x01) v = (u8)(v & ~0x80);   /* left down */
    if (e->mouse_buttons & 0x04) v = (u8)(v & ~0x40);   /* middle */
    if (e->mouse_buttons & 0x02) v = (u8)(v & ~0x20);   /* right */
```

and the packet was delivered: `UEFIDOS_TRACE_MOUSE` showed

```
[mouse] card dx=0 dy=0 btn=1 irq5=1
[mouse] irq5 -> 167D:0020
```

with the new counters (`in=28/1/10001/0 ... irq5 delivered=7`) proving the ISR
really did four reads per interrupt.  So the card, the IRQ and the driver were
all doing what they were told.  The click was dying further inside Windows.

### Two readings of the driver

The 1.01 driver (inside `WIN100.OVL`, loaded at cs `16A9`, ISR vectors to
`167D:0020`) reads the four nibbles at `0x16816`, builds an event word at
`[0x010E]` and the button state at `[0x0110]`:

```
1686A  mov ax,di / not ax / mov dl,ah / shr dl,3 / and dx,1   ; left = inverted bit 7
16881  xchg dx,[0x0110] / cmp dx,[0x0110]
1688D  orb [0x010E],4        ; press   (old < new)
1688B  orb [0x010E],2        ; release (old > new)
168C6  mov ax,bx / or ax,cx / je 168D1
168CC  orb [0x010E],1        ; "moved" -- ONLY when X or Y is non-zero
```

and then far-calls the Windows handler at `[0x0014]` = `1FF7:5BC2` with
`AX = [0x010E]`.  The handler starts like this:

```
25B8E  test al,1
25B90  jne  25B95      ; the moved bit -> do the work below
25B92  jmp  25C5D      ; no moved bit -> pop ds/si and return, doing NOTHING
```

That is the whole bug.  The button bits are carried *inside* the movement
event: Windows only reads them on a packet that also reports movement
(`shr dx,1 / shr dx,1` twice, once per button, at `25B76`), and a packet that
says "nothing moved" is thrown away before any of that code runs.  A button on
its own produces `X = Y = 0`, so the packet that said "the left button just went
down" was silently discarded on every single click, while motion packets went
through and moved the pointer perfectly -- which is exactly the symptom that was
reported.

### The fix

A button change now travels with one count of movement, signed by the
transition, so the two packets of a click cancel exactly and the pointer does
not creep:

```c
/* A button on its own has to travel as movement. ... */
if (e->mouse_buttons != buttons && !rx && !ry) {
    int pressed = buttons & ~e->mouse_buttons & 0x07;
    rx = pressed ? 1 : -1;
}
```

One count is two pixels on the 640x200 screen, added on the press and taken off
again on the release, so nothing is visible.  The card, the nibble protocol and
the 1.04 `MOUSE.DRV` path are untouched.

### Verified in the host harness

* `build\fclast.png` -- a double-click on the `CALC.EXE` row launched
  **Calculator**, with its display, its MC/MR/M+/CE column and its keypad.
* `build\rulast.png` -- press `File`, drag into the drop-down, release on
  `Run...`: the Run dialog appears with its edit field.
* `build\dclast.png` / `build\mnlast.png` -- a single click selects a row
  (`CALENDAR.EXE` highlighted), which it never did before.
* `build\r4last.png` -- Windows 1.04, same double-click: **Calendar
  (untitled)** with its hour list and scrollbar.  No regression.
* `--itest`: 96 passed, 0 failed.

### Two false leads worth recording

The pointer we had been looking at was **not ours**.  `UEFIDOS_NO_PTR_OVERLAY=1`
(new, host only) suppresses the emulator's own arrow in a frame dump; with it
set the dump is byte-identical to the one with it, so the arrow that follows the
mouse is Windows' own cursor and `INT 33h` is never called at all (`show=0` in
the counter line).  Everything we had "seen working" was genuine guest
rendering.

The second: a full `UEFIDOS_TRACE_PORT` run is the wrong tool here.  It slows the
machine ~100x and the run then spends its whole budget inside the driver's
10000-iteration probe loop, which made it look as if the ISR never read the card.
Measuring is cheap instead: the new `UEFIDOS_TRACE_MOUSE` summary at exit prints
`in=<23C>/<23D>/<23E>/<23F> out=... irq5 delivered=...` for the whole run, which
is what proved the four reads per packet in one line.

## Round 47 -- the click that never left the firmware (1.10.3)

Round 46 fixed clicking **inside the machine**: Windows throws away a bus-mouse
packet whose "moved" bit is clear, so a press with no travel had to be smuggled
in as one count of movement.  The host harness then double-clicked CALC.EXE into
Calculator and press-dragged the File menu into the Run dialog, and the stick was
rewritten with that loader.

The laptop still could not click -- the wired mouse and the touchpad alike --
while the pointer travelled perfectly.  Movement working is exactly what a
*button-only* fault looks like from the outside, and the guest half is provably
good (the harness proves it), so the loss had to be at the firmware boundary, in
`plat_mouse_poll()` in `src/uefi/efi_plat.c`.

### The bug: an OR that a phantom device owns

Buttons were accumulated across every handle the firmware publishes:

```c
        int btns = g_mouse_last_buttons < 0 ? 0 : g_mouse_last_buttons;
...
            btns |= (st.LeftButton ? 1 : 0) | (st.RightButton ? 2 : 0);
...
        changed = (btns != (g_mouse_last_buttons < 0 ? 0 : g_mouse_last_buttons));
```

A laptop publishes several pointing handles: the USB mouse, the I2C-HID
touchpad, and often a stub that answers `GetState` for ever with the same
content.  If any one of them reports "left button held" -- and a stub has no
reason not to -- that bit is OR'd in on every poll, `btns` stops changing, and
`changed` never fires again.  The guest then receives no button event at all for
the rest of the session, from *any* device, while motion keeps working because
motion takes the winner-take-one path and never looks at `btns`.  One phantom
handle silently owns the whole machine's click.

### The fix: a device has to prove itself

Buttons are now tracked per device, and a device may only speak once it has
proven it is real input -- it moved, or its own buttons changed:

```c
static void dev_buttons(int slot, int b)          /* per-device edge detection */
static int  live_buttons(int *live_count)         /* OR over proven devices only */
```

- `g_dev_btn[]`, `g_dev_btn_live[]`, `g_dev_btn_changes[]`, indexed
  `0..MOUSE_MAX_DEV-1` for simple pointers and `MOUSE_MAX_DEV+0..` for absolute
  ones, reset by `mouse_reset_all()`.
- `-1` means "no sample yet", so the first all-up sample is not counted as a
  change -- the same trick `g_mouse_last_buttons` already used.
- A change is only a change against *the same device's own* previous sample.  A
  handle that starts out reporting "left held" and keeps saying so therefore
  never produces an edge and never becomes live; the device the user is actually
  holding becomes live on its first real edge, or the moment it moves.
- `live_buttons()` returns the OR **over proven devices only**, and 0 when
  nothing is proven -- which is exactly what an unplugged or phantom handle
  deserves.  A mouse that is moved and then clicked is live by then, so the click
  is reported; a mouse whose *first* action is a click still works, because the
  edge is measured per device.

Nothing on the guest side changed: the card protocol, the IRQ5 path, the +-1
nudge from Round 46 and the 1.04 `MOUSE.DRV` mapping are untouched, so this round
cannot regress the machines that already work.

### A verdict on the screen instead of in a log

`MOUSE` (the shell probe from 1.9.2) now answers the only question that matters
at this boundary.  `plat_mouse_detail()` prints per device

```
  dev 0: simple-pointer  moves=37 last=3,-1 raw=6,-2  btn=0 chg=4 [live]
  dev 1: absolute-pointer moves=0 last=0,0 raw=0,0 btn=1 chg=0 [not proven]  range 0..0 x 0..65536
  buttons: reported=0 from 1 proven device(s)
```

and the probe ends with `mouse: buttons seen during the probe: N change(s)` plus
one verdict: *the buttons do reach UEFI-DOS* (a click missing in a guest is then
the guest side) or *NO button event was ever reported by the firmware* (with the
Fast-Boot-without-a-hub advice).  The misleading "the buttons answer but no
counts ever arrive" line is now gated on a button actually having been seen
during the probe, and a handle that answers with an empty state gets its own
message.

### Verified

- EFI build clean, `BOOTX64.EFI` 271616 B / `BOOTIA32.EFI` 262333 B containing
  `1.10.3`, `proven device`, `not proven`, `carry neither`; host build clean.
- `--itest` 96 passed / 0 failed.
- Host harness `MOUSE` run prints the new table and verdict (`0 change(s)` with
  no scripted click, and the empty-state message rather than the button one).
- A real laptop cannot be reached from here, so the remaining confirmation is one
  command on the machine: run `MOUSE`, hold the left button during the ten second
  probe, and read the `buttons seen during the probe:` line.

## Round 48 -- the first real benchmark, and four lines that said "no clock" (1.10.4)

The stick from Round 47 was booted on the laptop and `BENCH` was run.  The
numbers are the first ones this project has from real hardware, and they also
exposed a bug in the benchmark itself.

### The figures (ASUS TUF Gaming F16, i9-14900HX, 16 GB DDR5)

16-bit real mode, one-second windows:

```
ALU chain (8 ops) ... 17664000 /s      MUL r/m16 x2 ........ 6869120 /s
DIV r/m16 ........... 3435648 /s       REP MOVSW copy KB ... 126292 /s
REP STOSW fill KB ... 228184 /s        REP LODSW read KB ... 352204 /s
INT 21h call ........ 2637912 /s       Disk read KB ........ 14720 /s
640x200 frame ....... 728 /s           Insertion sort 256 .. 162 /s
CRC16 over 1 KB ..... 540 /s           8x8 matmul .......... 2115 /s
```

Native 64-bit (`BENCH64.EXE`, TSC-timed): TSC 2409328576 Hz, ALU
6704232448 /s, MUL 2518245888, DIV 849068800, copy 84687744 KB/s, fill
74592896 KB/s, FPU double chain 874349568, DSQRT (Newton) 11534720, sieve to
65536 21648, insertion sort 1024 16277, CRC32 154272 KB/s, matmul 32x32
5648711680 MACs/s.

Against the same figures from the host harness on the same laptop (ALU 6.7M/s),
the **EFI build interprets the guest 2.6x faster than the host harness does** --
the harness carries a heap of host-side plumbing per step that the freestanding
EFI build simply does not have.  Disk is the opposite story: 14720 KB/s on the
stick versus 144512 KB/s through the harness, because the harness reads the
image as a file while the real machine goes through `EFI_BLOCK_IO` 512 bytes at
a time on a USB stick.

### The bug: four tests reported `<no usable PIT clock>`

x87 chain, FSQRT, CGA text fill and sieve produced no figure while the other
twelve did -- and they are not a contiguous block (9, 10, 12, 13 failed; 11 and
14-16 passed), and the same binary reports all sixteen in the host harness.  The
timeout branch is reached only from `BENCHDONE`, i.e. after the inner loop has
run at least once, so this is not a hung test: the elapsed-count accumulator
never reached 1193182 counts inside the 200-tick (11 s) watchdog.

Two mechanisms can do that, and they need different fixes:

1. **The polls are too far apart.** `el_poll` reads a 16-bit down-counter and
   adds `(prev - now) mod 65536`; a single unit that takes longer than 54925
   counts (54.9 ms) loses whole wraps and the accumulator runs slow for ever.
2. **The watchdog fires too early.** It counts BIOS ticks (`0040:006C`), which
   the pacer regenerates from the wall clock and re-learns every 125 ms; if the
   tick counter bursts during a particular instruction mix, 200 ticks can go by
   long before 1.25 s of real time.

The timeout line now carries the evidence for both, and printing it costs
nothing when a test passes:

```
<no PIT clock> units=<outer iterations> maxgap=<largest single poll delta> el=<accumulated counts>
```

`units` small means the watchdog fired early (mechanism 2); `units` large with
`maxgap` near 65536 means the delta wrapped (mechanism 1); `units` large with
`maxgap` small and `el` growing means something reset the accumulator.  The
strings are shortened to `<no PIT clock>` so the line still fits in 80 columns.
Verified: the harness run of the same binary still reports all sixteen figures,
the mode-13h test included.

One command on the machine settles which mechanism it is -- run `BENCH` and read
the four diagnostic lines.

## Round 49 -- one clock, a screen that comes back, and 8 GB of extended memory (1.11.0)

The 1.10.4 result file the machine wrote (`D:\B261128.TXT`, 2035 bytes) settled
the benchmark question and opened two more: on the real laptop two of the
sixteen tests still refused to fill their window, *after* Windows was closed the
picture came back as a small box instead of the upscaled desktop, and opening the
Clock applet froze the session.  All three turned out to be about time and modes.

### The two clocks a guest could see disagreed

`INT 1Ah AH=00` computed its tick count as `plat_ticks_ms()/55` while
`0040:006C` was written from `e->bios_ticks` -- two counters, two sources, one
guest.  On the machine they drifted apart by a factor of hundreds (the
benchmark's diagnostic said `units=2 maxgap=4773 el=7159`: no wraparound, the
PIT simply had not moved), which is exactly the shape of "a benchmark window that
never fills" and "an applet that waits for a second that never arrives".

* `int1a_handler` (src/emu/int21.c) now answers with `e->bios_ticks`, the same
  counter the emulator bumps at 18.2 Hz and mirrors into `0040:006C`.  Every
  clock a guest can read derives from that one counter.
* `plat_ticks_ms()` (src/uefi/efi_plat.c) no longer latches a failed TSC
  calibration: it used to set `g_tsc_tried` even when `gBS->Stall` was not there
  yet, which fixed the clock permanently on the **RTC fallback** -- whole-second
  granularity, a 1000 ms staircase where a millisecond clock is expected.  It
  also clamps monotonic now, because the RTC fallback genuinely steps backwards.
* New shell command **`CLOCK`** measures the platform clock against the
  firmware's own `Stall()`: ten 100 ms sleeps, each timed with
  `plat_ticks_ms()`, plus the source (`TSC` or `RTC fallback`) and the calibrated
  units per millisecond.  On a healthy machine it prints `1000 ms requested,
  ~1090 ms measured` and `clock: tracks real time`.  On a machine where the
  emulator's clock is the problem it prints the number that is wrong, which is
  what the guest-side symptoms cannot tell you.
* `tools/autobanch.asm`: the watchdog went from 200 ticks (11 s) to 1200 (66 s),
  because a clock that only steps once per second needs ~88 steps to fill the
  one-second window -- the old watchdog declared such a clock dead *before* the
  window could fill, which is why the two failing tests reported nothing.

### After Windows exits, the screen comes back small

`plat_video_text()` cleared the framebuffer and blanked the console grid but
never put the firmware back into a text mode.  Windows 1.x runs 640x200 CGA for
its whole life, and `plat_video_gfx_begin()` had switched the GOP to the mode
that upscales that picture 3-4x (2560x1440 on a 15" panel).  When Windows exits
and sets mode 3, ConOut then painted 80x25 characters into a 2560x1440
framebuffer: tiny text in the middle of a black screen -- "the picture shrinks to
a little box".

`plat_init()` now remembers the 80x25 console mode (`g_out_text_mode`) and
`plat_video_text()` calls `gOut->SetMode(gOut, g_out_text_mode)` before anything
else, which re-binds the console to its own text mode and switches the GOP with
it.  A new `gop_refresh_info()` re-reads the cached mode information after any
mode change (SetMode leaves `Mode->Info` pointing at firmware memory that some
implementations rewrite).

### Windows 2.03

Improved but not finished.  With `SETVER WIN.COM/WIN200.BIN/MSDOS.EXE 3.30` the
installer tree now gets as far as loading `WIN200.BIN`, setting a graphics mode
(`gfx: mode set 640x200x8`) and creating its `\xchg.$$$` exchange file -- then it
takes its generic fatal path, the one whose message is `Incorrect DOS version:
` (which in 2.03 is not a version check at all: it is the message the kernel
prints when its own initialisation fails).  The instruction stream at that point
reads the INT 22h vector back out of the IVT and compares it with what it just
wrote; anything that disturbs the low 1 KB in between (2.03 relocates its own
module blocks during load) makes it give up.  Real-mode Windows 2.x also wants
XMS and a 286 with A20 -- the XMS driver now exists (see below), so the next
thing to try is with extended memory available.

### 8 GB of extended memory

The full design is in `docs/hugemem.md`; the short version:

* A sparse pool of `UEFIDOS_XMS_MB` = **8192 MB** in `src/emu/emu.c`, committed
  in 64 KB pages on first write (`g_xms_tab[]`, 1 MB of pointers when untouched).
  Offsets are 64-bit: 8 GB is 33 bits, and the first version wrapped at 4 GB.
* **XMS driver**: `INT 2Fh AX=4300h/4310h`, entry point `F000:F000` =
  `int E1h; retf`, handler `int_e1_handler()` in `src/emu/int2f.c` (version 3.00,
  query/alloc/free/move/lock/handle-info, HMA, A20 control, 32-bit 88h/89h).
* **Window API**: `INT E0h AH=FDh AL=10h..14h` (open/map/copy/close/stats) using
  the same 40-byte request block as the 64-bit file API.
* The high memory area became real: `noram_lin()` used to answer `FFh` for every
  real-mode address at or above `100000h`; with the HMA claimed and A20 open the
  first 64 KB-16 above 1 MB is now readable and writable.
* **`INT E0h`/`INT E1h` had to be registered.**  `hooked_int()` in
  `src/emu/emu.c` decides which vectors get an IVT trampoline; neither E0 nor E1
  was in it, so a guest's `int E1h` landed on the do-nothing stub and every XMS
  call silently returned whatever was in AX.  The symptom was perfect: `INT 2Fh
  AX=4300h` said "installed", the entry point was right, and every call after it
  did nothing.
* `MEM8 [MB]` (shell) writes, reads back and compares a pattern across the pool
  and also verifies the **last 64 KB** -- the "past 4 GB" proof; `XMSTEST.COM`
  (`tools/xmstest.asm`, 9560 bytes) does the same from inside DOS through the
  real XMS ABI.

Measured in the host harness (i9-14900HX, i.e. the host's memory, not the
emulated one): 8 GB claimed, 64 MB written and verified in 47 ms, 1361 MB/s for
the write+verify pair, 64 MB committed.  `--itest` stayed at 32 passed 0 failed
for the instruction set and 96 passed 0 failed for the CPU tests; Windows 1.01
still reaches its desktop with a working pointer (Control Panel opened by a
scripted double-click at (60,103), time advancing normally).

### Two traps worth remembering

* **`INT 2Fh AX=4310h` returns its answer in `ES:BX`** -- a real-mode program
  that then uses `repe cmpsw` is comparing against `ES:DI`, i.e. against the
  *driver's* segment.  XMSTEST failed its round-trip for exactly that reason
  until it restored `ES` after the call.
* **An XMS 3.0 answer can be 32-bit** (`EAX`/`EDX` of function 88h).  A 16-bit
  program asking with function 08h gets a 16-bit field that saturates at 65535
  KB; that is the API, not the pool.

## Round 50 -- the tick counter has three owners (1.11.1)

The report was "opening the Clock applet freezes everything: the hands move for a
moment and then stop".  The harness showed the same thing, which is the useful
part: the picture did not change *at all* afterwards -- the sixty-odd frames
dumped over the run were byte-identical, and the CPU sat in the Windows idle loop
(`0DBD:350C`, `cmpw $0, [0006]` -> `jz` back to the poll) with no pending
message.  So the guest was not hung; it was waiting for a timer message that
never came.

### Three writers, one dword

`0040:006C` is the BIOS tick counter.  Our `INT 8` stub
(`MAGIC_SEG:BIOS_IRQ8_OFF`) increments it on every tick, chains `INT 1Ch` and
EOIs, exactly like a real BIOS.  Windows 1.x additionally keeps its own time base
in the same dword -- its kernel writes all four bytes from its timer code.  And
the emulator **also** rewrote the dword from `e->bios_ticks` every 4096 steps, as
a convenience for programs that poll the variable without a timer ISR.

Three writers is one too many, and ours was by far the most frequent.  A probe on
the write path (`UEFIDOS_TRACE_TICKW=1`, new) counted **12,882 guest writes to
`0040:006C`/`6D`/`6E`/`6F` in one run** -- the last ones from `1B05:1EBA`, i.e.
the Windows kernel.  Every 4096 steps we then replaced that dword with our own
(also increasing, but a different series).  Windows reads it back a few thousand
instructions after setting it, sees a smaller number, takes it for time running
backwards and restarts its one-second window.  `SetTimer` therefore never became
due, no `WM_TIMER` was ever posted, and the Clock -- which repaints only when its
timer fires -- kept the hands it drew at start-up.

### The fix

The guest owns the location now:

* the periodic rewrite in `emu_run()` is gone (`src/emu/emu.c`, the
  `(steps & 0xFFFull) == 0` block only resets the interrupt guard now),
* `INT 1Ah AH=00` **reads** `0040:006C` instead of writing its own value into it
  (`src/emu/int21.c`) -- which is what a real BIOS does,
* `e->bios_ticks` stays as the emulator's internal tick count, which is what the
  delivery logic uses.

Measured afterwards in the harness, with the Clock open (`build/tk4.ppm.*`,
600M steps): the clock face changes **13 times** over the run instead of never,
and the drawn face is clean -- one second hand instead of the five-or-six
overlapping ghosts the old fight left behind, because the app now gets its
repaints and erases the previous hand properly.  The BIOS tick rate is still
`BIOS ticks 18 /s` in AUTOBANCH, so the counter really is advancing at 18.2 Hz
from the stub.

### Two more diagnostics from this round

* `UEFIDOS_TRACE_TICKW=1` (host): every guest write to `0040:006C`..`006F`, with
  the writer's `CS:IP`.  This is how the fight was found.
* `UEFIDOS_HALT_BYTES=n` (host): on the step-limit halt, dump `n` bytes around
  `CS:IP` to `build/halt_bytes.bin` (file offset 64 = `CS:IP`).  A guest that
  spins forever leaves nothing else behind, and `build/frameseq.py` (compare a
  dumped frame sequence) says whether the picture is moving at all.

### About the double-click in scripted runs

The 200 ms gap used in earlier rounds started failing once the machine got busy:
the emulator's guest time runs slower than the wall clock, so 200 ms of host time
can be more than `DoubleClickSpeed=500` of guest time and the two clicks arrive as
two separate selections.  60 ms works reliably (that is what `build/click101.ps1`
should be given for Windows 1.01/1.04 now).

## Round 51 -- what Windows 2.03 is actually asking for (1.11.2)

The open item was "2.03 never reaches its desktop".  It still does not, but the
failure is no longer a black box: it is a specific scan of a DOS structure we do
not build, and the round produced both the tooling that found it and one real gap
closed on the way.

### The symptom, measured

```
C:\WINDOWS> WIN
gfx: mode set 640x200x8
Incorrect DOS version:  <binary garbage>
```

exit code 1, after `WIN.COM` opened `WINDOWS\WIN200.BIN` twice and closed eight
handles.  Two things in that line are worth knowing: the message is 2.03's
*generic* initialisation failure (the same text it prints when its device opens
fail), and the **garbage after it is the program name** -- it prints
`Incorrect DOS version: ` + the name it read from a process field our PSP does
not fill in, so the string runs straight into executable code.

### The scan

With `UEFIDOS_TRACE_WINDOW=0E68:A3A0-A460` (note the format: `CS:LO-HI`, one
segment prefix) the whole routine is visible, and
`UEFIDOS_DUMP_AT=0E68:A3A5` snapshots memory at that instant so the code can be
read from *runtime* memory rather than from the file (WIN200.BIN relocates
0x6D-byte blocks while loading, so the file layout is not the memory layout).

What the routine does, in order:

1. opens `CON` **five times** and stores the handles in a table at `cs:0xA37A`,
2. `xor di,di / mov es,di` and then calls a helper that scans `ES:DI` for the
   byte `'C'` and, on a hit, compares the next three bytes against `"ON "` --
   i.e. it searches conventional memory for the string **`"CON "`**, the name
   field of a DOS device driver header, with

   ```
   cmp ax,0x8000 / ja -> return FFFF     ; "gave up"
   ```

   so it only looks at the first **512 KB**, and walks `ES += 0x0FFD` when a
   window has no hit,
3. converts the hit into `segment:offset`, then scans again from `found+3` and
   computes the distance between the two hits, requiring it to be under `0x100`,
4. closes the five handles again and returns.

Step 4 is the interesting one: it closes the handles it opened, which means this
is the **error/cleanup path**, not the init probe.  The real failure happens
earlier and this routine is what reports it -- so making the scan succeed cannot
by itself make 2.03 boot.

### The real gap it exposed

The scan ran off the 512 KB ceiling because UEFI-DOS intercepts devices inside
the kernel and therefore had **no device driver chain anywhere in guest memory**.
Real DOS keeps one in low memory, and every program that wants to find DOS's
internal structures locates it that way.  1.11.2 builds one:

* five headers at `0050h` (1.25 KB, just above the BIOS data area, comfortably
  below the `2000h` where program images start): `CON AUX PRN CLOCK$ NUL`,
* the authentic **0x12-byte** header layout -- `next` (offset:segment),
  attributes (`0x8000` = character device), strategy entry, interrupt entry,
  8-byte space-padded name,
* `next` links chained, the last one terminated with `FFFF:FFFF`,
* strategy and interrupt both point at a lone `RETF` at `F000:FFD0`, so a
  program that walks the chain sees the right shape and one that calls an entry
  gets an empty completion instead of a crash.

Verified by instruction trace: the scan now finds `"CON "` at `0050:000A`
(previously it never matched anything), and Windows 1.01 still reaches its
desktop with a working pointer, `--itest` is still 96/0.

### What 2.03 needs next

Same message, same exit code -- the chain closed one gap, not the failure.  The
remaining work is the part that makes a real DOS a real DOS:

* DOS's **internal data structures in low memory** (SFT, CDS, the DPB chain),
  because 2.03 reads them directly rather than through INT 21h,
* the **program name** field of the PSP (the garbage in its error message),
* **XMS**, now that the 1.11.0 driver exists (2.x real mode expects extended
  memory, which is what `INT 2Fh AX=4310h` is for).

That is a project of its own, of the same size as the Windows 1.x work was.

### New debugging tools from this round

| knob | what it does |
| --- | --- |
| `UEFIDOS_TRACE_WINDOW=CS:LO-HI` | trace every instruction executed in that range, with all registers |
| `UEFIDOS_DUMP_AT=CS:IP` | snapshot all 640 KB of low memory the first time execution reaches that address (`UEFIDOS_DUMP_AT_FILE` names the file) |
| `UEFIDOS_DUMP_MEM=SEG:OFF:LEN` | dump a slice of emulated RAM at the end of the run |
| `UEFIDOS_HALT_BYTES=n` | dump `n` bytes around `CS:IP` when the step budget runs out |
| `UEFIDOS_TRACE_TICKW=1` | every guest write to `0040:006C`..`006F` (Round 50) |

Two traps found while using them: `UEFIDOS_TRACE_WINDOW` wants `CS:LO-HI`, not
`CS:LO-CS:HI` (the second form silently matches nothing), and a dump taken at the
*end* of a run can capture memory the program has already exited out of -- which
is why `UEFIDOS_DUMP_AT` exists.

## Round 52 -- the DOS data area moves to low memory, and 2.03 stops saying "Incorrect DOS version" (1.11.3)

Round 51 left a precise description of the scan and no way past it.  The missing
piece was a reading of the routine that was off by a few bytes; with the
alignment fixed the algorithm turned out to be something quite different from
"find the device chain".

### What the scan really does

`0E68:A3A1` (correct disassembly, live memory, `build/scan_ok.bin`):

```
a3a1: xor di,di ; mov es,di
a3a5: call a428                 ; find "CON " in this window
a3a8: cmp ax,0xFFFF ; je ret    ; 512 KB ceiling reached
a3b0: jne a3bd                  ; found -> convert, else next window
a3bd: mov bx,ax ; and bx,0x0F   ; offset within the segment
a3c2: shr ax,1 x4 ; add ax,es   ; segment
a3d5: call a428                 ; find the NEXT "CON "
a3e2: mov dx,ax ; sub dx,bx     ; gap 1
a3e6: cmp dx,0x100 ; ja restart
a3f0: call a428                 ; find a THIRD "CON "
a3fd: mov cx,ax ; sub cx,dx     ; gap 2
a401: sub bx,cx ; je success    ; gap1 == gap2 -> the spacing IS the stride
a411: mov dx,cx ; close 5 handles ; ret (AX = the stride)
```

It looks for **three equally spaced occurrences of "CON "** and returns the
spacing.  That is the SFT entry length: DOS puts the device name in each open
handle's SFT entry, so with CON opened several times the names are one stride
apart.  Windows 2.x derives the SFT entry size from them and then reads the
table directly instead of calling DOS.

### The two things that were missing

1. **The DOS data area was above the ceiling.**  The list of lists, the DPB
   chain, the SFT and the swappable data area all lived at `F000:C000..` --
   linear 960 KB, three times higher than the 512 KB the scanner looks at.  They
   now live at `DOSDATA_SEG` = **0100h** (`linear 1000h`), in a compact block
   `0000h..0A00h` (`src/emu/int21.c`): list of lists at 0000h, DPB chain at 0040h,
   SFT at 0200h, SDA at 0800h.  The F000 service window keeps what belongs there
   (trampolines, BIOS stubs, the INT 20h stub).
2. **The SFT entries had no device names.**  `sft_entry_write` wrote zeros into
   the 8.3 name field for console handles.  A real DOS writes the device name,
   space padded, and handles 0-4 are DOS's own (`CON`, `CON`, `CON`, `AUX`,
   `PRN`), so the name is now derived from the handle number.

The SFT also has to *exist* before anyone asks: it used to be built only when
`INT 21h AH=52h` was called, and 2.03 scans memory without ever asking.
`int21_sft_init()` now builds it once at start-up.

### Result

**The `Incorrect DOS version` message is gone.**  2.03 now sets a graphics mode,
installs interrupt vectors (`AH=25h` twice), gets and sets file attributes, opens
and closes files, and runs for thousands of steps instead of dying at once.

It now stops somewhere else, and that is progress with a name:

```
[halt] segment trap at FF01:28C3 ss:sp=0E68:6574 ax=0C00 exit=00FE
[lowmem-hit] IVT[0]=4E450501 after step 3058 at 0E68:873E
```

The IVT is overwritten by a 64-byte copy of the NE header at step 3058.  The
code is `sub di,[bp-2] / mov es,ax / xor di,di / mov cx,0x40 / rep movsb`, and
`AX` comes from the helper at `0E68:5CAE`, called with three arguments
`(0, 0, 0x3D3)`:

```
5c0c: mov cx,[bp+4] ; dec cx ; mov es,cx     ; ES = arg1-1
5c1f: cmp cx, es:[di+1]
5c30: mov es, es:[di+1]                      ; ES = the far pointer stored there
5c34: cmpw $0x454e, es:(di)                  ; "NE"?
```

so the helper reads a **far pointer to the module's NE header from a table entry**
(here `0x3D2h:0x3D4h` = linear `0x40F4h`) and builds its answer out of it.  In our
run that entry is zero, the "NE" test never matches, and the helper returns 0 in
`AX` -- so `mov es,ax` makes the copy land on the interrupt vector table.

The next question is therefore: **who is supposed to fill that table entry**?  It
is inside WIN200.BIN's own loader, and it is the next thing to trace (the same
`UEFIDOS_TRACE_WINDOW` / `UEFIDOS_DUMP_AT` pair will do it).

### Regression check

Windows 1.01 (desktop, pointer, Control Panel) and Windows 1.04 (desktop,
Calendar launch) are unaffected by the move; `--itest` stays at 96/0.

## Round 53 -- 2.03's own NE bootstrap, and three hypotheses killed (investigation, no version bump)

Round 52 ended with the loader helper at `0E68:5CAE` returning 0 in `AX`, and the
`rep movsb` that follows copying 64 bytes of the NE header onto the interrupt
vector table.  This round took that apart; the round is recorded because every
one of the numbers below cost a run.

### The argument is a SIZE, not a segment

The caller (`0E68:86E7`) walks the NE header and accumulates the size of its
header tables:

```
86ff: mov di,[si+4]    ; entry table offset       = 0x0062
8702: add di,[si+6]    ; + entry table length     = 0x0276  -> 0x02D8
8705: mov cx,[si+1c]   ; + segment count (3) x1, x2
8715: mov cx,[si+30]   ; + movable entry count (0x24), x2, x4
8720: add di,0x10
8723: add di,[bp-2]    ; + the count byte read from the far pointer's buffer
                       ;                            -> DI = 0x03D3 = header size
```

and then does, with `push cs ; call near` (which is how a 16-bit far call is
spelled when the callee is in the same segment):

```
8728: push ax (0) ; push ax (0) ; push di        ; args: 0, 0, 0x03D3
872c: push cs
872d: call 0E68:5CAF
8730: sub di,[bp-2] / mov es,ax / xor di,di / mov cx,0x40 / rep movsb
```

Inside the callee `[bp+4]` is therefore the **pushed CS**, not the size, and:

```
5be2: mov dx,ss:[bx+2] / mov bx,ss:[bx]   ; the 32-bit size from the arg block
5bf7: shr dx,1 / rcr bx,1 (x4)            ; size -> paragraphs = 0x003E
5c0c: mov cx,[bp+4] / dec cx / mov es,cx  ; ES = CS-1 (the last paragraph before
                                          ; the module: the PSP area)
5c1f: cmp cx,es:[di+1]                    ; DI was zeroed by the call at 5cb6
5c30: mov es,es:[di+1] ; cmpw $0x454e     ; a far pointer to the NE header lives
                                          ; there, and it is tested for "NE"
```

and the value the caller uses as `ES` comes out of the tail:

```
5cab: call 5bce
5cae: ret
5bce: mov es,cs:[0x0020] / mov cx,cs:[0x0022] / jcxz +2 / mov es,cx
5bdc: mov cx,es:[0x004e] / ret            ; CX = a segment out of module state
```

**Measured at the moment of the call** (`UEFIDOS_DUMP_AT=0E68:5BCE`,
`build/mem_mod.bin`): `cs:[0x0020] = 0000`, `cs:[0x0022] = 0000`, i.e. **the
module state the bootstrap reads was never initialised**.  Both words are zero,
so `ES = 0`, `CX = [0:0x4E] = 0`, and the caller's `mov es,ax` writes the header
over the IVT.

### Hypotheses tested and killed

- **CPU profile**: `UEFIDOS_MACHINE=xt` (8088 XT identity) produces the *same*
  trap at the same place, so the 286/AT model is not the trigger.
- **Coprocessor**: `UEFIDOS_NOFPU=1` — same trap.  Not the 8087 either.
- **Memory allocation**: with `UEFIDOS_TRACE_LOWMEM=1` the only allocation calls
  are `[mem] 4Ah es=0D00 want=0109 ok` and `[mem] 48h need=FFFF fail
  max=91B5 psp=0D00`.  The `FFFF` request is the classic "how much is there?"
  probe, our answer (583 KB free, error 8) is what real DOS gives, and 2.03 never
  asks again -- so memory sizing is not the blocker.
  (The trace used to print the *returned* maximum in the `need` field; it now
  keeps the real request in a local `want` -- `src/emu/int21.c`, `case 0x48`.)

### What this means for the next round

The kernel dies in its very first bootstrap step, before it loads a single
driver: the whole DOS call ring before the trap is
`AH=30, 52, 35, 25, 25, 43, 3D, 57, 3E` -- no `system.drv`, no `display.drv`, no
fonts.  So the question is not "which driver is missing" but **who is supposed to
write `cs:[0x0020]` / `cs:[0x0022]` of the loaded module**, and that writer is
almost certainly the media's own `WIN.COM` (6990 bytes), which loads WIN200.BIN
and then jumps into it.  The next step is a write trace over the first few
thousand steps with the program counter recorded (the emulator has the hooks --
`UEFIDOS_TRACE_TICKW` is exactly this shape for `0040:006C`), pointed at
`0E680+0x20`, to see whether WIN.COM touches it at all.

## Round 54 -- a one-byte Executive, a word nobody writes, and a load address that changes nothing (1.11.4)

The 2.03 thread was carried three more steps. None of them booted Windows, but one of them was a
genuine defect in the install tree that we had been carrying for a while, and one of them closed
off a whole family of explanations.

### The MS-DOS Executive in the tree was one byte long

`F:\1231\_tmp\w203full\WINDOWS\MSDOS.EXE` held **1 byte**. The flattened dump of the media
carries placeholder stubs whose names are the real name with a `WINDOWS_` prefix, and
`WINDOWS_MSDOS.EXE` is one of them (`F:\1231\_tmp\win203x\WINDOWS_MSDOS.EXE`, 1 byte). `mk203.ps1`
stripped the prefix and copied files in directory order, so the stub could land on top of the real
46224-byte Executive; `SYSTEM.INI` then had `shell=msdos.exe` pointing at a one-byte program.

Fixed twice over: the real file was copied into the tree from `F:\1231\_tmp\win203c\MSDOS.EXE`
(46224 B, `build\w203full.img` rebuilt), and `build\mk203.ps1` now copies plain names in a first
pass and only lets a `WINDOWS_`-prefixed file fill a gap or replace another stub (anything over 200
bytes wins), then prints any file still under 200 bytes in the tree. The bootstrap fault is
unchanged, so the Executive was not the blocker -- but a one-byte shell would have been the next
wall immediately after it.

### Nobody writes the module state the loader reads

The `rep movsb` that lands on the IVT is driven by a value the loader gets back from its own
helper: `0E68:5BCE mov es,cs:[0x0020]` / `mov cx,cs:[0x0022]` / `mov cx,es:[0x004E]`. With
`cs:[0x0020]` and `cs:[0x0022]` both zero the helper hands back a zero segment, and the caller's
`mov es,ax` then makes the copy run at `0000:0000`.

New host knob **`UEFIDOS_WATCH_WRITE=<hex linear>[:len]`** answers "who initialises this word?" by
printing every write into a small window with the instruction that made it. Pointed at
`0E6A0:4` (that is `cs:[0x0020]` for the module's base) it printed the banner line and **not one
write** for the whole run: the words are never touched by anybody, so "somebody forgot to set them"
is the wrong model.

### Three more hypotheses closed

- **Load address is irrelevant.** `UEFIDOS_PSP_SEG` at `0x1000`, `0x2000`, `0x3000` and `0x4000`
  moves the whole failure by exactly that much and changes nothing about it
  (`[halt] segment trap at FF01:28C3 ss:sp=<base+0x68>:6574`), so it is not an alignment or
  arena-location problem.
- **Protecting the IVT does not rescue it.** An `UEFIDOS_GUARD_IVT` experiment (drop guest writes
  below `0400h`) kept the vectors intact, but the machine then trapped at `0000:0000` with
  `ax=0F6D`, because the guard also ate the vector installs our own INT 21h AH=25h performs -- the
  experiment was confounded, and the guard has been removed rather than shipped half-working.
- **The failure is deterministic.** Five runs at `UEFIDOS_MAX_STEPS=60000000` (three plain, two
  with `UEFIDOS_TICK_STEPS=65536`) all end at `[halt] segment trap at FF01:28C3 ss:sp=0E68:6574
  ax=0C00 exit=00FE`. It is not a race with the timer; earlier "it stops at different steps"
  readings came from runs that hit the instruction limit while still inside the splash-logo loop at
  `0E07:003E`.

### What is left

2.03's real-mode kernel runs its CON-scan (Round 52), then walks its own module tables, asks this
helper for a segment, is handed zero, and copies 64 bytes of its NE header onto the interrupt
vector table; the next `int 21h` vector goes to `FF01:28C3` and the machine traps. The remaining
question is not "which register is wrong" but "which table entry was the helper supposed to read" --
that entry is filled by code we have not identified yet, and static disassembly of `WIN200.BIN` is
unreliable because the module relocates 0x6D-byte blocks around `cs:0x0034`-`cs:0x9848`.

## Round 55 -- mapping 2.03's module loader, one call site at a time (investigation, no version bump)

Round 54 left the question "which table entry was the helper supposed to read". This round replaced
that with something much narrower: the loader is now mapped, its only caller is known, and the
failing call has a shape that can be compared against the helper's sixteen other call sites.

### The only caller

A scan of the live module for near `call` instructions targeting `86E7` finds exactly one:
`0E68:810D`. A memory snapshot taken the moment that instruction is reached
(`UEFIDOS_DUMP_AT=0E68:86E7`, `build/mem_entry.bin`, step 2671, `SP=18D5:0170 DS=9FA1 ES=0E3A
SS=18D5`) has the return address `8110` sitting at the top of the stack, which confirms the frame.
The caller is short and readable:

```
80f7: mov %sp,%di                  ; DI = a 0x88-byte scratch block on the stack
80f9: mov %cs:0x7cc4,%es           ; ES = the segment that block lives in (0E3A)
80fe: mov %cs:0x26,%ax             ; AX = cs:[0026]
8102: mov %ax,%es:0x3e             ; descriptor field 3E = that word
8106: push %cs:0x7cc4 / 810b: push %ss / 810c: push %di
810d: call 0x86e7                  ; load the module described by that block
8110: add $0x88,%sp
8114: or %ax,%ax                   ; test the result
```

`cs:[7CC4]` is a cell the kernel computes for itself from `SS` plus a size
(`845E: mov ax,ss / 8460: add ax,bx / 8462: mov cs:[7CC4],ax`), so the descriptor is a stack
block, not a file image.

### What 86E7 is

It is an NE module loader, and it is written against a descriptor whose first bytes are an **NE
header** (`4E 45 05 01` = "NE", linker version 5.1 -- Windows 2.x):

```
86ef: lds %si,0x4(%bp)      ; arg1 = the descriptor block
86f4: mov (%si),%al         ; byte 0 of the block
86f6: inc %ax / 86f7: mov %ax,-0x2(%bp)
86fa: mov 0x8(%bp),%ds      ; DS = arg3 = the block's segment
86fd: xor %si,%si
86ff: mov 0x4(%si),%di / add 0x6(%si),%di        ; entry table offset + length
8705: mov 0x1c(%si),%cx / add cx / add cx        ; segment count, 3 words each
8715: mov 0x30(%si),%cx / add cx / add cx / add cx  ; movable entries, 5 words each
8720: add $0x10,%di / 8723: add -0x2(%bp),%di     ; data area + count+1  -> DI = 0x3D3
8726: xor %ax,%ax / push %ax / push %ax / push %di
872d: call 0x5caf                                 ; <- the call that returns 0
8730: sub -0x2(%bp),%di
8733: mov %ax,%es                                 ; <- ES = 0 here, and everything after is a lie
8738: mov $0x40,%cx / 873c: rep movsb             ; copy 64 header bytes to ES:0
873e: mov %es:0x1c,%cx / 8743: mov %di,%es:0x22
8748: movsw / movsw / and $0x11f9,%ax / or $0xc000,%ax / stos / movsw / stos / loop
8758: mov %es:0x26,%cx / sub %es:0x24,%cx / mov %di,%es:0x24 / rep movsb
```

So after the copy it *builds the segment table in the destination segment*: per entry it masks the
flags word with `0x11F9` and ORs in `0xC000`, then records the rebuilt table offsets at `ES:0x22`
and `ES:0x24`. That is a loader that has been handed zero paragraphs and is writing the whole
module structure to segment `0000`.

### The helper, and why "0" is not automatically an error

`0E68:5CAF` is the segment/block request routine (`inc bp / push bp ...` -- the classic Windows
`INC BP` frame marker -- then `call 5994`, `xor dx,dx`, `mov ax,[bp+0x0A]`,
`lea bx,[bp+6]`, `call 5BE2` which divides a 32-bit size by 16 into paragraphs and collapses to
`FFFE` on overflow, `call 4B9E`, `call 599F`, `retf 6`). Its sixteen other call sites all push
**three words whose third is a flags/type word**: `0002`, `0022`, `3002`, `3040`, `8042`, `A040`.
The loader at `0x8726` is the only caller that pushes `0` there (`xor ax,ax` immediately before),
and it is also the only caller that is ever reached in a failing run: probes at `0E68:0608`,
`0E68:0898` and `0E68:22D3` report "never reached".

`0x4B9E` is not an allocator: `dec bp / je 4ba4 / jmp 4bb9`, then `4ba4: or %ax,%ax / ret` and
`4bb9: xor %ax,%ax / ret`. It leaves AX exactly as it arrived. So the helper returns AX=0 because
AX was 0 on entry, and the "segment" the loader uses is whatever AX happened to hold.

### Two more explanations closed

- **MZ relocation cannot be involved.** `WIN200.BIN`'s header says `crlc = 0`: it has no relocation
  entries at all (earlier notes read `lfarlc=0040` as "64 relocations" -- it is only the offset
  where a table *would* start). There is nothing for a relocator to get wrong.
- **`WIN200.BIN` is not an NE file.** The load module at file offset `0x200` begins `0E 1F`
  (`push cs` / `pop ds`), so a static scan for an NE header finds nothing; the `NE 05 01` seen at
  `0E3A:0` is the *stack descriptor* the caller built, describing a three-segment module.
  Related: `cs:0` in memory is a runtime structure (`+0x0A=65D8 +0x0C=66D8 +0x12=9FA1 +0x26=0203
  +0x30=0001 +0x36=FFFF`) that does not match the file, so Round 54's "`cs:[0x0020]` is a file cell
  nobody initialises" is wrong: the cell is zero in a live descriptor, and byte-pattern scans for
  instructions writing `cs:[0020]`/`cs:[0022]` across the whole first megabyte find only four
  unaligned false hits.

### The descriptor is not the problem

Breaking at `0E68:80F7`, again at `0E68:8106` and once more at `0E68:86E7`
(`build/mem_pre.bin`, `build/mem_fill.bin`, `build/mem_entry.bin`) shows the 0x88-byte block at
`0E3A:0000` is a complete, self-consistent NE header already before the caller runs:
`4E 45 05 01` = "NE", version 5.1, entry table offset `0062`, entry table length `0276`, flags
`8001`, and the size the loader derives (`0x62 + 0x276 + 3*segcount + 5*movable + 0x10 +
first_byte + 1` = `0x3D3`) matches. The only bytes that change between the three snapshots are
`3E/3F: 0000 -> 0203`, written by the caller itself. So the input to the request is sound and the
zero comes out of the lookup, not out of the descriptor.

`cs:[0x14]` is `0000` at that moment while the word it is compared against --
`(CS-1):0001` = `0E67:0001` -- is `3FCD`. Tested with a new one-shot knob
`UEFIDOS_FORCE=<hex linear>:<hex word>` (keep forcing one word of guest memory to a value,
diagnostic only) at `E694:3FCD`: identical trap, same `ss:sp=0E68:6574`. So that particular
comparison is not the branch that decides the outcome.

### Where this leaves it

Windows 2.03 dies on the **first** use of its own segment request routine, at step ~2670, before
opening a single file. Everything the loader needs is inside the descriptor WIN.COM built on the
stack, and that descriptor reports sizes that reduce to zero paragraphs. The next round should
watch the block get *filled* (break on `0E68:80F7`, dump the 0x88 bytes, then break again at
`0E68:8106`) rather than reading the width of the failure after the fact.

## Round 56 -- 2.03's module loader, found from the file up (1.11.6)

The first thing this round did was throw away a wrong assumption that had been poisoning every
reading of the 2.03 crash: the live module's **base mapping**. Static disassembly of `WIN200.BIN`
had been treated as "file offset 0x200+ip equals cs:0+ip", and it is not. Searching live memory for
the byte pattern of the 5CAF wrapper found it at **file offset 0x638F** for `cs:0x5CAF`, and the
loader body at file **0x8DC7** for `cs:0x86E7` -- both exactly **+0x6E0**. With that base the live
image and the file agree in **133 of 224288 bytes** (14 small runs: the fields DOS itself fills),
i.e. the module is loaded intact and nothing in the emulator is corrupting it. Every earlier
"the module relocates 0x6D-byte blocks so static reading is unreliable" note was a symptom of the
wrong base, not of relocation.

### What the loader actually does

Re-read from the file with the right base, `0E68:86E7` is:

```
86e7  push bp / mov bp,sp / sub sp,2 / push si / push di
86f2  lds si,[bp+4]        ; arg1 = the NE descriptor (built on the stack)
86f4  xor ax,ax / mov al,[si] / inc ax / mov [bp-2],ax   ; = 0x1E
86fa  mov ds,[bp+8]        ; arg3 = the module data segment (9FA1)
86ff  mov di,[si+4] / add di,[si+6] / mov cx,[si+1C] ... ; table sizes -> DI = 0x3D3
8726  xor ax,ax / push ax / push ax / push di / push cs / call 5caf
8730  sub [bp-2],di
8733  mov es,ax            ; <-- the destination segment
8735  xor di,di / cld / mov cx,0x40 / rep movsb   ; copy the 64-byte NE header into ES:0
873e  mov es:[1C],cx / mov es:[22],di / ...       ; then build the segment table there
```

and its only caller `0E68:80F7` uses the same value:

```
810d  call 86e7
8110  add sp,0x88 / or ax,ax / je retry
8118  mov es,ax / mov cs:[0x14],ax / incw es:2 / mov si,es:[22] ...
```

So both frames agree: **`5CAF` must return the new module's segment in AX**. The call is
`5CAF(size = 0x3D3, type = 0)`, and other call sites confirm the contract (`0x22D0` does
`call 5caf / or ax,ax / jne ok / jmp error`, then `dec ax / mov ds,ax`; `0x8860` does the same with
type `0x1000`; the third variant takes `0x3040`). The type word is a flag set: AH bit 5 selects
"hand back the module's own block", other bits ride along into the returned handle.

### Why it returns zero here

Traced with `UEFIDOS_TRACE_WINDOW`, the routine takes the "no module yet" branch:

* `5C17 cmpb $0,cs:[0x10C]` -- `0x10C` is 1 in the file itself, so the module-list walk at
  `5C1F..5C57` is skipped by design (forcing it to 0 runs the walk, hands `ES=3FCD`, finds no "NE"
  header there and reaches the same tail).
* the tail reaches `5C9E je 5CAB` -> `5CAB call 5BCE`, and `5BCE` is
  `mov es,cs:[0x20] / mov cx,cs:[0x22] / jcxz / mov es,cx / mov cx,es:[4E]`.
  `cs:[0x20]` is **0 in the file too** (`cs:0x00..0x7F` of the file's module header and of live
  memory differ only where DOS writes), so `ES` becomes 0 and `CX` is read out of the IVT.
* the wrapper then calls `4B9E` (the arena commit helper) and returns whatever AX holds. `4B9E`
  only ever puts a segment into AX on its `or bx,bx / je 4bc9 / xchg ax,cx` path, i.e. when the
  paragraph count is zero; with `0x3E` paragraphs requested it goes through `50CB` instead.
* `50CB` walks the kernel's own heap registry (`[di+0x06]` chain, count in `[di+0x22]`, then
  `call 4B48`) and both of its exits leave AX at 0 in this environment.

So the fault is **before** any DOS call we can see: at `cs:0x8733` the guest does
`mov es,ax` with AX=0 and then `rep movsb` of 64 NE-header bytes into segment 0, which is why the
IVT afterwards reads `4E 45 05 01` ("NE", version 5.1). The MCB arena is *not* the cause: dumped at
that moment it is exactly what DOS should hand a program --

```
0CFF: M owner=0D00 size=0109   (WIN.COM's own block)
0E09: Z owner=0000 size=91B5   (583 KB free)
```

-- and the `AH=48h failed` line in the trace is the harmless `BX=FFFF` "how much is there?" probe.
The remaining suspect is the heap registry `50CB` walks, which is Windows' own structure, not DOS's.

### ARENA.COM: the arena, from inside a guest

Chasing this needs the chain visible on real hardware too, so `tools/arena.asm` builds
**ARENA.COM** (1408 bytes, same as/ld/objcopy recipe as AUTOBANCH -- see `build/mkbench.ps1`).
It calls `INT 21h AH=52h`, walks the MCBs itself and prints tag, owner, size and the owner name,
just like the DOS tools of the era, then says which of the three states it found: broken chain, a
single block owned by the caller (normal at start-up -- `AH=4Ah` splits the tail off), or several
blocks with none free (the "a memory manager sees no memory" case).

Writing it exposed two real gaps on our side, both fixed:

* **the MCB owner-name field was never filled.** `arena_setup()` wrote tag/owner/size and left
  `+8..15` as zeros, so every tool printed `name='........'`. Real DOS writes the program name
  there and `ARENA` is the proof: now `0CFF Z owner=0D00 size=92BF(586K) name='ARENA   '`.
* **freeing a block did not clear the name**, so a merged free block kept the old owner's name.
  `arena_free()` now zeroes `+8..15` with the owner word.

And one piece of pure build rot: **`build.ps1` did not parse at all** (a stray `"` after a closing
brace in the XMSTEST block left a string unterminated; the parser reported six cascading errors).
Anyone following the README's build instructions hit a parse error rather than a build. Fixed, plus
ARENA.COM is now assembled by `build.ps1` and listed by `make_release.ps1`, `build/mk_release.ps1`
and `tools/stage_usb.ps1`.

Verified: `--itest` 96 passed / 0 failed; Windows 1.01 still reaches the Executive and its
pointer; 2.03 stops at the same instruction as before (this round changed nothing on that path --
it explains it).

## Round 57 -- 2.03's loader: the free hole is 27 paragraphs (1.11.7)

Round 56 ended with the module loader `0E68:86E7` getting AX=0 back, so `mov es,ax` put
ES=0 and a 64-byte copy of the NE header landed on the interrupt vector table. This round
found *why* the allocator says no, and what the run looks like once it says yes.

### The walk, instruction by instruction
`50CB` is the allocator. DS=0x9FA1 (the module data segment, `cs:[0x12]`), DI=0, SI = request-1:

```
5108  mov cx,[di+0x22]        ; number of hole descriptors = 1
510d  mov es,[di+0x06]        ; first hole = 0x0E1A
5110  mov es,es:[di+0x0e]     ; follow -> 0x0E1C
5114  cmp si,es:[di+0x03]     ; request 0x3F paragraphs vs hole size 0x001B
5118  jbe 511f                ; 63 > 27 -- falls through
511a  loop 5110
511c  jmp 5298                ; "no space": AX = 0
```

The chain as it exists in memory: `9FA1+6 = 0E1A -> 0E1C (size 0x001B = 27 paragraphs)
-> 9FBE -> FFFF`. The module needs 63 paragraphs; Windows' own free list offers 27.

### The decisive experiment
`UEFIDOS_FORCE=E1C3:5A46` (the hole size at linear 0xE1C3) for a single run:

- `0E68:8730` returns `AX=0E1D`; `8733 mov es,ax` -> ES=0E1D; `873C rep movsb` copies the
  NE header to `0E1D:0` **instead of `0000:0`**;
- the `[halt] segment trap at FF01:28C3` disappears entirely;
- the run then reaches the step limit at `5D22:CBE6` (20M steps) and later at `5D22:01EE`
  (90M steps) -- i.e. 2.03 is executing code in a freshly loaded segment 0x5D22.

So the IVT wipe was never a DOS bug: it is the visible symptom of "the module loader could
not get 63 paragraphs". Forcing the count `[9FA1+0x22]` to 3 instead walks past 0E1C to the
sentinel 9FBE and then FFFF and still finds nothing large, so the free list itself is wrong,
not merely the count. The FORCE value is a probe, not a fix: with a bogus 0x5A46-paragraph
hole the kernel later spins in 5D22 over a corrupt heap.

### Real bug fixed: the write watch only covered one store path
`UEFIDOS_WATCH_WRITE` was hooked into `emu_wb` only, while the 32-bit-offset store path
`emu_wb32` -- the one most of the CPU decoder uses -- bypassed it. Every earlier
"nobody ever writes this cell" reading was therefore worthless. `src/emu/emu.c` now calls
`wwatch(e, a, v)` from both paths (forward declaration above `emu_wb32`). Re-running the
watch across the module data segment (`9FA10:48`) shows exactly one writer: `0E68:983F`,
64 zero-writes = Windows' own BSS clear. Nothing writes the non-zero hole descriptors.

### Open questions for the next round
Who fills `[9FA1+6]`, `[9FA1+0x20]`, `[9FA1+0x22]`, and why does the free list hold a single
27-paragraph hole when the child block is 0x91B5 paragraphs (`PSP+2 = 0x9FC0`)? Tools now
available: `UEFIDOS_WATCH_WRITE` on the node fields (both store paths watched), and a
reference run on the bootable MS-DOS 5 floppy at
`F:\1231\_tmp\msdos5\Microsoft MS-DOS 5 Single Disk Version (3.5-1.44mb)\disk01.img`
to compare the same cells on a system where 2.03 does boot.

Verified this round: host build 0 warnings, EFI build 0 warnings, `--itest` 96 passed /
0 failed, `build\BOOTX64.EFI` contains `1.11.7`.

## Round 58 -- CPU temperature, a clock knob, and a Windows twin for AUTOBANCH (1.12.0)

AUTOBANCH could measure the CPU but never say *which* CPU, how hot it was, or how
much of the host it was getting. This round adds all three, plus a native Windows
program that runs the same tests so the two reports can be put side by side.

### INT E0h grew a CPU group
`AX=FD00h` now reports `CX=0x000F` (bit3 = CPU clock/temperature), `DX=0x0108`.

| call | in | out |
| --- | --- | --- |
| `AL=21h` | - | `AX` = package temperature in 0.1 deg C, `DX` = TjMax (0.1 deg C), `BX` = 1 package / 2 core DTS; CF set and `AX=0xFFFF` when no sensor |
| `AL=22h` | `CX` = percent 5..100 | `AX` = applied, `DX` = 1 when clamped |
| `AL=23h` | - | `AX` = current emulated clock percentage |
| `AL=24h` | - | `AX`=family `BX`=model `CX`=stepping `DX`=base MHz `SI`=current MHz |

Temperature is real: `plat_cpu_temp_c10()` checks CPUID leaf 6 bit 0 (digital
thermal sensor) first, then reads `IA32_TEMPERATURE_TARGET` (0x1A2, TjMax) and
`IA32_PACKAGE_THERM_STATUS` (0x1B1, else `IA32_THERM_STATUS` 0x19C), returning
`TjMax - DTS`. The CPUID guard is not optional: an RDMSR the CPU does not
implement raises #GP, which resets the machine instead of returning an error.
The host harness has no ring 0, so it reports `n/a`; a real machine reports the
package temperature.

### The clock knob is honest about its ceiling
`AL=22h` sets the emulated CPU clock. The emulated 8086 cannot run faster than
the host interpreter, so values above 100 clamp (DX=1 tells the caller). Below
100 the run loop measures its free-running step rate once and then sleeps off
the excess (`cpu_throttle()` in `src/emu/emu.c`, baselined every >=20 ms,
capped at 50 ms of sleep per correction).

### AUTOBANCH 2.1
The report now opens with a CPU section before the environment block:

```
CPU ................. f6/m183/s1  (base)0/0 MHz  (current)
CPU clock ........... 100 % of host speed
Temperature (before)  n/a -- no thermal sensor reachable here
...
Temperature (after)   n/a
```

Temperature is sampled before and after the suite, so a real machine shows
thermal throttling as a delta. String transfer through ES:DI proved unreliable
past 14 bytes, so the CPU identity travels as *numbers* in registers
(`AL=24h`); the ASCII form (`plat_cpu_describe()`) stays in the platform layer
but is not exposed over INT E0h yet.

### WINBENCH.EXE -- the same tests on Windows
`tools/winbench.c` builds `build/WINBENCH.exe` and runs the same fourteen tests
with the same names, the same 1.000 s window (calibrated from
`QueryPerformanceCounter`) and the same table layout, then appends its section
to `B<yymmdd>.TXT` -- the same file AUTOBANCH writes. Environment block adds the
CPUID brand string, TSC MHz and total RAM; the temperature is read through WMI
(`MSAcpi_ThermalZoneTemperature`) in a hidden PowerShell child with a 5 s cap,
and says `n/a` when that is not available.

Verified: host + EFI builds 0 warnings, `--itest` 96 passed / 0 failed,
AUTOBANCH prints the CPU group (`f6/m183/s1` on this i9-14900HX) and both
temperature lines.

## Round 59 -- instructions per cycle, and the clock it is divided by (1.14.0)

Every benchmark so far answered "how much work per second". None of them answered
"how much work per *cycle*", because a native program had no way to ask what the
core clock actually was. So the round began with an API hole, not a test.

### The hole: no clock visible to native code

`plat_cpu_numbers()` already existed (it reads `IA32_PERF_STATUS`, MSR `0x198`,
and the brand string), and the 16-bit guest could reach it through `INT E0h`
function `AL=24h`. Native 32/64-bit programs cannot: they go through
`dosapi_services`, which had no entry for it. Added

```c
    i32 (*cpu_info)(u16 *family, u16 *model, u16 *stepping,
                    u32 *base_mhz, u32 *cur_mhz);
```

as the **last** member of `dosapi_services` -- slot 27 of 28 function pointers,
after `fs_type`, so no existing offset moved -- implemented in `src/api/dosapi.c`
as `dapi_cpu_info()` over `plat_cpu_numbers()`, in the file's existing
`dapi_*` + positional-initialiser style. `DOSAPI_VERSION` went `0x0101u` ->
`0x0102u` (258).

The header exists **twice**: `sdk/include/uefidos/dosapi.h` is an ABI copy of
`src/api/dosapi.h`, and `src/api/dosapi.c` is compiled with `-Isrc`, so the same
member and the same version bump had to land in both or the kernel's table and
every native app's view of it would disagree. Callers guard with
`if (api->version >= DOSAPI_VERSION)`, so a new `BENCH64.EXE` cannot call past an
older kernel's table and crash.

### The measurement: a 64-instruction dependency chain

A loop body of 8 groups of 8:

```
add imm,%a / xor %b,%a / rol imm,%a / add %a,%b
sub imm,%b / xor %b,%a / ror imm,%a / xor %a,%b
```

= **64 instructions**, each one reading the previous one's result, written in
`volatile` inline asm with `"+r"` constraints so the count is a property of the
source and not of `-O2`. The chain is the point: with independent instructions
the CPU overlaps iterations and the "instructions per cycle" figure becomes a
measurement of the out-of-order window instead of the core.

Counted honestly and then checked in the emitted code (`build\blk64.txt` and
`build\blk32.txt`, objdump, lines 11-74 = exactly 64 instructions in both,
matching the source one-for-one). The **loop scaffolding is outside the block**
and is not free: 2 instructions per iteration on i386 (`sub`, `jne`) and 6 on
x86-64 (gcc keeps the loop-carried registers in a different pair, so 2 moves in
and 2 moves out plus `sub`/`jne`). The reported rate therefore under-reports real
retirement by about **3 % (32-bit)** and **9 % (64-bit)**; both numbers are in the
comment next to the kernel.

### Two clock states, deliberately driven

Software cannot set the frequency, so the test drives the CPU into two states and
measures each:

* **light (turbo)** -- ~200 ms of near-idle (`PAUSE`, polled so it still uses the
  CPU a little), then one TSC-timed second of the kernel single-threaded. The
  core is at its highest turbo ratio here.
* **loaded (sustained)** -- roughly three seconds of this file's own memory-copy,
  FPU and memory-read loops first (about 3 s of sustained load), then the same
  one-second window. The core is power/thermally limited and has fallen back
  towards its rated clock.

Each state prints `instructions/s`, `clock at that moment` (the clock is sampled
at the **end** of the window -- the steady state, not the instant it spiked),
and `IPC` to three decimals. `rated clock` from `cpu_info`'s `base_mhz` sits
above them, and the section closes with `IPC drift (loaded/light)`.

### What the number means

IPC should be a property of the code and the core, not of the frequency: a
drift near **1.000** says the core executes the same instructions per cycle at
both ends of its clock range, which is the expected result for a dependency-
chained integer kernel. A drift clearly below 1.000 at the high clock means the
boost state is **feed-limited** -- the pipeline is waiting on cache or
prefetch rather than on its own latency, which is a more interesting finding
than the clock itself. `IPC` above ~1-2 for this kernel would be the opposite
warning: a chain that is not really chained (taken as a bug in the test, not a
record).

Guard rails: `cpu_info` returning non-zero, or both clocks 0 (no MSR access, e.g.
a VM that traps `RDMSR`), prints one row `IPC  unavailable (no MSR access)` and
skips the rest of the section. `ipc_milli()` returns -1 for a zero clock, so
there is no division to guard at the call site. No libgcc helper is needed --
`-nostdlib` links clean on both targets, `u64tod()` and `udiv_small()` do the
64-bit work.

### Also this round: the EFI build is warning-free again

`src/uefi/efi_plat.c` had accumulated four `-Wsign-compare`,
three `-Wmisleading-indentation` and one `-Wunused-variable` diagnostic around
`plat_cpu_describe()`/`plat_cpu_temp_c10()` (the string builder used `int n`
against `u32 max`, and `cpu_p32()` took `int` for both). Fixed by making the
types agree at each site and by splitting the three `if (...) ...; n = ...`
one-liners. Host build and EFI build both report **0 warnings, 0 errors**;
`--itest` remains **96 passed / 0 failed**.

Sizes: `BENCH64.EXE` 14130 -> **16778**, `BENCH32.EXE` 14757 -> **17918**,
`BOOTX64.EFI` 286263 -> **287337**, `BOOTIA32.EFI` 279102 -> **279153**.
Release zip 602141 -> **605603** bytes; the image carries `BENCH64 EXE 16778`
and `BENCH32 EXE 17918` (verified with `--fatlist`, because the stale
`build/BENCH64.EXE` shadowing `build/sdk/BENCH64.EXE` had already produced one
fake release earlier in this line of work).

## Round 60 -- one Down arrow, forty lines: the break code nobody sent (1.14.1)

Reported from the real machine: in Windows 1.01's Notepad one press of the Down
arrow scrolls many lines. The benchmark numbers were fine, the desktop was fine,
the pointer and the clicks were fine -- and this one was ours.

### The keyboard path only ever sent make codes

When a guest installs its own INT 9 handler -- which is exactly what the Windows
1.x/2.x keyboard driver does -- `emu_kbd_pump()` hands the key over the hardware
way: latch the scan code for port 60h and raise IRQ1. It latched `scan` and
stopped there. A real keyboard sends the **break code** (`scan | 0x80`) when the
key is released, and the Windows keyboard driver repeats a key typematically
until that break arrives. So every press looked like a key held down for ever:
one Down produced cursor-down, then another, and another, at the driver's repeat
rate. Typing in a character key would have done the same thing, which is why the
symptom looked like "the keyboard is too fast" rather than "a code is missing".

UEFI cannot supply the release event -- `EFI_SIMPLE_TEXT_INPUT` and its
`..._EX` variant report key presses only -- so the break has to be synthesised.

### What the fix does

`emu_kbd_pump()` now queues **two** bytes for the hardware path:

```c
    if (!vector_is_ours(e, 9)) {
        kbd_hw_queue(e, (u8)(scan & 0x7F));
        kbd_hw_queue(e, (u8)((scan & 0x7F) | 0x80));
        e->kbd_irq_pending = 1;
        return;
    }
```

and the IRQ1 delivery latches **one byte per interrupt**, leaving the second one
pending:

```c
    if (e->kbd_qh != e->kbd_qt) {
        e->kbd_irq_scan = e->kbd_q[e->kbd_qh];
        e->kbd_qh = (u8)((e->kbd_qh + 1) & 7);
        e->kbd_out_valid = 1;
    }
    e->kbd_irq_pending = (e->kbd_qh != e->kbd_qt);
    inject_irq(e, 9);
```

One byte per IRQ1 is what makes the ordering safe: the break stays pending until
the guest has EOId the make, and the 8259 holds the next request while the ISR
bit is set, so the driver always reads make then break. The FIFO is eight bytes
(`e->kbd_q[8]`, `kbd_qh`/`kbd_qt`) and a full queue drops rather than wedging.
The BIOS-buffer path -- what the shell and every DOS program that does not hook
INT 9 uses -- is untouched: it takes the make code only, as it always did.

Net effect for the guest: **one press is one event**. There is no typematic
repeat any more, because the emulator cannot know how long a key was held; a tap
is the honest model of what the firmware told us.

### Evidence

New host-only knob `UEFIDOS_TRACE_KBD=1` prints every port-60h read and every
IRQ1 latch. Booting Windows 1.01 with `UEFIDOS_KBD=DOWN,DOWN,DOWN,DOWN` and
reading the trace of the *guest's own* handler at `1607:01A1`:

```
[kbd] irq1 latch=50 queued=1
[kbd] port60 read 50 (make) at 1607:01A1
[kbd] irq1 latch=D0 queued=0
[kbd] port60 read D0 (break) at 1607:01A1
```

four times, exactly once per scripted key -- make, break, no duplicates, in
order, read by the driver rather than by us. Before the change the second and
fourth lines did not exist.

Host build and EFI build 0 warnings, `--itest` 96 passed / 0 failed.

Honest scope: the *mechanism* is verified at the driver boundary. Whether Notepad
now moves exactly one line per press is the user's test on the real laptop --
that is the whole point of the fix, and reporting it as verified without that
would be the kind of claim this file has had to retract before.

## Round 61 -- a mouse the firmware enumerates and never feeds (1.14.2)

Reported from a virtual machine: *in the VM the pointer does not move at all,
while the keyboard is fine.* The host harness has no such problem and neither
does the ASUS laptop, so the question was what a firmware does differently.

### What the VM actually does

`build/qemu_mouse_test.ps1` boots the staged stick under QEMU + OVMF with an
emulated USB mouse, AUTOEXEC runs the shell `MOUSE` probe, and QMP injects
motion and clicks.  The probe's own verdict, in full:

```
mouse: simple-pointer=1 (polling)  absolute-pointer=1 (polling)
  dev 0: simple-pointer  moves=0 last=0,0 raw=0,0  btn=-1 chg=0 [not proven]
  dev 1: absolute-pointer moves=0 last=0,0  btn=-1 chg=0 [not proven]  range 0..0 x 0..65536
  0 events / 0 moving, total 0,0 buttons 0        (ten times)
mouse: 3294 polls
mouse: silence -- no counts at all.
```

Both protocols are there, `GetState` succeeds 3294 times and never once has
anything to report.  Two separate conclusions came out of chasing it:

1. **The injection never reached the device.** `input-send-event` without a
   `device` argument goes to the current console's input, and with
   `-display none` that is not this USB mouse: naming the device
   (`"device":"usbmouse"`) gives `Property 'qemu-fixed-text-console.device' not
   found`, and the QOM path (`/machine/peripheral/usbmouse`) gives
   `{"error": {"class": "DeviceNotFound"}}`.  So this QEMU build could not be
   made to move that mouse at all, and **the harness can neither confirm nor
   refute a VM mouse bug**.  Recorded here so the next round does not spend
   another hour on it.
2. **Our absolute-pointer path threw devices away too eagerly.** The handle
   above reports a Mode block of `0..0 x 0..65536`; the range test
   (`spanx < 64 || spany < 64` -> `continue`) dropped the device *before*
   its buttons were even latched, so a tablet-style device with a sloppy Mode
   block was both unmovable **and** unclickable.  Fixed: buttons are latched
   first, and an unusable range now falls back to using the raw coordinate
   deltas one count to one half-count instead of dropping the device.

### The event pump, and what it did not fix

Firmware input drivers run their polling in a timer callback registered at
`TPL_CALLBACK`, and callbacks at that level only run when the firmware's TPL
drops below it -- which a program that never leaves its own loop never allows.
`plat_mouse_poll()` now calls `fw_pump_events()`, which creates a 2 ms periodic
event and does `RestoreTPL(RaiseTPL(TPL_HIGH_LEVEL))` once per poll, so queued
notifies run.  Under OVMF this changed nothing (still `0 events`), which is
consistent with conclusion 1 above: nothing was being injected in the first
place.  It is kept because the mechanism is real on other firmware, and because
it costs one TPL round-trip per poll (polls are paced to ~500/s).

### What is verified, and what is not

* Host harness, host build and EFI build 0 warnings, `--itest` 96 passed / 0
  failed.
* The `MOUSE` probe still reports truthfully under OVMF, and now distinguishes
  "range useless but buttons real" from "silence".
* **Not verified: that a VM pointer now moves.** The virtual machine has to be
  the judge, with the probe's four lines as the evidence.

## Round 62 -- Windows 2.03 stops crashing: the image goes to the top of its block (1.14.3)

Round 55-59 left 2.03 dying at one instruction: the module loader `0E68:86E7`
got AX=0 from the allocator `0E68:50CB` because its free hole was 27 paragraphs
(named HEAP HOLE) while the request was 63, and `mov es,ax` with AX=0 then made
`rep movsb` copy 64 bytes of the NE header onto the interrupt vector table.  The
`UEFIDOS_FORCE=E1C3:5A46` experiment proved the diagnosis (force the hole bigger
and the trap disappears) but a forced hole is not a fix.

### What was wrong

Two things, both about the memory block DOS hands a program:

1. **`minalloc`/`maxalloc` were ignored.** DOS gives an .EXE
   `min(available, image + maxalloc)`, and never less than `image + minalloc`;
   `maxalloc == 0` therefore means "my image and nothing else".  `WIN200.BIN`
   really does declare `minalloc = 0, maxalloc = 0` (verified from the file:
   `4D 5A 00 01 BA 01 00 00 20 00 | 00 00 | 00 00 | ...`), while `arena_setup()`
   handed *every* program all of conventional memory and wrote `PSP:0002 =
   9FC0h`.  A program reads its own block end from `PSP:0002` and plans around
   it, so every EXE believed it was 640 KB big.  Now `arena_setup_alloc()`
   honours the header and appends the leftovers as a free MCB, so `AH=48h` /
   `AH=4Ah` see the rest of memory as they would on DOS.
2. **The image was loaded at the bottom of the block, not flush against its
   top.** This is the one that decided the boot.  The reference MS-DOS 5.00 run
   quoted in Round 42 has the Windows kernel image at `top - size` with the PSP
   at the bottom, and `EXECHIGH=ON` already implemented that -- but the harness
   runs of 2.03 never set it, so every earlier round was testing a geometry
   Windows never sees on a real machine.

### Result

With `EXECHIGH` (`UEFIDOS_EXEC_HIGH_IMAGE=1` on the host, `EXECHIGH=ON` in
`CONFIG.SYS` on the stick -- which the stick has had since 1.5.x):

```
[exe] psp=0E0A load=68B0 paras=3710 cs=68B0 ss=68BB min=0000 max=0000
```

instead of `load=0E1A`.  The allocator finds its 63 paragraphs, the module loads,
and **the segment trap is gone**: 2.03 draws its splash screen
(`build/w203_mid.png`: "Microsoft Windows Version 2.03") and then settles into
the Windows idle loop (`INT 21h AH=4F` / `AH=1A` from `8DA1:0728`/`0724`), which
is exactly the signature Windows 1.x shows when it is sitting on its desktop
waiting for input.  400 million steps without a fault.

### What is still wrong

* The desktop is not painted: after the splash the screen goes blank while the
  kernel idles.  The splash text itself is sheared -- every glyph row shifted a
  pixel -- which points at our CGA 640x200 graphics emulation (the two-bank,
  80-byte-row layout), not at Windows: the logo bitblt beside it is intact.
  Next: dump the CGA plane layout the driver writes and compare with the
  interleaved bank model.
* `MSDOS.EXE` (the shell 2.03 launches) was the 1-byte placeholder stub in the
  assembled tree until Round 55; the tree we boot now has the real 46224-byte
  file, so the shell it launches is the right one.

### Regression check

Windows 1.01 and Windows 1.04 both still reach their MS-DOS Executive desktops
(idle loop `AH=4F`/`AH=1A`) after the allocation change, with frames captured.
`--itest`: 96 passed / 0 failed.  Host and EFI builds: 0 warnings.

## Round 63 -- Windows 2.03 was running all along: the EGA planes nobody displayed (1.15.0)

Round 62 ended with the kernel alive, the splash drawn, the screen then blank, and
an idle loop that turned out to be a full enumeration of `\WINDOWS` -- the MS-DOS
Executive listing its own directory.  The desktop was there.  It was being painted
somewhere the emulator never looked.

**The evidence.** A one-megabyte memory snapshot from the end of a run has 21959
non-zero bytes in `A0000..AFFFF` and nothing at all in `B8000..BFFFF`.  Rendering
that block as 640x350, one bit per pixel, produces the file list: `ATTDC.DRV`,
`CALENDAR.EXE`, `CONTROL.EXE`, six columns of it, with the menu bar and the
scrollbar in place.  The guest had called `INT 10h AH=00` with `AL=10h` -- EGA
640x350x16 -- and `emu_gfx_geometry()` did not know that mode, so
`emu_set_video_mode()` took its *text* path: it restored the 80x25 console (the
`gfx: back to 80x25 text mode` line in every log) and every following store to
`A0000` landed in plain RAM, the four colour planes overwriting each other.

**What was missing.** EGA/VGA planar memory.  Implemented in `src/emu/emu.c`:

* four 64 KB planes behind the `A0000` aperture (`g_ega_plane[4][0x10000]`), with
  the sequencer's **map mask** (`3C5` index 2) deciding which planes a store
  reaches;
* the graphics controller (`3CE`/`3CF`): set/reset (0), enable set/reset (1),
  data rotate and the ALU function select (3), read map select (4), mode (5) and
  the bit mask (8);
* the four **latches**, loaded by every CPU read of the aperture, and **write mode
  1** replaying them into the planes -- the path a blitter uses;
* the attribute controller (`3C0`, index and data separated by a flip-flop) with
  its sixteen palette registers, each a 6-bit index into the standard 64-colour
  table;
* modes `0Dh` (320x200x16), `0Eh` (640x200x16), `0Fh` (640x350 mono),
  `10h` (640x350x16) and `12h` (640x480x16), rendered by `ega_render()`, which
  converts the planes into palette indices for the existing flush path -- with
  the CGA-style banked layout for `0Dh`/`0Eh` and a linear 80-byte row for the
  hi-res modes.

**One hardware detail that mattered.** In **write mode 2** the low four bits of the
stored value *are* the colour and the bit-mask register is ignored by the card.
Windows' driver leaves that register at `00h` because it never uses it there;
honouring it turned every fill into a black block.

**Where 2.03 stands now.** It sets mode `10h`, paints the 640x350 desktop, and
runs two hundred million steps without the loader trap of Rounds 55-62.  The menu
bar renders legibly (`File  Special  Window`); the window body's glyphs are still
drawn at the wrong vertical pitch -- the driver's own register state at that
moment reads write mode 0, map mask `0Fh`, bit mask `FFh`, so it is writing one
monochrome mask into all four planes and the residual defect is in how those
stores land, not in the mode set.  That is the next round's work.

**Debug knobs added** (host builds): `UEFIDOS_DUMP_EGA=<file>` writes the four
planes at the end of a run; `UEFIDOS_DUMP_EGA_FRAMES=<prefix>` writes one plane
dump per flush *and* prints `[ega] frame N mode=.. mm=.. wm=.. bm=.. sr04=.. gc..`
so a picture can be compared with the exact register state behind it.

**Verified**: `--itest` 96 passed / 0 failed; Windows 1.01 and 1.04 still reach
their MS-DOS Executive desktops with the pointer (their CGA path is untouched --
the new code only answers modes 0Dh..12h).

## Round 64 -- the pixel mask the card applies, and a real EGA driver for 2.03 (1.15.1)

Round 63 gave the emulator planar memory and Windows 2.03 painted its desktop into
it, but the picture was still wrong in a specific way: glyphs came out as solid
eight-pixel blocks of colour, and the whole screen was covered in vertical
stripes.  The menu bar was legible, the file list was not.

Two things were missing, and both are the sort of detail that only shows up when
a real driver (not a test program) is the one writing.

**The bit mask is a destination mask, not a data mask.**  The graphics
controller's bit-mask register (`3CF` index 8) decides which *pixels of the byte
being written* the access touches; the pixels it clears keep whatever was there.
1.15.0 applied it to the data instead (`src &= bitmask`), so a masked-off pixel
became black rather than keeping the background.  That is exactly how EGAHIRES
draws text: `write mode 2`, map mask `0Fh`, bit mask `FFh`/`F8h`/`00h`, one store
per glyph byte, the mask carving the glyph out of an eight-pixel colour run.  With
the old code the carve-out became eight solid pixels.  The pipeline is now the
hardware's: data rotate, then the ALU function, then
`plane = (old & ~mask) | (result & mask)` per selected plane.  The same rule now
also applies to write mode 1 (the latch blitter), which ignored the mask entirely.

**The row stride belongs to the CRTC.**  `ega_render()` assumed 80 bytes per scan
line.  The card's offset register (`3D4` index 13h) is the increment it applies
between scan lines, in words, and a driver is free to make it wider than the
visible row.  The renderer now reads it (and the byte/word bit of the mode
register, `3D4` index 17h) and falls back to bytes-per-row only when the register
is zero.

**The 2.03 tree now installs `EGAHIRES.DRV`.**  `build/mk203.ps1` used to copy
`CGA.DRV` to `display.drv`, which is the two-colour 640x200 profile; with the
planar card in place the right profile is the 640x350 sixteen-colour driver
(33040 bytes, shipped on the 2.03 media).  The script is tracked as
`tools/mk203.ps1` and its `[machine]` map now names `egahires.drv`.  The rebuilt
image is `build/w203ega.img`.

**What 2.03 looks like now.**  With `UEFIDOS_EXEC_HIGH_IMAGE=1` (the stick's
`CONFIG.EXE`-style rule, `CONFIG.SYS` has `EXECHIGH=ON`) the guest sets mode 10h,
loads `EGAHIRES.DRV`, and paints the MS-DOS Executive at 640x350x16: menu bar
(`File View Special`), the `C:\WINDOWS` path line, six columns of file entries,
scroll bar, and a patterned desktop.  Frames are dumped with
`UEFIDOS_DUMP_EGA_FRAMES=<prefix>` and rendered by `build/ega2ppm.py` (the
four-plane dump plus the standard sixteen-colour palette).

The texture of the desktop background is still not obviously right -- it comes
out as fine vertical striping rather than a smooth dither -- and there is no
reference picture of 2.03 on a real EGA card to compare against, so that stays
open.  The register evidence is that the driver itself writes those bytes: in the
frame dumps every plane of a background cell holds the *same* byte (`86h`, `55h`,
`AAh` alternating by row), which a mono store through map mask `0Fh` produces by
construction.

Diagnostics added (host only): `[ega] store writes=N off=min..max rows=M [a..b]
fill r0=.. r1=.. r2=.. r349=..` before every frame line, which answers "where does
the guest actually put its pixels" in one run, and the frame line now also prints
`crtc09` (max scan line), `crtc13` (offset), `crtc17` (mode) and `sr02` (map mask).

Verified: `--itest` 96 passed / 0 failed; Windows 1.01 still reaches its Executive
(`gfx: mode set 640x200x8`, 20 frames) so the CGA path is untouched.

## Round 65 -- what the EGA card is actually told, and a mouse the firmware never feeds (1.15.2)

Round 64 fixed the write pipeline, and the picture is now legible: menu bar, the
`C:\WINDOWS` path line, six columns of file names, a scroll bar.  It is still not
right, and this round is the measurement that says where the fault is *not*.

**The card's registers are at their defaults.**  Every frame dump reports
`gc=000000000002000000 sr=00000F0000 ac=00000000000000000000000000000000 mode=00
n=0 st=0` during the paint: the sequencer holds only the map mask (`0Fh`), the
graphics controller only the write mode (`02h`), and the attribute controller is
**never written at all** -- `n=0` is the count of `3C0` data writes, `st=0` the
count of `3DA` reads.  The CRTC (`3D4`/`3D5`) is never written either, so the
offset register stays zero and the renderer keeps its bytes-per-row fallback.
There is no odd/even mode, no data rotate, no set/reset, no ALU function: the
whole paint is "write mode 2, map mask all four planes, bit mask carves the
glyph".

**The stores land where the screen is.**  The new per-frame histogram shows
`writes` climbing to ~140k with `off=0..32767` and **all 350 rows touched**, so the
driver really does paint the whole 640x350 screen, more than once.  A mask
histogram separates the two kinds of access: ~105k stores with bit mask `FFh`
(fills) and ~6k with `00h`, plus the partial masks (`F8h` and friends) that stamp
glyphs.  Write mode 1 -- the latch blitter -- is used **zero** times.

**The pixel mapping is provably right.**  An 8x zoom of a background cell shows a
true one-pixel checkerboard where the plane data alternates `55h`/`AAh` on
consecutive rows, four-pixel colour bands where the data is constant, and glyphs
whose bit 7 is the leftmost pixel.  A wrong stride, a mirrored bit order or a
transposed plane would each destroy that; none of them does.  So the pattern on
screen is what the driver wrote, and the remaining oddity (a fine screen door
over the whole desktop) is either this driver's own output or a difference in how
a real EGA card *displays* those bytes.

**Which driver is loaded, tested three ways.**  Windows 2.03 here opens
`WINDOWS\WIN.INI` but never opens `SYSTEM.INI`, and no `.DRV` file is opened
through `INT 21h`, so the driver must come in through its own loader (FCB reads
are not traced).  Three experiments pin the behaviour down:

* `display.drv` deleted -> the guest falls back to mode 6 (640x200x2) and paints
  nothing at all, so the file *is* what supplies the driver;
* `SYSTEM.INI` `display.drv=egahibw.drv` -> still mode 10h, and the picture is
  noticeably more coherent (proper menu bar, scroll bar, column rules);
* `SYSTEM.INI` `display.drv=nosuch.drv` -> unchanged, because Windows 2.03 falls
  back to its built-in default table (`SYSTEM.DRV`, `KEYBOARD.DRV`, `MOUSE.DRV`,
  `DISPLAY.DRV`, `SOUND.DRV`, `COMM.DRV`, `FONTS.FON`, `OEMFONTS.FON`, found in
  `WIN200.BIN` at file offset `0x8B1E`).

**Host knob `UEFIDOS_NOEGA=1`** clears the EGA/VGA bits of `0040:0087` so a driver
with both personalities takes its CGA path; measured, 2.03 then sets 640x200 and
draws nothing, so hiding the card is not a workaround.

**QEMU's mouse: the firmware driver never runs.**  A 2 ms one-shot timer plus
`WaitForEvent` is now used as a real event-loop pump (every eighth poll, and only
while no device has ever reported movement, so a working mouse pays nothing):
`RestoreTPL(RaiseTPL(TPL_HIGH_LEVEL))` alone only dispatches notifications that
are already queued, while a driver that arms its own periodic timer -- OVMF's USB
mouse does -- needs the event loop to get control.  This is unverified on QEMU in
this round; what *is* verified is that injection cannot reach the emulated mouse
in this QEMU build (QMP `input-send-event` has no way to address the usb-mouse
device: `device` omitted goes to the console, `usbmouse` and the QOM path both
fail), so QEMU could never have confirmed a fix either way.

Verified: `--itest` 96 passed / 0 failed; the EFI builds are clean; the USB stick
was rewritten.


## Round 66 -- Windows 2.03 has no SYSTEM.INI (1.15.3)

The display of the 2.03 desktop is still wrong (the menu bar is legible, the file
list below it comes out as horizontal slabs), so this round went looking for
ground truth instead of guessing: a **real SETUP install** would tell us which
driver, font and mode Windows itself picks.  It turned out to be reachable, and
the trip rewrote what we know about this build.

### SETUP was never being driven correctly

`SETUP.EXE` (44039 B, MZ, `cs:ip 0000:5CA0`) is media-version correct and runs.
Its first screen is a **four-item menu**, whose text we recovered by scanning the
guest's own memory after the run (`build/showmem.py` dumps B800/B000 and greps
the 1 MB snapshot):

```
 to run from floppy disks or from your hard disk.
 Please indicate what kind of disks you want.
 Install on 1 high capacity disk (1.2MB or more)
 Install on 2 5.25" disks (360KB)
 Install on 2 3.5" disks (720KB)
 Install on a hard disk
```

Every earlier "SETUP fails" result was simply **ENTER on the default**, which is
the 1.2 MB *diskette* install.  That is why the DOS call trace showed

```
[i21] open mode=0 share=0 "SETUP.INF" -> h=5
[i21] open mode=0 share=0 "WIN.INI"   -> h=5
[i21] open mode=0 share=0 "WIN.CNF"   -> h=5
[i21] open mode=2 share=0 "A:WIN.COM" -> FAIL err=15 rc=7      ; invalid drive
Error: Can't open WIN.CNF (FILES= may be too small or disk full).
```

-- not a missing WIN.CNF at all (the file is 3952 B and opens fine) but a target
of **drive A:**, which this machine does not have.  Two further rules followed:

* `DOWN,DOWN,DOWN,ENTER` selects "Install on a hard disk".  SETUP then shows the
  destination directory (`C:\WINDOWS`, from `[data]` in `SETUP.INF`) and answers
  `It's impossible to set up Windows in the current directory.` if SETUP itself
  is being run from that directory -- so the media must live elsewhere
  (`C:\SETUP`) and the target stays `C:\WINDOWS`.
* `SETUP.INF`'s `[harddisk]` section maps *diskette numbers* to directories:
  `(1 = "c:\winsetup\disk1\")`, `(4 = "c:")`.  Our assembled tree has all nine
  installation disks flattened into one directory, so
  `(1..9 = "c:\setup\")` makes SETUP read every "diskette" from the hard disk
  instead of asking for A:.

With those three things SETUP drives a genuine install: it walks its menu, asks
for the destination, shows `Confirm your choice  ENTER`, and goes on to its
printer list (`Epson LQ800 [Epson LQ 2]`, ...).  A scripted install needs
`UEFIDOS_KBD='DOWN,DOWN,DOWN'` plus `UEFIDOS_KBD_GUARD=ENTER` (the guard is the
key handed out once the script is exhausted -- the knob exists exactly for
menu-driven installers); the harness's `UEFIDOS_KBD_MAX_POLLS` (default 100000)
must be raised, otherwise the guard stops arriving in a tight polling loop and
SETUP sits on its confirmation screen forever.

Tree assembly was also fixed for this: `build/mk203.ps1` now copies plain media
names first and only lets a `WINDOWS_<name>` placeholder fill a gap, because the
flattened media carries 1-byte stubs that used to overwrite real files (that is
how the MS-DOS Executive became a 1-byte `MSDOS.EXE` in 1.11.4).

### What a trace of the real startup says: this build never reads SYSTEM.INI

With `UEFIDOS_TRACE_FILES=1` (new: every `AH=3Dh` open, every `AH=3Ch` create,
and -- new in `src/emu/fcb.c` -- every FCB open) the entire file traffic of a
2.03 startup is:

```
[i21] open "C:\WINDOWS\WIN200.BIN"    [i21] open "CON" x5
[i21] open "C:\WINDOWS\WIN200.OVL" x3 [i21] open "C:\WINDOWS\WIN.INI"
```

and nothing else: **no SYSTEM.INI, no DISPLAY.DRV, no KERNEL.EXE, no GDI.EXE,
no USER.EXE, no FONTS.FON, and zero FCB calls**.  A string scan of every 2.03
binary (WIN200.BIN 226048 B, WIN200.OVL 272528 B, WIN.COM 6990 B, KERNEL.EXE,
GDI.EXE, USER.EXE) finds no `EGAHIRES`, `EGALORES`, `EGAHIBW` or `CGA.DRV`
anywhere -- only the generic `DISPLAY` token.  So this media is a
**combined-overlay build**: the kernel *and* its drivers are inside
`WIN200.OVL`, and the only configuration file it consults is `WIN.INI`.

That retroactively explains every failed driver experiment of Rounds 64-65
(deleting `display.drv`, swapping in `EGALORES.DRV`, writing a different
`SYSTEM.INI`, deleting `SYSTEM.INI`): none of them could have changed anything.
The garbled 640x350 picture has to be fixed in the emulator's EGA model, not in
the Windows file set.

Also cleared up: `[open-fail] \xchg.$$$  (abs xchg.$$$)` is harmless.  The name
is a literal in `WIN.COM` (file offset 0x15D, right next to `winoldap.grb`) and
in `WIN200.BIN`/`USER.EXE`; it is Windows 2.x's swap-out file, and the message
comes from `dos_unlink`/`dos_rmdir` in `src/kernel/dos.c` reporting that a stale
swap file is simply not there.  Our DOS *can* create that name (verified:
`COPY \SETUP\SETUP.INF \XCHG.$$$` -> `XCHG.$$$  20747  14:14  12-05-26`).

### New host diagnostics kept from this round

* `UEFIDOS_TRACE_FILES=1` -- `src/emu/int21.c` prints `[i21] open mode=%d
  share=%d "%s" -> h=%d` / `[i21] open err=%u rc=%d` for `AH=3Dh` and
  `[i21] create attr=%02X "%s" rc=%d err=%u -> h=%d` for `AH=3Ch`.
* The same knob makes `src/emu/fcb.c`'s `fcb_open()` print `[fcb] open "%s"` /
  `[fcb] create "%s"`, because FCB traffic is invisible to the handle-level
  trace.  (Measuring 2.03: zero FCB opens.  That is itself the finding.)
* `build/showmem.py` decodes both B800 and B000 text screens from a 1 MB
  `UEFIDOS_DUMP_MEM` snapshot and lists every printable string in low memory
  containing `drive`, `disk` or `windows` -- that is how the SETUP menu text and
  the `Please indicate what kind of disks you want.` prompt were recovered
  without a single screen dump.
* `build/mk203.ps1` (tracked) assembles a *source* tree for SETUP:
  `C:\SETUP` with all 203 media files (3936101 B) and an empty `C:\WINDOWS`,
  `[harddisk]` rewritten to `c:\setup\`, image `build/w203i2.img`.

Verified: `--itest` 96 passed / 0 failed; EFI builds clean; Windows 1.01/1.04
unaffected (no emulator behaviour changed this round, only tracing).


## Round 67 -- Windows 2.03 cannot live without the EGA, and the paint idiom is one byte (1.15.4)

Round 66 ended with "the screen has to be fixed in the emulator's EGA model".  This
round measured the paint path instead of guessing at it.

### Hiding the EGA does not give a usable CGA fallback

`UEFIDOS_NOEGA=1` (the host knob that zeroes the BDA adapter byte at `0040:0087`)
makes 2.03 write **nothing at all** to any video memory.  After a 120M-step run
the three apertures are empty:

```
A0000 EGA  nonzero=0
B0000 MDA  nonzero=0
B8000 CGA  nonzero=0
```

and no `gfx: mode set` line is ever printed -- 2.03 gives up rather than falling
back to 640x200.  So the EGA personality is mandatory for this media; there is no
"just run it in CGA" escape hatch.

### The driver's paint idiom, measured

`UEFIDOS_TRACE_EGA=<n>` (new host knob) prints the first n planar stores with the
whole register state that decides them:

```
[ega] w <off> v=<data> wm=<write mode> bm=<bit mask> mm=<map mask>
          sr0=<set/reset> sr1=<enable set/reset> gc3=<rotate|ALU> lat=<four latches>
```

For a 2.03 startup the first 3000 stores are almost perfectly uniform:

```
    ('0', 'FF', 'F') 2994        write mode 0, bit mask FF, map mask 0F
    ('0', 'FF', '3') 1           one per-plane set at the tail of the aperture
    ('0', 'FF', 'C') 1
    ('0', 'FF', '8') 1
    ('0', 'FF', '4') 1
    ('0', 'FF', '2') 1
    ('0', 'FF', '1') 1
values: v=86 x2990, v=00 x5, v=FF x2, v=03/02/01 once each
```

Read that literally: the driver **fills the whole 32 KB aperture with the single
byte `86h` through all four planes at once** (`mm=F`), and the only
plane-by-plane work in that window is one four-store sequence at offset `7FFD`
(`mm=8/4/2/1`, values 3/2/1/0) which lies **outside the visible 28000 bytes** of a
640x350 screen (`350*80 = 28000 = 0x6D60`).

Because all four planes receive the same byte, every pixel of that fill gets colour
index `0Fh` where `86h`'s bit is set and `00h` where it is not -- a 3-in-8 white
dither on black (`86h` = `1000 0110`, so pixels 0, 2, 5, 6 of every byte).  That
is exactly the fine screen-door the real-machine photos show.  So the desktop
background is *what the driver wrote*; the defect is not a lost store.

What is left, and is now the concrete open question, is the **text**: the menu bar
(`File  View  Special`) is legible in the same frames where the body of the window
is only dither, and a per-plane dump of one frame shows rows 8-10 with mixed
content (`aa e0 e0 e0 c4 84 84 84 ...`) and rows 0/4 with pure dither.  The next
step is to trace stores *after* the fill (a skip counter for
`UEFIDOS_TRACE_EGA`) and check whether the glyph stores are landing at the
expected offsets and with the expected bit masks -- the frame dumps also show
`bm=00` on the final frames (a bit mask of zero writes nothing, so those frames
are genuinely static) and the attribute controller is still never programmed
(`ac=` all zero, `n=0`, `st=0` for every frame).

### Also measured this round

* A fresh 220M-step run of `build/w203ega.img` produces 10 dumped frames: eight
  at 640x350 (the desktop) and two at 640x200 (the text restore on exit), i.e.
  2.03 does reach its desktop and stay there; nothing crashes.
* `UEFIDOS_DUMP_EGA_FRAMES=<prefix>` wrote 391 plane frames in a 120M-step run.
  Every one of the last three reports
  `mode=10 mm=0F wm=02 bm=00 rm=0 ... crtc=00:00 crtc09=00 crtc13=00 crtc17=00`
  -- write mode 2 with a bit mask of zero, which is a no-op, again saying that the
  picture was complete before those frames.

Verified: `--itest` 96 passed / 0 failed, host and EFI builds 0 warnings
(BOOTX64.EFI 293030 B, BOOTIA32.EFI 284885 B).

## Round 68 -- what Windows 2.03 asks the video BIOS, and what it never asks (1.15.5)

The report was "the desktop is reachable now but the picture is garbled". Three
photos from the real laptop and one host-harness frame agree byte for byte, so
the defect is in what 2.03 draws, not in the way UEFI-DOS puts it on a panel.

### Every video BIOS call 2.03 makes

New host knob `UEFIDOS_TRACE_VID=1` (`src/emu/int21.c`, `int10_handler`) prints
each call with the registers before and after. A full 2.03 start-up makes
exactly eight interesting ones:

```
[vid10] AX=0F6D ... -> AX=5003 at 0E07:0089     ; WIN.COM: get mode (3)
[vid10] AX=0006 ... -> AX=0006 at 0E07:00AA     ; set mode 6 (the splash)
[vid10] AX=121E BX=0010 -> AX=1212 BX=0000 at 9CAD:00F5   ; get EGA config
[vid10] AX=0F00 ... -> AX=5006 at 9CAD:008D     ; get mode (6)
[vid10] AX=0010 ... -> AX=0010 at 9CAD:0093     ; set mode 10h (640x350x16)
[vid10] AX=0F00 ... -> AX=5010 at 9CAD:0098     ; get mode (10h)
```

Everything else is `AH=0Eh` teletype output for the splash. Three real gaps
were found and closed:

* **`AH=12h` with `BL=10h` (get EGA configuration) was answered with zero**
  (`BX=0`, i.e. "colour display, 0 KB of display memory"). The driver does
  `and bl,3 / cmp bl,3` on that answer. Now it returns `BH=0` (colour),
  `BL=3` (256 KB) and `CX=0009` (feature bits).
* **`AH=10h` only had DAC subfunctions.** `AL=00` was even handled as a *DAC*
  write, so a driver programming palette register 3 wrote DAC entry 3 instead.
  `AL=00` (set one palette register), `AL=01` (overscan), `AL=02` (all sixteen
  plus overscan from `ES:DX`), `AL=03` (intensity/blink) and `AL=07`/`AL=08`
  (read back) are implemented now, and the sixteen attribute registers start
  at the values a real BIOS leaves after a 350-line mode set
  (`00 02 08 0A 20 22 24 2A 15 17 1D 1F 35 37 3D 3F`).
* **Reading the attribute controller returned a hard zero** (ports `3C0`/
  `3C1`). It now follows the index/data flip-flop and answers with the palette
  register contents.

Windows 1.01 and 1.04 are unaffected: after all three changes both still paint
their MS-DOS Executive perfectly (`build/w1mid.png`, `build/w2mid.png`), and
`--itest` is still 96 passed / 0 failed.

### What the driver writes into the EGA aperture

Two new filters on the planar store trace (`src/emu/emu.c`, all host only):

* `UEFIDOS_TRACE_EGA_SKIP=<n>` -- ignore the first n stores. The desktop fill
  alone is 32 768 stores, so every earlier capture showed nothing but the fill.
* `UEFIDOS_TRACE_EGA_DIFF=1` -- hide the fill itself (value `86`, write mode 0,
  bit mask `FF`, map mask `F`) and print only what makes the picture.

With those, the whole vocabulary of the driver is visible. Its fills are
*dithers*, not solid colours:

| value | pixels lit of 8 | seen as |
| --- | --- | --- |
| `86` | 3 | desktop, rows 0-21 |
| `AA` / `55` | 4 (alternating rows) | 50 % grey |
| `84` | 2 | window body |
| `E7` | 6 | file-list background |
| `E0` | 3 (left) | border runs |

and glyph strokes are written on top of those with `23 27 07 87 C7` on an `E7`
ground. Every store uses write mode 0 or 2 with map mask `0Fh`, so all four
planes receive the same byte and the composite index is only ever 0 or 15 --
a two-colour driver approximating greys with patterns. Store histogram for a
whole run: masks `ff=104934 00=6652 f8=1157`, write modes
`w0=86307 w1=0 w2=57835 w3=0`, offsets `0..32767` with all 350 rows touched.
The attribute controller is never written (`n=0`) and the CRTC is never
programmed (`crtc09=00 crtc13=00 crtc17=00`), which is consistent with a driver
that inherited its mode set from the BIOS and only paints.

### The larger finding: no driver file is ever opened

`UEFIDOS_TRACE_FILES=1` on a clean image (`build/w203p.img`, rebuilt from
`F:\1231\_tmp\w203full`) shows the complete file traffic of a 2.03 start-up:

```
open "C:\WINDOWS\WIN200.BIN"   open "CON" x5   open "C:\WINDOWS\WIN.INI"
open "C:\WINDOWS\WIN200.OVL" x3
```

No `DISPLAY.DRV`, no `SYSTEM.DRV`, no `GDI.EXE`, no `USER.EXE`, no `FONTS.FON`,
and zero FCB opens. Everything 2.03 paints therefore comes out of the overlay
it loaded, which is why every driver-swap experiment of Rounds 64-65 changed
nothing at all: the files were never consulted.

That points at the missing step: **the tree was assembled by hand, never
installed by SETUP**, so `WIN.COM` is still the one from the flattened media
(6990 B) rather than the one SETUP builds (10028 B). Driving SETUP on a hard
disk is possible and was worked out this round:

* The opening menu's first entry is the 1.2 MB diskette install, which fails
  with `Error: Can't open WIN.CNF (FILES= may be too small or disk full)`.
  `DOWN,DOWN,DOWN,ENTER` picks "Install on a hard disk", and SETUP then really
  does copy files (trace: `open "c:\setup\KERNEL.EXE"` ...
  `create "C:\WINDOWS\WIN200.BIN"`).
* Media belongs in `C:\SETUP` with `SETUP.INF` `[harddisk]` rewritten to
  `(1..9 = "c:\setup\")`, otherwise SETUP refuses with `It's impossible to
  set up Windows in the current directory.`
* A scripted run now reaches `Setup is installing files ...` and writes
  `WIN.COM` (10028 B), `WIN200.BIN`, `SPOOLER.EXE`, `WINOLDAP.MOD/GRB`,
  `CLIPBRD.EXE` and the applets into `C:\WINDOWS`, then stops on the printer
  screen (`Install a printer or plotter I / Continue Setup C`) and dies in a
  `[halt] segment trap at 0000:0017 ss:sp=14EA:2537` after
  `[open-fail] C:\WINDOWS\MSDOS.EXE`. The source tree also carries the
  1-byte `MSDOS.EXE` placeholder, so the install is not finished: that is the
  next thing to fix, and until it is finished 2.03 keeps painting out of
  `WIN200.OVL`.

Verified: `--itest` 96 passed / 0 failed, host and EFI builds 0 warnings.

## Round 69 -- the palette that read past its own table, and a card test that
## settles the argument (1.15.6)

The 2.03 screen has been "garbled" for several rounds, and every guess about the
driver was made without a way to tell a driver bug from an emulator bug.  This
round fixed a real emulator bug and then built the instrument that answers the
question instead of guessing.

### The bug: an attribute register lookup indexed a 16-entry table with a 64-value code

EGA attribute-controller palette registers hold a **six-bit colour**, two bits
per gun (red in bits 5-4, green in 3-2, blue in 1-0), each two-bit level
expanding to 0 / 21 / 42 / 63 of the DAC's own six-bit scale.  `emu.c` did

```c
const u8 *c = g_vga_default[color & 0x3F];   /* g_vga_default[16][3] */
```

i.e. it used the *CGA* sixteen-colour table as an index into the 64-colour EGA
palette space, so any register above 15 read 141 bytes past the end of the
array and painted a colour that exists in no palette.  Windows 2.03 programs all
sixteen registers through `INT 10h AX=1002h` with the table
`00 3C 3A 3E 39 3D 3B 3F 00 3C 3A 3E 39 3D 3B 3F` (found at `cs:0x00DE` of its
display code and confirmed live: the frame dump showed exactly those bytes in
`g_ega_ac[]`), so **every one of its fifteen colours came from out of bounds** --
which is why the desktop looked like magenta soup rather than like Windows.

The fix is the hardware decode:

```c
static const u8 step[4] = { 0, 21, 42, 63 };
e->dac[idx * 3 + 0] = step[(color >> 4) & 3];
e->dac[idx * 3 + 1] = step[(color >> 2) & 3];
e->dac[idx * 3 + 2] = step[color & 3];
```

Decoding that way reproduces the standard EGA BIOS palette exactly (0x02 blue,
0x08 green, 0x20 red, 0x2A light grey, 0x35 light red, 0x3D yellow, 0x3F white),
so the same code now also serves the BIOS default table that `emu_ega_palette()`
installs at mode set.

### The instrument: `EGATEST.COM`

Guessing which write mode a driver uses had already cost two rounds, so this
round added `tools/egatest.asm` -> `build/EGATEST.COM` (472 bytes, entry
`8C C8`), which drives the planar pipeline with data whose expected picture is
obvious:

| rows | what it does | expected picture |
| --- | --- | --- |
| 0..99 | write mode 2, data = colour index, map mask `0Fh` | sixteen vertical colour bars, standard EGA order |
| 100..199 | write mode 0, data `FF` | solid white |
| 200..219 | write mode 2, data `05`, **bit mask `F0h`** | left four pixels of every byte index 5, right four black |
| 300..319 | write mode 1 (latch copy) after reading one white byte | solid white |

All four came out exactly as designed (`build/eg1.png`): the bars are the
familiar EGA colours, the masked band is a fine purple comb, and the latch copy
reproduces the white byte.  **So the card is faithful**: mode 0, mode 1, mode 2,
the map mask, the bit mask, the latches and the palette decode all behave the
way the hardware does.

That settles the argument in the useful direction: what Windows 2.03 paints is
what it *asks* for.  Its display code fills the screen with dithers (value
`86h`, `E0h`, `AAh` with write mode 0 and map mask `0Fh`, i.e. index 0/15
patterns) and draws glyph pixels one bit at a time (write mode 2, data `08h`,
bit mask `10h`).  On a real EGA the desktop is a screen-door pattern of two
colours, which is exactly what the photographs of the real laptop show -- the
emulator and the machine agree byte for byte.

### What is still open

2.03 reaches its desktop and idles there (`[halt] i21 AH=4F at 8DA1:0728`), its
EGA pictures are the ones it draws, and the palette bug is gone.  The remaining
question is why *this* build of the display code dithers everything instead of
painting solid colours -- the candidates are the driver personality (a
black-and-white driver emits exactly these dithers) and the font resource, and
both live inside `WIN200.BIN`/`WIN200.OVL`, which load no `.DRV` and no `.FON`
at all (Round 68).  Measured for the record: with `fonts.fon=fonthi.fon` 2.03
sometimes exits right after the splash, with `fontlo.fon` it always settles on
the desktop, which is why the stick's `W203` tree uses `fontlo.fon`.

### The rest of the line-up still works, and the applications do too

Windows 1.01 was exercised app by app this round (scripted clicks, host
harness): the MS-DOS Executive, **Clock** (drawn face with hands), **Paint**
(full menu bar, tool palette and pattern box; `build/ap_paint.png`), **Cardfile**
(`build/b_cardfile.png`), **Calculator** (`build/b_calendar.png`) all open and
render, and the "`Cannot run ROMAN.FON`" dialog draws its icon, text and `Ok`
button (`build/b_reversi.png`).  Windows 1.04 still renders its desktop and
launches Calendar.

One harness detail worth recording: the host build now runs 200M guest steps in
about six seconds, so `UEFIDOS_MOUSE_WAIT` must be about **4000 ms**, not the
9000 ms that suited the slower traced runs -- with 9000 ms the whole scripted
click arrives after the emulator has already halted, which looks exactly like
"the mouse stopped working".

Verified: `--itest` 96 passed / 0 failed, host and EFI builds 0 warnings,
`BOOTX64.EFI` 293832 B and `BOOTIA32.EFI` 287238 B carry `1.15.6`.


## Round 70 -- what Windows 2.03 does *not* ask the card, and a smoother picture (1.16.0)

Round 69 ended with a puzzle: 2.03 reaches its 640x350 EGA desktop, its own
`EGAHIRES` driver paints it, and yet every fill is a dither -- `86h`, `AAh`,
`E0h`, `E7h` written to all four planes -- so the screen reads as stripes
instead of colours.  This round measured what the driver actually looks at, and
then gave the user a switch that makes the result look right even if the dither
is authentic.

**Instrument first.** `emu_in_port` / `emu_out_port` now count video register
traffic (`3C0 3C1 3C4 3C5 3CE 3CF 3D4 3D5 3DA 3BA`) and `UEFIDOS_TRACE_VID=1`
prints the counts plus the CRTC/sequencer/GC registers at exit:

```
[vid] reg in  3C0=0 3C1=0 3C4=0 3C5=0 3CE=0 3CF=0 3D4=0 3D5=0 3DA=0 3BA=0
[vid] reg out 3C0=0 3C1=0 3C4=1 3C5=479 3CE=2005 3CF=22059 3D4=0 3D5=0 3DA=0 3BA=0
              crtc=00:00:00:00 sr=00000F0000 gc=0000000000
```

**The display driver reads nothing.** Not one read of any of those ten ports in
a whole run, and it never writes the CRTC (`3D4`/`3D5` = 0) or the attribute
controller (`3C0` = 0 -- it programs the palette with `INT 10h AX=1002h`
instead).  It only ever writes the sequencer (479 writes, map mask `0Fh`) and
the graphics controller (22 059 writes -- write mode and bit mask per
operation).  Consequence: no answer we give through a *register* can change its
mind, and every "make the card look different" experiment has to be done through
`INT 10h` or the BIOS data area.

**Three candidate answers, all measured, all inert.** Two host knobs were added
for this (`UEFIDOS_BDA85=<n>` char height, `UEFIDOS_BDA87=<hex>` the
`0040:0087` video-flags byte, `UEFIDOS_EGA12=<bx>,<cx>` the answer to
`INT 10h AH=12h BL=10h`), and 2.03 was run with each:

| probe | values tried | effect on the picture |
| --- | --- | --- |
| `0040:0087` | `00 10 20 40 60 70` | none -- byte-for-byte identical frames |
| `0040:0085` char height | `8 / 14 / 16` | none |
| `INT 10h AH=12h BL=10h` | `BX=0003,0001,0000` x `CX=0000,0009,0010,0019` | none |

So the driver is not judging the card by the BIOS data area either.  What it
does obey is **`WIN.INI` `[colors]`**: with the section emptied the desktop
fills are `E7`/`86`/`AA`, and with any scheme present they become `E0`/`20`.
Specific RGB values (`255,255,255`, `0,0,0`, `0,0,255`) then produced identical
output, i.e. the *presence* of a scheme changes the code path but the values we
wrote did not map onto distinct fills -- the Windows 2.x `[colors]` syntax is
probably not `RGB(r,g,b)`, which is the next thing to try.

**Which driver is it?** The descriptor string inside the overlay settles it:
`F:\1231\_tmp\w203loo\WINDOWS\WIN200.OVL` (272 528 B) contains
`DISPLAY : 133, 96, 72 : EGA (more than 64K) with Enhanced Color Display` -- the
**colour** EGA personality.  The alternate 267 856-byte overlay that exists in
another copy of the media contains `DISPLAY : 200, 96, 48 : IBM (or compatible)
Color/Graphics Adapter`, i.e. the CGA personality.  Both `EGAHIRES.DRV` and
`EGAHIBW.DRV` report the same `133, 96, 72`, so the descriptor alone cannot
distinguish colour from black-and-white; what distinguishes them is the overlay
the install ships.

**Conclusion recorded**: 2.03's colour EGA driver itself asks for the dithers
(early Windows dithered colour by design -- that is what the
`Retrocomputing` question "what algorithm did Microsoft use to dither colour in
early versions of Windows" exists for), and it does so even with the colour
adapter, the colour palette and the colour personality.  On a 640x350 CRT those
50 % patterns averaged into light grey; on a 4x nearest-neighbour upscale they
read as stripes, which is exactly what the real-machine photos show.

**So: `SMOOTH`.** `plat_video_gfx_show_dirty` can now average each upscaled
pixel with its right and lower neighbour (`src/uefi/efi_plat.c`,
`plat_gfx_smooth()`), which turns a 50 % dither into flat grey -- what the
phosphor did -- while leaving the guest's own pixels untouched.  It is off by
default (text stays pixel-sharp) and can be switched on two ways:

```
CONFIG.SYS:   SMOOTH=ON
shell:        SMOOTH ON      (SMOOTH alone reports the state)
```

Verified: the host build compiles clean, `--itest` 96 passed / 0 failed, the EFI
loaders build clean, and Windows 1.01 / 1.04 are untouched (the switch only
changes the host-side upscale, and their 2-colour CGA picture has nothing to
average).

Also fixed on the stick: `AUTOEXEC.BAT` now carries `SETVER WIN200.BIN 3.30`
next to the `WIN.COM` and `MSDOS.EXE` lines, and `README.TXT` no longer claims
2.03 "still faults in its loader" -- it reaches its desktop, and the README
explains the dither and the `SMOOTH` switch.

## Round 71 -- Windows/286 2.10 boots: a drive that was never fixed, and code in the HMA (1.16.2)

Windows 2.10 (286, 1988-07-01, four 1.2 MB disks) is the next thing the user
asked for: it ships `FONTSQ.FON`, `8514.DRV` and a newer kernel than 2.03.
Getting it to run took two DOS-level bugs, and both are the kind that only a
real installer trip over.

**The media.** `F:\1231\_tmp\win\Microsoft Windows 2.10 286 (1988-07-01)
(5.25-1.2mb)` holds `disk01..disk04.img` (1 228 800 B each, FAT12).
`build/f12get.py` extracts them into `F:\1231\_tmp\w210\DISK1..4`
(70 / 54 / 41 / 29 files).  `build/mk210src.py` then merges the four disks into
`C:\SETUP` (194 files, 4 423 764 B -- the later disk wins on a name clash) and
patches `SETUP.INF`'s empty `[harddisk]` section to `(1..9 = "c:\setup\")`,
which is what makes SETUP read its four "diskettes" off the hard disk instead
of `A:`; `tools/make_tree_image.py` turns that into `build/w210.img`.  SETUP
refuses to install into the directory it runs from, so the target stays
`C:\WINDOWS` (`[data]` = `("WIN.COM") ("") ("C:\WINDOWS")`).

**Bug 1 -- `INT 21h AH=44h AL=08h` answered as if BX were a handle.**  SETUP
walks every drive letter from `C:` to `Z:` with `AX=4408h` and only installs
when one of them reports a fixed disk.  The trace (`UEFIDOS_TRACE_INTS=1
UEFIDOS_TRACE_ALL=1`) shows the calls as `BX=3E03, 3E04, ... 3E1A`, i.e.
`BL` = 3..26 = `C:`..`Z:`, and the old handler read the whole `BX` as a
*handle*, found nothing, answered `AX=0` ("removable") for every drive and
SETUP quit with

```
ERROR : Setup could not find a hard disk drive on your system.
        Windows can only be installed on a system with hard disk.
```

and exit code 8.  The handler now follows the spec: `BL` is the drive number
(0 = default), `AX=1` for a mounted fixed disk (`C:` and up), `AX=0` for a
mounted floppy.  Drive letters that are **not** mounted fall back to the old
handle interpretation, because Windows 1.04 asks this with `BX = 0..4` while it
builds its device table and needs its "character device" answer -- the comment
in `src/emu/int21.c` records the zero-width-window bug that an earlier
"always block device" answer caused.

**Bug 2 -- the runaway-execution trap rejected the high memory area.**
With the IOCTL fixed, SETUP walked a complete install (destination screen,
machine confirmation, the file copy, the printer screen) and the resulting
`C:\WINDOWS` had `WIN.COM` 5 489 B, `WIN200.BIN` 230 608 B, `WIN200.OVL`
257 824 B and every applet.  Running it then died at

```
[halt] segment trap at FFFE:7F06 ss:sp=18D5:095E ax=0006 exit=00FE
```

The instruction ring (`UEFIDOS_RINGLOG=1`) shows why:

```
9385:07E6  B8 5B BF      mov  ax,0BF5Bh
9385:07E9  BA FE FF      mov  dx,0FFFEh
9385:07EC  52 50         push dx / push ax        ; FFFE:BF5B
9385:07EE  8B 46 04      mov  ax,[bp+4]
9385:07F1  99            cwd
9385:07F2  52 50         push dx / push ax
9385:07F4  9A 32 AF FE ..  call far FFFE:AF32
```

`FFFE:BF5B` is linear `10BF3B` -- inside the high memory area, which
Windows/286 had just taken from our XMS driver (`INT 2Fh AX=4300h/4310h`,
then `INT E1h AH=01h` "request HMA").  `noram_lin()` in `src/emu/emu.c`
already allowed reads and writes at `100000h..10FFFFh` once the HMA is claimed
and A20 is open, but the trap that stops runaway execution
(`if (!(e->cr0 & CR0_PE) && (e->cs < 0x10 || (e->cs >= 0xA000 && e->cs != 0xF000)))`)
killed the machine the moment `CS` became `FFFE`.  It now exempts
`CS >= FFF0` when `a20_on` and the HMA is claimed -- exactly the condition a
real 286 is in when it runs code up there.  Both changes are in
`src/emu/emu.c` / `src/emu/int21.c`.

**Result.** 2.10 reaches its MS-DOS Executive:

```
gfx: mode set 640x200x8      (its splash, CGA)
gfx: mode set 640x350x8      (the desktop, EGA)
[halt] instruction limit reached at 0DFF:25D2 ss:sp=1783:1A2C
[halt]   i21 AH=4F at 8FF3:0728
[halt]   i21 AH=1A at 8FF3:0724
```

`AH=4Fh`/`AH=1Ah` in that ring is the same FindNext + SetDTA idle loop that
1.01, 1.04 and 2.03 sit in.  `build/v210_00005.png` (from
`UEFIDOS_GFX_DUMP`) shows the menu bar and the whole file list --
`CALC.EXE, CALENDAR.EXE, CARDFILE.EXE, CLIPBRD.EXE, CLOCK.EXE, CONTROL.EXE,
CVTPAINT.EXE, DISPLAY.DRV, DOTHIS.TXT, FONTHI.FON, HIMEM.SYS, KEYBOARD.DRV,
MEMSET.EXE, MOUSE.DRV, NOTEPAD.EXE, PAINT.EXE, PIFEDIT.EXE, PRACTICE.WRI,
README.TXT, REVERSI.EXE, SOUND.DRV, SYSTEM.DRV, SYSTEM.INI, TERMINAL.EXE,
WIN.COM, WIN.INI, WIN200.BIN, WIN200.OVL, WRITE.EXE` -- **legible at 640x350**,
which 2.03's own driver never managed.

**The install, finished by hand.** SETUP stops on
`Install a printer or plotter  I / Continue Setup  C / Exit  CONTROL+X`, and
its last screens are the ones that write the driver and font files.  Driving
it needed a guard key that is not always `ENTER`, so
`src/host/host_plat.c` now accepts a **comma-separated** `UEFIDOS_KBD_GUARD`
(`UEFIDOS_KBD_GUARD='ENTER,C'`) and cycles the entries one per 250 ms; the
guard used to be a single key handed out on every poll.  Rather than fight the
remaining screens, `build/mk210run.py` finished the job: it copies
`DISPLAY.DRV` (= `EGAHIRES.DRV`), `KEYBOARD.DRV` (= `KBDUS.DRV`), `MOUSE.DRV`,
`SYSTEM.DRV`, `SOUND.DRV`, `COMM.DRV`, `FONTHI.FON`, `FONTHIUS.FON`,
`MSDOSD.EXE` and the media's `WIN.INI` next to the SETUP-produced files, writes
a `SYSTEM.INI` (2.x barely reads it -- see below), `CONFIG.SYS`
(`FILES=40 / BUFFERS=20 / LASTDRIVE=D / EXECHIGH=ON / MOUSESPEED=2`) and a
one-line `AUTOEXEC.BAT`, and `tools/make_tree_image.py` builds
`build/w210r.img`.  `build/f32dir.py` (a tiny FAT32 extractor, both
superfloppy and MBR images) is how the installed tree got off the image
without running the emulator.

**Why 2.10 is two-colour (measured, so nobody has to guess again).**
`UEFIDOS_TRACE_OPEN=1` over a whole run: Windows 2.10 opens `WIN.COM`,
`WIN200.BIN` (twice), `WIN200.OVL` (five times) and `WIN.INI` -- and **no
`.DRV` and no `.FON` at all**.  The display code is compiled into
`WIN200.OVL`; the file list the kernel would load lives in `WIN200.BIN` at
file offset `8E67` (`SYSTEM.DRV KEYBOARD.DRV MOUSE.DRV DISPLAY.DRV SOUND.DRV
COMM.DRV FONTS.FON OEMFONTS.FON GDI.EXE USER.EXE MSDOSD.EXE`), and it is never
used here.  The planar stores say the same thing from the other side: over a
full run every write uses graphics-controller **write mode 0, bit mask FFh, map
mask 0Fh**, with `GC[0]`/`GC[1]` (set/reset, enable set/reset) at zero -- so
all four planes receive the same byte and a pixel can only be index 0 or 15.
`[colors]` from `WIN.INI` is ignored: a deliberately absurd scheme
(`Window=255 0 0`, `TitleBar=255 255 0`, ...) produced byte-identical frames.
`INT 10h AX=1200h BL=10h` is asked once (answered `BX=0003`, `BH=0` colour /
`BL=3` = 256 KB) and `AX=1002h` programs the 16-colour EGA palette
(`00 3C 3A 3E 39 3D 3B 3F ...`), so the card is colour-capable and `EGATEST.COM`
proves it; the driver simply chooses two colours.  What still *looks* wrong is
the 50 % dither, and that is what `SMOOTH` fixes -- `WIN210.BAT` therefore runs
`SETVER`-free (`2.10` wants DOS 3.0-or-higher and is happy with 4.00) and ends
with `SMOOTH ON`, `CD \W210`, `WIN`.

**Open question for the next round.** If Windows 2.x would load its own
`EGAHIRES.DRV` the desktop would be 16-colour.  The candidates are a `device=`
line in `WIN.INI`'s `[windows]` section (the 1.x way of declaring drivers) or
a different `WIN.COM` shape; both need a trace that shows a `.DRV` being
opened before we can claim anything.

## Round 72 -- SMOOTH on real hardware: the box was too small for the dither cell (1.16.3)

The 1.16.0/1.16.1 SMOOTH switch averaged a 2x2 source neighbourhood during the
GOP upscale.  On the laptop the user reported that `SMOOTH ON` + `WIN203.BAT`
still looked striped -- "只不过成黑白的了", i.e. the palette fix of 1.16.0 had
taken effect (no more magenta soup) but the pattern was still there.

**Measurement, not guesswork.**  A 2.03 frame dumped by the host harness
(`build/raw.ppm.00008.ppm`, 640x350) row-decoded as

```
row 40 : #.#.#.#.###..######..######..######..######..######..######..###
row 41 : #.##.#..###..######..###........................................
row 200: #.#.#.#.###..###..#..###..#..######.#######..###..#..###..#..###
```

so the fills are **8-pixel cells** (a run of six set pixels, two clear) with a
one-pixel checker prefix -- the period of the dither is the character cell, not
two pixels.  A 2x2 box average over a period-8 pattern does not flatten it; it
only turns it into a coarser pattern, which is exactly what the user kept
seeing.  An unconditional 8x2 box (tried next) does flatten it -- the harness
render became a clean grey desktop -- but it also averages every glyph with its
neighbouring 8 columns and the text turned into grey mush.

**The rule that shipped**: flatten a cell only when the cell *repeats*.  In
`plat_video_gfx_show_dirty()` (`src/uefi/efi_plat.c`) `row_smooth()` walks the
row in `SMOOTH_CELL` = 8 steps; for each cell it sums the 8x2 tap block and
compares cell `c` with cell `c+1` pixel by pixel over both scan lines.  Identical
means "this is a dither fill" -> the whole cell becomes its own average tone.
Anything else (text, icons, the pointer, a window border) is copied through
untouched, so glyph edges stay exactly as the driver drew them.  Cost: 16 taps
plus 16 comparisons per cell, recomputed once per source row pair.

**Same rule on the host**, because the harness cannot otherwise see the switch:
`gfx_write_ppm()` in `src/host/host_plat.c` applies the identical repeating-cell
test when `UEFIDOS_SMOOTH=1` is set, so `UEFIDOS_GFX_DUMP` frames show what the
panel will show.  Rendering the same runs both ways is how this round was
judged:

* `build/ad203.png` -- Windows 2.03, SMOOTH ON: desktop background and menu bar
  flat and clean, file-list cells (which contain glyphs) left as drawn.
* `build/s210.png` -- Windows 2.10, SMOOTH ON: the whole Executive is clean and
  every file name is crisp; this is the best-looking 2.x picture so far.
* `build/s101b.png` -- Windows 1.01, SMOOTH ON: unchanged (1.01 draws solid
  fills, so no cell repeats and nothing is touched).

**What this does not fix.**  2.03 still paints its window body as a dither,
because the display driver that ends up running is a two-colour one: every
planar store uses map mask `0Fh` with the same byte in all four planes, so the
composite index can only be 0 or 15 and every "grey" has to be a pattern.  A
16-colour EGA driver would not need the pattern at all.  That is the next thread
(`DISPLAY.DRV` selection), not a smoothing problem.

## Round 73 -- two hands, one pointer: the touchpad that shook the mouse (1.16.4)

Report from a Huawei MatePad D14: the pointer shakes / flies while a wired mouse
is in use.  The host harness cannot reproduce it (it has no absolute-pointer
device), so this round is reasoning from the code plus a rule that cannot hurt a
machine with only one real device.

Three things in `plat_mouse_poll()` (`src/uefi/efi_plat.c`) could put a second
hand on the pointer:

1. **Absolute devices steered whenever no relative device moved in that single
   poll.**  A laptop firmware commonly publishes the *touchpad* as an
   `AbsolutePointer` and the *wired mouse* as a `SimplePointer`.  Both describe
   the same hand, and the relative device is legitimately silent for a poll at a
   time, so the touchpad's position was converted into a delta and added on top.
   Now an absolute handle only speaks when **no relative device has moved for
   `REL_HOLD_POLLS` = 250 polls (~0.5 s)**: a moving mouse holds the pointer, and
   after the user switches to the touchpad it takes over half a second later.
   The shell's `MOUSE` command prints which source is in charge
   (`source: relative ...` / `source: absolute only ...`).
2. **A per-unit deadband on absolute devices.**  A touchpad's absolute position
   wanders by a count or two while the finger rests, and the 1280/span mapping
   turned that into motion.  Scaled deltas below 2 counts are now dropped.
3. **The per-axis fill borrowed an axis from any device, ever.**  When the
   winner reports X but no Y, the Y axis was taken from whichever handle
   reported one -- including a handle that reported a single count minutes
   earlier, which then kept steering that axis.  The fill now requires the
   donor device to have moved within the last 8 polls.

Also: the per-poll clamp dropped from 96 counts to **32** counts (16 px, i.e.
8000 px/s at the 2 ms polling rate).  A hand cannot exceed that; a glitch can,
and 96 counts per poll was enough to throw the pointer across the screen.

Nothing here changes a machine with one relative device: the harness confirms
`--itest` 96 passed / 0 failed and Windows 1.01/1.04 still reach their desktops.

**Open**: the Huawei case has not been verified on that machine yet.  The user
has `MOUSE` on the stick; the `source:` line and the per-device table say whether
the touchpad or the mouse is the one moving the pointer.

## Round 74 -- SMOOTH, third rule: the paper is a colour pair, not a pattern (1.16.5)

Following "继续完善 win203".  Round 72/73 shipped a repeating-cell rule; it
flattens the desktop but still leaves the file list speckled.  This round
measured what a 2.03 frame actually contains instead of guessing again.

**The measurement.**  A raw desktop frame (`r1.ppm.00007.ppm`, 640x350) uses
FIVE colours in the whole picture:

```
(252,252,252) white   52.2%   <- paper
(0,0,0)       black   37.0%   <- paper
(252,168,84)  orange   7.9%   <- the file names
(252,168,252) magenta  1.6%
(252,252,0)   yellow   1.3%   <- the scroll bar
```

So the "stripes" are a two-colour dither that *is* the paper, and the text is
drawn in colours of its own.  Window 1.01/1.04, by contrast, use exactly two
colours for the entire desktop.

**The rule.**  Count the frame's colours, pick the two most frequent as the
"paper pair", and flatten a pixel to their weighted average only when its colour
is one of those two.  Every other colour is content and is written out exactly
as the driver drew it, so no glyph pixel can be lost.

Two details that mattered:

* **Count by COLOUR, not by palette index.**  The first attempt used indices and
  left half the black behind as stripes: the attribute-controller values Windows
  programs map several indices onto the same RGB, so an index histogram splits
  the paper in two.  Counting 0xRRGGBB fixes it (measured flat tone 153/164 vs
  147 by hand).
* **A cell only gets flattened when a neighbour cell is pure paper** (all 16
  pixels of the 8x2 cell are paper colours).  Without that gate a monochrome
  window body -- 2.10's black client area with white text -- qualified as
  "paper" and was averaged into grey, glyphs and all.  The gate is what keeps
  2.10 (which has no colour in the frame at all) on the older repeating-cell
  rule and leaves 1.01/1.04 completely untouched.

Results in the harness (`UEFIDOS_SMOOTH=1`, `UEFIDOS_GFX_DUMP`):

* `build/m203.png` -- 2.03: flat grey paper, orange file names visible, yellow
  scroll bar; 91.8% of the frame is one tone.
* `build/m210b.png` -- 2.10: unchanged, still clean and crisp.
* `build/m101.png` -- 1.01: byte-for-byte unchanged (two-colour frame).

**Still inherent.**  2.03's driver dithers the glyphs themselves as well as the
paper, so the letters read as orange dots rather than solid strokes; that
information is not in the framebuffer, and no post-processing can invent it.  A
16-colour driver would not dither at all -- but the descriptor inside
`WIN200.OVL` is the colour EGA one already (`DISPLAY : 133, 96, 72 : EGA (more
than 64K) with Enhanced Color Display`), and 2.03 opens no `.DRV` at all
(verified again with the file trace: only `WIN200.BIN`, 5x`CON`,
`WIN200.OVL` x3, `WIN.INI`), so the driver really is compiled in.

## Round 75 -- SMOOTH, fourth rule: flatten the dither cell, not its neighbourhood (1.16.6)

Following "继续完善 win203" and "顺便看看彩色".  Round 74's gate -- flatten a
cell only when a *neighbouring* cell is pure paper -- is the reason `SMOOTH ON`
still looked striped on 2.03: in a real desktop frame that gate never fires.

**The measurement that killed the gate.**  Counting uniform blocks in
`build/raw.ppm.00018.ppm` (the 5-colour desktop frame, 640x350):

```
block 2x2 uniform  39%      <- some
block 4x4 uniform   2%      <- almost none
block 8x8 uniform   0%      <- none at all
```

Zero pure 8x8 paper blocks in the whole frame, so a rule that *requires* one
does nothing.  The period is 8 pixels **along a row**, not in both directions:
an ASCII dump of paper rows reads `###..######..######..` (3 white, 2 black, 3
white, repeating) and a glyph row reads `OO#.OO` with `OOOOOO` for the
crossbar -- that is the letter's own 2-pixel stems with a 2-pixel gap, not
missing pixels.  The glyphs are whole; the paper beneath them is the problem.

**The rule.**  Walk the frame in 8-pixel cells and flatten a cell's paper
pixels to the frame's weighted average tone **only when that cell holds BOTH
paper colours** -- a cell that holds both is a dither.  A cell of one solid
paper colour is a real white or black area (window frame, menu bar, title
lettering, drive icons) and is left exactly as drawn.  Content colours are
never touched.  One pass, no neighbour lookup, no 3x3 window.

Results (`UEFIDOS_SMOOTH=1`, `UEFIDOS_GFX_DUMP`):

* `build/dth203.png` -- 2.03: paper is one flat 147-grey tone (0x939393,
  194,553 of 224,000 pixels), the file names keep their orange (17,789 px),
  light magenta (3,480) and yellow (2,868); the title bar, menu bar and drive
  icons survive because they are solid-colour cells.  The frame now matches the
  offline prototype byte for byte (same SHA-256), which is how the C code was
  checked before it went into the build.
* `build/dth210.png` -- 2.10: untouched (two-colour frame -> the older
  repeating-cell rule); ARRANGE.INF, CLOCK.EXE, CONTROL.EXE, SETUP.EXE,
  WIN200.BIN all legible.
* 1.01/1.04: same two-colour path as 2.10, no change.

**What "colour" means for 2.03 (the second half of the request).**  The
attribute-controller table 2.03 programs is `00 3C 3A 3E 39 3D 3B 3F` twice,
which decodes (R = `(v>>4)&3`, G = `(v>>2)&3`, B = `v&3`, levels 0/21/42/63) to
eight *warm* colours only: black, yellow, salmon, pale yellow, orange, yellow,
light magenta, white.  There is **no grey entry at all**, so every "light grey"
in the 2.03 UI is a black+white dither -- authentic 2.03-on-EGA, not an
emulator fault, and the reason the desktop cannot simply be drawn in flat
colours by the driver.  A 16-colour driver is not reachable either: the
descriptor inside `WIN200.OVL` is already `DISPLAY : 133, 96, 72 : EGA (more
than 64K) with Enhanced Color Display`, and 2.03 opens no `.DRV` file.

**Also fixed this round (found by the EFI build's own warning).**
`mouse_reset_all()` in `src/uefi/efi_plat.c` nested the move-sequence loop
inside the array-clearing loop, so `i` came out as `2*MOUSE_MAX_DEV` and the
next five statements wrote one element past the end of `g_dev_moves[]`,
`g_dev_dx_now[]`, `g_dev_dy_now[]`, `g_dev_btn[]`, `g_dev_btn_live[]` and
`g_dev_btn_changes[]` (`array subscript 16 is above array bounds of 'int[16]'`).
Both loops are now flat and the warning is gone.

itest: 96 passed / 0 failed.  `BOOTX64.EFI` 298,542 B, `BOOTIA32.EFI`
290,948 B.  USB stick `D:` written from `build/usb` with
`verify: 0 problem(s)`.

## Round 76 -- SMOOTH never worked on an incremental repaint (1.16.7)

Following "win210+smooth on 同样还是那样".  The host harness could not have
caught this one: it dumps whole frames, so `all` is always 1 there.  On a real
panel almost every repaint is a dirty rectangle.

**Two defects in the same few lines of `plat_video_gfx_show_dirty()`:**

* **The row cache had no row number.**  `g_sm_ready` was a bare flag, reset per
  row only for full frames (`if (!rows || all) g_sm_ready = 0;`).  For an
  incremental repaint -- `rows[]` set, `all == 0` -- the flag stayed set, so the
  FIRST dirty row's tones were reused for every later row: anything the guest
  redrew came out smeared with another row's flat/content colours.  The cache
  is now stamped with the source row (`g_sm_row`) and recomputed whenever the
  row changes.
* **The paper pair was only measured on a full frame**
  (`if (g_gfx_smooth && all && !g_sm_frame_ready)`).  `SMOOTH ON` is typed in
  the shell, long after the mode set that produced the only full frame, so the
  measurement never ran: `g_sm_ncol` stayed 0, the code took the *two-colour*
  branch (`row_smooth_cell`) and ran the repeating-cell rule over a colour
  frame -- which is exactly "smooth on and it is still striped, only now in
  black and white".  Affected 2.03 **and** 2.10, because both are multi-colour
  frames when the desktop is up.  The paper is now measured lazily on the first
  smooth pass whatever kind of repaint it is, and `plat_gfx_smooth()` throws
  the in-flight measurement away when the switch moves.

Both were silent: no warning, no crash, just wrong pixels, and only on
hardware that repaints incrementally -- which is all of it.

itest: 96 passed / 0 failed.  `BOOTX64.EFI` 298,531 B, `BOOTIA32.EFI`
290,946 B (clean build, no warnings).

## Round 77 -- SMOOTH stops eating the pointer: dither by texture, not by colour (1.16.8)

Following "在win210中鼠标都没了，按键似乎没有任何反应，smoot on的合并太狠了，
界面还是有问题".

The 1.16.6 colour rule decides what "paper" is from the frame's two most
frequent colours and then averages every pixel of those colours inside a cell
that holds both.  Windows 2.10's Executive is a **two-colour** frame -- white
text on a black background whose "grey" is a one-pixel vertical stripe dither --
so a glyph's ink and the paper under it are literally the same two colours: the
rule flattened the text, it flattened a reverse-video menu highlight (which is
why keys looked dead -- the popup was averaged into the desktop), and it
flattened the 12x12 arrow, which is drawn white-on-black.  The pointer had not
moved off the screen; it had been averaged into the background.

**Colour cannot separate ink from paper in a two-colour frame.  Texture can.**
Measured on a real 2.10 desktop frame (640x350 = 28000 cells): the 8-pixel paper
mask `0xEF` (`####.####`) is used by 17,539 cells and its other-row partner
`0x9E` by another 4,139 -- that is the dither -- while a glyph stem, a highlight
block and the arrow each produce a mask the frame uses nowhere else.  So the two
frame types now split honestly:

* **More than two colours** (2.03): keep the 1.16.6 rule.  The paper is a colour
  pair, ink is a third colour, content is never touched.
* **Exactly two colours** (2.10, 1.01): flatten only cells whose mask is one of
  the frame's OWN recurring masks -- at least 5% of all cells, at most four
  masks, never a solid cell.  Text, highlights and the arrow stay pixel-sharp
  while the dither becomes one flat tone.  A minority phase of the dither under
  5% stays striped; measured on 2.10 that leaves the menu bar and the window
  border, with 77% of the frame flat.

`frame_paper()` also had to stop returning early for a two-colour frame: the
paper pair and its flat tone are now derived for any frame with two or more
colours, and `frame_texture()` builds the mask histogram when it counts exactly
two.

**The pointer is protected by contract, not by luck.**  `plat_gfx_keep_rect()`
(`src/plat.h`) lets the emulator declare the rectangle it has just drawn the
arrow in; the platform clears the smooth cache over it for the next flush and
forgets it afterwards (one shot, so a stale rectangle cannot keep sharp
something that has moved on).  `emu_video_flush()` calls it with the 12x12 arrow
rectangle, or an empty one when the pointer is hidden, so no future rule --
whatever it decides paper is -- can erase the cursor again.  This matters for
2.03 too: its arrow is white-on-black, i.e. paper colours, and the colour rule
was averaging it away there as well.  The host mirror applies the same rectangle
so a `UEFIDOS_GFX_DUMP` frame shows the arrow a panel would show.

Verified on the host (`UEFIDOS_SMOOTH=1` mirrors both rules): the 2.10 desktop
renders as crisp white text on flat dark grey with the dither gone, 2.03 keeps
flat grey paper with its orange list, and 1.01 stays two-colour, byte-identical
to a raw dump, arrow visible.

itest: 96 passed / 0 failed.

`BOOTX64.EFI` 300,359 B, `BOOTIA32.EFI` 291,767 B (clean build, no warnings).

## Round 78 -- Windows 2.10 is a BUS-MOUSE guest, and its driver walks away (1.16.9)

Following "鼠标指针没看见on和off都一样" -- the pointer is missing in
Windows 2.10 with SMOOTH **on and off**, so smoothing was never the cause (it
was 1.16.6's rule that ate the arrow, and 1.16.8 stopped that).

**Measured, with the two new traces.** `UEFIDOS_TRACE_MOUSE=1` now also reports
every callback the emulated driver delivers and the INT 0Dh vector at exit.
Windows 2.10 makes exactly **two** INT 33h calls in a whole session -- `AX=0014`
and then `AX=0000`, both from `9C89:0138` / `9C89:015F` with `ES:DX=9C89:01AF`
-- and then never polls again. So its `MOUSE.DRV` is not an INT 33h client at
all: it is the **Microsoft Bus Mouse (InPort)** driver, exactly as
`SYSTEM.INI`'s `[boot.description] mouse.drv=Microsoft Mouse (Bus or Serial)`
says. Disassembled, its init is:

    23F <- 91h              ; config: mode set, card active
    23D <- A5h              ; signature, read back and compared
    23E <- 10h              ; control: select
    call probe              ; file offset 0x87

and the probe (offset 0x87) unmasks IRQ2-IRQ5 in the 8259 (`in 21h`, `or al,3Ch`),
writes `23F<-91h` and `23E<-00h`, then reads `23E` in a tight loop for **three
timer ticks** (`0040:006C` gates it), ORs the low nibbles together, and does

    and bx,0x0F
    cmp bl,8
    ja  fail                ; > 8 => no card
    mov cx, cs:[0x659 + 2*bx]

with a nine-entry table behind it. Our card returns `0Fh` there (the latch
1.04's driver depends on), the nibble lands on 15, and the driver retries the
next base port and unloads -- **so Windows ends up with no mouse driver: no
pointer, no clicks, and no INT 33h polling.** That is the whole 2.10 symptom.

Forcing the nibble to `08h` (`UEFIDOS_CARD_STAT=08`) makes the probe pass and
the driver really does hook IRQ5 (`ivt0D=1B23:0014`), but it then takes exactly
**one** packet, unhooks and gives up -- so the card's data path is the next thing
to get right, and `00h/02h/04h/09h/0Ch` all fail either way. That calibrated
nibble stays available as a host-only hook; the shipped default is unchanged so
1.01/1.04/2.03 keep the behaviour they were tuned on.

**What 1.16.9 ships.** The pointer the user can actually see:

* INT 33h function 00h (reset) no longer hides the emulator's arrow. A real
  driver *displays* its pointer as part of the reset; a guest that only *probes*
  the driver (2.10's MOUSE.DRV) must not switch ours off for good. Verified on a
  real 2.10 desktop frame: the 12x12 arrow is back at 320,100.
* Function 14h ("exchange user routines") now **keeps** the far routine the
  client registers in `ES:DX`, and `mouse_inject()` calls it on events with
  `AX`=event mask, `BX`=buttons, `CX`/`DX`=column/row. Measured: 181-206
  deliveries in a 2.10 session (`cb=` in the trace). Delivery is skipped while
  the guest sits in protected mode (counted as `cb_pe`) because a real-mode far
  call cannot be pushed there.
* Event bits now use the documented layout -- 0 = moved, 1/2 = left press and
  release, 3/4 = right press and release, 5/6 = middle. The old code used
  `2+2*b` / `3+2*b`, i.e. it told a driver "left **released**" where a driver
  reads "left pressed".
* The `MOUSE` shell command reports how often the guest touched INT 33h and
  which function it asked for last, so a Windows session can be diagnosed from
  the shell afterwards instead of guessing.

itest 96 passed / 0 failed.

## Round 79 -- C++11 arrives, and the loader bug that made it impossible (1.17.0)

Not a Windows round, but it lands in the same release series, and the loader fix
below is the kind of thing that only a C++ image could expose.

**Goal.**  A real C++11 target for native apps: `RUN64 CPP11.EXE` is a
freestanding C++11 program (no CRT, no libstdc++, no libgcc) whose output is the
feature matrix, 19 groups of `[ok]`/`[fail]`.

**What the language side needed.**

* `sdk/include/cxx11/` -- our own `<vector>`, `<string>`, `<memory>`, `<array>`,
  `<algorithm>`, `<type_traits>`, `<utility>`, `<limits>`, `<initializer_list>`,
  `<new>`, `<cstdint>`, `<cstddef>`.  `-nostdinc++` makes them the only standard
  headers in scope, so a stray `#include <map>` fails at compile time instead of
  dragging libstdc++ into a `-nostdlib` link.
* `sdk/cxx/runtime.cpp` -- `operator new/delete` over a 4 MB static arena,
  `memcpy/memset/memmove/memcmp/strlen` (gcc emits calls to them even
  freestanding), `atexit`/`__cxa_atexit`/`__cxa_finalize`, `__cxa_guard_*`,
  `__cxa_pure_virtual`.
* Deliberately absent, and documented: exceptions, RTTI, iostreams, `std::map`,
  `std::function`, threads.  See `docs/cpp11.md` for the matrix and the reasons.

**Allocator, measured.**  The first build crashed inside `std::string`'s
constructor at `-O2` but worked at `-O0`/`-Os` -- gcc vectorises the copy loop
into 16-byte SSE moves, and a payload at 8 mod 16 faults.  The block header is
now 32 bytes with 16-byte-rounded sizes, so `new` gives the alignment `malloc`
would.

**Loader defect 1: static constructors never ran.**  g++ puts each translation
unit's `_GLOBAL__sub_I_*` into a `.ctors` section.  The loader mapped the image
and called the entry point, so nothing walked it: global objects were
unconstructed.  It now calls every entry of a `.ctors` PE section before the
entry point.  `-Wl,--unique=.ctors` is required, because without it ld folds that
orphan section into `.bss` and the list disappears.

**Loader defect 2: `.bss` was filled with the first bytes of the PE file.**  The
section copy read `n = raw_size ? raw_size : vsize` and then copied from
`raw_ptr` -- which is 0 for an uninitialised section.  So `.bss` received `vsize`
bytes of the image file starting at offset 0: PE headers, then `.text`.
Harmless while `.bss` held only scalars that were assigned before use; fatal once
a 4 MB zeroed arena lived there.  The allocator's head pointer came back holding
`0xe0412b4820e88348` -- the bytes of `sub $0x20,%rax; sub -0x20(%rcx),%rax` from
its own free path.  File-less sections are now skipped entirely (the whole image
is already memset to zero).

**Debugging support that found it.**  A fault in a native app kills the harness
process and takes the buffered console with it.  Host builds now install a
vectored exception handler that reports `rip`, `rip - image_base` (feed it to
`objdump -d`), the fault address and `rax`/`rcx`/`rdx` through the *unbuffered*
serial path.

**Verification.**  `CPP11.EXE` 19 ok / 0 failed; `CPP1132.EXE` builds for the
IA32 firmware; `HELLO64`/`FILET64`/`BENCH64` unchanged; itest 96 passed /
0 failed.

## Round 80 -- a network card, a virtual LAN, and a C++11 stack on top (1.18.0)

Not a Windows round either: this is the second half of the C++/network request
that shipped 1.17.0.

**What was built.**  An emulated **NE2000 (DP8390)** at I/O base `0x300`
(`src/emu/nic.c`), wired to a virtual segment inside the emulator: 10.0.2.0/24,
guest 10.0.2.15, gateway 10.0.2.2, which answers ARP, ICMP echo and UDP port 7.
The register model is the real one (page 0 / page 1, remote DMA through the data
port, the 4-byte ring header with a little-endian length, `CURR`/`BNRY`/`PSTART`/
`PSTOP`), because writing a fake card teaches nothing about why drivers are
written the way they are.

**Three ways in.**

* DP8390 register programming -- what a DOS packet driver or mTCP-style stack
  would do;
* `INT 7Fh`, a packet-driver-shaped gate (probe / reset / send / receive /
  counters / ring state) for 16-bit guests;
* `svc->net_send` / `net_recv` / `net_info` / `net_reset`, appended to the DOS
  API as version `0x0103` so nothing existing moved.

**Two deviations, both deliberate and documented.**  `CURR` starts equal to
`PSTART` (on real hardware the first frame lands one page past the reader's
boundary, which only matters when a foreign driver programs `CURR`; `ring_pop()`
resynchronises in that case), and no IRQ line exists -- the clients poll, so a
guest driver that never acknowledges cannot wedge the timer.

**Bugs found while bringing it up**, in the order they bit:

1. The virtual LAN read ARP/IP/UDP fields with the *ring's* little-endian helper.
   Every field on the wire is big-endian, so `ptype 0x0800` read back as `0x0008`
   and nothing ever matched.  There are now `rd16`/`wr16` (ring, LE) and
   `rd16be`/`wr16be` (wire, BE) with a comment saying why both exist.
2. The IPv4 replies still wrote their ethertype little-endian while the ARP
   reply had already been fixed -- so ARP worked and ICMP/UDP silently did not.
3. The guest's ARP request put the target IP where the target MAC belongs
   (`a+18` instead of `a+24`), so the request asked "who has 0.0.0.0".
4. `CURR`/`BNRY` started one page apart, so the reader looked at a page the card
   never wrote.

The lesson worth keeping: three of those four were found by making the shell
`NET` command print the *head of the last transmitted frame in hex*.  Reading
`FF FF FF FF FF FF 52 54 46 44 4F 53 08 06 00 01 08 00 06 04` told us in one line
that the frame was a correct ARP request and the parser was at fault, which is
much faster than reasoning about the stack.

**Verification.**  `NETPROBE.EXE`: 6 ok / 0 failed (ARP, ICMP echo, UDP echo,
counters both ways, no drops).  `NET` prints registers and counters.  Windows
2.10 still reaches its desktop with the card present (frame rendered and
inspected); 2.03 unchanged (same splash, same halt pattern).  itest 96 passed /
0 failed.

**Next.**  Bridge the same card to `EFI_SIMPLE_NETWORK` (raw Ethernet in, raw
Ethernet out) so a real wire becomes reachable -- nothing above `nic.c` has to
change, which is exactly why the layer was built this way.

## Round 81 -- a 16-bit guest finally drives the network card (1.19.0)

Round 80 shipped the NE2000 and three ways to talk to it, verified two of them,
and took the third (`INT 7Fh`) on trust.  `NET16.COM` (`tools/net16.asm`,
`build/mkbench.ps1`) closes that hole by driving the silicon from an emulated
8086 exactly like a real packet driver would, and it immediately found a bug:

* **`hooked_int()` in `src/emu/emu.c` did not list `0x7F`.**  Every vector the
  emulator does not service points at `MAGIC_SEG:STUB_OFF`, a lone `IRET`, and
  the dispatch shortcut returns before any handler runs — so a guest's
  `int 7Fh` returned with `AX` untouched.  The packet driver needed by every DOS
  network program was unreachable from real mode, and the native
  `svc->net_*` path (no IVT involved) worked, which is precisely why the
  1.18.0 verification missed it.  One `|| n == 0x7F` fixes it.
* Writing the test also produced two lessons kept in the source: the ring
  header address is **absolute card memory** (`page << 8`), so adding the
  window base `4000h` makes every remote-DMA read return zeros; and a diagnostic
  line (`ring bnry=.. cur=.. hdr=....  read=....`) turns that class of bug into
  one glance at `hdr=01474000 read=003C`.

The test walks both paths and asserts on the reply frame, not on the card's
opinion of itself:

    net16: ring bnry=0046 cur=0047 hdr=01474000 read=003C
    net16: [ok] register path: transmit, ring read, ICMP echo reply
    net16: packet driver MAC words 52544F53
    net16: [ok] packet driver path: probe, send, receive
    net16: checks passed 0002 of 2

`NET16.COM` is on the stick (`TOOLS\NET16.COM`) and in the release zip.  Windows
regression re-run on the same build: 2.10 still reaches its desktop
(`build/net210reg.png`), `--itest` 96 passed / 0 failed.  The two firmware images
are byte-for-byte the same size as 1.18.0 (BOOTX64.EFI 310226 B, BOOTIA32.EFI
302734 B): all fifteen serviced vectors fit in one 16-bit mask test, so adding
`0x7F` to it costs nothing.

## Round 82 -- the card reaches the real wire, and a DHCP client proves it (1.20.0)

The emulated NE2000 can now be backed by the firmware's own NIC.  `src/plat.h`
grew four hooks (`plat_net_present` / `plat_net_mac` / `plat_net_send` /
`plat_net_recv`); `uefi/efi_plat.c` implements them over
`EFI_SIMPLE_NETWORK_PROTOCOL` (Start, `Initialize(0,0)`, receive filters,
`Transmit` with `HeaderSize` = 14, polled `Receive` into aligned staging
buffers), and `host/host_plat.c` answers "no wire" so the harness keeps its
virtual LAN.  `emu/nic.c` picks the medium once per reset
(`nic_pick_media()`), relays TX through `plat_net_send()`, and moves received
frames into the ring from `nic_wire_poll()` -- one `Receive()` per millisecond,
driven from every NIC port access, every `INT 7Fh` call and every
`svc->net_recv`.

The virtual LAN also gained a DHCP server (UDP 67 -> OFFER 10.0.2.15/24, router
and DNS 10.0.2.2, lease 86400 s), the QEMU-parity hand-out that makes a DHCP
client an address-independent test: no static address is needed, so one program
proves TX and RX in the harness and on a real LAN.

`tools/netwire.asm` -> `NETWIRE.COM` (4132 bytes) is that program: it builds
Ethernet/IPv4/UDP/BOOTP by hand, broadcasts a DISCOVER through `INT 7Fh AH=02`,
polls `AH=03` once per BIOS timer tick and prints the offered address, mask,
router and DNS.  Harness run: OFFER of 10.0.2.15 / 255.255.255.0 / 10.0.2.2 /
10.0.2.2, `[ok] DISCOVER -> OFFER`.

Writing it found a real defect in the packet driver: `ring_pop()` returned `u8`,
so `INT 7Fh AH=03` truncated every frame longer than 255 bytes -- the 322-byte
OFFER arrived as 66 and was rejected.  `NET16` had only ever exchanged 60-byte
frames, which is why the bug survived.  The pop now returns `int`.

Regressions: `--itest` 96 passed / 0 failed, `NET16` 2 of 2, `NETPROBE` 6 ok /
0 failed, Windows 2.10 still reaches its desktop with a legible file list and
the pointer at 320,100.  `BOOTX64.EFI` 313822 B, `BOOTIA32.EFI` 306757 B.

## Round 83 -- the network round is checked on the wire side too (1.21.0)

Not a Windows round: no change to the emulator's 8086, video or mouse paths.
1.21.0 gives the **firmware-NIC path a synthetic wire in the harness**, so the
bridge shipped in 1.20.0 is now executed rather than merely compiled
(`docs/network.md`, "The harness wire").  A DHCP DISCOVER from `NETWIRE` comes
back as an OFFER of **192.168.1.50/24** -- an address range the in-emulator
virtual LAN cannot produce -- which proves the frame travelled through
`plat_net_send()` and back through `plat_net_recv()`.

Regression evidence for this document: Windows 2.10 still reaches its desktop
with the card present (frame rendered and inspected, pointer at 320,100),
Windows 2.03 unchanged, `--itest` 96 passed / 0 failed.

## Round 84 -- the network test learns the LAN instead of assuming it (1.22.0)

Again not a Windows round.  1.22.0 closes the gap that 1.21.0 exposed: the
harness wire executed the firmware-NIC path, but every test that used it still
had an address baked in (`NETPROBE` pings 10.0.2.2, `NETWIRE` prints whatever it
is offered).  Neither can be pointed at a real LAN and neither proves much.

`NETBOOT.EXE` (+ `NETBOOT32.EXE`) asks the LAN instead: `svc->net_mac` for the
card's own address (new `DOSAPI_VERSION` 0x0104 -- an invented MAC passes against
the emulated card, which accepts any source, and fails on real silicon, where the
server answers the `chaddr` it was given and the NIC drops replies addressed to
somebody else), then DHCP DISCOVER/OFFER, then ARP for the router from the lease,
then an ICMP echo to it.  Eight checks.  On the virtual LAN it reports
10.0.2.15/24 via 10.0.2.2, on the harness wire 192.168.1.50/24 via 192.168.1.1,
and on a home router whatever that router hands out -- one binary, three media,
no address in common.

The harness wire grew ARP and ICMP answers to go with its DHCP server
(`h_wire_respond()` in `src/host/host_plat.c`), and doing so found a real
liveness bug: `nic_wire_poll()` throttles wire polling to once per millisecond,
so a native client that calls `net_recv()` in a tight loop spends its whole poll
budget inside one millisecond and the reply that arrives later is never fetched.
`NETBOOT` failed at ARP with `tx 2, rx 1`.  Fixed with `WIRE_SKIP_EVERY 8` (a
repeat inside the same millisecond is skipped at most seven times), and the test
now prints the poll count that would have shown it.

Regression evidence for this document: Windows 2.10 still reaches its desktop
(frames dumped, 672015-byte desktop frames), Windows 2.03 unchanged, `--itest`
96 passed / 0 failed, `NETPROBE` 6 ok, `NET16` 2 of 2, `NETBOOT` 8 ok on both the
virtual LAN and the wire.

## Round 85 -- the network test learns to say where it is (1.23.0)

Still not a Windows round.  1.22.0 made `NETBOOT` ask the LAN instead of assuming
it, which exposed the last way a network test can lie: the LAN *inside the
emulator* answers ARP, ICMP and DHCP by itself, so on a machine with no cable at
all `NETBOOT` printed eight `[ok]` lines and a lease.  Everything on that screen
was true except the thing the reader cares about.

So the service table grew `net_media()` (`DOSAPI_VERSION` 0x0105) and `NETBOOT`
prints it first:

```
       medium: PHYSICAL WIRE -- frames go through the firmware NIC, link up
       firmware NIC: opened (Start + Initialize + filters)
```

or `virtual LAN inside the emulator  <-- NOT your cable` followed by a NOTE
spelling out that no frame reached a cable.  The word packs bit 0 (wire/virtual),
bit 1 (link up) and bits 8-13 (how far opening the firmware NIC got) because all
three are always wanted together.

The stage is the second half.  `plat_net_present()` returning 0 used to mean *no
network* for four completely different reasons; `snp_open()` in
`src/uefi/efi_plat.c` now records which: 1 = no boot services, 2 = the firmware
publishes no `EFI_SIMPLE_NETWORK` (no NIC driver, or none of them SNP-based),
3 = instance found but `Start`/`Initialize`/`Transmit`/`Receive`/`Mode` missing,
4 = hardware address shorter than 6 bytes, 5 = opened.  `NET` prints the stage
plus the raw `EFI_STATUS` of `Start` and `Initialize`, so a laptop with an
unbound NIC reports *which* step refused instead of "the network did not work".

Verification for this document: `--itest` 96 passed / 0 failed; `NETBOOT` 8 ok on
the in-emulator LAN (`10.0.2.15/24`, medium line says virtual + NOTE) and 8 ok on
the harness wire (`UEFIDOS_WIRE=1`, `192.168.1.50/24`, medium line says PHYSICAL
WIRE); `NETPROBE` 6 ok; `NET16` 2 of 2; Windows 2.10 still reaches its desktop
(38 frames of 672015 bytes), Windows 2.03 unchanged.

## Round 86 -- the network learns names (1.24.0)

Still not a Windows round.  The IP stack could resolve a MAC from an address,
echo across a gateway and lease an address from a DHCP server, but every entry
point started from a *number*.  `net_dns()` closes that gap: a single A query, a
parser that walks real labels and compression pointers, and two servers that
answer it -- the virtual LAN and the harness wire.

The interesting part is a bug both servers had inherited.  They built the reply
by copying the query and swapping the ports, and both read the wrong field:

```c
u16 sport = rd16be(ou + 2);   /* the DESTINATION port, i.e. 53 */
```

So the answer went out addressed to port 53, arrived, incremented the receive
counter, and the client -- polling its own ephemeral port -- never saw it.  The
symptom was `DNS: uefidos.test -- no A record came back` while `NETBOOT` also
printed `tx 4, rx 4, dropped 0`: the frame really had come back, and that is
exactly the sort of half-true evidence that sends you looking in the wrong layer.
The source port of a datagram is at offset 0 of the UDP header.

`NETBOOT` treats DNS as a check only when a name is supplied
(`RUN64 TOOLS\NETBOOT.EXE --dns www.example.com`); without it the line is
information, because no single name exists on every LAN and a test that invents
one for somebody else's network is a test that fails for the wrong reason.

Verification for this document: `--itest` 96 passed / 0 failed; `NETBOOT` 8 ok on
the in-emulator LAN (`10.0.2.15/24`, `DNS: uefidos.test -> 10.0.2.2`) and 8 ok on
the harness wire (`UEFIDOS_WIRE=1`, `192.168.1.50/24`, `-> 192.168.1.1`), and
9 ok with `--dns uefidos.test` (the resolve becomes an `[ok]` line);
`NETPROBE` 6 ok; `NET16` 2 of 2; Windows 2.10 still reaches its desktop
(51 frames of 672015 bytes), Windows 2.03 unchanged.

## Round 87 -- the firmware NIC path, finally executed (1.24.1)

Still not a Windows round, and this time the round is about a test that was
lying to us by passing.

1.20.0 shipped a bridge from the emulated card to the firmware's
`EFI_SIMPLE_NETWORK`, and 1.21.0 gave that path a wire in the host harness.  The
wire answered whatever was sent to it -- so it proved our frames were
well-formed enough to be *echoed*, and proved nothing at all about whether the
firmware would *accept* them.  QEMU 11.1 was already installed and ships an EDK2
x86_64 build, so the same `BOOTX64.EFI` went into a disk image, an e1000 was
attached, and the console came back over `-serial file:`.

Privately, the first run looked fine: `medium: PHYSICAL WIRE -- link up`,
`firmware NIC: stage 5: opened`, `MAC 52:54:00:12:34:56` (the emulated card's
own address, read out of the firmware).  Then `NET` said

```
NET: wire state 2, last tx status 0x00000002
NET: wire frames tx 0 rx 0, errors tx 1 rx 0
```

`2` is `EFI_INVALID_PARAMETER`, and the NIC was in state 2 (initialized).  Two
things were wrong, and both are visible in EDK2's source rather than guessable:

* `Transmit(This, HeaderSize = MediaHeaderSize, ...)` is not "the frame starts
  with a media header".  A non-zero `HeaderSize` means *build the header for me*
  and requires `DestAddr` and `Protocol`; with NULLs it is invalid and the buffer
  is treated as payload only.  Building complete frames means `HeaderSize = 0`.
* The receive filters asked for `UNICAST | MULTICAST | BROADCAST`.  EDK2 rejects
  `MULTICAST` with an empty address list, which leaves
  `Mode.ReceiveFilterSetting == 0`, and `Receive()` then answers
  `EFI_DEVICE_ERROR` for ever.  `UNICAST | BROADCAST` is all this stack needs.

A third one turned up immediately afterwards, and it is the one worth keeping:
`net_dns()` waited 64 *polls*.  A poll is microseconds; a real resolver is tens
of milliseconds.  Against the harness's canned answer that passed, and against
the internet it printed "no A record came back" -- an opinion about our own
patience.  It now waits on the BIOS tick and retransmits once a second.

After the three fixes, on genuine firmware:

```
NETBOOT: 8 ok, 0 failed
       address 10.0.2.15  mask 255.255.255.0  router 10.0.2.2  dns 10.0.2.3
       echo reply #1 in 1 poll(s), 64 bytes on the wire
NETBOOT: 9 ok, 0 failed
       DNS: www.example.com -> 172.66.147.243
NET: wire frames tx 12 rx 12, errors tx 0 rx 0
```

`NET` also grew the diagnostics that made this a one-hour investigation instead
of a guessing game: `wire state`, `last tx status`, `last rx status`,
`hdr/maxpkt/iftype/hwaddr`, `filters mask` and `filters status`.  The rule this
round produced: when a device refuses, print the firmware's own reason
(structured `EFI_STATUS`), not a count of refusals.

Verification for this document: `--itest` 96 passed / 0 failed; `NETBOOT` 8 ok on
the in-emulator LAN and 8 ok on the harness wire, 9 ok with `--dns` on both;
`NETBOOT` 8 ok and 9 ok (`DNS: www.example.com -> 172.66.147.243`) under QEMU +
EDK2 with an e1000; `NETPROBE` 6 ok; `NET16` 2 of 2; Windows 2.10 still reaches
its desktop (51 frames of 672015 bytes).
## Round 88 -- a run you can hand back (1.25.0)

Not a Windows round either.  Every network result so far ended as a green screen
on somebody else's machine, described to me in words, which is a strange thing
to call verification.

`--log FILE` now tees the console into a file from inside the SDK runtime
(`rt_write_stdout()` in `sdk/include/uefidos/runtime.h`), so `RUN64
TOOLS\NETBOOT.EXE --log \NETLOG.TXT` leaves the whole run on the stick, medium
line included; `tools/nettest.bat` runs `NET` plus both NETBOOT passes and types
both logs; and the QEMU + EDK2 recipe from Round 87 became
`tools/verify_net_vm.py`, which builds the image, boots the same `BOOTX64.EFI`
once with an e1000 and once with virtio-net behind QEMU's own network (a DHCP
server, a DNS relay and an ICMP responder we did not write), reads the console
off COM1 and asserts every expected line -- `e1000 PASS / virtio PASS`, or a
non-zero exit.  That is the regression that would have caught all three 1.24.1
bugs in a minute.

Writing it found two small bugs worth keeping.  `puts(buf)` on a plain `char`
array deduced `S = char[64]`, beat the `const char *` overload and then asked
the array for `c_str()`; the fix is the trailing return type
`-> decltype(s.c_str(), void())`.  And every log file printed through `TYPE`
came out double-spaced: the DOS layer stores a text file as CRLF while
`plat_putc()` already expands LF into CRLF, so the old "emit CR before a lone
LF" rule sent `<CR><CR><LF>` to the console.  `type_one()` in
`src/shell/shell.c` now decides a pending CR from the next byte and emits a
single LF per source line break, so CRLF, a lone CR and a lone LF all give one
break, and a CR split across a 512-byte read still works.

`--itest` 96 passed, 0 failed.  `NETTEST.BAT` on the virtual LAN: `8 ok` then
`9 ok`, both logs written and readable.  The Windows guests are untouched.

The new tool earned its keep on its first run.  `plat_net_send()` handed the
firmware whatever length the stack had built, and Ethernet's minimum frame is
60 bytes: an ARP request is 42, so on virtio-net the driver passed it through
unchanged and the user-mode stack behind it dropped the frame as malformed.  The
guest's other frames are big enough by accident -- DHCP 342 bytes, a DNS query
exactly 60 -- which made the symptom absurdly specific: on virtio the guest got
its DHCP lease and its DNS answer and no ARP reply at all, while the same
binary passed on e1000.  `plat_net_send()` pads to 60 now, where a NIC would,
and `python tools\verify_net_vm.py` reports `e1000 PASS / virtio PASS`.


## Round 88 -- TCP, and the first feature here that worked first try (1.26.0)

The IP stack could send datagrams (`net_udp_send`) and ask a name (`net_dns`),
and it could not hold a conversation: no stream, so no HTTP and nothing else a
program actually does with a network.  Round 88 adds the client half of TCP to
`sdk/include/uefidos/net.h`.

* `net_conn { peer, dport, sport, snd_nxt, rcv_nxt, state }` with one rule:
  `snd_nxt` is the number of the *next byte*, so SYN and FIN each consume one
  number and data consumes its length.
* `net_tcp_open()` (SYN retransmitted every 18 ticks until 110 ticks, about
  6 s), `net_tcp_send()` (`PSH|ACK`, MSS 1400), `net_tcp_recv()` (in order only;
  a segment that is not next is answered with the ACK we have and dropped),
  `net_tcp_close()` (`FIN|ACK`), and `net_http_get()` above them.
* The checksum needs the IPv4 pseudo-header, which `net_cksum()` cannot carry,
  so `net_tcp_cksum()` sums src + dst + protocol + length first.

Testability was the real work.  A client with no server cannot be tested, so
both media got the smallest useful one: `vnet_tcp()` in `src/emu/nic.c`
(10.0.2.2:80) and `h_wire_tcp_reply()` in `src/host/host_plat.c`
(192.168.1.1:80, `UEFIDOS_WIRE=1`).  Each answers SYN with SYN|ACK, sends one
canned `HTTP/1.0 200 OK` page whose body names its medium, and closes the way an
HTTP/1.0 server does.  `NETBOOT --http HOST [--path /x]` then runs the whole
conversation and asserts that the answer starts with `HTTP/` -- not that
"something came back", which a RST or a stray ARP reply also satisfies.

Results: virtual LAN `TCP: GET / from 10.0.2.2 -> HTTP/1.0 200 OK (93
bytes)`, harness wire `-> HTTP/1.0 200 OK (94 bytes)`, `NETBOOT: 9 ok, 0 failed`
on both media, 10 ok with `--dns` and `--http` together.

Then the run that mattered failed.  Under QEMU + EDK2 the same binary reached a
real web server's handshake and then printed `-- no HTTP answer` with
`tcp debug: segments 3, first 0 byte(s)`: three segments matched the connection,
none carried a byte.  `net_tcp_recv()` was handing the caller's buffer to the
poll, so any segment bigger than the caller's free space was dropped and -- worse
-- never acknowledged, which made the peer retransmit it for ever.  Our two test
servers send 93 and 94 bytes; a real server sends a full MSS, and the first
segment of that page was 1400 bytes against a 512-byte request buffer.  The fix
is `net_conn.rx[NET_TCP_MSS]`: take one whole segment off the wire, acknowledge
it, serve the caller out of the buffer in pieces, and advertise a window of
exactly that size.  Afterwards: `TCP: GET / from www.example.com -> HTTP/1.1 200
OK  (511 bytes)`.

`python tools\verify_net_vm.py` now asserts `NETBOOT: 10 ok, 0 failed` and
`HTTP/1.` on e1000 and on virtio-net, so the automated firmware regression
covers DNS *and* TCP against the open internet without a machine on a cable --
which is also the honest way to say that the canned answers were never going to
catch this one.  `--itest` 96 passed, 0 failed; Windows 2.10 still reaches its
desktop.

## Round 89 -- a browser, and what Windows 1.04 can actually run (1.27.0)

The request that started this round was "make a browser, port Google's, and run
it in Windows 1.04 -- doesn't 1.04 support colour?".  The colour part is right:
this guest reaches its desktop in EGA colour with a working mouse, and that has
been true since Round 70.  The Chrome part is not a matter of effort, and the
useful work was to say so once, precisely, and then build the thing that *can*
run (`docs/browser.md` has the full argument):

  * Windows 1.04 is 16-bit real mode on top of MS-DOS: 1 MB of address space, a
    usable ~640 KB, no protected mode, no paging, no preemption.
  * Chrome needs a 64-bit address space, an MMU (V8 writes code pages and then
    executes them), threads with futexes, process isolation for the sandbox,
    Skia and a compositor, and hundreds of megabytes before it draws anything.
  * Those are not difficulty ratings; the primitives it is written against do
    not exist on the machine.  The same objection, one size smaller, rules out
    Lynx and Dillo too.

What shipped instead is `BROWSE.EXE` (`sdk/examples/netbrowse.cpp`): a text
browser on the native 64-bit path over the stack 1.26.0 finished -- DHCP for an
address, DNS for a name, TCP for the connection, HTTP/1.0 for the document, then
a renderer that strips tags, skips `<script>`/`<style>` bodies, decodes
entities, wraps to 78 columns at a space, numbers every anchor and keeps an
eight-page history.  `--dump` renders one page and exits (a browser that needs a
human cannot be a regression test), `--link N` follows a link without a
keyboard, `--log FILE` leaves the whole run in a file.

The keyboard is why DOS API went to 1.06.  A native program could write to the
console but had no way to *read* it: `putc` existed, a blocking `getkey` did
not.  `getkey(u8 *scan)` is implemented as `emu_key_wait()`, which reads the
same BIOS keyboard buffer `INT 16h AH=00` gives a 16-bit guest, with the
harness's guard timer so an unattended run cannot hang -- one keyboard, two
worlds.

Verified on all three media.  On the virtual LAN the emulator's own server now
serves an HTML index with two links (it used to serve a one-line plain-text
page, which exercised none of the renderer), and the browser prints the page,
the link table, and follows a link on request.  On the harness wire the same
pipeline runs through `plat_net_send`/`plat_net_recv` against a differently
worded server at 192.168.1.1.  Under QEMU + EDK2 with an e1000 and a virtio-net
the browser fetched the **real** `example.com` through QEMU's user-mode network:
`DNS: example.com -> 172.66.147.243`, `HTTP 200`, 892 bytes, `Example Domain`
rendered, zero failures -- `python tools\verify_browse_vm.py` asserts it and
exits non-zero otherwise.

Two bugs came out of the runs, and both are the kind only a real document
finds.  The wrap rule broke at column 78 wherever it happened to land, so
"This" became "T" / "his" on screen; it now breaks at the last space and lets a
word with nowhere to break run over instead of being cut.  And one virtio run
returned an empty page after a successful handshake -- a flake, not a logic
error, but a browser that reports a flake as a failure is a browser nobody can
use on a cable either, so a second attempt now happens before the failure line
(and the failure line prints `tcp debug: segments N, first M byte(s)`, the four
numbers that separate "the ACK never came" from "the peer sent nothing").

The C++ standard library grew the rest of the way to what a program of this size
needs (`docs/cpp11.md` has the matrix): `<map>` (unbalanced search tree with
parent links, so iterators survive inserts), `<functional>` (`std::function`
with a 16-byte inline buffer and a heap path, plus the arithmetic and
comparison functors), `<tuple>` (`get<I>` through one base class per element,
which is how a C++11 implementation gets it for free) and `<cstring>` (the
`mem*`/`str*` set a freestanding build must supply, `memmove` included because
overlapping ranges are what a renderer does all day).  `CPP11.EXE` now runs 23
groups, all passing, on both the `-m64` and `-m32` builds.

What this round did **not** do: a browser inside Windows 1.04.  Windows 1.x can
run DOS applications full-screen, so the only route there is a 16-bit DOS-mode
browser over the `INT 7Fh` packet driver -- and the 16-bit side currently stops
at `NETWIRE.COM`'s DHCP exchange and `NET16.COM`'s DP8390 register work.  That
is a project of its own, and `docs/browser.md` records where it would start.

## Round 90 -- Windows 1.04, reinstalled with a colour display (1.28.0)

The ask was to reinstall Windows 1.04 choosing a colour screen and see whether a
colour desktop appears.  It does -- and the way in matters, because Windows 1.x
has no `.DRV` file to edit after the fact.

**How 1.04 stores its display driver.** `WIN.INI` has no `display=` key, the
kernel opens no `.DRV` at run time (file tracing on both the CGA and the EGA
builds shows only `WIN100.OVL`, `WIN.INI`, the `.FON` files and `WIN100.BIN`),
and `WIN100.BIN` contains no driver names at all.  SETUP *merges* the chosen
driver into the kernel: the EGA-high-res install has `WIN.COM` 5002 /
`WIN100.OVL` 220160, the CGA install 4879 / 216512.  So the display type can only
be changed by running SETUP again.

**Running SETUP.** The install set is `F:\1231\_tmp\win104\d1..d7.img` (360 KB
disks) with 1.44 MB rebuilds `h1..h7.img` beside them.  Two traps:

* a 360 KB image in a 1.44 MB drive fails large reads -- `SETUP.EXE` dies with
  `General failure reading drive A` even though `DIR A:` lists the disk fine.
  Use the 1.44 MB rebuilds.
* the first read after any `change floppy0` fails once; settle the media with a
  `DIR A:` before starting SETUP.

Answer sequence that works (`build/q104.py` drives the QEMU monitor,
`build/inst104.py` is the scripted variant):

```
a: -> SETUP -> C (continue) -> ENTER (C:\WINDOWS) -> C -> ENTER (US keyboard)
-> 2 (Microsoft Mouse, Bus/Serial) -> <graphics> -> ENTER
-> Build disk -> Utilities disk -> N (no printer) -> Font disk
-> Desktop Applications -> Write disk
```

The graphics list matters:

| # | choice | driver | mode |
|---|--------|--------|------|
| 1 | IBM CGA / COMPAQ | CGA.DRV | 640x200x2 (mono) |
| 3 | EGA with Monochrome Display | EGAMONO.DRV | 640x350x2 |
| 4 | EGA with Enhanced Color Display (B/W only) | EGAHIBW.DRV | 640x350x2 |
| 5 | EGA with Enhanced Color Display or PC Color Display | EGALORES.DRV | 320x200x16 |
| 6 | EGA (more than 64K) with Enhanced Color Display | EGAHIRES.DRV | 640x350x16 |

**Option 5 gives a colour desktop.**  `build/q104_62.png` is the QEMU screendump
of the freshly installed system: white window body, blue title bar with
`MS-DOS Executive`, yellow menu bar, cyan/green borders, black text -- sixteen
colours, legible text, the file list of `C:\WINDOWS` in three columns.  That is
Windows 1.04 in colour, installed from its own SETUP disks, on this emulator's
disk format.

**Option 6 (640x350x16) does not come out right.**  SETUP merges it (OVL grows to
220160, `WIN.COM` to 5002) and QEMU renders a colour desktop whose *layout* is
correct but whose glyphs are noise -- the fonts the hires driver wants are not
the ones the merge produced.  Not pursued: option 5 already answers the question.

**On UEFI-DOS itself the colour install does not paint.**  Booted from a
UEFI-DOS image built out of the installed tree, Windows 1.04 runs, sets mode 6
(the splash), then mode 3, then mode 6 again, and idles in its
`INT 21h AH=4F/AH=1A` loop with a blank 640x200 screen; `UEFIDOS_TRACE_VID` shows
no other video call and `UEFIDOS_TRACE_PORTS` shows no EGA register write at all.
So the colour display driver stops before it switches modes -- an emulator gap,
not a DOS gap, since the *CGA* install of the same version reaches its desktop
here.  It is the next thing to chase in this line of work, and it is written down
here rather than left as a surprise.

The CGA desktop of the same release still boots in UEFI-DOS, and the colour
install's file set is kept at `F:\1231\_tmp\w104lo` (extracted from
`F:\1231\_tmp\win104\hd.img`).

## Round 91 -- the firmware NIC reported from real hardware (1.28.1)

First real-machine result of the network work: NETBOOT.EXE took over the
motherboard firmware's NIC and printed the card's real MAC, but the link was
DOWN -- the machine is a Wi-Fi laptop, and SNP reports no carrier for a wireless
adapter.  Two fixes: a NIC with no carrier no longer swallows the run (frames
stay on the in-emulator LAN and the medium line says why, `NET_MEDIUM_NIC_DOWN`
bit 2), and `snp_open()` now walks *every* SNP handle preferring one whose media
is present instead of taking whichever instance `LocateProtocol()` handed back --
which is how a dock or USB Ethernet adapter would have been missed.  Reproduced
in the harness with `UEFIDOS_WIRE=down`.  Details in `docs/network.md`.

## Round 92 -- which card was that? (1.28.2)

The real laptop's two interfaces were identified from the host OS: a Realtek
PCIe GbE (wired, `30-C5-99-0F-F9-4C`) with **no cable in it**, and a Realtek
8852CE Wi-Fi (`9C-C7-D3-8B-CC-CE`) carrying the network at 192.168.1.228 with
gateway/DHCP 192.168.1.1.  So the "link DOWN" reported last round had the
simplest possible cause, and SNP would report the same for the Wi-Fi adapter in
any case.  `NET` now lists every firmware interface with its MAC and carrier
state and marks the one the run is using (`plat_net_ifaces()`,
`plat_net_iface()`), so the next real-machine report names the card instead of
leaving it to be guessed.  Details in `docs/network.md`.
