# Starts the game in the background for tests: a window behind the user's windows that never takes the focus, driven
# only by commands appended to scratch\input.txt (see wrapper\src\input.c), frames saved to scratch\frames.
# Usage: powershell -File tools/play.ps1 [-Width 1720] [-Height 720] [-Mode window] [-Seconds 600] [-Level 2]
# Then: Add-Content scratch\input.txt "key ESC"; "shot menu" saves scratch\frames\menu.bmp (tools\shot.ps1 -> png).
param([int]$Width = 1720, [int]$Height = 720, [string]$Mode = "window", [int]$Seconds = 600, [int]$Level = 2,
      [string]$Extra = "")
$root = Split-Path -Parent $PSScriptRoot
$game = Join-Path $root "game"
$exe = Join-Path $game "Resource\Focom.exe"
if (Get-Process Focom -ErrorAction SilentlyContinue) { Write-Output "Focom.exe is already running: not starting a test"; exit 1 }
$frames = Join-Path $root "scratch\frames"
Remove-Item $frames -Recurse -ErrorAction SilentlyContinue; New-Item -ItemType Directory $frames | Out-Null
$input = Join-Path $root "scratch\input.txt"
Set-Content $input "" -NoNewline
Remove-Item (Join-Path $game "ForceCommander.log") -ErrorAction SilentlyContinue
$env:FCR_LOG_LEVEL = $Level; $env:FCR_INPUT = $input; $env:FCR_BACKGROUND = 1; $env:FCR_FRAMES_DIR = $frames
$env:FCR_MODE = $Mode; $env:FCR_WIDTH = $Width; $env:FCR_HEIGHT = $Height
foreach ($kv in ($Extra -split " " | Where-Object { $_ })) { $k, $v = $kv -split "=", 2; Set-Item "env:$k" $v }
$t0 = Get-Date
$p = Start-Process -FilePath $exe -WorkingDirectory (Split-Path $exe) -PassThru
Write-Output "started pid $($p.Id)"
if (-not $p.WaitForExit($Seconds * 1000)) { Write-Output "still running after $Seconds s: closing it"; Stop-Process -Id $p.Id -Force }
else { Write-Output ("game exited after {0:n1}s with code 0x{1:X8}" -f ((Get-Date) - $t0).TotalSeconds, $p.ExitCode) }
Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000; StartTime = $t0 } -ErrorAction SilentlyContinue |
    Where-Object { $_.Message -match 'Focom' } | ForEach-Object { "WER: " + (($_.Message -split "`n")[0..4] -join " | ") }
