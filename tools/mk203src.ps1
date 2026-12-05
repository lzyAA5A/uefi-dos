# mk203src.ps1 -- assemble the source tree Windows 2.03 SETUP wants.
#
# SETUP.EXE installs from the directory it is started in and refuses to install
# *into* that directory, so the media has to sit somewhere else than the target
# (C:\WINDOWS).  It also insists on "diskettes": SETUP.INF's [harddisk] section
# maps installation disk numbers to directories, which is how a flattened media
# dump becomes installable without a drive A:.
#
#   1. F:\1231\_tmp\win203x  (flattened media, files named WINDOWS_<NAME>)
#      F:\1231\_tmp\win203c  (installer set, real names)
#   2. -> <Out>\SETUP  (all media, largest copy wins) and <Out>\WINDOWS (empty)
#   3. SETUP.INF [harddisk] gets (1..9 = "c:\setup\")
#   4. -> a 64 MB FAT32 test image via tools\make_tree_image.py
#
# Usage: pwsh -File tools\mk203src.ps1 [-Out F:\1231\_tmp\w203src] [-Img build\w203i2.img]
param(
    [string]$Out = 'F:\1231\_tmp\w203src',
    [string]$Img = 'build\w203i2.img',
    [string]$MediaA = 'F:\1231\_tmp\win203x',
    [string]$MediaB = 'F:\1231\_tmp\win203c'
)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
if (Test-Path $Out) { [System.IO.Directory]::Delete($Out, $true) }
New-Item -ItemType Directory -Path (Join-Path $Out 'SETUP') -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $Out 'WINDOWS') -Force | Out-Null

$src = Join-Path $Out 'SETUP'
foreach ($m in @($MediaA, $MediaB)) {
    if (-not (Test-Path $m)) { continue }
    Get-ChildItem $m -File | ForEach-Object {
        $name = $_.Name -replace '^WINDOWS_', ''
        $t = Join-Path $src $name
        if (-not (Test-Path $t) -or (Get-Item $t).Length -lt $_.Length) {
            Copy-Item $_.FullName $t -Force
        }
    }
}
# A 1-byte WINDOWS_<NAME> placeholder must never win over a real file.
Get-ChildItem $src -File | Where-Object { $_.Length -lt 200 } | ForEach-Object {
    Write-Host ("warning: placeholder-sized file " + $_.Name + " " + $_.Length)
}

$inf = Join-Path $src 'SETUP.INF'
$raw = [System.IO.File]::ReadAllText($inf, [System.Text.Encoding]::GetEncoding(28591))
$nl = if ($raw.Contains("`r`n")) { "`r`n" } else { "`n" }
$lines = $raw -split [regex]::Escape($nl)
$i = 0; for ($k = 0; $k -lt $lines.Count; $k++) { if ($lines[$k].Trim().ToLower() -eq '[harddisk]') { $i = $k + 1; break } }
$j = $i
while ($j -lt $lines.Count -and ($lines[$j].Trim().StartsWith(';') -or $lines[$j].Trim() -eq '')) { $j++ }
$add = @('', '; UEFI-DOS: every installation disk of this release is unpacked into one',
         '; directory, so all nine of them map to it.') + (1..9 | ForEach-Object { '(' + $_ + ' = "c:\setup\")' })
$lines = @($lines[0..($j-1)]) + $add + @($lines[$j..($lines.Count-1)])
[System.IO.File]::WriteAllText($inf, ($lines -join $nl), [System.Text.Encoding]::GetEncoding(28591))

"media files: " + (Get-ChildItem $src -File).Count
python (Join-Path $Root 'tools\make_tree_image.py') (Join-Path $Root $Img) $Out --size-mb 64