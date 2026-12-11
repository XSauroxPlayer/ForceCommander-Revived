# Converts the .bmp frames in scratch\frames to .png (optionally scaled to -MaxWidth) and removes the .bmp files.
param([int]$MaxWidth = 1720)
Add-Type -AssemblyName System.Drawing
$dir = Join-Path (Split-Path -Parent $PSScriptRoot) "scratch\frames"
Get-ChildItem $dir -Filter *.bmp | ForEach-Object {
    try { $img = [System.Drawing.Image]::FromFile($_.FullName) } catch { return }   # still being written
    $w = [Math]::Min($img.Width, $MaxWidth); $h = [int]($img.Height * $w / $img.Width)
    $out = New-Object System.Drawing.Bitmap $w, $h
    $g = [System.Drawing.Graphics]::FromImage($out); $g.DrawImage($img, 0, 0, $w, $h); $g.Dispose()
    $out.Save(($_.FullName -replace '\.bmp$', '.png'), [System.Drawing.Imaging.ImageFormat]::Png)
    $out.Dispose(); $img.Dispose(); Remove-Item $_.FullName
    Write-Output ($_.FullName -replace '\.bmp$', '.png')
}
