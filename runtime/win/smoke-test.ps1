# SPDX-License-Identifier: GPL-2.0-or-later
# Start a portable Windows build twice and check that it draws what it should, in CI or by hand:
#
#   pwsh runtime/win/smoke-test.ps1 -Game <unpacked zip folder> -Obb <main...obb> -Out <folder> [-Baseline <png>]
#   pwsh runtime/win/smoke-test.ps1 -Picture <png> -Baseline <png>      (how alike two pictures are)
#
# The first start is a new player's: no data but the OBB (linked in, so it is not downloaded), so the x64
# build translates the game first. The second start must find the translation it saved (x64). The third (x64
# only) is an updating player's: a saved translation that no longer matches the game's code must bring up the
# preparing window, not a black window for as long as the translation takes (Reflourished issue #47). Each start
# passes once the game draws frames and, with -Baseline, once a picture of its window matches the baseline
# (at least -Match percent alike, within 30 s). Each start's log and picture go to -Out.
# Exits 1 when a start shows an error, ends on its own, draws nothing in time or draws the wrong picture,
# or when its log shows a library function the game's libraries need that this runtime lacks.
param(
    [string]$Game,
    [string]$Obb,
    [string]$Out,
    [string]$Baseline,
    [string]$Picture,
    [int]$Match = 90,
    [int]$FirstMinutes = 40,
    [int]$SecondMinutes = 5,
    [string]$ExeFilter = 'PvZ2*.exe',                      # the program's name in -Game
    [string]$Package = 'com.ea.game.pvz2_auz'        # the mod's package: the OBB's folder
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type -Namespace Smoke -Name Win -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
[DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr w, out RECT r);
[DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr w, IntPtr dc, uint flags);
public struct RECT { public int Left, Top, Right, Bottom; }
'@
[Smoke.Win]::SetProcessDPIAware() | Out-Null

# How alike two pictures are, in percent, over the Welcome box alone: the middle of each window (26-74% of
# its width, 17-91% of its height, all inside the box), scaled to 40x48, the share of pixels whose red, green
# and blue are each within 32 of the other's. Only the box: the art behind it shows the mod's live news,
# which its server changes. The box is the game's own, so a black window, broken drawing or a window of
# another shape (the box moves) still come out far apart.
function Get-Alike([string]$a, [string]$b) {
    $w = 40; $h = 48
    $small = foreach ($path in $a, $b) {
        $src = [System.Drawing.Image]::FromFile((Resolve-Path -LiteralPath $path).Path)
        $bmp = New-Object System.Drawing.Bitmap $w, $h
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $box = New-Object System.Drawing.Rectangle ([int]($src.Width * 0.26)), ([int]($src.Height * 0.17)),
            ([int]($src.Width * 0.48)), ([int]($src.Height * 0.74))
        $g.DrawImage($src, (New-Object System.Drawing.Rectangle 0, 0, $w, $h), $box, [System.Drawing.GraphicsUnit]::Pixel)
        $g.Dispose(); $src.Dispose()
        , $bmp
    }
    $same = 0
    for ($y = 0; $y -lt $h; $y++) {
        for ($x = 0; $x -lt $w; $x++) {
            $p = $small[0].GetPixel($x, $y); $q = $small[1].GetPixel($x, $y)
            if ([Math]::Abs($p.R - $q.R) -le 32 -and [Math]::Abs($p.G - $q.G) -le 32 -and [Math]::Abs($p.B - $q.B) -le 32) { $same++ }
        }
    }
    $small[0].Dispose(); $small[1].Dispose()
    return [Math]::Round($same * 100.0 / ($w * $h), 1)
}

if ($Picture) {
    if (-not $Baseline) { throw '-Picture needs -Baseline' }
    Write-Host "smoke: $Picture is $(Get-Alike $Picture $Baseline)% like $Baseline"
    exit 0
}
foreach ($need in 'Game', 'Obb', 'Out') { if (-not (Get-Variable $need -ValueOnly)) { throw "-$need is needed" } }
# Without its baseline the starts still run and keep their pictures (the new baseline), then fail
$noBaseline = $Baseline -and -not (Test-Path -LiteralPath $Baseline)
if ($noBaseline) { Write-Host "smoke: no baseline picture at ${Baseline}: the pictures are kept, and the test fails"; $Baseline = $null }

$exe = Get-ChildItem -LiteralPath $Game -Filter $ExeFilter | Select-Object -First 1
if (-not $exe) { throw "no $ExeFilter in $Game" }
if (-not (Test-Path -LiteralPath (Join-Path $Game 'portable'))) { throw "$Game is not a portable copy (no 'portable' file)" }
$x64 = $exe.Name -like '*x64*'
$data = Join-Path $Game 'data'
$log = Join-Path $data 'pvz2.log'
New-Item -ItemType Directory -Force -Path $Out | Out-Null

# The OBB where the game looks for it, as a hard link: the same volume, no 1.3 GB copy
$obbDir = Join-Path $data (Join-Path 'sdcard\Android\obb' $Package)
New-Item -ItemType Directory -Force -Path $obbDir | Out-Null
$obbTo = Join-Path $obbDir (Split-Path $Obb -Leaf)
if (-not (Test-Path -LiteralPath $obbTo)) {
    try { New-Item -ItemType HardLink -Path $obbTo -Target $Obb | Out-Null }
    catch { Copy-Item -LiteralPath $Obb -Destination $obbTo }
}

# The game's window as it draws it (PrintWindow's full content: even under other windows), else the screen
function Save-Screen([string]$path, $p) {
    try {
        $p.Refresh()
        $w = $p.MainWindowHandle
        $r = New-Object Smoke.Win+RECT
        if ($w -ne [IntPtr]::Zero -and [Smoke.Win]::GetWindowRect($w, [ref]$r) -and $r.Right -gt $r.Left) {
            $bmp = New-Object System.Drawing.Bitmap ($r.Right - $r.Left), ($r.Bottom - $r.Top)
            $g = [System.Drawing.Graphics]::FromImage($bmp)
            $dc = $g.GetHdc()
            $ok = [Smoke.Win]::PrintWindow($w, $dc, 2)
            $g.ReleaseHdc($dc)
            if ($ok) { $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png); $g.Dispose(); $bmp.Dispose(); return }
            $g.Dispose(); $bmp.Dispose()
        }
        $b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
        $bmp = New-Object System.Drawing.Bitmap $b.Width, $b.Height
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.CopyFromScreen($b.Location, [System.Drawing.Point]::Empty, $b.Size)
        $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
        $g.Dispose(); $bmp.Dispose()
    } catch { Write-Host "smoke: no screenshot: $_" }
}

function Read-Log {
    if (-not (Test-Path -LiteralPath $log)) { return '' }
    # The game keeps the log open for writing: read it shared
    $fs = [System.IO.File]::Open($log, 'Open', 'Read', 'ReadWrite, Delete')
    try { (New-Object System.IO.StreamReader($fs)).ReadToEnd() } finally { $fs.Dispose() }
}

# Once frames are drawn: the window's picture, taken until it matches the baseline (30 s at most). Keeps the
# closest one as <name>.png; true when it matches, or when there is no baseline to match.
function Test-Picture([string]$name, $p) {
    $path = Join-Path $Out "$name.png"
    # Without a baseline, the picture that will become one: past the loading screen
    if (-not $Baseline) { Start-Sleep -Seconds 10; Save-Screen $path $p; return $true }
    $try = Join-Path $Out "$name-try.png"
    $best = -1
    $until = (Get-Date).AddSeconds(30)
    do {
        if ($p.HasExited) { break }
        Save-Screen $try $p
        if (Test-Path -LiteralPath $try) {
            $alike = Get-Alike $try $Baseline
            if ($alike -gt $best) { $best = $alike; Move-Item -Force -LiteralPath $try -Destination $path }
            if ($best -ge $Match) { break }
        }
        Start-Sleep -Seconds 3
    } while ((Get-Date) -lt $until)
    if (Test-Path -LiteralPath $try) { Remove-Item -LiteralPath $try -Force }
    Write-Host "smoke: $name start: the picture is $best% like the baseline (at least $Match% needed)"
    if ($best -ge $Match) { return $true }
    Copy-Item -LiteralPath $Baseline -Destination (Join-Path $Out 'baseline.png') -Force
    return $false
}

# The functions the game's libraries need and this runtime lacks: the loader names each one at the start
# ("ld: <library>: unresolved import <name>") and each first call ("ld: CALLED an unresolved import: <name>").
# A missing function returns 0 when called, so the game goes on wrongly instead of stopping (#40: the mod's
# __read_chk). Crashlytics, the Android crash reporter, is never started and may lack some; any other
# library may not, and nothing may call one. The x64 build also needs each host function's argument types
# (x64/sigs-tables.inc, made by x64/gen-all.sh): one the runtime has but the list lacks gets the same
# answer-0 stub ("x64: <name> has no signature"). True when the log is clean.
function Test-Imports([string]$name, [string]$text) {
    $missing = [regex]::Matches($text, 'ld: (\S+): unresolved import (\S+)') |
        Where-Object { $_.Groups[1].Value -notlike 'libcrashlytics*' } |
        ForEach-Object { "$($_.Groups[1].Value): $($_.Groups[2].Value)" }
    $called = [regex]::Matches($text, 'ld: CALLED an unresolved import: (\S+)') | ForEach-Object { $_.Groups[1].Value }
    $unsigned = [regex]::Matches($text, 'x64: (\S+) (has no signature|needs a handler of its own)') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique
    foreach ($m in $missing) { Write-Host "smoke: $name start: this runtime lacks a function the game needs: $m" }
    foreach ($c in $called) { Write-Host "smoke: $name start: the game called a function this runtime lacks: $c" }
    foreach ($u in $unsigned) { Write-Host "smoke: $name start: x64 has no signature for $u (run runtime/win/x64/gen-all.sh)" }
    return -not ($missing -or $called -or $unsigned)
}

# One start: true once a 5 s frame line shows frames drawn and the picture matches; false on an error, an
# exit, the time limit or another picture.
function Start-Game([string]$name, [int]$minutes, [string[]]$must) {
    Write-Host "smoke: $name start of $($exe.Name)"
    # The previous start's log is kept in -Out: without it, its frame lines cannot pass this start
    if (Test-Path -LiteralPath $log) { Remove-Item -LiteralPath $log -Force }
    $p = Start-Process -FilePath $exe.FullName -WorkingDirectory $Game -PassThru
    $deadline = (Get-Date).AddMinutes($minutes)
    $shown = 0
    $drew = $false
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 5
        $text = Read-Log
        # The log so far, a line at a time, so a slow start shows where it is
        $lines = $text -split "`r?`n"
        for ($i = $shown; $i -lt $lines.Count - 1; $i++) {
            if ($lines[$i] -cmatch 'preparing|translated|translation|frames=|failed|cannot|could not') { Write-Host "  $($lines[$i])" }
        }
        $shown = [Math]::Max($shown, $lines.Count - 1)
        if ($text -match 'the translation failed|could not start') { Write-Host "smoke: $name start: the log shows an error"; break }
        $drawn = [regex]::Matches($text, 'windows: frames=(\d+), last 5s=([\d.]+) fps') |
            Where-Object { [int64]$_.Groups[1].Value -gt 0 -and [double]$_.Groups[2].Value -gt 0 }
        if ($drawn) { $drew = $true; break }
        if ($p.HasExited) { Write-Host "smoke: $name start: the game ended with exit code $($p.ExitCode)"; break }
    }
    if (-not $drew -and (Get-Date) -ge $deadline) { Write-Host "smoke: $name start: no frames in $minutes minutes" }
    $ok = $drew
    if ($drew) { $ok = Test-Picture $name $p }
    elseif (-not $p.HasExited) { Save-Screen (Join-Path $Out "$name.png") $p }
    $text = Read-Log
    Set-Content -LiteralPath (Join-Path $Out "$name.log") -Value $text
    if (-not (Test-Imports $name $text)) { $ok = $false }
    foreach ($line in $must) {
        if ($text -notmatch [regex]::Escape($line)) { Write-Host "smoke: $name start: the log never says '$line'"; $ok = $false }
    }
    $last = [regex]::Matches($text, 'windows: frames=\d+, last 5s=[\d.]+ fps') | Select-Object -Last 1
    if ($last) { Write-Host "smoke: $name start: $($last.Value)" }
    if (-not $p.HasExited) {
        Stop-Process -Id $p.Id -Force
        $p.WaitForExit(30000) | Out-Null
    }
    Start-Sleep -Seconds 2
    return $ok
}

# An updating player's start (Reflourished issue #47): the previous version's translation is there, under the name of other code.
# The saved module, renamed, stands in for it; the start passes once the log says the preparing window is up,
# without waiting for the translation, and fails if the game draws first or 3 minutes pass.
function Start-Update {
    Write-Host "smoke: update start of $($exe.Name)"
    $dir = Join-Path $data 'translated'
    $dll = Get-ChildItem -LiteralPath $dir -Filter '*.dll' | Sort-Object Length -Descending | Select-Object -First 1
    if (-not $dll) { Write-Host 'smoke: update start: no saved translation to stand in for an older one'; return $false }
    Rename-Item -LiteralPath $dll.FullName -NewName '00000000000000000000000000000000.dll'
    if (Test-Path -LiteralPath $log) { Remove-Item -LiteralPath $log -Force }
    $p = Start-Process -FilePath $exe.FullName -WorkingDirectory $Game -PassThru
    $deadline = (Get-Date).AddMinutes(3)
    $ok = $false
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 2
        $text = Read-Log
        if ($text -match 'the preparing window is up') { $ok = $true; break }
        if ($text -match 'windows: frames=[1-9]') { Write-Host 'smoke: update start: the game drew without translating again'; break }
        if ($p.HasExited) { Write-Host "smoke: update start: the game ended with exit code $($p.ExitCode)"; break }
    }
    if ($ok) {
        Start-Sleep -Seconds 3
        Save-Screen (Join-Path $Out 'update.png') $p
        Write-Host 'smoke: update start: the preparing window is up'
    } elseif ((Get-Date) -ge $deadline) { Write-Host 'smoke: update start: no preparing window in 3 minutes' }
    Set-Content -LiteralPath (Join-Path $Out 'update.log') -Value (Read-Log)
    if (-not $p.HasExited) {
        Stop-Process -Id $p.Id -Force
        $p.WaitForExit(30000) | Out-Null
    }
    return $ok
}

$first = Start-Game 'first' $FirstMinutes $(if ($x64) { @('functions translated in') } else { @() })
$second = $false
if ($first) {
    $second = Start-Game 'second' $SecondMinutes $(if ($x64) { @('the x64 translation cache is there') } else { @() })
}
$update = -not $x64
if ($first -and $second -and $x64) { $update = Start-Update }
if ($first -and $second -and -not $update) { Write-Host 'smoke: FAILED: an update start shows no preparing window'; exit 1 }
if ($first -and $second -and $noBaseline) { Write-Host 'smoke: FAILED: both starts drew, but there is no baseline to compare with'; exit 1 }
if ($first -and $second) { Write-Host 'smoke: both starts drew the picture they should'; exit 0 }
Write-Host 'smoke: FAILED'
exit 1
