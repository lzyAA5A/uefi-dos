# NOTE: this is the versioned copy of build\stage_usb.ps1 (build\ is gitignored).
# The three Windows trees it copies are extracted install media and are NOT in
# the repository; point $w101 / $w104 / $w203 at your own copies.

# Stage the USB stick content in build\usb (what gets copied to the stick).
#
# Contents: UEFI-DOS loaders, three Windows trees (1.01, 1.04, 2.03), the
# tools directory (autobanch + the test programs), and a README that also covers
# the "the BIOS will not boot it" cases (Secure Boot, CSM, boot-menu entry).
$ErrorActionPreference = 'Stop'
Set-Location 'F:\1231\UEFI-DOS'

$stage = 'build\usb'
$w101  = 'F:\1231\_tmp\win\w101mouse\WINDOWS'
$w104  = 'F:\1231\_tmp\win104\tree\WINDOWS'
$w203  = 'F:\1231\_tmp\w203loo\WINDOWS'
# Windows/286 2.10: the tree SETUP built (C:\WINDOWS of the installed image)
# plus the drivers/fonts SETUP copies at the very end, which our scripted run
# never reached -- see docs/windows1x.md Round 71.
$w210  = 'F:\1231\_tmp\w210run\WINDOWS'
# 2.03 exits right after its splash often enough when SYSTEM.INI names
# fonthi.fon that the tree staged here is the one that names the low-res
# fonts; point $w203 at any other installed tree to experiment.
if (-not (Test-Path $w203)) { $w203 = 'F:\1231\_tmp\w203full\WINDOWS' }

if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Path "$stage\EFI\BOOT", "$stage\TOOLS" -Force | Out-Null

# --- boot loaders (built from the current source tree) ----------------------
Copy-Item build\BOOTX64.EFI, build\BOOTIA32.EFI "$stage\EFI\BOOT\" -Force

# --- the Windows trees, each in its own directory ---------------------------
foreach ($pair in @(@('W101', $w101), @('W104', $w104), @('W203', $w203), @('W210', $w210))) {
    $dst = Join-Path $stage $pair[0]
    if (-not (Test-Path $pair[1])) { "MISSING tree: $($pair[1])"; continue }
    New-Item -ItemType Directory -Path $dst -Force | Out-Null
    Copy-Item (Join-Path $pair[1] '*') $dst -Recurse -Force
    "staged $($pair[0]) <- $($pair[1])"
}

# --- tools ------------------------------------------------------------------
$tools = @('AUTOBANC.COM', 'XMSTEST.COM', 'NET16.COM', 'NETWIRE.COM','WINBENCH.EXE', 'ARENA.COM', 'EGATEST.COM', 'INFO.COM', 'CAL.COM', 'SUM.COM', 'HEX.COM',
           'CLOCK.COM', 'HELLO.COM', 'MOUSETST.COM', 'CGATEST.COM', 'CGATEXT.COM',
           'VRAM.COM', 'VESATEST.COM', 'GFXTEST.COM', 'KEYTEST.COM', 'DOS4TEST.COM')
foreach ($t in $tools) {
    $src = "build\$t"
    if (Test-Path $src) { Copy-Item $src "$stage\TOOLS\$t" -Force } else { "MISSING $src" }
}
# native 32/64-bit benchmarks and the C++11 feature check (sdk/build_sdk.ps1)
foreach ($t in @('BENCH64.EXE', 'BENCH32.EXE', 'CPP11.EXE', 'CPP1132.EXE', 'NETPROBE.EXE',
                 'NETBOOT.EXE', 'NETBOOT32.EXE', 'BROWSE.EXE', 'BROWSE32.EXE',
     'BROWSEG.EXE', 'BROWSEG32.EXE')) {
    $src = "build\sdk\$t"
    if (Test-Path $src) { Copy-Item $src "$stage\TOOLS\$t" -Force } else { "MISSING $src" }
}

function WriteLf([string]$path, [string[]]$lines) {
    [System.IO.File]::WriteAllText((Join-Path (Get-Location) $path), (($lines -join "`n") + "`n"),
        (New-Object System.Text.ASCIIEncoding))
}

WriteLf "$stage\CONFIG.SYS" @(
    'FILES=40',
    'LASTDRIVE=D',
    'EXECHIGH=ON',
    'MOUSESPEED=2'
)

WriteLf "$stage\AUTOEXEC.BAT" @(
    'ECHO.',
    'ECHO   UEFI-DOS 1.28.0 on real hardware -- booted from this USB stick',
    'ECHO   ==========================================================',
    'ECHO.',
    'ECHO   BENCH    autobanch: 16 tests in 16/64-bit, saved to B+date.TXT',
    'ECHO   WIN101   Windows 1.01  (desktop + pointer)',
    'ECHO   WIN104   Windows 1.04  (desktop + pointer, needs SETVER 3.30)',
    'ECHO   WIN203   Windows 2.03  (286, EGA 640x350 -- SMOOTH ON for grey)',
    'ECHO   WIN210   Windows 2.10  (286, EGA 640x350, legible text)',
    'ECHO   MOUSE    what the firmware says about the mouse (10 s probe)',
    'ECHO   CLOCK    which clock this machine gave us (run it if time misbehaves)',
    'ECHO   MEM8     walk the 8 GB extended-memory pool (writes and verifies)',
    'ECHO   XMSTEST  XMS driver from inside DOS (extended memory, 16-bit side)',
    'ECHO.',
    'ECHO   NET      which medium the network card is on: MAC, link, counters',
    'ECHO   NETBOOT  DHCP an address, then ARP + ping it -- works on any LAN',
    'ECHO      RUN64 TOOLS\NETBOOT.EXE --http www.example.com  (TCP: fetch a page)',
    'ECHO   NETWIRE  DHCP DISCOVER through the card -- proves the real wire',
    'ECHO   NET16    drive the DP8390 registers from a 16-bit DOS program',
    'ECHO   (NETWIRE needs a DHCP server on the LAN; any home router is one)',
    'ECHO   (NETBOOT is the friendlier one: RUN64 TOOLS\NETBOOT.EXE)',
    'ECHO   NETTEST  all network tests in one go -- writes NETLOG.TXT to keep',
    'ECHO.',
    'ECHO   TOOLS\   test programs (MOUSETST, CGATEST, VRAM, VESATEST ...)',
    'ECHO   TYPE README.TXT',
    'ECHO.',
    'PATH \TOOLS',
    'SETVER WIN.COM 3.30',
    'SETVER WIN100.BIN 3.30',
    'SETVER WIN200.BIN 3.30',
    'SETVER MSDOS.EXE 3.30'
)

# The shell's batch runner has no IF and skips GOTO lines (see run_batch_text in
# src/shell/shell.c), so these stay straight-line: change directory, start WIN.
WriteLf "$stage\WIN101.BAT" @(
    'ECHO Starting Windows 1.01 ...',
    'CD \W101',
    'WIN'
)

WriteLf "$stage\WIN104.BAT" @(
    'ECHO Starting Windows 1.04 ...',
    'CD \W104',
    'WIN'
)

WriteLf "$stage\WIN210.BAT" @(
    'ECHO Starting Windows 2.10 (286) ...',
    'REM  2.10 checks for DOS 3.0 or higher and is happy with ours, so no',
    'REM  SETVER lines are needed here (unlike 1.01/1.04/2.03).',
    'REM  It paints its greys as 1-pixel dithers; average them into flat grey.',
    'SMOOTH ON',
    'CD \W210',
    'WIN'
)

WriteLf "$stage\WIN203.BAT" @(
    'ECHO Starting Windows 2.03 (286) ...',
    'SETVER WIN.COM 3.30',
    'SETVER WIN200.BIN 3.30',
    'SETVER MSDOS.EXE 3.30',
    'REM 2.03 paints its greys as 50% dithers; average them so the desktop reads',
    'REM as grey instead of stripes.  WIN101/WIN104 stay pixel-sharp.',
    'SMOOTH ON',
    'CD \W203',
    'WIN'
)

# One file, three views of the same machine: 16-bit through the emulator,
# then the same box natively in 64 bits.  Both append to B<yymmdd>.TXT, so
# the timings end up on one page.
WriteLf "$stage\BENCH.BAT" @(
    'ECHO ==== UEFI-DOS performance probe ====',
    'ECHO   16-bit real mode (this is the Windows 1.x path) ...',
    'TOOLS\AUTOBANC',
    'ECHO',
    'ECHO   64-bit native ...',
    'RUN64 TOOLS\BENCH64.EXE',
    'ECHO',
    'ECHO   BENCH32.EXE is the 32-bit twin, but a 64-bit kernel runs only',
    'ECHO   64-bit images: boot BOOTIA32.EFI to use it.',
    'ECHO',
    'ECHO ==== results file ====',
    'TYPE B*.TXT'
)

$readme = @(
    'UEFI-DOS -- USB stick',
    '=====================',
    '',
    'This stick boots UEFI-DOS on x86-64 or x86 UEFI firmware:',
    '  EFI\BOOT\BOOTX64.EFI   64-bit firmware',
    '  EFI\BOOT\BOOTIA32.EFI  32-bit firmware',
    'The firmware is the only requirement: no BIOS, no CSM, no install,',
    'no boot manager.  The rest of the stick is C:.',
    '',
    'WHAT IS ON IT',
    '  W101\   Windows 1.01   -- desktop and pointer work',
    '  W104\   Windows 1.04   -- desktop and pointer work (the SETVER 3.30',
    '                           lines are already in AUTOEXEC.BAT)',
    '  W203\   Windows 2.03   -- 286 build, EGA 640x350 desktop; see below',
    '  W210\   Windows 2.10   -- 286 build, EGA 640x350, text is legible; see below',
    '  TOOLS\  AUTOBANC.COM   autobanch, the performance test',
    '  TOOLS\  ARENA.COM     walks the DOS memory chain (INT 21h AH=52h)',
    '          MOUSETST.COM   INT 33h mouse test',
    '          CGATEST.COM    CGA 320x200x4 colour test',
    '          VRAM.COM       video RAM / mode dump',
    '          VESATEST.COM   VESA BIOS extension report',
    '          BENCH.BAT / WIN101.BAT / WIN104.BAT / WIN203.BAT / WIN210.BAT',
    '          NETTEST.BAT  (the network self-test; leaves NETLOG.TXT)',
    '',
    'IF YOU SEE "Secure Boot Violation / Invalid signature detected"',
    '---------------------------------------------------------------',
    'That is the firmware refusing this loader because it is not signed by',
    'Microsoft -- and it is good news about everything else: the firmware found',
    'EFI\BOOT\BOOTX64.EFI on this stick and tried to start it, so the filesystem,',
    'the partition and the boot entry are all fine.  Only the signature failed.',
    '',
    'ASUS TUF / ROG laptop (TUF Gaming F16, "TianXuan 6 Pro"):',
    '  power on and tap F2, press F7 for Advanced Mode, then',
    '    Security -> Secure Boot -> Secure Boot Control = Disabled',
    '  and F10 to save and exit.  Plug the stick in again and pick',
    '  "UEFI: 1401" in the boot menu (F8 on ASUS).',
    '',
    'If "Secure Boot Control" is greyed out, in this order:',
    '  a) Boot menu -> Fast Boot = Disabled, save, back to Security.',
    '  b) Security -> Secure Boot -> Key Management -> "Delete all Secure Boot',
    '     Keys" (this puts the firmware in Setup Mode, where unsigned loaders',
    '     run), save, then try the stick again.',
    '  c) Security -> Secure Boot -> "Secure Boot Mode" = Custom, then back to',
    '     Standard with Control = Disabled.',
    '',
    'Windows is otherwise unaffected; re-enabling Secure Boot later restores the',
    'old behaviour ("Restore Factory Keys").  If this laptop uses BitLocker or',
    'Windows device encryption, have the recovery key at hand before changing',
    'Secure Boot settings.',
    '',
    'IF THE BIOS DOES NOT OFFER THE STICK',
    '------------------------------------',
    '1. SECURE BOOT.  This is the usual reason.  BOOTX64.EFI is not signed by',
    '   Microsoft, so a Secure Boot machine refuses it without saying much.',
    '   Turn Secure Boot OFF (Security -> Secure Boot -> Disabled), or put the',
    '   firmware in "Other OS" / setup-mode trust, then try again.',
    '2. CSM / LEGACY.  UEFI-DOS is a pure UEFI application: there is no boot',
    '   sector, so Legacy/CSM-only mode cannot start it.  Set the firmware to',
    '   UEFI mode (CSM off, "Boot mode: UEFI only").',
    '3. PICK THE "UEFI:" ENTRY.  The boot menu usually lists the stick twice:',
    '   once as "UEFI: 1401" (this one) and once as a legacy device (which',
    '   cannot work).  Some firmware hides the UEFI entry until CSM is off.',
    '4. FAST BOOT / USB.  With Fast Boot on, some boards skip USB enumeration.',
    '   Turn Fast Boot off and/or enable "USB legacy support" for the setup',
    '   screens only.',
    '5. PORT.  Front-panel USB3 ports on some boards are not enumerated by the',
    '   firmware before the boot menu; use a rear (chipset) port, ideally USB2.',
    '6. PARTITION TYPE.  This volume is FAT32.  A few firmwares only boot from',
    '   a partition whose type byte is EFh (EFI System) rather than 0Ch',
    '   (FAT32 LBA); if everything above fails, reformat with a tool that makes',
    '   an EFI System Partition, or patch the MBR type byte to EF.',
    '',
    'WHAT IT CAN DO ON REAL HARDWARE',
    '  video   the firmware own GOP mode is used; a 640x200 CGA picture is',
    '          upscaled (integer scale, up to 4x) and centred 4:3',
    '  mouse   EFI_SIMPLE_POINTER_PROTOCOL, i.e. any USB mouse the firmware',
    '          supports, presented to programs as a Microsoft bus mouse',
    '          (MOUSETST / Windows 1.x pointer)',
    '  colour  CGA 320x200x4 colours, plus text',
    '  speed   run BENCH: 16-bit, 32-bit and 64-bit probes, one result file',
    '  memory  MEM8  (the shell) walks an 8 GB extended-memory pool: it claims',
    '          all of it, writes and verifies 64 MB, and also checks the very',
    '          last 64 KB -- past 4 GB -- which is the proof that the pool is',
    '          33 bits wide.  Only the pages a program really writes cost RAM.',
    '          XMSTEST.COM does the same from inside DOS through the standard',
    '          XMS ABI (INT 2Fh AX=4310h): version, free, allocate, move in,',
    '          move back, compare, 32-bit offset, free.',
    '  network NET (the shell) prints the emulated NE2000: I/O base, MAC,',
    '          ring pointers and counters; NETPROBE.EXE drives the same card',
    '          from a native program, and NET16.COM does it from 16-bit DOS',
    '          twice over -- once by programming the DP8390 registers itself',
    '          (remote DMA, TBCR/TXP, ISR PTX, then reading the reply out of',
    '          the ring through BNRY/CURR) and once through the INT 7Fh packet',
    '          driver.  Both send a real ICMP echo to 10.0.2.2 and check the',
    '          reply that comes back: "checks passed 0002 of 2".',
    '          NETWIRE.COM broadcasts a DHCP DISCOVER and prints the OFFER it',
    '          gets back -- no static IP needed, so on a machine whose',
    '          firmware has a NIC the frame really leaves through it.  NET',
    '          says which medium is live: "virtual LAN" or "physical wire".',
    '          NETBOOT.EXE is the same question asked from the native side,',
    '          and it is the network test to run on real hardware: it takes',
    '          the address DHCP gives it, resolves the router by ARP and pings',
    '          it -- no 10.0.2.x anywhere, so it cannot pass by accident.  8',
    '          checks: RUN64 TOOLS\NETBOOT.EXE',
    '          Its FIRST lines say where the card is: "medium: PHYSICAL WIRE"',
    '          plus the firmware-NIC stage (5 = opened), or "virtual LAN inside',
    '          the emulator  <-- NOT your cable" when the firmware has no NIC --',
    '          the emulator LAN answers ARP/ping/DHCP itself, so a green run',
    '          there proves the emulator, not your cable.  NET prints the same',
    '          stage 1..5 with the Start/Initialize EFI_STATUS codes.',
    '  clock   CLOCK measures the platform clock against the firmware own',
    '          Stall() -- if a guest clock ever misbehaves (a benchmark never',
    '          filling its window, a clock applet that sits there), run this',
    '          FIRST: it prints the number that is wrong.',
    '',
    'IF THE MOUSE DOES NOT MOVE',
    '--------------------------',
    'Type MOUSE at the C: prompt.  It prints, first, what the firmware',
    'published:',
    '  simple-pointer=1 (in use)   the firmware gave us a relative pointer --',
    '                              the usual answer for a USB mouse',
    '  absolute-pointer=1         an absolute device (tablet, some touchpads)',
    '  both 0                     no pointing device at all in the firmware',
    'Then it lists each device it holds (moves=, last=) -- that table is what',
    'says WHICH handle is moving -- and for ten seconds prints one line per',
    'second (events / moving / total dx,dy / buttons).  Move the mouse and',
    'click while it runs.',
    '',
    'The table is printed BEFORE and AFTER the ten seconds, so one run tells you',
    'what each device did.  last= is what we pass to the guest, raw= is what the',
    'firmware itself reported, and the last line says whether the PS/2 fallback',
    '(the i8042 controller) decoded any packet.',
    '',
    'If the pointer moves but jumps around: only ONE device moves the pointer',
    'per poll (the one that moved most), because firmware often publishes the',
    'same mouse twice and adding both doubled every movement.  A handle that',
    'repeats the same counts for a third of a second is treated as stuck and',
    'ignored.',
    '',
    '  counts appear      the firmware side is fine; the problem is then the',
    '                     guest side -- report the numbers',
    '  one axis only      every count arrives on X and Y stays 0: that was a',
    '                     wrong structure layout in 1.10.0 and is fixed here',
    '  clicks dead        the pointer moves but a button does nothing: that',
    '                     was the whole 1.10.x story, and it had TWO causes.',
    '                     1.10.1 fixed the structure that made the pointer',
    '                     travel on one line; 1.10.2 fixed the guest side --',
    '                     Windows only reads a packet that also reports',
    '                     movement, so the card sends one count with the',
    '                     button, signed by the transition (press +1,',
    '                     release -1), which cancels out and leaves the',
    '                     pointer still; 1.10.3 fixed the firmware side --',
    '                     one phantom pointing handle that kept reporting',
    '                     "left held" froze the button value for the whole',
    '                     machine, because the buttons of every handle were',
    '                     OR-ed together.  A device may now only speak about',
    '                     buttons once it has proven itself (it moved, or its',
    '                     own buttons changed), and the MOUSE probe ends with',
    '                     a verdict line:',
    '',
    '                       mouse: buttons seen during the probe: N change(s)',
    '',
    '                     Press and hold the left button WHILE the probe runs.',
    '                     N > 0 means the firmware does deliver buttons and a',
    '                     click missing in a guest is a guest-side bug -- send',
    '                     me that line.  N = 0 means the firmware never gives',
    '                     any application a button, which no emulator can fix:',
    '                     then try Fast Boot off and the mouse plugged in',
    '                     before power-on, and read the device table the probe',
    '                     prints (btn= / chg= / [live] / [not proven]).',
    '',    '  no protocol (0)    the firmware never initialised the mouse: Fast Boot',
    '                     off, plug the mouse in before powering on, and avoid',
    '                     hubs and USB-C docks for the test',
    '  protocol but 0      the driver was bound to a device that is not the',
    '                     mouse (typically the built-in I2C touchpad).  Plug in',
    '                     a USB mouse and reboot so the firmware scans it.',
    '',
    'A laptop touchpad wired to I2C is not reachable from a UEFI application:',
    'the firmware usually does not publish it, and it never reaches the PS/2',
    'controller either, so a real USB mouse is the reliable answer.',
    '',
    'WINDOWS 1.x AND THE MOUSE',
    '-------------------------',
    'Both builds now move, click and drag: single click selects, double',
    'click launches an application (Calculator, Calendar, ...), and the',
    'menu bar works the classic way -- press on the title, drag into the',
    'drop-down, release on the item.  A plain click on a menu title opens',
    'the menu only while the button is held, which is how Windows 1.x',
    'tracked menus.',
    '',    'BENCHMARKS -- WHERE THE NUMBERS GO',
    '----------------------------------',
    'BENCH runs the probes and writes every figure into ONE file on this stick,',
    'named B plus today s date (B261128.TXT for 28 Nov 2026):',
    '',
    '  TOOLS\AUTOBANC.COM   16-bit real mode, the Windows 1.x path.  Sixteen',
    '                       one-second windows: ALU, MUL, DIV, memory copy /',
    '                       fill / read, INT 21h calls, disk read, x87 FPU',
    '                       chain, FSQRT, a 640x200 frame written by hand, CGA',
    '                       text fill, sieve of Eratosthenes, insertion sort,',
    '                       CRC16, 8x8 matrix multiply',
    '  TOOLS\BENCH64.EXE    64-bit native (started with RUN64), TSC-timed:',
    '                       ALU, MUL, DIV, copy, fill, double FPU chain, Newton',
    '                       sqrt, sin/cos chain, memchr scan, sieve to 65536,',
    '                       insertion sort 1024, CRC32, 32x32 matrix multiply;',
    '                       then MEMORY (fill/copy/read at 64K/256K/1M, a 1M',
    '                       pointer-chase latency in ns/hop, strided read)',
    '                       and IPC -- 64 dependency-chained instructions run',
    '                       twice, once turbo and once after ~3 s of load, with',
    '                       instructions/s, the clock read from the MSR at the',
    '                       end of each window, IPC to three decimals, and the',
    '                       loaded/light drift ratio',
    '  TOOLS\BENCH32.EXE    the 32-bit twin of BENCH64, but a 64-bit kernel',
    '                       runs only 64-bit images: it needs the 32-bit',
    '                       loader (EFI\BOOT\BOOTIA32.EFI)',
    '',
    'C++11 -- A REAL COMPILER TARGET, NOT A TOY',
    '  RUN64 TOOLS\CPP11.EXE    runs the C++11 feature check: 19 groups print',
    '                       [ok]/[fail] (classes, virtual dispatch, templates,',
    '                       lambdas, move semantics, std::vector/string/array,',
    '                       unique_ptr/shared_ptr, initializer_list, enum class,',
    '                       user-defined literals, static ctors, allocator).',
    '                       Heap is a 4 MB static arena, 0 leaked bytes at exit.',
    '  docs\cpp11.md        the feature matrix, the exact g++ command line, and',
    '                       what is deliberately missing (exceptions, RTTI,',
    '                       iostreams, threads, std::map).',
    '',
    'NETWORK -- A CARD IN THE MACHINE, NOT A GUESS',
    '  RUN64 TOOLS\NETPROBE.EXE  emulated NE2000 (DP8390) at I/O 300h with a',
    '                       deterministic virtual LAN inside the emulator',
    '                       (10.0.2.0/24, guest .15, gateway .2): resolves the',
    '                       gateway by ARP, pings it, and echoes a UDP datagram',
    '                       off port 7 -- 6 checks, all [ok] with no cable.',
    '  RUN64 TOOLS\\NETBOOT.EXE   the same card, but it learns the LAN instead',
    '                       of assuming it: DHCP DISCOVER/OFFER, then ARP for',
    '                       the router it was told about, then an ICMP echo to',
    '                       it -- 8 checks.  This is the one to run on real',
    '                       hardware: nothing is hardcoded, and the report',
    '                       prints the address, mask, router and DNS it got.',
    '                       First line is the medium: PHYSICAL WIRE (with the',
    '                       firmware-NIC stage) or "virtual LAN inside the',
    '                       emulator  <-- NOT your cable" plus a NOTE.',
    '  NET                  card registers, MAC, ring pointers and counters.',
    '  docs\network.md      register map, ring protocol, the INT 7Fh packet',
    '                       driver, and how to bridge it to the firmware SNP.',
    '',
    'TYPE B*.TXT prints the file (TYPE accepts wildcards).  Compare two machines',
    'line by line; AUTOBANC total summed rate is a rough single figure.',
    '',
    'ABOUT WINDOWS 2.03',
    '  The 2.03 media is the installer set, so this directory was assembled by',
    '  hand.  Since UEFI-DOS 1.14.3 the kernel boots: WIN203 starts WIN.COM,',
    '  loads WIN200.BIN, sets EGA 640x350 (mode 10h) and shows the MS-DOS',
    '  Executive desktop.  Mouse and keyboard work.',
    '',
    '  WHY THE DESKTOP LOOKS STRIPED',
    '  2.03 display driver (inside WIN200.OVL) paints its grey areas as 50%',
    '  dither patterns -- that is what early Windows did, and a 640x350 CRT',
    '  averaged them into grey.  At 4x upscale they read as stripes.  Type',
    '    SMOOTH ON',
    '  to average each upscaled pixel with its right/lower neighbour (dithers',
    '  become flat grey), and SMOOTH OFF to go back.  SMOOTH=ON in CONFIG.SYS',
    '  makes it the default.  Windows 1.01 and 1.04 are unaffected.',
    '  WIN203.BAT already does this for you; start 2.03 with WIN203.',
    '',
    'UEFI-DOS is MIT licensed. This stick is disposable: rewriting it is fine.'
)
Set-Content -Path "$stage\README.TXT" -Value $readme -Encoding Ascii

$files = Get-ChildItem $stage -Recurse -File
"staged total: $($files.Count) files, " + [math]::Round((($files | Measure-Object Length -Sum).Sum / 1MB), 2) + " MB"

# The benchmark batch lives in toolsench.bat so it can grow without editing
# this script; copy it over whatever we staged above.
$benchSrc = Join-Path $PSScriptRoot '..\tools\bench.bat'
if (Test-Path $benchSrc) {
    Copy-Item $benchSrc (Join-Path $PSScriptRoot 'usb\BENCH.BAT') -Force
}

# The network self-test is a tree file too, so it can grow without this script.
$netSrc = Join-Path $PSScriptRoot '..\tools\nettest.bat'
if (Test-Path $netSrc) {
    Copy-Item $netSrc (Join-Path $PSScriptRoot 'usb\NETTEST.BAT') -Force
}
