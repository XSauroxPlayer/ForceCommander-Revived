# Builds the playable release: the game folder from the two original disc images and the official 1.1 update, plus
# the launcher ForceCommander.exe, our Resource\dinput.dll, the default settings and the readme.
# Usage: powershell -ExecutionPolicy Bypass -File tools/make_dist.ps1 [-Cd1 "CD1.iso"] [-Cd2 "CD2.iso"] [-Patch "FocomUpdate1_1.exe"]
# Writes dist\ForceCommander\ and dist\ForceCommander-Revived.zip. Needs Python 3, 7-Zip and Visual Studio 2022 (C++).
param([string]$Cd1 = "", [string]$Cd2 = "", [string]$Patch = "")
$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$dist = Join-Path $root "dist"
$game = Join-Path $dist "ForceCommander"
$zip = Join-Path $dist "ForceCommander-Revived.zip"
$sevenZip = "$env:ProgramFiles\7-Zip\7z.exe"
if (-not (Test-Path $sevenZip)) { throw "7-Zip not found: $sevenZip" }

& (Join-Path $root "build.bat")
if ($LASTEXITCODE) { throw "build failed" }

Remove-Item $dist -Recurse -Force -ErrorAction SilentlyContinue
$imageArgs = @()
if ($Cd1) { $imageArgs += "--cd1", $Cd1 }
if ($Cd2) { $imageArgs += "--cd2", $Cd2 }
if ($Patch) { $imageArgs += "--patch", $Patch }
python (Join-Path $root "tools\build.py") @imageArgs --out $game
if ($LASTEXITCODE) { throw "tools\build.py failed" }

Copy-Item (Join-Path $root "wrapper\build\port\Release\dinput.dll") (Join-Path $game "Resource")
Copy-Item (Join-Path $root "wrapper\build\launcher\Release\ForceCommander.exe") $game
Copy-Item (Join-Path $root "wrapper\ForceCommander.ini") $game
Copy-Item (Join-Path $root "docs\README-Revived.txt") $game

# The release must be complete: everything the game reads, from the discs, the update and us.
$required = @("ForceCommander.exe", "ForceCommander.ini", "README-Revived.txt",
              "Resource\Focom.exe", "Resource\dinput.dll", "Resource\mss32.dll", "Resource\Smush.dll",
              "Resource\MSVCP60.DLL",
              "Resource\forcecommand\forcecommand.rpk", "Resource\forcecommand\Voice Lines.rpk",
              "Resource\forcecommand\fcv1p1.rpk", "Resource\forcecommand\project.gam",
              "lang\en\appname.ini", "lang\en\Focom Translation\keyboard.txt",
              "lang\it\appname.ini", "lang\it\Focom Translation\keyboard.txt", "lang\it\Focom Translation\focom.txt")
$missing = $required | Where-Object { -not (Test-Path -LiteralPath (Join-Path $game $_)) }
if ($missing) { throw "missing in ${game}: $($missing -join ', ')" }
foreach ($dir in "Movies", "Music") {
    if (-not (Get-ChildItem (Join-Path $game "Resource\$dir") -File -Recurse)) { throw "no files in Resource\$dir" }
}

& $sevenZip a -tzip -mx=7 $zip $game | Out-Null
if ($LASTEXITCODE) { throw "zip failed" }
Write-Output "$zip ($([math]::Round((Get-Item $zip).Length / 1MB)) MB)"
