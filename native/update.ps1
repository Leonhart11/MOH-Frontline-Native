# Medal of Honor: Frontline, native PC version: updates this release's own files from the project's GitHub releases.
# The launcher runs it ("Check for updates"), then restarts and lets the setup rebuild what changed in the game.
#   -Check     prints "new: <version>" or "none"
#   -Install   downloads the newest release, checks it, and swaps it in. The old files stay in update\old until the next setup.
# Game folders, saves, settings and the launcher's hldata folder are not touched: only files and folders that are part of a
# release are replaced. Nothing about this PC or its user is sent.
param([string]$Root = (Split-Path -Parent $PSScriptRoot), [switch]$Check, [switch]$Install)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
# The repository by its number (it stays the same when the project is renamed), then by name.
$Feeds = 'https://api.github.com/repositories/1484511948/releases?per_page=30', 'https://api.github.com/repos/Leonhart11/MOH-Frontline-Native/releases?per_page=30'
$From = 'https://github.com/'                  # downloads must come from here
function Pct([int]$p, [string]$m) { Write-Host ('[{0,3}%] {1}' -f $p, $m) }
function Fail([string]$m) { Write-Host "error: $m"; exit 1 }
trap { Fail "$($_.Exception.Message)" }
# "1.2.3-beta4" as something that sorts; a finished version comes after its betas; $null for anything else
function Rank([string]$v) {
    if ($v -notmatch '^v?(\d{1,4})\.(\d{1,4})\.(\d{1,4})(?:-beta(\d{1,4}))?$') { return $null }
    $b = if ($Matches[4]) { [int]$Matches[4] } else { 9999 }
    '{0:D4}.{1:D4}.{2:D4}.{3:D4}' -f [int]$Matches[1], [int]$Matches[2], [int]$Matches[3], $b
}

$Root = (Resolve-Path -LiteralPath $Root).Path.TrimEnd('\')
if (-not (Test-Path -LiteralPath "$Root\native\version.txt") -or (Test-Path -LiteralPath "$Root\.git")) { Fail 'This launcher is not in an unpacked release, so it cannot update itself.' }
$mine = (Get-Content -LiteralPath "$Root\native\version.txt" -Raw).Trim()
$list = $null
foreach ($f in $Feeds) { try { $list = @(Invoke-RestMethod $f -UseBasicParsing -TimeoutSec 20 -UserAgent 'HonorLauncher' -Headers @{ Accept = 'application/vnd.github+json' } | ForEach-Object { $_ }); break } catch { } }
if ($null -eq $list) { Fail "Couldn't reach GitHub to look for updates. Check the internet connection and try again later." }
$best = $null; $bestRank = Rank $mine
foreach ($r in $list) {
    if ($r.draft) { continue }
    $v = "$($r.tag_name)" -replace '^v', ''; $k = Rank $v
    $a = @($r.assets | Where-Object { $_.name -eq "MOHFrontline-Native-v$v-windows-x64.zip" -and $_.state -eq 'uploaded' })[0]
    if ($k -and $a -and (-not $bestRank -or [string]::CompareOrdinal($k, $bestRank) -gt 0)) { $best = @{ V = $v; A = $a }; $bestRank = $k }
}
if (-not $best) { Write-Host 'none'; exit 0 }
if (-not $Install) { Write-Host "new: $($best.V)"; exit 0 }

$a = $best.A; $url = "$($a.browser_download_url)"
if (-not $url.StartsWith($From)) { Fail 'The download is not on GitHub.' }
if ("$($a.digest)" -notmatch '^sha256:([0-9a-f]{64})$') { Fail 'GitHub gave no checksum for the download. Download the new version by hand.' }
$sha = $Matches[1]
$up = "$Root\update"
if (Test-Path -LiteralPath $up) { Remove-Item -LiteralPath $up -Recurse -Force }
New-Item -ItemType Directory -Force -Path "$up\new", "$up\old" | Out-Null
Pct 10 "Downloading version $($best.V) ($('{0:N1}' -f ($a.size / 1e6)) MB)"
$zip = "$up\release.zip"
try { Invoke-WebRequest $url -OutFile $zip -UseBasicParsing -UserAgent 'HonorLauncher' } catch { Fail 'The download failed. Check the internet connection and try again.' }
if ((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne $sha) { Fail 'The download is damaged. Try again.' }
Pct 60 'Unpacking'
Expand-Archive -LiteralPath $zip -DestinationPath "$up\new"
$src = "$up\new\MOHFrontline-Native-v$($best.V)-windows-x64"
foreach ($n in 'HonorLauncher.exe', 'native\version.txt', 'native\setup_native.ps1', 'kit', 'runtime') { if (-not (Test-Path -LiteralPath "$src\$n")) { Fail 'The new version is incomplete. Nothing was changed.' } }
if ((Get-Content -LiteralPath "$src\native\version.txt" -Raw).Trim() -ne $best.V) { Fail 'The new version is mislabeled. Nothing was changed.' }

Pct 80 'Replacing the old files'
$done = @()            # Directory.Move renames (files too): whole or not at all. Move-Item may go file by file.
try {
    foreach ($i in Get-ChildItem -LiteralPath $src -Force) {
        $n = $i.Name; if ($n -in 'hldata', 'update') { continue }
        $had = Test-Path -LiteralPath "$Root\$n"
        if ($had) { [IO.Directory]::Move("$Root\$n", "$up\old\$n") }          # (a running exe can be moved, not overwritten)
        $done += @{ N = $n; Had = $had }
        [IO.Directory]::Move($i.FullName, "$Root\$n")
    }
} catch {
    $why = $_.Exception.Message
    for ($k = $done.Count - 1; $k -ge 0; $k--) {                                           # all or nothing
        $n = $done[$k].N
        try {
            if (Test-Path -LiteralPath "$Root\$n") { Remove-Item -LiteralPath "$Root\$n" -Recurse -Force }
            if ($done[$k].Had) { [IO.Directory]::Move("$up\old\$n", "$Root\$n") }
        } catch { }
    }
    Fail "The old version was kept, because a file could not be replaced: $why"
}
Pct 100 "Updated to $($best.V)"
exit 0
