# Builds the release zip of the native version: dist\MOHFrontline-Native-v<native\version.txt>-windows-x64.zip
# It holds the launcher, the setup and sources only. The game itself is compiled on each player's PC from their own disc:
# mohf_native.exe contains the game's program, so it (and the build folder it is in) must never be shared.
#
# usage: powershell -ExecutionPolicy Bypass -File tools\package_native.ps1 -Llvm <llvm-mingw folder>
#            -Runtime <folder with dolrecomp.exe and vcruntime140.dll> [-Profile <native_pgo.profdata>] [-Out <folder>]
#   -Profile  the speed profile from claude_pgo.cmd (counts of how often each piece of code runs): players' builds are then
#             laid out like yours; without it the game runs a little slower
param(
    [Parameter(Mandatory = $true)][string]$Llvm,
    [Parameter(Mandatory = $true)][string]$Runtime,
    [string]$Profile,
    [string]$Out
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = "$repo\dist" }
$version = (Get-Content -LiteralPath "$repo\native\version.txt" -Raw).Trim()
$name = "MOHFrontline-Native-v$version-windows-x64"
$stage = "$Out\$name"
$zip = "$Out\$name.zip"
if ((Test-Path -LiteralPath $stage) -or (Test-Path -LiteralPath $zip)) { throw "$stage (or its .zip) already exists. Delete or rename it, or change native\version.txt." }

# Copies named files or patterns only, so nothing unexpected gets in.
function Put([string]$from, [string]$to, [string[]]$only) {
    New-Item -ItemType Directory -Force -Path "$stage\$to" | Out-Null
    foreach ($p in $only) {
        $f = @(Get-ChildItem -Path "$from\$p" -File)
        if (-not $f.Count) { throw "nothing matches $from\$p" }
        $f | Copy-Item -Destination "$stage\$to"
    }
}

# the launcher
$hl = "$repo\honor-launcher"
New-Item -ItemType Directory -Force -Path $stage | Out-Null
Push-Location $hl
try {
    & "$Llvm\bin\windres.exe" src\honor.rc -O coff -o "$Out\honor_res.o"
    if ($LASTEXITCODE -ne 0) { throw 'launcher resources failed' }
    & "$Llvm\bin\clang.exe" -O2 -s -std=gnu11 -municode -mwindows -D_WIN32_WINNT=0x0A00 -o "$stage\HonorLauncher.exe" `
        src\gfx.c src\ini.c src\games.c src\frontline.c src\ui.c src\plat_win32.c "$Out\honor_res.o" `
        -lshell32 -lcomdlg32 -lole32 -lgdi32 -luser32 -static
    if ($LASTEXITCODE -ne 0) { throw 'launcher build failed' }
} finally { Pop-Location }
Put "$hl\fonts" 'fonts' '*.ttf', '*-LICENSE.txt'
Put "$repo\tools" '.' 'Setup.cmd'
Put $repo '.' 'README.md', 'LICENSE'

# what the setup compiles on the player's PC
Put "$repo\native" 'native' 'setup_native.ps1', 'update.ps1', 'build_native.py', 'apply_inject.py', 'optimize_chunks.py', 'region_native.py', 'inject_native.txt', 'version.txt'
Put "$repo\native\host" 'native\host' '*.c', '*.h', '*.inc'
Put "$repo\native\gx" 'native\gx' '*.c', '*.h', '*.inc'
if ($Profile) { Copy-Item -LiteralPath $Profile -Destination "$stage\native\native_pgo.profdata" }
Put "$repo\kit" 'kit' 'elf2dol.py', 'ciso2iso.py', 'patch_data.py', 'inject.txt'
foreach ($d in 'abi', 'mod', 'gx\src\core', 'gx\include\core', 'gx\include\cpu', 'gx\include\gxruntime') { Put "$repo\kit\module-src\$d" "kit\module-src\$d" '*.*' }
Put $Runtime 'runtime' 'dolrecomp.exe', 'vcruntime140.dll'
Put "$repo\patches" 'patches' '*.*'            # the changes to DolRecomp and ModernGekko (GPL)
Put "$repo\tools\music" 'tools\music' 'import_hq.cmd', 'import_hq.py', 'README.md'

# nothing from the game, and no program but these two
$bad = Get-ChildItem -LiteralPath $stage -Recurse -File | Where-Object {
    $_.Extension -in '.iso', '.gcm', '.ciso', '.rvz', '.dol', '.elf', '.viv', '.gsh', '.gci', '.raw', '.pcm', '.wav', '.mp3', '.flac', '.log', '.cache', '.mohfs', '.o', '.png', '.bmp' -or
    ($_.Extension -eq '.exe' -and $_.Name -notin 'HonorLauncher.exe', 'dolrecomp.exe') }
if ($bad) { throw "must not be in a release: $($bad.FullName -join ', ')" }

Compress-Archive -LiteralPath $stage -DestinationPath $zip
Get-Item -LiteralPath $zip | Select-Object Name, Length
