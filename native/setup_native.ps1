# Medal of Honor: Frontline, native PC version: setup.
#
# Builds the game on this PC from YOUR disc: extracts it, applies the data fix (kit\patch_data.py), recompiles the game
# program to C with DolRecomp and compiles that together with the native host into mohf_native.exe. Nothing from the game is
# in this package, and the exe must not be shared: it contains the game's program.
#
# Started by HonorLauncher.exe (Setup page) or Setup.cmd. Safe to run again: it only redoes what changed, and never touches
# saves (user\), settings (launcher.ini) or HQ music.
#   -Root  the unpacked release (kit\, native\, runtime\)      -Data  where the game goes
#   -Disc  .iso/.gcm/.ciso, or an extracted disc's folder or its files\Moh2RelGC.elf (asked for when missing)
#   -Rebuild  recompile everything
# Progress lines are "[ 42%] text", problems "error: text"; the launcher reads them. Everything is also in <Data>\setup.log.
param(
    [string]$Root = (Split-Path -Parent $PSScriptRoot),
    [string]$Data,
    [string]$Disc,
    [switch]$Rebuild
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'   # Invoke-WebRequest crawls with a progress bar on PowerShell 5.1
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$Root = (Resolve-Path -LiteralPath $Root).Path.TrimEnd('\')
if (-not $Data) { $Data = "$env:LOCALAPPDATA\MOHF-Native" }
New-Item -ItemType Directory -Force -Path $Data | Out-Null
$Data = (Resolve-Path -LiteralPath $Data).Path.TrimEnd('\')
$kit = "$Root\kit"; $runtime = "$Root\runtime"; $native = "$Root\native"
$tools = "$Data\tools"; $dl = "$tools\downloads"; $game = "$Data\game"; $build = "$Data\build"; $obj = "$Data\native_obj"; $exe = "$Data\mohf_native.exe"

# Downloads are pinned and must match their SHA-256. (Every player gets the same compiler, so online play stays in step.)
$Pins = @{
    llvm   = @{ Url = 'https://github.com/mstorsjo/llvm-mingw/releases/download/20260616/llvm-mingw-20260616-ucrt-x86_64.zip'
                Sha = 'b9b68a4d276e16fa25802aaba458e4638f64b3884c290aaccdc2d87083b6ca35'; Dir = 'llvm-mingw'; What = 'the compiler'; Size = 187504083; From = 12; To = 18 }
    python = @{ Url = 'https://www.python.org/ftp/python/3.14.6/python-3.14.6-embed-amd64.zip'
                Sha = 'df901e84a896ff1ee720ad03377e0c8d8c2244fda79808aeeaff6316df1cb75c'; Dir = 'python'; What = 'Python'; Size = 0; From = 10; To = 11 }
}
# Medal of Honor: Frontline, USA (GMFE69): the recompiled program and all the fixes are for this exact file.
$GameId = 'GMFE69'
$ElfSha = '8a3e0c1db8be94a7c1a320ca7586f59dd723d7f8768c2c711565af894fda589c'   # files\Moh2RelGC.elf
$DolSha = 'a23783816c14a44c7432badf89ebac29440ae2c214c6cbebcc309c66ff921f52'   # the DOL made from it

if ((Test-Path -LiteralPath $exe) -and -not (Test-Path -LiteralPath "$Data\.made-by-setup")) {     # (before anything is written there)
    Write-Host "error: $Data already holds a game that this setup did not make. Choose another folder."; exit 1 }
if (Test-Path -LiteralPath "$Root\update\old") { Remove-Item -LiteralPath "$Root\update" -Recurse -Force -ErrorAction SilentlyContinue }      # what update.ps1 replaced
$log = "$Data\setup.log"
Set-Content -LiteralPath $log -Value "setup $(Get-Date -Format s)" -Encoding UTF8
function Say([string]$m) { Write-Host $m; Add-Content -LiteralPath $log -Value $m -Encoding UTF8 }
function Pct([int]$p, [string]$m) { Say ('[{0,3}%] {1}' -f $p, $m) }
# The time left, put after the message (the launcher shows it by itself). Before the compiler runs it can only be a guess
# from the number of processor threads; from then on it is measured.
$CompileGuess = 2000 / [Environment]::ProcessorCount
function Left([double]$s) {
    if ($s -lt 60) { return ' | less than a minute left' }
    $m = [int][math]::Ceiling($s / 60)
    if ($m -eq 1) { ' | about 1 minute left' } elseif ($m -lt 90) { " | about $m minutes left" } else { ' | about {0:N1} hours left' -f ($m / 60) }
}
function Fail([string]$m) { Say "error: $m"; exit 1 }
trap { Fail "$($_.Exception.Message)" }
# Native tools write to stderr; under 'Stop', PowerShell 5.1 would make that fatal.
function Native([scriptblock]$b) { $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'; try { & $b } finally { $ErrorActionPreference = $old } }
function Sha([string]$f) { (Get-FileHash -LiteralPath $f -Algorithm SHA256).Hash.ToLower() }
function Text([string]$f) { if (Test-Path -LiteralPath $f) { "$(Get-Content -LiteralPath $f -Raw)".Trim() } else { '' } }
function Read-Id([string]$f) { $b = New-Object byte[] 6; $s = [IO.File]::OpenRead($f); try { [void]$s.Read($b, 0, 6) } finally { $s.Dispose() }; [Text.Encoding]::ASCII.GetString($b) }
function Wrong-Disc([string]$id) { if ($id -match '^[A-Z0-9]{6}$') { "This disc is $id, not Medal of Honor: Frontline USA ($GameId)." } else { "That file is not a plain GameCube disc image." } }
function Is-Link([string]$f) { (Test-Path -LiteralPath $f) -and ((Get-Item -LiteralPath $f -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) }
# game\files may be a link to the player's own extracted disc (the older Dolphin-based kit made one): unlink it first, so
# removing game\ can never reach through it.
function Remove-Game {
    if (Is-Link "$game\files") { [IO.Directory]::Delete("$game\files", $false) }
    if (Test-Path -LiteralPath $game) { Remove-Item -LiteralPath $game -Recurse -Force }
}
# Downloads a file showing how far it is, and goes on where a broken download stopped. Windows' own curl does the work (it
# gives up on a connection that stands still for a minute); PowerShell's downloader is the fallback.
function Get-File($p, [string]$zip) {
    if ((Test-Path -LiteralPath $zip) -and (Sha $zip) -eq $p.Sha) { return }
    $curl = "$env:SystemRoot\System32\curl.exe"
    if (Test-Path -LiteralPath $curl) {
        for ($try = 1; $try -le 5; $try++) {
            $c = Start-Process $curl -ArgumentList "-q -L --fail -sS --connect-timeout 30 --speed-limit 1000 --speed-time 60 -C - -o `"$zip`" $($p.Url)" -NoNewWindow -PassThru
            $null = $c.Handle                         # (or ExitCode stays empty)
            $shown = -1; $n0 = -1; $clock = [Diagnostics.Stopwatch]::StartNew()
            while (-not $c.WaitForExit(1000)) {
                $n = if (Test-Path -LiteralPath $zip) { (Get-Item -LiteralPath $zip).Length } else { 0 }
                if ($n0 -lt 0) { $n0 = $n; $clock.Restart() }
                if ($n -eq $shown) { continue }; $shown = $n
                $eta = ''
                if ($p.Size -and $clock.Elapsed.TotalSeconds -ge 3 -and $n -gt $n0) { $eta = Left (($p.Size - $n) * $clock.Elapsed.TotalSeconds / ($n - $n0) + 60 + $CompileGuess) }
                $at = $p.From; $of = ''
                if ($p.Size) { $at += [int][math]::Floor(($p.To - $p.From) * [math]::Min(1.0, $n / $p.Size)); $of = ' of {0:N0}' -f ($p.Size / 1e6) }
                Write-Host ('[{0,3}%] Downloading {1}: {2:N0}{3} MB{4}' -f $at, $p.What, ($n / 1e6), $of, $eta)
            }
            if ($c.ExitCode -eq 0) { return }
            Say "download stopped (curl $($c.ExitCode)), try $try of 5"
            if ($c.ExitCode -in 22, 33) { Remove-Item -LiteralPath $zip -ErrorAction SilentlyContinue }     # can't be continued: from the start
            Start-Sleep 3
        }
    }
    Pct $p.From "Downloading $($p.What) another way (no progress is shown, it can take several minutes)"
    try { Invoke-WebRequest $p.Url -OutFile $zip -UseBasicParsing } catch { Fail "Could not download $($p.Url). Check the internet connection, VPN and antivirus, then start the setup again." }
}
# Downloads one pinned zip, checks it and unpacks it into tools\<Dir> (once: a marker records the checksum).
function Get-Pinned([string]$key) {
    $p = $Pins[$key]; $dest = "$tools\$($p.Dir)"; $marker = "$dest\.pinned"
    if ((Text $marker) -eq $p.Sha) { return $dest }
    New-Item -ItemType Directory -Force -Path $dl | Out-Null
    $zip = "$dl\$key.zip"
    Get-File $p $zip
    if ((Sha $zip) -ne $p.Sha) { Remove-Item -LiteralPath $zip; Fail "The download of $($p.Url) failed its checksum. Try again." }
    Pct $p.To "Unpacking $($p.What) (can take a few minutes when antivirus checks every file)$(if ($p.Size) { Left (60 + $CompileGuess) })"
    $tmp = "$dl\$key.x"
    foreach ($d in $dest, $tmp) { if (Test-Path -LiteralPath $d) { Remove-Item -LiteralPath $d -Recurse -Force } }
    New-Item -ItemType Directory -Force -Path $tmp | Out-Null
    Native { & "$env:SystemRoot\System32\tar.exe" -xf $zip -C $tmp 2>&1 | Out-Null }
    if ($LASTEXITCODE -ne 0) { Fail "Could not unpack $zip." }
    $items = @(Get-ChildItem -LiteralPath $tmp -Force)
    if ($items.Count -eq 1 -and $items[0].PSIsContainer) { Move-Item -LiteralPath $items[0].FullName -Destination $dest; Remove-Item -LiteralPath $tmp -Recurse -Force }
    else { Move-Item -LiteralPath $tmp -Destination $dest }
    Remove-Item -LiteralPath $zip
    Set-Content -LiteralPath $marker -Value $p.Sha
    return $dest
}

foreach ($f in "$runtime\dolrecomp.exe", "$kit\elf2dol.py", "$kit\inject.txt", "$kit\module-src\mod\mohf_frame.c", "$native\build_native.py", "$native\version.txt") {
    if (-not (Test-Path -LiteralPath $f)) { Fail "This package is incomplete: $f is missing. Unpack the whole zip again." }
}
$version = Text "$native\version.txt"
Pct 0 "Medal of Honor: Frontline $version, into $Data"
if (Test-Path -LiteralPath $exe) {
    try { $s = [IO.File]::Open($exe, 'Open', 'ReadWrite', 'None'); $s.Dispose() } catch { Fail 'The game is running. Close it and start the setup again.' }
}

Set-Content -LiteralPath "$Data\.made-by-setup" -Value $version

# ---------------------------------------------------------------- disc
$discFile = "$Data\disc.txt"
if (-not $Disc) { $Disc = Text $discFile; if ($Disc -and -not (Test-Path -LiteralPath $Disc) -and -not (Test-Path -LiteralPath "$game\files\Moh2RelGC.elf")) { $Disc = '' } }
if (-not $Disc) {
    Add-Type -AssemblyName System.Windows.Forms
    $owner = New-Object System.Windows.Forms.Form -Property @{ TopMost = $true; ShowInTaskbar = $false }
    $dlg = New-Object System.Windows.Forms.OpenFileDialog -Property @{ Title = 'Choose your Medal of Honor: Frontline (USA) disc'
        Filter = 'GameCube disc image (*.iso;*.gcm;*.ciso)|*.iso;*.gcm;*.ciso|Extracted disc (Moh2RelGC.elf)|Moh2RelGC.elf' }
    try { if ($dlg.ShowDialog($owner) -eq 'OK') { $Disc = $dlg.FileName } } finally { $owner.Dispose() }
    if (-not $Disc) { Fail 'No disc chosen.' }
}
if (Test-Path -LiteralPath $Disc) { $Disc = (Resolve-Path -LiteralPath $Disc).Path }
$mark = "$game\.extracted-from"
$have = (Text $mark) -eq $Disc -and (Test-Path -LiteralPath "$game\files\Moh2RelGC.elf") -and -not (Is-Link "$game\files")
if (-not $have) {
    if (-not (Test-Path -LiteralPath $Disc)) { Fail "$Disc does not exist." }
    $drive = New-Object IO.DriveInfo ([IO.Path]::GetPathRoot($Data))
    if ($drive.AvailableFreeSpace -lt 4GB) { Fail "Drive $($drive.Name) has too little free space: about 4 GB is needed." }
    $src = ''
    if ((Get-Item -LiteralPath $Disc).PSIsContainer) { $src = $Disc }
    elseif ([IO.Path]::GetFileName($Disc) -eq 'Moh2RelGC.elf') { $src = Split-Path -Parent (Split-Path -Parent $Disc) }
    $ext = [IO.Path]::GetExtension($Disc).ToLower()
    if ($src) {
        if (-not ((Test-Path -LiteralPath "$src\sys\boot.bin") -and (Test-Path -LiteralPath "$src\files\Moh2RelGC.elf"))) { Fail "$src is not a complete extracted disc (sys\boot.bin and files\Moh2RelGC.elf)." }
        $id = Read-Id "$src\sys\boot.bin"
        if ($id -ne $GameId) { Fail (Wrong-Disc $id) }
        if ($src.TrimEnd('\') -eq $game) { Fail 'Choose your own disc, not the game folder this setup made.' }
        Pct 1 'Copying your extracted disc (about 1.4 GB)'      # a copy: the data fix must not change your own files
        Remove-Game
        Native { & robocopy.exe "$src\sys" "$game\sys" /E /NFL /NDL /NJH /NJS /NP | Out-Null }
        if ($LASTEXITCODE -ge 8) { Fail 'Could not copy the disc files.' }
        Native { & robocopy.exe "$src\files" "$game\files" /E /NFL /NDL /NJH /NJS /NP | Out-Null }
        if ($LASTEXITCODE -ge 8) { Fail 'Could not copy the disc files.' }
    } elseif ($ext -in '.iso', '.gcm', '.ciso') {
        $image = $Disc; $tempIso = "$Data\disc-temp.iso"
        if ($ext -eq '.ciso') {
            $python = "$(Get-Pinned 'python')\python.exe"
            Pct 1 'Unpacking the CISO (about 1.4 GB, removed afterwards)'
            Native { & $python -I "$kit\ciso2iso.py" $Disc $tempIso 2>&1 | ForEach-Object { Say "$_" } }
            if ($LASTEXITCODE -ne 0) { Remove-Item -LiteralPath $tempIso -ErrorAction SilentlyContinue; Fail 'Could not read that CISO image.' }
            $image = $tempIso
        }
        $id = Read-Id $image
        if ($id -ne $GameId) { Remove-Item -LiteralPath $tempIso -ErrorAction SilentlyContinue; Fail (Wrong-Disc $id) }
        Pct 2 'Extracting your disc (about 1.4 GB)'
        Remove-Game
        Native { & "$runtime\dolrecomp.exe" extract $image $game 2>&1 | Select-Object -Last 3 | ForEach-Object { Say "$_" } }
        $ok = $LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath "$game\files\Moh2RelGC.elf")
        Remove-Item -LiteralPath $tempIso -ErrorAction SilentlyContinue
        if (-not $ok) { Fail 'Could not extract that disc image.' }
    } else { Fail "$Disc is not a .iso, .gcm or .ciso image. Convert other formats (.rvz, .gcz, .nkit) to ISO in Dolphin first." }
    if ((Sha "$game\files\Moh2RelGC.elf") -ne $ElfSha) { Fail 'This disc is another revision of the game; only the USA release is supported.' }
    Set-Content -LiteralPath $mark -Value $Disc -Encoding UTF8
}
Set-Content -LiteralPath $discFile -Value $Disc -Encoding UTF8

# ---------------------------------------------------------------- tools and the game program
Pct 10 'Getting Python (about 10 MB, the first time only)'
$python = "$(Get-Pinned 'python')\python.exe"
Pct 12 'Getting the compiler (188 MB to download, the first time only)'
$llvm = Get-Pinned 'llvm'
if (-not (Test-Path -LiteralPath "$llvm\bin\clang.exe")) { Fail "The compiler is incomplete: $llvm\bin\clang.exe is missing." }

Pct 20 'Preparing the game program'
$dol = "$game\sys\main.dol"
if (-not (Test-Path -LiteralPath $dol) -or (Sha $dol) -ne $DolSha) {
    Native { & $python -I "$kit\elf2dol.py" "$game\files\Moh2RelGC.elf" $dol 2>&1 | ForEach-Object { Say "$_" } }
    if ($LASTEXITCODE -ne 0 -or (Sha $dol) -ne $DolSha) { Fail 'Could not prepare the game program (Moh2RelGC.elf).' }
}
Native { & $python -I "$kit\patch_data.py" "$game\files" 2>&1 | ForEach-Object { Say "$_" } }
if ($LASTEXITCODE -ne 0) { Say 'note: the Operation Rapunzel fix could not be applied; the game works without it.' }
foreach ($d in 'user\Config', 'user\GC\USA\Card A', 'states') { New-Item -ItemType Directory -Force -Path "$Data\$d" | Out-Null }

# What the generated C depends on. (The host and mod sources are compiled from this package directly.)
$inputs = @("$kit\inject.txt", "$runtime\dolrecomp.exe") + @(Get-ChildItem -LiteralPath "$kit\module-src" -Recurse -File | Where-Object { $_.Extension -ne '.pyc' -and $_.DirectoryName -notlike '*\mod' } | Sort-Object FullName | ForEach-Object { $_.FullName })
$key = "$DolSha " + (($inputs | ForEach-Object { (Sha $_).Substring(0, 12) }) -join ' ')
$kitStamp = "$Data\.recompiled-from"
if ($Rebuild -or (Text $kitStamp) -ne $key -or -not (Test-Path -LiteralPath "$build\generated\generated.h")) {
    Pct 22 'Recompiling the game program to C (DolRecomp)'
    Remove-Item -LiteralPath $kitStamp -ErrorAction SilentlyContinue
    foreach ($d in $build, $obj) { if (Test-Path -LiteralPath $d) { Remove-Item -LiteralPath $d -Recurse -Force } }
    New-Item -ItemType Directory -Force -Path $build | Out-Null
    Native { & robocopy.exe "$kit\module-src" $build /E /NFL /NDL /NJH /NJS /NP | Out-Null }
    if ($LASTEXITCODE -ge 8) { Fail 'Could not copy the sources.' }
    $env:DOLRECOMP_SEMANTICS = 'fast'; $env:DOLRECOMP_C_SPARSE_ENTRIES = '1'; $env:DOLRECOMP_C_CHUNK_INSTRUCTIONS = '1024'
    $env:DOLRECOMP_C_INJECT = "$kit\inject.txt"
    Native { & "$runtime\dolrecomp.exe" "-j$([Environment]::ProcessorCount)" --backend=c --cpu gekko --gamecube $dol $build 2>&1 | Select-String -Pattern 'chunks|inject|error' | ForEach-Object { Say "$_" } }
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath "$build\generated\generated.h")) { Fail 'DolRecomp failed.' }
    Copy-Item -LiteralPath $dol -Destination "$build\generated\main.dol" -Force
    Set-Content -LiteralPath $kitStamp -Value $key
} elseif ((Text "$Data\version.txt") -ne $version -and (Test-Path -LiteralPath $obj)) {
    # another version: unpacked files can be older than the objects made from their predecessors, so dates say nothing
    Get-ChildItem -LiteralPath $obj -Filter *.o | Where-Object { $_.Name -notlike 'chunks_*' } | Remove-Item -Force
}

# ---------------------------------------------------------------- compile
Pct 25 "Compiling the game (the long part)$(Left $CompileGuess)"
Remove-Item -LiteralPath "$Data\version.txt" -ErrorAction SilentlyContinue
foreach ($v in 'MOHF_PGO_GEN', 'MOHF_PGO', 'MOHF_GAME_OPT', 'MOHF_MARCH', 'MOHF_LTO', 'MOHF_CONSOLE') { Remove-Item -LiteralPath "Env:$v" -ErrorAction SilentlyContinue }
Native { & $python "$native\build_native.py" $Data 2>&1 | ForEach-Object {
    if ("$_" -match '^\s+(\d+)/(\d+)\s+\S+(?:\s+left (\d+))?') { $eta = if ($Matches[3]) { Left ([double]$Matches[3] + 5) } else { '' }; Pct (25 + [int](73 * [int]$Matches[1] / [int]$Matches[2])) "Compiling the game: $($Matches[1]) of $($Matches[2]) files$eta" } else { Say "$_" } } }
if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $exe)) { Fail "The game did not compile. Details: $log" }
Set-Content -LiteralPath "$Data\version.txt" -Value $version
Pct 100 'Setup is complete. The game is ready to play.'
exit 0
