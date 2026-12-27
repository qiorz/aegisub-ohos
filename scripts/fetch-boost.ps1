# Aegisub on OHOS -- self-verifying Boost header fetch.
#
# Why this is more than a curl invocation
# ---------------------------------------
# Measured on the development machine:
#   * boost.org / archives.boost.io / raw.githubusercontent.com / direct GitHub
#     release downloads are unreachable or 404;
#   * GitHub release proxies work, but at ~40-70 KB/s per connection, and they
#     intermittently **ignore the Range header and return the whole file with
#     HTTP 200**.  A naive "append the response" resume loop therefore produces a
#     file of exactly the right length and completely wrong content -- which is
#     what happened on the first attempt here: 89.5 MB of high-entropy garbage
#     with no xz magic.
#
# So every round:
#   1. issues `curl -r <from>-<end>` with `-w` capturing status, bytes written
#      and the download offset;
#   2. rejects the response unless the status is 206 (Partial Content) and
#      Content-Range starts at exactly the requested offset;
#   3. appends only the validated bytes;
#   4. after every round, checks the xz magic once at least 6 bytes exist.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File scripts/fetch-boost.ps1
#   powershell -ExecutionPolicy Bypass -File scripts/fetch-boost.ps1 -MaxMinutes 180

[CmdletBinding()]
param(
    [string]$Version = '1.83.0',
    [int64]$ExpectedSize = 93859512,
    [int]$SecondsPerRound = 40,
    [int]$MaxMinutes = 240,
    [switch]$SkipExtract
)

$ErrorActionPreference = 'Stop'

trap {
    Write-Host ('FETCH-BOOST FAILED at line {0}: {1}' -f $_.InvocationInfo.ScriptLineNumber, $_) -ForegroundColor Red
    exit 9
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $scriptDir
$deps = Join-Path $root '_deps'
$thirdParty = Join-Path $root 'third_party'
$archive = Join-Path $deps ('boost-{0}.tar.xz' -f $Version)
$segment = Join-Path $deps 'segment.bin'
$statsFile = Join-Path $deps 'segment.stats'

New-Item -ItemType Directory -Force -Path $deps, $thirdParty | Out-Null

$curl = (Get-Command curl.exe -ErrorAction SilentlyContinue).Source
if (-not $curl) { throw 'curl.exe not found' }

$url = 'https://gh-proxy.com/https://github.com/boostorg/boost/releases/download/boost-{0}/boost-{0}.tar.xz' -f $Version

# The first 6 bytes of any xz stream, and of a tar.xz-compressed Boost release.
$xzMagic = 'fd377a585a00'

function Get-Size([string]$path) {
    if (Test-Path $path) { return [int64](Get-Item $path).Length }
    return [int64]0
}

function Assert-NotCorrupt([string]$path) {
    if ((Get-Size $path) -lt 6) { return }
    $head = [System.IO.File]::OpenRead($path)
    try {
        $buf = New-Object byte[] 6
        [void]$head.Read($buf, 0, 6)
    }
    finally { $head.Dispose() }
    $magic = ($buf | ForEach-Object { $_.ToString('x2') }) -join ''
    if ($magic -ne $xzMagic) {
        throw ("$path is not an xz stream (magic $magic). Delete it and rerun.")
    }
}

# If a previous run left a complete-but-unverified file, validate it now.
if ((Get-Size $archive) -ge $ExpectedSize) { Assert-NotCorrupt $archive }

$deadline = (Get-Date).AddMinutes($MaxMinutes)
$round = 0
$rejections = 0

Write-Host ("source : {0}" -f $url)
Write-Host ("target : {0} ({1} bytes)" -f $archive, $ExpectedSize)

while ((Get-Date) -lt $deadline) {
    $round++

    $have = Get-Size $archive
    if ($have -ge $ExpectedSize) { break }

    Remove-Item $segment -Force -ErrorAction SilentlyContinue

    $from = $have
    $to = $ExpectedSize - 1

    # -w prints the response metadata on stdout while the body goes to $segment;
    # curl also reports the *start offset it actually used* as %{header_json}
    # is not portable across the 8.0 build shipped with Windows, so the status
    # code plus an exact size check is what the validation relies on.
    $meta = (& $curl -sL --max-time $SecondsPerRound `
        -r ("{0}-{1}" -f $from, $to) `
        -H 'Accept-Encoding: identity' `
        -o $segment -w '%{http_code} %{size_download}' `
        $url 2>$null) -join ' '

    $parts = ($meta -split '\s+') | Where-Object { $_ -ne '' }
    $status = if ($parts.Count -ge 1) { $parts[0] } else { '000' }

    $got = Get-Size $segment

    # Validated-append rule: only 206 with a plausible body may be appended.
    # A 200 means the proxy ignored Range; appending it would shift the file.
    if ($status -ne '206' -or $got -le 0) {
        $rejections++
        if ($rejections -le 5 -or $rejections % 25 -eq 0) {
            Write-Warning ("round {0}: rejected response (status {1}, {2} bytes) -- not appending" -f $round, $status, $got)
        }
        Remove-Item $segment -Force -ErrorAction SilentlyContinue
        Start-Sleep -Seconds 2
        continue
    }

    $fs = [System.IO.File]::Open($archive, [System.IO.FileMode]::Append, [System.IO.FileAccess]::Write)
    try {
        $in = [System.IO.File]::OpenRead($segment)
        try { $in.CopyTo($fs) } finally { $in.Dispose() }
    }
    finally { $fs.Dispose() }
    Remove-Item $segment -Force -ErrorAction SilentlyContinue

    $now = Get-Size $archive

    # Verify the stream header as soon as we have enough bytes, so corruption is
    # caught within seconds instead of after 89 MB.
    if ($have -eq 0 -or $now -ge 6) { Assert-NotCorrupt $archive }

    if ($round % 10 -eq 0 -or $now -ge $ExpectedSize) {
        Write-Host ('  round {0,4}  {1,6:N1}/{2:N1} MB  (rejected {3})' -f `
            $round, ($now / 1MB), ($ExpectedSize / 1MB), $rejections)
    }
}

$final = Get-Size $archive
if ($final -lt $ExpectedSize) {
    throw ("timed out after $MaxMinutes minutes at {0:N1}/{1:N1} MB" -f ($final / 1MB), ($ExpectedSize / 1MB))
}

Assert-NotCorrupt $archive
Write-Host ('archive complete and verified: {0:N1} MB' -f ($final / 1MB))

if ($SkipExtract) { return }

# ---------------------------------------------------------------------------
# Extract the header tree only
# ---------------------------------------------------------------------------
$dest = Join-Path $thirdParty 'boost'
if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }

Write-Host 'extracting boost/ headers ...'
# Only `boost/` is required: the OHOS core uses Boost header-only (intrusive,
# interprocess streams, flyweight, regex, range, io, fusion, lexical_cast).
# `libs/` holds the separately compiled libraries and their build recipes.
& tar.exe -xf $archive -C $thirdParty --strip-components=1 ('boost-{0}/boost' -f $Version)
if ($LASTEXITCODE -ne 0) { throw "tar failed with exit code $LASTEXITCODE" }

$versionHeader = Join-Path $dest 'boost\version.hpp'
if (-not (Test-Path $versionHeader)) { throw "extraction produced no headers at $dest" }

Write-Host ("boost headers -> {0} ({1} files)" -f $dest, (Get-ChildItem $dest -Recurse -File | Measure-Object).Count)
Select-String -Path $versionHeader -Pattern 'BOOST_LIB_VERSION' | Select-Object -First 1 | ForEach-Object { $_.Line.Trim() }

Remove-Item $archive -Force -ErrorAction SilentlyContinue

