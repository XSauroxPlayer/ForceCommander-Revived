# Runs game\Resource\Focom.exe for a few seconds with the port's log, closes it and prints what happened.
# Usage: powershell -File tools/run_test.ps1 [-Lang en|it] [-Seconds 20] [-Shots 5] [-Keys "8:ENTER 12:ESC"] [-Level 2]
#   -Shots n       saves a screenshot of the screen every n seconds in scratch\shots
#   -Keys          "second:key[+ms] ..." keys sent as scan codes (DirectInput reads those): ESC ENTER SPACE UP DOWN LEFT
#                  RIGHT CTRL ALT SHIFT TAB F1..F10 A..Z 0..9; +ms holds the key that long (default 120);
#                  KEY~KEY presses them together (ALT~F4); CLOSE sends WM_CLOSE to the window (the close button)
#   -Level 3       also logs every file the game opens
#   -Frames n      saves the picture the game shows every n seconds (from DirectDraw) in scratch\frames as png
param([string]$Lang = "", [int]$Seconds = 20, [int]$Shots = 0, [string]$Keys = "", [int]$Level = 2, [double]$Frames = 0)

$root = Split-Path -Parent $PSScriptRoot
$game = Join-Path $root "game"
$exe = Join-Path $game "Resource\Focom.exe"
$ini = Join-Path $game "ForceCommander.ini"
$env:FCR_LOG_LEVEL = $Level
if ($Lang) {
    Add-Type -Namespace W -Name P -MemberDefinition '[DllImport("kernel32.dll")] public static extern bool WritePrivateProfileString(string s, string k, string v, string f);'
    [W.P]::WritePrivateProfileString("port", "language", $Lang, $ini) | Out-Null
}
$shotDir = Join-Path $root "scratch\shots"
if ($Shots) { Remove-Item $shotDir -Recurse -ErrorAction SilentlyContinue; New-Item -ItemType Directory $shotDir | Out-Null }
Remove-Item (Join-Path $game "ForceCommander.log") -ErrorAction SilentlyContinue
if (Get-Process Focom -ErrorAction SilentlyContinue) { Write-Output "Focom.exe is already running: not starting a test"; exit 1 }

$frameDir = Join-Path $root "scratch\frames"
if ($Frames) {
    Remove-Item $frameDir -Recurse -ErrorAction SilentlyContinue; New-Item -ItemType Directory $frameDir | Out-Null
    $env:FCR_FRAMES = $Frames; $env:FCR_FRAMES_DIR = $frameDir
}
$t0 = Get-Date
$p = Start-Process -FilePath $exe -WorkingDirectory (Split-Path $exe) -PassThru
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type -Namespace W -Name Cap -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
[DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
public struct RECT { public int Left, Top, Right, Bottom; }
'@
# Saves the game window (also when other windows cover it), else the whole screen.
function Save-Shot($name) {
    $p.Refresh()
    $h = $p.MainWindowHandle
    $r = New-Object W.Cap+RECT
    if ($h -ne [IntPtr]::Zero -and [W.Cap]::GetWindowRect($h, [ref]$r) -and $r.Right -gt $r.Left) {
        $bmp = New-Object System.Drawing.Bitmap ($r.Right - $r.Left), ($r.Bottom - $r.Top)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $dc = $g.GetHdc()
        [W.Cap]::PrintWindow($h, $dc, 2) | Out-Null
        $g.ReleaseHdc($dc)
    } else {
        $b = [System.Windows.Forms.SystemInformation]::VirtualScreen
        $bmp = New-Object System.Drawing.Bitmap $b.Width, $b.Height
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.CopyFromScreen($b.Left, $b.Top, 0, 0, $bmp.Size)
    }
    $bmp.Save((Join-Path $shotDir $name), [System.Drawing.Imaging.ImageFormat]::Png)
    $g.Dispose(); $bmp.Dispose()
}
Add-Type @"
using System; using System.Runtime.InteropServices; using System.Threading;
public static class ScanKeys {
    [StructLayout(LayoutKind.Sequential)] struct KEYBDINPUT { public ushort vk, scan; public uint flags, time; public IntPtr extra; }
    // type, then the union (sized by MOUSEINPUT): 28 bytes on x86, 40 on x64
    [StructLayout(LayoutKind.Sequential)] struct INPUT { public uint type; public KEYBDINPUT ki; public long pad; }
    [DllImport("user32.dll")] static extern uint SendInput(uint n, INPUT[] inputs, int size);
    [DllImport("user32.dll")] static extern IntPtr SendMessageTimeoutA(IntPtr h, uint msg, IntPtr w, IntPtr l, uint flags, uint ms, out IntPtr r);
    public static void Close(IntPtr h) { IntPtr r; SendMessageTimeoutA(h, 0x10, IntPtr.Zero, IntPtr.Zero, 0, 5000, out r); }
    static void Send(int code, bool up) {
        var i = new INPUT { type = 1 };
        i.ki.scan = (ushort)(code & 0xff);
        i.ki.flags = 8u | (up ? 2u : 0u) | ((code & 0xe000) != 0 ? 1u : 0u);
        SendInput(1, new[] { i }, Marshal.SizeOf(typeof(INPUT)));
    }
    public static void Press(int[] codes, int ms) {
        foreach (var c in codes) Send(c, false);
        Thread.Sleep(ms);
        for (int k = codes.Length - 1; k >= 0; k--) Send(codes[k], true);
    }
}
"@
$scan = @{ ESC = 0x01; ENTER = 0x1C; SPACE = 0x39; UP = 0xE048; DOWN = 0xE050; LEFT = 0xE04B; RIGHT = 0xE04D;
           CTRL = 0x1D; ALT = 0x38; SHIFT = 0x2A; TAB = 0x0F; F1 = 0x3B; F2 = 0x3C; F3 = 0x3D; F4 = 0x3E; F5 = 0x3F;
           F6 = 0x40; F7 = 0x41; F8 = 0x42; F9 = 0x43; F10 = 0x44 }
$row = @{ "1234567890" = 0x02; "QWERTYUIOP" = 0x10; "ASDFGHJKL" = 0x1E; "ZXCVBNM" = 0x2C }
foreach ($r in $row.Keys) { for ($i = 0; $i -lt $r.Length; $i++) { $scan[[string]$r[$i]] = $row[$r] + $i } }
foreach ($k in ($Keys -split " " | Where-Object { $_ })) {
    $at, $key = $k -split ":", 2
    $key, $hold = $key -split "\+", 2
    if (-not $hold) { $hold = 120 }
    $left = [int]$at * 1000 - ((Get-Date) - $t0).TotalMilliseconds
    if ($left -gt 0 -and $p.WaitForExit([int]$left)) { break }
    if ($key -eq "CLOSE") { $p.Refresh(); [ScanKeys]::Close($p.MainWindowHandle) }
    else { [ScanKeys]::Press([int[]]@($key.ToUpper() -split "~" | ForEach-Object { $scan[$_] }), [int]$hold) }
    Write-Output "sent $key at $at s"
}
while (-not $p.HasExited) {
    $left = $Seconds * 1000 - ((Get-Date) - $t0).TotalMilliseconds
    if ($left -le 0) { break }
    if ($Shots) {
        if ($p.WaitForExit([int][Math]::Min($left, $Shots * 1000))) { break }
        Save-Shot ("{0:000}.png" -f [int]((Get-Date) - $t0).TotalSeconds)
    } elseif ($p.WaitForExit([int]$left)) { break }
}
if ($p.HasExited) { Write-Output ("game exited after {0:n1}s with code 0x{1:X8}" -f ((Get-Date) - $t0).TotalSeconds, $p.ExitCode) }
else { Write-Output "game still running after $Seconds s: closing it"; Stop-Process -Id $p.Id -Force }
Start-Sleep -Seconds 1
if ($Frames) {
    Get-ChildItem $frameDir -Filter *.bmp | ForEach-Object {
        $img = [System.Drawing.Image]::FromFile($_.FullName)
        $img.Save(($_.FullName -replace '\.bmp$', '.png'), [System.Drawing.Imaging.ImageFormat]::Png); $img.Dispose()
        Remove-Item $_.FullName
    }
}
Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000; StartTime = $t0 } -ErrorAction SilentlyContinue |
    Where-Object { $_.Message -match 'Focom' } | ForEach-Object { "WER: " + (($_.Message -split "`n")[0..4] -join " | ") }

Get-Content (Join-Path $game "ForceCommander.log") -ErrorAction SilentlyContinue | Select-Object -Last 60
