# UEFI-DOS build script (PowerShell, Windows).
# Builds the x86_64 UEFI application, the Windows host test harness and
# (optionally) a bootable FAT32 image.
#
# Toolchain discovery (override with environment variables if yours differ):
#   UEFIDOS_GCC_DIR  directory holding gcc.exe / objdump.exe (default: MSYS2 mingw64)
#   UEFIDOS_PYTHON   python interpreter used to generate test programs and images
#   UEFIDOS_DOS211   path to a real MS-DOS 2.11 floppy image; when set it is
#                    copied into the test image as DOS211.IMG for the mount
#                    tests.  No such image ships with this repository.
param(
    [switch]$SkipImage,
    [switch]$SkipHost,
    [string]$Dos211Image = $env:UEFIDOS_DOS211
)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$Mingw = if ($env:UEFIDOS_GCC_DIR) { $env:UEFIDOS_GCC_DIR } else { 'C:\msys64\mingw64\bin' }
$Gcc = Join-Path $Mingw 'gcc.exe'
$Objdump = Join-Path $Mingw 'objdump.exe'
if (-not (Test-Path $Gcc)) { $Gcc = 'gcc' }          # fall back to PATH
if (-not (Test-Path $Objdump)) { $Objdump = 'objdump' }
$Python = if ($env:UEFIDOS_PYTHON) { $env:UEFIDOS_PYTHON } else { 'python' }
$Build = Join-Path $Root 'build'
New-Item -ItemType Directory -Force -Path $Build | Out-Null
Push-Location $Root
try {
    $cflags = @(
        '-m64','-O2','-std=gnu11','-ffreestanding','-Wall','-Wextra',
        '-fno-asynchronous-unwind-tables','-fno-unwind-tables',
        '-fno-stack-protector','-fno-builtin','-mno-red-zone','-mno-stack-arg-probe',
        '-fno-ident','-Isrc'
    )
    $sources = @(
        'src/uefi/main.c',
        'src/uefi/efi_plat.c',
        'src/common/util.c',
        'src/common/divdi3.c',
        'src/common/cp437.c',
        'src/common/font8x8.c',
        'src/fs/fat.c',
        'src/kernel/dos.c',
        'src/shell/shell.c',
        'src/api/dosapi.c',
        'src/api/native.c',
        'src/emu/emu.c',
        'src/emu/int21.c',
            'src/emu/fcb.c',
        'src/emu/int2f.c', 'src/emu/int33.c',
        'src/emu/dpmi.c'
    )
    $objs = @()
    foreach ($s in $sources) {
        $o = Join-Path $Build ((Split-Path $s -Leaf) -replace '\.c$', '.u.o')
        & $Gcc @cflags -c $s -o $o
        if ($LASTEXITCODE -ne 0) { throw "compile failed: $s" }
        $objs += $o
    }
    $efi = Join-Path $Build 'BOOTX64.EFI'
    & $Gcc '-m64' '-nostdlib' '-o' $efi '-Wl,--subsystem,10' '-Wl,-e,efi_main' '-Wl,--no-insert-timestamp' '-Wl,--enable-reloc-section' @objs '-lgcc'
    if ($LASTEXITCODE -ne 0) { throw 'link failed' }
    Write-Host "built: $efi"
    $hdr = & $Objdump -p $efi | Select-String 'Subsystem|DllCharacteristics|Entry'
    $hdr | ForEach-Object { Write-Host $_ }

    # ---- IA32 (32-bit UEFI) build ----
    $cflags32 = @('-m32','-O2','-std=gnu11','-ffreestanding','-Wall','-Wextra',
        '-fno-asynchronous-unwind-tables','-fno-unwind-tables',
        '-fno-stack-protector','-fno-builtin','-mno-stack-arg-probe',
        '-fno-ident','-Isrc')
    $objs32 = @()
    foreach ($s in $sources) {
        $o = Join-Path $Build ((Split-Path $s -Leaf) -replace '\.c$', '.i.o')
        & $Gcc @cflags32 -c $s -o $o
        if ($LASTEXITCODE -ne 0) { throw "compile32 failed: $s" }
        $objs32 += $o
    }
    $efi32 = Join-Path $Build 'BOOTIA32.EFI'
    & $Gcc '-m32' '-nostdlib' '-o' $efi32 '-Wl,--subsystem,10' '-Wl,-e,efi_main' '-Wl,--no-insert-timestamp' @objs32
    if ($LASTEXITCODE -ne 0) { throw 'link32 failed' }
    Write-Host "built: $efi32"
    (& $Objdump -p $efi32 | Select-String 'Subsystem|Base Relocation|Entry') | ForEach-Object { Write-Host $_ }

    if (-not $SkipHost) {
        $hflags = @('-m64','-O2','-std=gnu11','-Wall','-Wextra','-DUEFIDOS_HOST','-Isrc')
        $hsources = @(
            'src/host/host_main.c',
            'src/host/host_plat.c',
            'src/host/dual_test.c',
            'src/host/fat16_test.c',
            'src/fs/fat.c',
            'src/kernel/dos.c',
            'src/shell/shell.c',
            'src/api/dosapi.c',
            'src/api/native.c',
            'src/emu/itest.c',
            'src/emu/emu.c',
            'src/common/font8x8.c',
            'src/emu/int21.c',
            'src/emu/fcb.c',
            'src/emu/int2f.c', 'src/emu/int33.c',
            'src/emu/dpmi.c'
        )
        $hostExe = Join-Path $Build 'hosttest.exe'
        & $Gcc @hflags @hsources '-o' $hostExe
        if ($LASTEXITCODE -ne 0) { throw 'host build failed' }
        Write-Host "built: $hostExe"
    }

    # ---- AUTOBANC.COM: the benchmark tool --------------------------------
    # A 16-bit DOS .COM assembled from tools/autobanch.asm.  The mingw binutils
    # here link PE only (no ELF emulation), so the .COM is produced by linking a
    # PE image with .text at 0x100 and then stripping it down to that one
    # section; the recipe is written up at the top of tools/autobanch.asm.
    {
        $As = Join-Path $Mingw 'as.exe'
        $Ld = Join-Path $Mingw 'ld.exe'
        $Oc = Join-Path $Mingw 'objcopy.exe'
        $benchSrc = Join-Path $Root 'tools/autobanch.asm'
        if ((Test-Path $As) -and (Test-Path $Ld) -and (Test-Path $Oc) -and (Test-Path $benchSrc)) {
            $bo   = Join-Path $Build 'autobanch.o'
            $bpe  = Join-Path $Build 'autobanch.pe'
            $bcom = Join-Path $Build 'AUTOBANC.COM'
            & $As '--32' '-o' $bo $benchSrc
            if ($LASTEXITCODE -ne 0) { throw 'autobanch assemble failed' }
            & $Ld '-m' 'i386pe' '-Ttext' '0x100' '--image-base' '0' '-nostdlib' '-o' $bpe $bo
            if ($LASTEXITCODE -ne 0) { throw 'autobanch link failed' }
            & $Oc '-O' 'binary' '--only-section=.text' $bpe $bcom
            if ($LASTEXITCODE -ne 0) { throw 'autobanch objcopy failed' }
            Write-Host "built: $bcom"

            # XMSTEST.COM -- the XMS / extended-memory probe, same recipe
            $xmSrc = Join-Path $Root 'tools/xmstest.asm'
            if (Test-Path $xmSrc) {
                $xo   = Join-Path $Build 'xmstest.o'
                $xpe  = Join-Path $Build 'xmstest.pe'
                $xcom = Join-Path $Build 'XMSTEST.COM'
                & $As '--32' '-o' $xo $xmSrc
                if ($LASTEXITCODE -ne 0) { throw 'xmstest assemble failed' }
                & $Ld '-m' 'i386pe' '-Ttext' '0x100' '--image-base' '0' '-nostdlib' '-o' $xpe $xo
                if ($LASTEXITCODE -ne 0) { throw 'xmstest link failed' }
                & $Oc '-O' 'binary' '--only-section=.text' $xpe $xcom
                if ($LASTEXITCODE -ne 0) { throw 'xmstest objcopy failed' }
                Write-Host "built: $xcom"
            }

            # ARENA.COM -- walks the DOS MCB chain (INT 21h AH=52h) so the
            # arena a program sees on real hardware can be inspected; same
            # as/ld/objcopy recipe as the two above.
            $arSrc = Join-Path $Root 'tools/arena.asm'
            if (Test-Path $arSrc) {
                $ao   = Join-Path $Build 'arena.o'
                $ape  = Join-Path $Build 'arena.pe'
                $acom = Join-Path $Build 'ARENA.COM'
                & $As '--32' '-o' $ao $arSrc
                if ($LASTEXITCODE -ne 0) { throw 'arena assemble failed' }
                & $Ld '-m' 'i386pe' '-Ttext' '0x100' '--image-base' '0' '-nostdlib' '-o' $ape $ao
                if ($LASTEXITCODE -ne 0) { throw 'arena link failed' }
                & $Oc '-O' 'binary' '--only-section=.text' $ape $acom
                if ($LASTEXITCODE -ne 0) { throw 'arena objcopy failed' }
                Write-Host "built: $acom"
            }

            # EGATEST.COM -- drives the EGA planar pipeline (mode 10h) with
            # patterns whose expected picture is known, so "the 2.03 screen
            # looks wrong" can be answered with the card instead of Windows.
            $egSrc = Join-Path $Root 'tools/egatest.asm'
            if (Test-Path $egSrc) {
                $eo   = Join-Path $Build 'egatest.o'
                $epe  = Join-Path $Build 'egatest.pe'
                $ecom = Join-Path $Build 'EGATEST.COM'
                & $As '--32' '-o' $eo $egSrc
                if ($LASTEXITCODE -ne 0) { throw 'egatest assemble failed' }
                & $Ld '-m' 'i386pe' '-Ttext' '0x100' '--image-base' '0' '-nostdlib' '-o' $epe $eo
                if ($LASTEXITCODE -ne 0) { throw 'egatest link failed' }
                & $Oc '-O' 'binary' '--only-section=.text' $epe $ecom
                if ($LASTEXITCODE -ne 0) { throw 'egatest objcopy failed' }
                Write-Host "built: $ecom"
            }
        }
    }

    # ---- BENCH32.EXE / BENCH64.EXE: the native probes ----------------------
    # Built by sdk/build_sdk.ps1 (freestanding PE, no CRT); copied here so that
    # make_release.ps1 finds them next to the other bundled tools.
    {
        $sdkScript = Join-Path $Root 'sdk/build_sdk.ps1'
        $gccExe = Join-Path $Mingw 'gcc.exe'
        if ((Test-Path $sdkScript) -and (Test-Path $gccExe)) {
            & $sdkScript -Gcc $gccExe -OutDir $Build
            Write-Host 'built: BENCH32.EXE / BENCH64.EXE (with the SDK examples)'
        } else {
            Write-Host 'skip BENCH32/64: sdk/build_sdk.ps1 or gcc not available'
        }
    }

    if (-not $SkipImage) {
        $img = Join-Path $Build 'UEFIDOS.img'
        $generators = @(
            @{ script = 'tools/make_hello.py';    what = 'demo COM/EXE programs' },
            @{ script = 'tools/make_pm_tests.py'; what = 'protected-mode and DPMI test' },
            @{ script = 'tools/make_fcb_test.py'; what = 'FCB test program' },
            @{ script = 'tools/make_tools.py';    what = 'bundled utility set' }
    @{ script = 'tools/make_keytest.py';  what = 'keyboard scan-code probe' }
    @{ script = 'tools/make_cgatext.py';  what = 'CGA graphics-mode text probe' }
    @{ script = 'tools/make_tailtest.py'; what = 'command-tail (PSP:0080h) probe' }
        @{ script = 'tools/make_gfx_test.py'; what = 'graphics mode probes (mode 13h + VESA)' }
    @{ script = 'tools/make_cwd_test.py'; what = 'INT 21h AH=47h / AH=57h probe' }
        @{ script = 'tools/make_video_test.py'; what = 'CGA mode 4 and INT 33h mouse probes' }
        @{ script = 'tools/make_dos4_test.py'; what = 'DOS 4.0 conformance probe' }
        )
        foreach ($g in $generators) {
            $gp = Join-Path $Root $g.script
            if (-not (Test-Path $gp)) { Write-Host "skip $($g.what): $($g.script) not present"; continue }
            & $Python $gp $Build
            if ($LASTEXITCODE -ne 0) { throw "$($g.what) generation failed" }
        }
        # native 64-bit SDK examples (sdk/): PE images run on the real CPU
        $sdkScript = Join-Path $Root 'sdk/build_sdk.ps1'
        if ((Test-Path $sdkScript) -and (Test-Path $Gcc)) {
            & powershell -NoProfile -ExecutionPolicy Bypass -File $sdkScript -Gcc $Gcc -OutDir $Build
            if ($LASTEXITCODE -ne 0) { throw 'native SDK examples failed to build' }
        } else {
            Write-Host 'skip native SDK examples'
        }

        # Optional hook: pull a curated third-party game/tool set from local DOS
        # disk images.  Nothing of that kind ships with this repository, so this
        # only runs when you drop in tools/import_cardputer.py yourself.
        $importScript = Join-Path $Root 'tools/import_cardputer.py'
        if (Test-Path $importScript) {
            & $Python $importScript 2>&1 | Select-Object -Last 1 | Write-Host
        }

        $programs = @('HELLO.COM','TELETYPE.COM','MZEXE.EXE','RUNNER.COM','VRAM.COM',
                      'UPCALL.COM','DTATEST.COM','I2FTEST.COM','DPMITEST.COM','FCBTEST.COM',
                      'INFO.COM','CLOCK.COM','HEX.COM','SUM.COM','CAL.COM','KEYTEST.COM','TAILCHK.COM',
                            'GFXTEST.COM','VESATEST.COM','DOS4TEST.COM',
                            'CGATEST.COM','MOUSETST.COM','CWDCHK.COM','CGATEXT.COM')
        # the native SDK examples are PE images, not DOS programs: optional
        $nativePrograms = @()
        foreach ($p in @('HELLO64.EXE','HELLO32.EXE','FILET64.EXE','FILET32.EXE')) {
            if (Test-Path (Join-Path $Build $p)) { $nativePrograms += $p }
        }
        foreach ($prog in $programs) {
            if (-not (Test-Path (Join-Path $Build $prog))) { throw "missing generated program: $prog" }
        }
        $extraFiles = @()
        foreach ($prog in $programs) { $extraFiles += @('--file', "$Build/$prog=$prog") }
        foreach ($prog in $nativePrograms) { $extraFiles += @('--file', "$Build/$prog=$prog") }
        # autobanch is optional: it needs binutils (as/ld/objcopy) to be built
        if (Test-Path (Join-Path $Build 'AUTOBANC.COM')) {
            $extraFiles += @('--file', "$Build/AUTOBANC.COM=AUTOBANC.COM")
        }
        if (Test-Path (Join-Path $Build 'XMSTEST.COM')) {
            $extraFiles += @('--file', "$Build/XMSTEST.COM=XMSTEST.COM")
        }
        if (Test-Path (Join-Path $Build 'WINBENCH.EXE')) { $extraFiles += 'WINBENCH.EXE' }
        if (Test-Path (Join-Path $Build 'ARENA.COM')) {
            $extraFiles += @('--file', "$Build/ARENA.COM=ARENA.COM")
        }
        if (Test-Path (Join-Path $Build 'EGATEST.COM')) {
            $extraFiles += @('--file', "$Build/EGATEST.COM=EGATEST.COM")
        }

        $autoexecLines = @(
            'VER','DIR','TYPE HELLO.TXT','HELLO','TELETYPE','MZEXE','RUNNER','VRAM',
            'APITEST','UPCALL','DTATEST','I2FTEST','DPMITEST','DOS4TEST',
            'MD TEMP','COPY HELLO.TXT TEMP\COPY.TXT','TYPE TEMP\COPY.TXT','DEL TEMP\COPY.TXT','RD TEMP',
            'ECHO WRITE-OK'
        )
        if ($Dos211Image -and (Test-Path $Dos211Image)) {
            $extraFiles += @('--file', "$Dos211Image=DOS211.IMG")
            $autoexecLines += @('MOUNT A: DOS211.IMG','DIR A:','COPY HELLO.TXT A:UP.TXT',
                                'TYPE A:UP.TXT','DEL A:UP.TXT','ECHO FLOPPY-WRITE-OK','ECHO FLOPPY-OK')
        } else {
            Write-Host 'note: UEFIDOS_DOS211 is not set, so the test image ships without a'
            Write-Host '      2.11 floppy: the MOUNT/floppy-write checks will be skipped.'
        }
        if ($nativePrograms -contains 'HELLO64.EXE') { $autoexecLines += @('RUN64 HELLO64.EXE') }
        if ($nativePrograms -contains 'HELLO32.EXE') { $autoexecLines += @('RUN64 HELLO32.EXE') }
        if ($nativePrograms -contains 'FILET64.EXE') { $autoexecLines += @('RUN64 FILET64.EXE -w NATBIG.TXT 3000','RUN64 FILET64.EXE -s NATBIG.TXT','RUN64 FILET32.EXE -w NATBIG.TXT 3000','RUN64 FILET32.EXE -s NATBIG.TXT','DEL NATBIG.TXT') }
        if (Test-Path (Join-Path $Build 'SECOND.img')) {
            $autoexecLines += @('DRIVES','DIR D:','TYPE D:\SECOND.TXT','ECHO SECOND-DRIVE-OK')
        }
        $autoexecLines += @('DIR *.TXT','CONFIG','FCBTEST','INFO','CAL','SUM HELLO.TXT','HEX HELLO.TXT','SHUTDOWN')

        $imported = Join-Path $Build 'imported'
        if (Test-Path $imported) {
            foreach ($f in Get-ChildItem $imported -File | Sort-Object Name) {
                $extraFiles += @('--file', "$($f.FullName)=$($f.Name)")
            }
        }
        # a second disk: proves D: enumeration (attached as a second IDE disk by
        # run_uefi.ps1 / run_tests.ps1 and mounted by dos_mount_all())
        $img2 = Join-Path $Build 'SECOND.img'
        & $Python (Join-Path $Root 'tools/make_image.py') $img2 --size-mb 48 --noboot `
            --text 'SECOND.TXT=this volume is D:, not C:' --autoexec 'REM second disk' | Out-Null
        if ($LASTEXITCODE -ne 0) { throw 'second image build failed' }
        Write-Host "built: $img2"

        & $Python (Join-Path $Root 'tools/make_image.py') $img --boot $efi --boot-ia32 $efi32 --size-mb 64 `
            --text "HELLO.TXT=Hello UEFI-DOS!`n" --dir 'TESTDIR' --text 'TESTDIR/INNER.TXT=inner file' `
            --text 'CONFIG.SYS=FILES=20\nFCBS=4\nLASTDRIVE=D\nDEVICE=NONE\n' `
            @extraFiles `
            --autoexec ($autoexecLines -join "`n")
        if ($LASTEXITCODE -ne 0) { throw 'image build failed' }
        Write-Host "built: $img"
    }
} finally {
    Pop-Location
}
