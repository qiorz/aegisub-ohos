# Build HarfBuzz for OHOS, one architecture at a time.
#
# ## Why HarfBuzz is built rather than found
#
# Same reason as FreeType: OHOS ships no public HarfBuzz.  `native_drawing` wraps text shaping
# internally but exposes none of it, so the subtitle stack brings its own.
#
# ## What is switched off, and what is switched on
#
# Every optional backend is off: ICU, GLib, Graphite2, Cairo, Uniscribe, DirectWrite, GDI,
# CoreText.  None of them exist here, and ICU in particular would be a large dependency for
# Unicode property tables that HarfBuzz already carries its own copy of.
#
# **FreeType interop is switched ON**, and that is the one that matters.  libass hands HarfBuzz a
# FreeType face and asks it to shape; without the interop helpers HarfBuzz can still shape but
# cannot be driven that way, and libass's shaping path would not build.
#
# The subset/raster/vector/gpu libraries are off: libass uses core shaping only, and each is a
# separate build with its own dependencies.

[CmdletBinding()]
param(
    [ValidateSet('arm64-v8a', 'x86_64')]
    [string]$Arch = 'x86_64',

    [string]$SdkPath = '',
    [string]$Version = '14.5.1'
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$thirdParty = Join-Path $root 'native\third_party'

function Find-Sdk([string]$explicit) {
    if ($explicit) {
        $candidate = Join-Path $explicit 'native'
        if (Test-Path (Join-Path $candidate 'build\cmake\ohos.toolchain.cmake')) { return $candidate }
        throw "no OHOS native toolchain under $explicit"
    }
    $candidates = @(
        'C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony\native',
        "$env:LOCALAPPDATA\Huawei\Sdk\openharmony\native",
        "$env:LOCALAPPDATA\Huawei\HarmonyOS-SDK\openharmony\native"
    )
    foreach ($c in $candidates) {
        if (Test-Path (Join-Path $c 'build\cmake\ohos.toolchain.cmake')) { return $c }
    }
    throw 'Could not find the OHOS native SDK; pass -SdkPath explicitly.'
}

$sdk = Find-Sdk $SdkPath
$toolchain = Join-Path $sdk 'build\cmake\ohos.toolchain.cmake'
$cmake = Join-Path $sdk 'build-tools\cmake\bin\cmake.exe'
$ninja = Join-Path $sdk 'build-tools\cmake\bin\ninja.exe'
if (-not (Test-Path $cmake)) { $cmake = (Get-Command cmake).Source }
if (-not (Test-Path $ninja)) { $ninja = (Get-Command ninja).Source }

Write-Host "OHOS SDK    : $sdk"
Write-Host "architecture: $Arch"

# ---------------------------------------------------------------------------
# FreeType first: HarfBuzz's interop is built against it
# ---------------------------------------------------------------------------
$freetypeRoot = Join-Path $thirdParty 'freetype-VER-2-14-3'
$freetypeInclude = Join-Path $freetypeRoot 'include'
$freetypeLib = Join-Path $thirdParty "build\freetype\$Arch\libfreetype.a"
if (-not (Test-Path $freetypeLib)) {
    throw "FreeType is not built for $Arch. Run scripts/build-freetype.ps1 -Arch $Arch first."
}

# ---------------------------------------------------------------------------
# Fetch the source, once
# ---------------------------------------------------------------------------
$sourceDir = Join-Path $thirdParty "harfbuzz-$Version"
if (-not (Test-Path (Join-Path $sourceDir 'CMakeLists.txt'))) {
    $archive = Join-Path $thirdParty "harfbuzz-$Version.tar.gz"
    if (-not (Test-Path $archive)) {
        $url = "https://github.com/harfbuzz/harfbuzz/archive/refs/tags/$Version.tar.gz"
        Write-Host "downloading $url"
        $previous = $ProgressPreference
        $ProgressPreference = 'SilentlyContinue'
        try { Invoke-WebRequest -Uri $url -OutFile $archive -UseBasicParsing -TimeoutSec 600 }
        finally { $ProgressPreference = $previous }
    }
    Write-Host 'extracting'
    & tar -xzf $archive -C $thirdParty
    # tar reports a failure for entries whose names are illegal on Windows (the upstream archive
    # contains a `CLAUDE.md` at the top level, and this filesystem rejects it).  The flag that
    # matters is whether the build files arrived, so that is what is checked instead of tar's exit
    # code -- failing on a cosmetic extraction error would make this script unusable.
    if (-not (Test-Path (Join-Path $sourceDir 'CMakeLists.txt'))) {
        throw "extraction did not produce $sourceDir\CMakeLists.txt"
    }
}

# ---------------------------------------------------------------------------
# Configure and build
# ---------------------------------------------------------------------------
$buildDir = Join-Path $thirdParty "build\harfbuzz\$Arch"
Write-Host "configuring into $buildDir"

& $cmake -S $sourceDir -B $buildDir -G Ninja `
    "-DCMAKE_MAKE_PROGRAM=$ninja" `
    "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
    "-DOHOS_ARCH=$Arch" `
    -DCMAKE_BUILD_TYPE=Release `
    -DBUILD_SHARED_LIBS=OFF `
    -DHB_HAVE_FREETYPE=ON `
    "-DFREETYPE_INCLUDE_DIRS=$freetypeInclude" `
    "-DFREETYPE_LIBRARY=$freetypeLib" `
    -DHB_HAVE_ICU=OFF `
    -DHB_HAVE_GLIB=OFF `
    -DHB_HAVE_GRAPHITE2=OFF `
    -DHB_HAVE_CAIRO=OFF `
    -DHB_HAVE_UNISCRIBE=OFF `
    -DHB_HAVE_DIRECTWRITE=OFF `
    -DHB_HAVE_GDI=OFF `
    -DHB_HAVE_CORETEXT=OFF `
    -DHB_BUILD_SUBSET=OFF `
    -DHB_BUILD_RASTER=OFF `
    -DHB_BUILD_VECTOR=OFF `
    -DHB_BUILD_GPU=OFF `
    -DHB_BUILD_UTILS=OFF
if ($LASTEXITCODE -ne 0) { throw 'cmake configure failed' }

Write-Host 'building'
& $cmake --build $buildDir --parallel
if ($LASTEXITCODE -ne 0) { throw 'cmake build failed' }

$library = Join-Path $buildDir 'libharfbuzz.a'
if (-not (Test-Path $library)) {
    # Reported with what *is* there, because HarfBuzz's output name depends on its options and a
    # bare "no library" would send the next person looking in the wrong place.
    $found = Get-ChildItem $buildDir -Filter 'libharfbuzz*' -ErrorAction SilentlyContinue |
        ForEach-Object { $_.Name }
    throw "no library at $library; found: $($found -join ', ')"
}

Write-Host ''
Write-Host "library : $library"
Write-Host ("size    : {0:N0} bytes" -f (Get-Item $library).Length)
Write-Host "headers : $(Join-Path $sourceDir 'src')"
