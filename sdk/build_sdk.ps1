# Build the native SDK examples with the local MinGW-w64 toolchain (Windows host).
# Unix/macOS users should use sdk/Makefile with a mingw-w64 cross compiler.
#
# Two flavours are built:
#   C    examples with gcc   (freestanding, no CRT, -std=gnu11)
#   C++11 examples with g++  (-std=c++11, -fno-exceptions -fno-rtti, plus the
#                             freestanding runtime in sdk/cxx/runtime.cpp)
param(
    [string]$Gcc = 'C:\msys64\mingw64\bin\gcc.exe',
    [string]$Gxx = '',
    [string]$OutDir = 'build\sdk'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
Set-Location $root
if (-not (Test-Path $Gcc)) { throw "gcc not found: $Gcc" }
if (-not $Gxx) { $Gxx = Join-Path (Split-Path -Parent $Gcc) 'g++.exe' }
New-Item -ItemType Directory -Force $OutDir | Out-Null

$cflags = @(
    '-O2', '-std=gnu11', '-ffreestanding', '-Wall', '-Wextra',
    '-fno-builtin', '-fno-stack-protector', '-fno-asynchronous-unwind-tables',
    '-fno-unwind-tables', '-fno-ident', '-fno-pic', '-Isdk/include'
)
# -Wl,--unique=.ctors keeps the C++ static-constructor list a real PE section;
# without it ld folds .ctors into another section and the loader cannot find the
# static initialisers (a C++ app then runs with unconstructed globals).
$ldflags = @(
    '-nostdlib', '-Wl,--subsystem,10', '-Wl,-e,uefidos_main',
    '-Wl,--unique=.ctors', '-Wl,--enable-reloc-section', '-Wl,--no-insert-timestamp'
)

$ctargets = @(
    @{ name = 'HELLO64.EXE'; machine = '-m64'; src = 'sdk/examples/hello64.c' },
    @{ name = 'HELLO32.EXE'; machine = '-m32'; src = 'sdk/examples/hello64.c' },
    @{ name = 'FILET64.EXE'; machine = '-m64'; src = 'sdk/examples/filetool.c' },
    @{ name = 'FILET32.EXE'; machine = '-m32'; src = 'sdk/examples/filetool.c' },
    @{ name = 'BENCH64.EXE'; machine = '-m64'; src = 'sdk/examples/bench.c' },
    @{ name = 'BENCH32.EXE'; machine = '-m32'; src = 'sdk/examples/bench.c' }
)
foreach ($t in $ctargets) {
    $out = Join-Path $OutDir $t.name
    Write-Host "SDK: $($t.name)"
    & $Gcc @cflags @($t.machine) @ldflags -o $out $t.src
    if ($LASTEXITCODE -ne 0) { throw "sdk build failed for $($t.name)" }
    Write-Host ("SDK: {0} ({1} bytes)" -f $out, (Get-Item $out).Length)
}

# ---- C++11 ---------------------------------------------------------------
if (Test-Path $Gxx) {
    $cxxflags = @(
        '-O2', '-std=c++11', '-ffreestanding', '-Wall', '-Wextra',
        '-fno-exceptions', '-fno-rtti', '-fno-threadsafe-statics',
        '-fno-builtin', '-fno-stack-protector', '-fno-asynchronous-unwind-tables',
        '-fno-unwind-tables', '-fno-ident', '-fno-pic',
        # -nostdinc++ makes our own <vector>/<string>/... in sdk/include/cxx11 the
        # only standard headers in scope, so nothing can pull in libstdc++.
        '-nostdinc++', '-Isdk/include/cxx11', '-Isdk/include'
    )
    $cxxtargets = @(
        @{ name = 'CPP11.EXE'; machine = '-m64'; src = 'sdk/examples/cpp11.cpp' },
        @{ name = 'CPP1132.EXE'; machine = '-m32'; src = 'sdk/examples/cpp11.cpp' },
        @{ name = 'NETPROBE.EXE'; machine = '-m64'; src = 'sdk/examples/netprobe.cpp' },
        # NETBOOT learns the LAN instead of assuming it (DHCP -> ARP -> ICMP), so
        # it is the network test that also passes on a real cable.  32-bit build
        # included: the DHCP code is plain arithmetic and a long is 32 bits in
        # both, so the two binaries must agree on the wire.
        @{ name = 'NETBOOT.EXE'; machine = '-m64'; src = 'sdk/examples/netboot.cpp' },
        @{ name = 'NETBOOT32.EXE'; machine = '-m32'; src = 'sdk/examples/netboot.cpp' },
        # BROWSE is the browser: DHCP -> DNS -> TCP -> HTTP -> rendered text.
        # It is the first SDK app that needs the keyboard (link numbers, back,
        # reload), which is why DOS API 1.06 added getkey().  The name is 8.3
        # on purpose: the FAT12/16 image in the release zip keeps short names
        # only, and a 9-character "NETBROWSE.EXE" arrived there as NETBRO~1.EXE.
        @{ name = 'BROWSE.EXE'; machine = '-m64'; src = 'sdk/examples/netbrowse.cpp' },
        @{ name = 'BROWSE32.EXE'; machine = '-m32'; src = 'sdk/examples/netbrowse.cpp' },
@{ name = 'BROWSEG.EXE'; machine = '-m64'; src = 'sdk/examples/netgfx.cpp' },
@{ name = 'BROWSEG32.EXE'; machine = '-m32'; src = 'sdk/examples/netgfx.cpp' }
    )
    foreach ($t in $cxxtargets) {
        $out = Join-Path $OutDir $t.name
        Write-Host "SDK: $($t.name) (C++11)"
        & $Gxx @cxxflags @($t.machine) @ldflags -o $out $t.src sdk/cxx/runtime.cpp
        if ($LASTEXITCODE -ne 0) { throw "sdk C++ build failed for $($t.name)" }
        Write-Host ("SDK: {0} ({1} bytes)" -f $out, (Get-Item $out).Length)
    }
} else {
    Write-Host "SDK: g++ not found ($Gxx) -- C++11 examples skipped"
}
