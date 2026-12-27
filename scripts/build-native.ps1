# Aegisub on OHOS -- build the native subtitle core from the command line.
#
# This is the same build hvigor performs (entry/src/main/cpp/CMakeLists.txt
# delegates to native/CMakeLists.txt), but driven directly so that the native
# code can be compiled, iterated on and verified without a full HAP build.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File scripts/build-native.ps1
#   powershell -ExecutionPolicy Bypass -File scripts/build-native.ps1 -Arch x86_64
#   powershell -ExecutionPolicy Bypass -File scripts/build-native.ps1 -Clean -Verbose
#
# Output:
#   native/build/<arch>/libaegisub_ohos.so     the NAPI module ArkTS imports
#   native/build/<arch>/libaegisub_core.a      the static subtitle core

[CmdletBinding()]
param(
    # arm64-v8a matches every current HarmonyOS device; x86_64 is for emulators
    # that run an x86 system image.
    [ValidateSet('arm64-v8a', 'x86_64')]
    [string]$Arch = 'arm64-v8a',

    [ValidateSet('Debug', 'Release', 'RelWithDebInfo', 'MinSizeRel')]
    [string]$BuildType = 'RelWithDebInfo',

    # Path to the DevEco Studio bundled OHOS SDK.  Auto-detected when omitted.
    [string]$SdkPath = '',

    [switch]$Clean
)

$ErrorActionPreference = 'Stop'

trap {
    Write-Host ('BUILD FAILED at line {0}: {1}' -f $_.InvocationInfo.ScriptLineNumber, $_) -ForegroundColor Red
    exit 1
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $scriptDir
$nativeDir = Join-Path $root 'native'

# ---------------------------------------------------------------------------
# Locate the OHOS SDK native toolchain
# ---------------------------------------------------------------------------
function Find-Sdk([string]$explicit) {
    if ($explicit) {
        $candidate = Join-Path $explicit 'native'
        if (Test-Path (Join-Path $candidate 'build\cmake\ohos.toolchain.cmake')) { return $candidate }
        throw "no OHOS native toolchain under $explicit"
    }

    $candidates = @(
        'C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony\native',
        "$env:LOCALAPPDATA\Huawei\Sdk\openharmony\native",
        "$env:LOCALAPPDATA\Huawei\HarmonyOS-SDK\openharmony\native",
        "$env:USERPROFILE\AppData\Local\OpenHarmony\Sdk\openharmony\native"
    )
    foreach ($c in $candidates) {
        if (Test-Path (Join-Path $c 'build\cmake\ohos.toolchain.cmake')) { return $c }
    }
    throw @'
Could not find the OHOS native SDK.
Pass it explicitly, e.g.:
  -SdkPath "C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony"
'@
}

$sdk = Find-Sdk $SdkPath
$toolchain = Join-Path $sdk 'build\cmake\ohos.toolchain.cmake'
Write-Host "OHOS SDK native : $sdk"
Write-Host "toolchain file  : $toolchain"

# ---------------------------------------------------------------------------
# Locate cmake / ninja (DevEco bundles both)
# ---------------------------------------------------------------------------
$cmake = Join-Path $sdk 'build-tools\cmake\bin\cmake.exe'
$ninja = Join-Path $sdk 'build-tools\cmake\bin\ninja.exe'
if (-not (Test-Path $cmake)) { $cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source }
if (-not (Test-Path $ninja)) { $ninja = (Get-Command ninja -ErrorAction SilentlyContinue).Source }
if (-not $cmake) { throw 'cmake not found (looked in the DevEco SDK and on PATH)' }

# Make the compiler wrappers usable: the NDK ships shell wrappers plus .exe
# binaries; CMake uses the .exe, so nothing extra is required on Windows.
$llvmBin = Join-Path $sdk 'llvm\bin'
$env:PATH = "$llvmBin;$env:PATH"

Write-Host "cmake           : $cmake"
if ($ninja) { Write-Host "ninja           : $ninja" }

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------
$boostRoot = Join-Path $root 'third_party\boost'
if (-not (Test-Path (Join-Path $boostRoot 'boost\version.hpp'))) {
    throw @'
Boost headers are missing.
  powershell -ExecutionPolicy Bypass -File scripts/fetch-boost.ps1
'@
}
Write-Host "boost headers   : $boostRoot"

# ---------------------------------------------------------------------------
# Configure + build
# ---------------------------------------------------------------------------
$buildDir = Join-Path $nativeDir "build\$Arch"
if ($Clean -and (Test-Path $buildDir)) {
    # Guard: only ever delete the directory this script owns.
    $resolved = (Resolve-Path $buildDir).Path
    if (-not $resolved.StartsWith((Resolve-Path $nativeDir).Path)) {
        throw "refusing to clean ${resolved}: outside the native source tree"
    }
    Write-Host "cleaning $resolved"
    Remove-Item $resolved -Recurse -Force
}

$generator = if ($ninja) { 'Ninja' } else { 'Unix Makefiles' }

$configureArgs = @(
    '-S', $nativeDir,
    '-B', $buildDir,
    '-G', $generator,
    "-DCMAKE_TOOLCHAIN_FILE=$toolchain",
    "-DOHOS_ARCH=$Arch",
    "-DCMAKE_BUILD_TYPE=$BuildType",
    "-DBOOST_ROOT=$boostRoot",
    '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON'
)
if ($ninja) { $configureArgs += @('-DCMAKE_MAKE_PROGRAM=' + $ninja) }

Write-Host ''
Write-Host '--- configure ---'
& $cmake @configureArgs
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed (exit $LASTEXITCODE)" }

Write-Host ''
Write-Host '--- build ---'
& $cmake --build $buildDir --parallel
if ($LASTEXITCODE -ne 0) { throw "cmake build failed (exit $LASTEXITCODE)" }

# ---------------------------------------------------------------------------
# Report what was produced
# ---------------------------------------------------------------------------
Write-Host ''
Write-Host '--- artifacts ---'
$so = Join-Path $buildDir 'libaegisub_ohos.so'
$a = Join-Path $buildDir 'libaegisub_core.a'
foreach ($f in @($so, $a)) {
    if (Test-Path $f) {
        $item = Get-Item $f
        Write-Host ("{0,-24} {1,10:N1} KB" -f $item.Name, ($item.Length / 1KB))
    }
    else {
        Write-Warning "expected artifact missing: $f"
    }
}

if (Test-Path $so) {
    $readelf = Join-Path $sdk 'llvm\bin\llvm-readelf.exe'
    if (Test-Path $readelf) {
        Write-Host ''
        Write-Host '--- ELF header ---'
        & $readelf -h $so | Select-String -Pattern 'Class|Machine|Type'
    }
}
