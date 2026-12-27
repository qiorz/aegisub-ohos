# Aegisub on OHOS -- compile-check the port's own translation units.
#
# `probe-native.ps1` proves the toolchain works but only compiles the probe.
# This script compiles every file in native/port/ and native/api/ for OHOS
# individually (syntax + full semantic analysis, no linking), so that errors in
# the port's own code surface in seconds instead of after a full 200-file core
# build.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File scripts/check-port.ps1
#   powershell -ExecutionPolicy Bypass -File scripts/check-port.ps1 -Arch x86_64

[CmdletBinding()]
param(
    [string]$SdkPath = '',
    [ValidateSet('arm64-v8a', 'x86_64')]
    [string]$Arch = 'arm64-v8a'
)

$ErrorActionPreference = 'Stop'

trap {
    Write-Host ('CHECK-PORT FAILED at line {0}: {1}' -f $_.InvocationInfo.ScriptLineNumber, $_) -ForegroundColor Red
    exit 1
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $scriptDir

function Find-Sdk([string]$explicit) {
    $candidates = @()
    if ($explicit) { $candidates += (Join-Path $explicit 'native') }
    $candidates += @(
        'C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony\native',
        "$env:LOCALAPPDATA\Huawei\Sdk\openharmony\native"
    )
    foreach ($c in $candidates) {
        if (Test-Path (Join-Path $c 'build\cmake\ohos.toolchain.cmake')) { return $c }
    }
    throw 'OHOS native SDK not found; pass -SdkPath'
}

$sdk = Find-Sdk $SdkPath
$clangxx = Join-Path $sdk 'llvm\bin\clang++.exe'
$sysroot = Join-Path $sdk 'sysroot'
$target = switch ($Arch) {
    'arm64-v8a' { 'aarch64-linux-ohos' }
    'x86_64' { 'x86_64-linux-ohos' }
}

$outDir = Join-Path $root "native\build\check-port-$Arch"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$boostRoot = Join-Path $root 'third_party\boost'
$haveBoost = Test-Path (Join-Path $boostRoot 'boost\version.hpp')

# NOTE: this must not be called `$args` -- that is a PowerShell automatic
# variable and assigning to it makes the invocation fail in confusing ways.
$compileArgs = @(
    '-target', $target,
    "--sysroot=$sysroot",
    '-D__MUSL__',
    '-DAGI_OHOS=1',
    # Mirrors native/CMakeLists.txt: upstream's Meson build bakes these into
    # acconf.h, the port passes them as definitions.  The escaped quotes are
    # needed because PowerShell strips plain inner quotes when building the
    # argument vector, which would leave a bare path token.
    '-DP_DATA=\"/data/local/tmp/aegisub\"',
    '-DP_LOCALE=\"/data/local/tmp/aegisub/locale\"',
    '-std=c++20',
    '-fsyntax-only',
    '-Wall',
    '-Wextra',
    '-Wno-unused-parameter',
    '-include', (Join-Path $root 'native\compat\incl\agi_ohos_port.h'),
    '-I', (Join-Path $root 'native\compat\incl'),
    # native/port comes before the upstream include tree so that the port's
    # replacements (libaegisub/unicode.h, libaegisub/util.h, ...) win.
    '-I', (Join-Path $root 'native\port'),
    '-I', (Join-Path $root 'native\libaegisub\include'),
    '-I', (Join-Path $root 'native\core'),
    # native/libaegisub/common is searched LAST on purpose: it holds upstream's
    # unguarded charset_6937.h, which must not win over the generated guarded copy
    # in native/port (see native/port/charset_conv.cpp).
    '-idirafter', (Join-Path $root 'native\libaegisub\common'),
    '-I', (Join-Path $root 'native\api'),
    # The three third-party libraries the text stack is built from, for the one api/ file that
    # legitimately includes them (`agi_subtitle_render.cpp`, which drives libass).  Listed rather
    # than exempting that file from this check: the point of the check is that every source file
    # still compiles, and "it needs a header" is not a reason to stop looking at it.
    '-I', (Join-Path $root 'native\third_party\libass-0.17.5\libass'),
    '-I', (Join-Path $root 'native\third_party\freetype-VER-2-14-3\include'),
    '-I', (Join-Path $root 'native\third_party\harfbuzz-14.5.1\src'),
    '-I', (Join-Path $root 'native\third_party\fribidi-1.0.17\lib')
)
if ($haveBoost) { $compileArgs += @('-I', $boostRoot) }

Write-Host "target   : $target"
Write-Host "boost    : $(if ($haveBoost) { $boostRoot } else { 'NOT PRESENT' })"
Write-Host ''

# Files whose only missing dependency is Boost are expected to fail until
# scripts/fetch-boost.ps1 has completed; they are reported separately instead of
# as failures.
$boostDependent = @(
    'serialize_ass_ohos.cpp',    # ass_file.h -> boost/intrusive
    'ass_file_ohos.cpp',         # ass_file.h -> boost/intrusive
    'ass_style_ohos.cpp',        # ass_style.h -> libaegisub/color.h -> boost
    'charset_conv.cpp',          # upstream charset_conv.cpp -> boost/algorithm
    'charset_ohos.cpp',          # file_mapping.h -> boost/interprocess
    'karaoke_matcher_ohos.cpp',  # karaoke.h -> signal.h -> boost/config
    'log_ohos.cpp',              # log.h -> boost/interprocess bufferstream
    'text_file_reader.cpp',      # text_file_reader.h -> boost/algorithm trim
    'util_ohos.cpp',             # log.h -> boost/interprocess bufferstream
    'agi_core_c_api.cpp'         # ass_entry.h -> boost/intrusive list_hook
)

$files = @()
$files += Get-ChildItem (Join-Path $root 'native\port') -Filter *.cpp -File
$files += Get-ChildItem (Join-Path $root 'native\api') -Filter *.cpp -File

$ok = 0
$skipped = 0
$failed = @()

foreach ($f in $files) {
    # Compiler diagnostics arrive on stderr; with ErrorActionPreference=Stop
    # PowerShell would turn that into a terminating error, so degrade it for the
    # duration of the invocation and rely on the exit code instead.
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $output = & $clangxx @compileArgs $f.FullName 2>&1
        $exitCode = $LASTEXITCODE
    }
    finally {
        $ErrorActionPreference = $prev
    }
    $text = ($output | Out-String)

    if ($exitCode -eq 0) {
        Write-Host ("[ ok ] {0}" -f $f.Name) -ForegroundColor Green
        $ok++
        continue
    }

    if ((-not $haveBoost) -and ($boostDependent -contains $f.Name) -and ($text -match 'boost/')) {
        Write-Host ("[skip] {0} (needs Boost headers)" -f $f.Name) -ForegroundColor Yellow
        $skipped++
        continue
    }

    Write-Host ("[FAIL] {0}" -f $f.Name) -ForegroundColor Red
    $output | Select-Object -First 20 | ForEach-Object { "        $_" }
    $failed += $f.Name
}

Write-Host ''
Write-Host ("ok={0}  skipped(boost)={1}  failed={2}" -f $ok, $skipped, $failed.Count)
if ($failed.Count -gt 0) {
    Write-Host ("failed: {0}" -f ($failed -join ', '))
    exit 1
}
