# Assemble a runnable Windows 2.03 tree + FAT image from the media copy that the
# earlier rounds exploded into F:\1231\_tmp\win203x (flat names: "WINDOWS_X.EXE"
# means WINDOWS\X.EXE, a bare name was a root-of-diskette file).
#
# The media is the *installer* set: it has WIN.CNF (the loader template) but no
# WIN.COM and no SYSTEM.INI, because SETUP.EXE creates both.  This script does
# what SETUP would do for the "IBM PC, XT, AT" + CGA profile -- copy the machine
# profile's drivers under their canonical names and write SYSTEM.INI -- so that
# WIN.COM can be tried without driving the interactive installer.
#
#   pwsh build\mk203.ps1            # tree -> F:\1231\_tmp\w203full, image -> build\w203full.img
param(
    [string]$Src  = 'F:\1231\_tmp\win203x',
    [string]$Root = 'F:\1231\_tmp\w203full',
    [string]$Img  = 'build\w203full.img',
    [int]$SizeMb  = 64
)
$ErrorActionPreference = 'Stop'
Set-Location 'F:\1231\UEFI-DOS'

if (Test-Path $Root) { [System.IO.Directory]::Delete($Root, $true) }
$win = Join-Path $Root 'WINDOWS'
New-Item -ItemType Directory -Path $win -Force | Out-Null

# --- every media file lands in \WINDOWS (the install directory SETUP.INF names)
$skip = @('CONFIG.SYS', 'AUTOEXEC.BAT', 'EFI', 'PIF')
$n = 0
# Two passes, because the flattened dump of the media carries placeholder stubs
# named WINDOWS_<NAME> (WINDOWS_MSDOS.EXE is ONE byte).  Copying in directory
# order let that stub overwrite the real 46224-byte MS-DOS Executive and
# SYSTEM.INI's shell=msdos.exe then pointed at a 1-byte program.  Real names
# win; a WINDOWS_ name only fills a gap (or replaces another stub).
foreach ($f in Get-ChildItem $Src -File) {
    if ($skip -contains $f.Name.ToUpper()) { continue }
    if ($f.Name.ToUpper().StartsWith('WINDOWS_')) { continue }
    [System.IO.File]::Copy($f.FullName, (Join-Path $win $f.Name), $true)
    $n++
}
foreach ($f in Get-ChildItem $Src -File) {
    if (-not $f.Name.ToUpper().StartsWith('WINDOWS_')) { continue }
    $name = $f.Name.Substring(8)
    $dst = Join-Path $win $name
    if ((Test-Path $dst) -and ((Get-Item $dst).Length -gt 200)) { continue }
    [System.IO.File]::Copy($f.FullName, $dst, $true)
    $n++
}
# never leave a placeholder behind
foreach ($f in Get-ChildItem $win -File) {
    if ($f.Length -lt 200) { Write-Host ("  stub in tree: " + $f.Name + " (" + $f.Length + " bytes)") }
}

# --- what SETUP does with the [machine] profile: canonical driver names
# EGAHIRES (640x350x16) is what UEFI-DOS now renders: the emulator has the
# planar card, and it looks far better than the 2-colour CGA profile.
$map = @{ 'egahires.drv' = 'display.drv'; 'usa.drv' = 'keyboard.drv' }
foreach ($k in $map.Keys) {
    $s = Join-Path $win $k
    if (Test-Path $s) { [System.IO.File]::Copy($s, (Join-Path $win $map[$k]), $true) }
}
# WIN.COM is WIN.CNF plus the DOS-side loader; the media's own built copy wins
# if it is there, otherwise copy the template exactly as SETUP would.
if (-not (Test-Path (Join-Path $win 'WIN.COM'))) {
    [System.IO.File]::Copy((Join-Path $win 'WIN.CNF'), (Join-Path $win 'WIN.COM'), $true)
}

# --- SYSTEM.INI: [boot] names the drivers the [machine] profile selected
$sysini = @'
[boot]
system.drv=system.drv
keyboard.drv=keyboard.drv
mouse.drv=mouse.drv
display.drv=display.drv
sound.drv=sound.drv
comm.drv=comm.drv
fonts.fon=fontlo.fon
fixedfon.fon=fontlo.fon
oemfonts.fon=fontlous.fon
shell=msdos.exe
mouse=1

[386enh]
32BitDiskAccess=off
'@
Set-Content -Path (Join-Path $win 'SYSTEM.INI') -Value $sysini -Encoding Ascii

# --- boot files at the volume root
Set-Content -Path (Join-Path $Root 'CONFIG.SYS') -Value @'
FILES=40
BUFFERS=20
LASTDRIVE=D
MOUSESPEED=2
'@ -Encoding Ascii
Set-Content -Path (Join-Path $Root 'AUTOEXEC.BAT') -Value @'
@ECHO OFF
PROMPT $P$G
PATH \WINDOWS;\TOOLS
CD \WINDOWS
ECHO Windows 2.03 (286, EGA 640x350) -- loading...
WIN
'@ -Encoding Ascii

"staged $n media files into $win"

# --- FAT image from the tree
$py = 'C:\Users\asus\AppData\Local\Programs\Python\Python310\python.exe'
Remove-Item $Img -ErrorAction SilentlyContinue
Start-Process -FilePath $py -ArgumentList @(
    'tools\make_tree_image.py', $Img, $Root, '--size-mb', "$SizeMb"
) -NoNewWindow -Wait -RedirectStandardOutput build\mk203.out -RedirectStandardError build\mk203.err
Get-Content build\mk203.err -ErrorAction SilentlyContinue | Select-Object -First 5
Get-Content build\mk203.out -ErrorAction SilentlyContinue | Select-Object -Last 3
if (Test-Path $Img) { "image: $Img  $((Get-Item $Img).Length) bytes" } else { "IMAGE FAILED" }
