# Aegisub on OHOS -- finish the Boost fetch unattended.
#
# The download loop (scripts/fetch-boost.ps1, or a manual curl -r loop) can take
# a long time on a throttled network.  This watchdog waits for the archive to
# reach its expected size, verifies that it really is an xz stream, extracts the
# header tree into third_party/boost, and cleans up.
#
# Run it in a background window alongside the download:
#   powershell -ExecutionPolicy Bypass -File scripts/finish-boost.ps1
#
# It exits 0 once third_party/boost/boost/version.hpp exists.

[CmdletBinding()]
param(
    [string]$Version = '1.83.0',

    # Expected size of boost-<version>.tar.xz.  Pass 0 to accept whatever is on
    # disk once the download loop has stopped growing the file.
    [int64]$ExpectedSize = 93859512,

    [int]$PollSeconds = 30,
    [int]$MaxMinutes = 240
)

$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $scriptDir
$deps = Join-Path $root '_deps'
$thirdParty = Join-Path $root 'third_party'
$archive = Join-Path $deps ('boost-{0}.tar.xz' -f $Version)
$dest = Join-Path $thirdParty 'boost'
$done = Join-Path $dest 'boost\version.hpp'

if (Test-Path $done) {
    Write-Host "Boost headers already present: $dest"
    exit 0
}

New-Item -ItemType Directory -Force -Path $deps, $thirdParty | Out-Null

$deadline = (Get-Date).AddMinutes($MaxMinutes)
$lastSize = [int64]-1
$stable = 0

Write-Host "waiting for $archive (expected $ExpectedSize bytes, up to $MaxMinutes minutes)"

while ((Get-Date) -lt $deadline) {
    $size = if (Test-Path $archive) { [int64](Get-Item $archive).Length } else { [int64]0 }

    if ($size -ne $lastSize) {
        Write-Host ('  {0:HH:mm:ss}  {1:N1} MB' -f (Get-Date), ($size / 1MB))
        $lastSize = $size
        $stable = 0
    }
    else {
        $stable++
    }

    $complete = ($ExpectedSize -gt 0 -and $size -ge $ExpectedSize) -or
                ($ExpectedSize -le 0 -and $stable -ge 4)

    if ($complete) {
        Write-Host ("archive complete: {0:N1} MB" -f ($size / 1MB))

        # Verify the xz magic (FD 37 7A 58 5A 00) before trusting the file.
        $head = [byte[]](Get-Content $archive -Encoding Byte -TotalCount 6)
        $magic = ($head | ForEach-Object { $_.ToString('x2') }) -join ''
        if (-not $magic.StartsWith('fd377a585a00')) {
            throw "downloaded file is not an xz archive (magic: $magic); delete $archive and retry the download"
        }

        if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }
        Write-Host 'extracting boost/ headers ...'
        & tar.exe -xf $archive -C $thirdParty --strip-components=1 ('boost-{0}/boost' -f $Version)

        if (-not (Test-Path $done)) { throw "extraction produced no headers at $dest" }

        $count = (Get-ChildItem $dest -Recurse -File | Measure-Object).Count
        Write-Host "boost headers -> $dest ($count files)"
        Select-String -Path $done -Pattern 'BOOST_LIB_VERSION' | Select-Object -First 1 | ForEach-Object { $_.Line.Trim() }

        Remove-Item $archive -Force -ErrorAction SilentlyContinue
        Get-ChildItem $deps -Filter 'boost.part*' -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
        Get-ChildItem $deps -Filter 'seg.bin' -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
        exit 0
    }

    Start-Sleep -Seconds $PollSeconds
}

throw "timed out after $MaxMinutes minutes waiting for $archive"
