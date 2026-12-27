# Aegisub on OHOS -- toolchain and compatibility probe.
#
# Builds native/probe/probe_main.cpp for OHOS together with the handful of
# libaegisub sources that do not need Boost, then reports the ELF architecture.
#
# The probe cannot be *run* here (it is an OHOS aarch64 binary and this is a
# Windows host), so the script verifies what can be verified locally:
#   * the sources compile with the OHOS NDK clang and sysroot;
#   * the object files are aarch64 OHOS objects;
#   * the link step resolves against musl, libc++, ICU, zlib and iconv.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File scripts/probe-native.ps1

[CmdletBinding()]
param(
    [string]$SdkPath = '',
    [ValidateSet('arm64-v8a', 'x86_64')]
    [string]$Arch = 'arm64-v8a'
)

$ErrorActionPreference = 'Stop'

trap {
    Write-Host ('PROBE FAILED at line {0}: {1}' -f $_.InvocationInfo.ScriptLineNumber, $_) -ForegroundColor Red
    exit 1
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $scriptDir

# --- locate the SDK ---------------------------------------------------------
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
$llvm = Join-Path $sdk 'llvm\bin'
$clangxx = Join-Path $llvm 'clang++.exe'
$readelf = Join-Path $llvm 'llvm-readelf.exe'
$sysroot = Join-Path $sdk 'sysroot'

$target = switch ($Arch) {
    'arm64-v8a' { 'aarch64-linux-ohos' }
    'x86_64' { 'x86_64-linux-ohos' }
}

Write-Host "SDK      : $sdk"
Write-Host "target   : $target"
Write-Host "compiler : $clangxx"

# --- output directory -------------------------------------------------------
$out = Join-Path $root "native\build\probe-$Arch"
New-Item -ItemType Directory -Force -Path $out | Out-Null

# --- sources -----------------------------------------------------------------
# The probe is free of Boost and of the rest of the core.  It does include the
# port's own segmentation implementation, because that is what replaces ICU's
# break iterators on OHOS and therefore has to be exercised on the device.
$sources = @(
    (Join-Path $root 'native\probe\probe_main.cpp'),
    (Join-Path $root 'native\port\unicode_ohos.cpp')
) | Where-Object { Test-Path $_ }

if ($sources.Count -lt 2) { throw 'probe sources are missing' }

# --- compile ----------------------------------------------------------------
$includeArgs = @(
    '-I', (Join-Path $root 'native\compat\incl'),
    # native/port first: the port's libaegisub/unicode.h etc. must win.
    '-I', (Join-Path $root 'native\port'),
    '-I', (Join-Path $root 'native\libaegisub\include'),
    # native/port/charset_conv.cpp #includes upstream's charset_conv.cpp, which
    # includes its sibling charset_6937.h by unqualified name.
    '-I', (Join-Path $root 'native\libaegisub\common')
)

$commonArgs = @(
    "-target", $target,
    "--sysroot=$sysroot",
    '-D__MUSL__',
    '-DAGI_OHOS=1',
    '-std=c++20',
    '-O1',
    '-g',
    '-Wall',
    '-Wextra',
    '-Wno-unused-parameter',
    '-include', (Join-Path $root 'native\compat\incl\agi_ohos_port.h')
) + $includeArgs

$objects = @()
$index = 0
foreach ($src in $sources) {
    $obj = Join-Path $out ("{0:d2}_{1}.o" -f $index++, [System.IO.Path]::GetFileNameWithoutExtension($src))
    Write-Host ''
    Write-Host "cc  $([System.IO.Path]::GetFileName($src))"
    & $clangxx @commonArgs -c $src -o $obj
    if ($LASTEXITCODE -ne 0) { throw "compile failed for $src" }
    $objects += $obj
}

# --- link -------------------------------------------------------------------
$exe = Join-Path $out 'aegisub_probe'
Write-Host ''
Write-Host "link aegisub_probe"
& $clangxx "-target" $target "--sysroot=$sysroot" '-D__MUSL__' @objects '-o' $exe '-lz' '-licu' '-lm' '-ldl'
if ($LASTEXITCODE -ne 0) { throw 'link failed' }

# --- inspect ----------------------------------------------------------------
Write-Host ''
Write-Host '--- ELF header ---'
& $readelf -h $exe | Select-String -Pattern 'Class:|Machine:|Type:|OS/ABI'

Write-Host ''
Write-Host '--- dynamic dependencies ---'
$needed = & $readelf -d $exe | Select-String -Pattern 'NEEDED'
$needed | ForEach-Object { $_.Line.Trim() }

Write-Host ''
Write-Host '--- symbols of interest (undefined, resolved on device) ---'
& $readelf --dyn-syms --wide $exe |
    Select-String -Pattern 'iconv_open|ucnv_|u_charType|zlibVersion|_ZN3agi' |
    Select-Object -First 12 |
    ForEach-Object { $_.Line.Trim() }

Write-Host ''
Write-Host ("PROBE BUILD OK -> {0}" -f $exe) -ForegroundColor Green
Write-Host 'Note: this is an OHOS binary; run it on a device/emulator with:'
Write-Host ("  hdc file send {0} /data/local/tmp/ && hdc shell /data/local/tmp/aegisub_probe" -f $exe)
