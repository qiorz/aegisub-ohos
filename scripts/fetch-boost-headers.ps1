# Aegisub on OHOS -- vendor the Boost headers the port needs, module by module.
#
# Why not the Boost release tarball
# ---------------------------------
# The obvious approach -- download boost-1.83.0.tar.xz (89.5 MB) and extract the
# `boost/` directory -- is what this script replaces.  On this network it does
# not work reliably:
#
#   * the release archives (boost.org, archives.boost.io) are unreachable;
#   * only GitHub release *proxies* work, at ~40-70 KB/s, and they occasionally
#     ignore the Range header and return the whole file;
#   * the result was a multi-round concatenation that passed the xz magic check
#     and whose length was correct, but failed to decompress ("Truncated input
#     file") -- i.e. internally inconsistent compressed blocks.
#
# The individual Boost libraries are separate GitHub repositories, each a few
# hundred KB, with headers under `include/boost/`.  Fetching those gives:
#   * ~25 MB instead of 89.5 MB;
#   * one small self-contained archive per module, so a failure retries one
#     module instead of the whole 89 MB;
#   * no xz-level stream consistency problem.
#
# The module list below covers Boost's own transitive dependencies for the
# libraries Aegisub uses.  `test`, `build`, `tools` and the compiled libraries
# are not fetched.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File scripts/fetch-boost-headers.ps1
#   powershell -ExecutionPolicy Bypass -File scripts/fetch-boost-headers.ps1 -Only interprocess,intrusive

[CmdletBinding()]
param(
    [string]$Version = '1.83.0',
    [int]$MaxAttemptsPerModule = 12,
    [string[]]$Only = @()
)

$ErrorActionPreference = 'Stop'

trap {
    Write-Host ('FETCH-BOOST-HEADERS FAILED at line {0}: {1}' -f $_.InvocationInfo.ScriptLineNumber, $_) -ForegroundColor Red
    exit 9
}

# `powershell -File script.ps1 -Only a,b` passes "a,b" as ONE string, unlike
# `pwsh -Command` or an interactive prompt which bind it as a two-element array.
# Normalise both spellings so the documented usage works either way.
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ -ne '' } | ForEach-Object { $_.Trim() })

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $scriptDir
$work = Join-Path $root '_deps\boost-modules'
$dest = Join-Path $root 'third_party\boost'

New-Item -ItemType Directory -Force -Path $work | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $dest 'boost') | Out-Null

$curl = (Get-Command curl.exe -ErrorAction SilentlyContinue).Source
if (-not $curl) { throw 'curl.exe not found' }

$proxies = @(
    'https://gh-proxy.com/https://github.com/boostorg/{0}/archive/refs/tags/boost-{1}.tar.gz'
    'https://ghproxy.net/https://github.com/boostorg/{0}/archive/refs/tags/boost-{1}.tar.gz'
)

# Boost modules whose headers the port needs.
#
# This list is the transitive header closure for what Aegisub actually includes
# (checked against the #include graph of libaegisub/ and src/): intrusive,
# interprocess streams, flyweight, regex, range, algorithm, io, fusion, phoenix,
# spirit, lexical_cast, asio, container, type_traits, preprocessor, mpl.
#
# Only repositories that exist under github.com/boostorg are listed; every entry
# here has been fetched successfully at least once.  `test`, `build`, `tools`,
# `boostdep` and the separately compiled libraries are deliberately absent.
$modules = @(
    # foundation
    'config', 'assert', 'throw_exception', 'static_assert', 'core', 'utility',
    'type_traits', 'preprocessor', 'mpl', 'container', 'move', 'intrusive',
    'container_hash', 'describe', 'mp11', 'concept_check', 'function_types',
    'typeof', 'optional', 'smart_ptr', 'iterator', 'range', 'algorithm',
    'io', 'lexical_cast', 'numeric_conversion',

    # Boost's own legacy support headers (boost/detail/*), still included by
    # flyweight and iterator in 1.83.
    'detail',

    # Needed by boost/flyweight's hashed_factory, which Aegisub's
    # boost::flyweight<std::string> members instantiate.
    'multi_index',

    # boost/predef/* is included by boost/phoenix/version.hpp, i.e. by the
    # Spirit/Phoenix parser that libaegisub's options parser uses.
    'predef',

    # the libraries Aegisub uses directly
    'flyweight', 'interprocess', 'regex', 'fusion', 'phoenix', 'spirit',
    'bind', 'function', 'type_index', 'align', 'winapi', 'integer', 'rational',
    'tuple', 'array', 'unordered', 'pool', 'exception', 'system', 'variant2',
    'variant', 'endian', 'dynamic_bitset', 'local_function', 'proto',
    'signals2', 'any', 'conversion', 'parameter', 'multiprecision', 'compat',
    'asio'
) | Select-Object -Unique

if ($Only.Count -gt 0) {
    $modules = $modules | Where-Object { $Only -contains $_ }
}

Write-Host ("fetching {0} Boost modules into {1}" -f $modules.Count, $dest)

$failed = @()
$index = 0

foreach ($module in $modules) {
    $index++
    $tag = 'boost-{0}' -f $Version
    $archive = Join-Path $work ("{0}-{1}.tar.gz" -f $module, $Version)

    # Expected size, from a HEAD request.  Without this check a *truncated* 200
    # response is indistinguishable from a complete one -- which is how the first
    # attempt produced archives that failed with "Truncated tar archive detected".
    $expected = [int64]0
    foreach ($template in $proxies) {
        $head = @(& $curl -sIL --max-time 30 ($template -f $module, $Version) 2>$null)
        foreach ($h in $head) {
            if ($h -match '^content-length:\s*(\d+)') { $expected = [int64]$Matches[1]; break }
        }
        if ($expected -gt 0) { break }
    }

    $haveArchive = (Test-Path $archive) -and ($expected -gt 0) -and ((Get-Item $archive).Length -eq $expected)

    if (-not $haveArchive) {
        $ok = $false
        for ($attempt = 1; $attempt -le $MaxAttemptsPerModule -and -not $ok; $attempt++) {
            $url = $proxies[($attempt - 1) % $proxies.Count] -f $module, $Version
            Remove-Item $archive -Force -ErrorAction SilentlyContinue
            & $curl -sL --max-time 120 -o $archive $url 2>$null | Out-Null

            if (-not (Test-Path $archive)) { Start-Sleep -Seconds 3; continue }
            $size = (Get-Item $archive).Length

            # Three independent acceptance criteria:
            #   1. the size matches the HEAD Content-Length (catches truncation);
            #   2. the gzip magic is present (catches HTML error pages);
            #   3. the archive lists cleanly (catches a torn tail that kept the
            #      right length but lost bytes -- concatenated proxy responses).
            if ($expected -gt 0 -and $size -ne $expected) {
                Write-Verbose ("{0}: size {1} != expected {2}" -f $module, $size, $expected)
                Remove-Item $archive -Force -ErrorAction SilentlyContinue
                Start-Sleep -Seconds 2
                continue
            }

            $magic = [System.IO.File]::ReadAllBytes($archive)[0..1]
            if ($magic[0] -ne 0x1f -or $magic[1] -ne 0x8b) {
                Remove-Item $archive -Force -ErrorAction SilentlyContinue
                Start-Sleep -Seconds 2
                continue
            }

            $listing = & tar.exe -tzf $archive 2>&1
            if ($LASTEXITCODE -ne 0) {
                Remove-Item $archive -Force -ErrorAction SilentlyContinue
                Start-Sleep -Seconds 2
                continue
            }

            $ok = $true
        }

        if (-not $ok) {
            Write-Warning ("[{0}/{1}] {2}: download failed after {3} attempts" -f $index, $modules.Count, $module, $MaxAttemptsPerModule)
            $failed += $module
            continue
        }
    }

    # Each module repository keeps its headers under `include/boost/`.  Extract
    # the whole archive into a scratch directory (Windows' bsdtar does not support
    # `--wildcards`, so no include filtering is attempted) and then merge only
    # `include/boost/` into the shared header tree.  Copy-Item -Recurse merges
    # into the existing tree, which is exactly the "collect one flat boost/
    # header tree" behaviour that is wanted.
    $scratch = Join-Path $work ("x_{0}" -f $module)
    if (Test-Path $scratch) { Remove-Item $scratch -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $scratch | Out-Null

    & tar.exe -xf $archive -C $scratch 2>$null
    $rc = $LASTEXITCODE

    $sourceRoot = Get-ChildItem $scratch -Directory -ErrorAction SilentlyContinue |
                  Select-Object -First 1
    $copied = 0
    if ($sourceRoot) {
        $boostDir = Join-Path $sourceRoot.FullName 'include\boost'
        if (Test-Path $boostDir) {
            Copy-Item -Path (Join-Path $boostDir '*') -Destination (Join-Path $dest 'boost') -Recurse -Force
            $copied = (Get-ChildItem $boostDir -Recurse -File | Measure-Object).Count
        }
    }

    if ($copied -eq 0) {
        Write-Warning ("[{0}/{1}] {2}: archive contained no include/boost (tar rc={3})" -f $index, $modules.Count, $module, $rc)
        $failed += $module
    }
    else {
        Write-Host ("[{0,2}/{1}] {2,-18} +{3,5} files" -f $index, $modules.Count, $module, $copied)
    }

    Remove-Item $scratch -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host ''
$versionHeader = Join-Path $dest 'boost\version.hpp'
if (Test-Path $versionHeader) {
    Select-String -Path $versionHeader -Pattern 'BOOST_LIB_VERSION' | Select-Object -First 1 | ForEach-Object { $_.Line.Trim() }
}
else {
    Write-Warning "boost/version.hpp was not produced (it lives in the 'config' module)"
}

$total = (Get-ChildItem $dest -Recurse -File -ErrorAction SilentlyContinue | Measure-Object).Count
Write-Host ("boost headers: {0} files in {1}" -f $total, $dest)

if ($failed.Count -gt 0) {
    Write-Warning ("modules that failed: {0}" -f ($failed -join ', '))
    exit 1
}
