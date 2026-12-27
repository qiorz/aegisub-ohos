# Aegisub on OHOS -- sync the upstream Aegisub sources into native/.
#
# The OHOS port keeps the upstream tree untouched and copies the files it needs
# into native/libaegisub/ and native/core/.  Files whose upstream content cannot
# compile on OHOS are NOT copied here; they are maintained as OHOS-specific
# replacements in native/port/ and listed in docs/PORTING.md.
#
# Usage:
#   pwsh -File scripts/sync-upstream.ps1 [-Source <path to Aegisub-3.5.0>] [-Force]

[CmdletBinding()]
param(
    [string]$Source = "C:\Users\Lenovo\Downloads\Aegisub-3.5.0\Aegisub-3.5.0",
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

if (-not (Test-Path (Join-Path $Source 'meson.build'))) {
    throw "Not an Aegisub source tree: $Source"
}

# --- libaegisub: everything that is platform neutral -------------------------
# Headers live in libaegisub/include/ and are copied wholesale further down; only
# implementation files are listed here.
$libaegisub = @(
    'ass/dialogue_parser.cpp',
    'ass/karaoke.cpp',
    'ass/string_codec.cpp',
    'ass/time.cpp',
    'ass/uuencode.cpp',

    # --- audio (phase 2) -----------------------------------------------------
    # These are the PCM layer of Aegisub's audio stack, and none of them touches
    # wxWidgets: they are the format-neutral interface, the RIFF/WAVE reader, the
    # converter that normalises every provider to signed 16-bit mono, the RAM
    # cache and the thread-safe lock wrapper.
    #
    # They are reused verbatim on purpose.  The decoder backends (ffmpegsource,
    # avisynth) and the playback backends (alsa, pulse, ...) are NOT synced: those
    # are exactly the parts OHOS has native replacements for, and they are the
    # parts that would otherwise pull in a media framework the platform already
    # provides.
    'audio/provider.cpp',
    'audio/provider_pcm.cpp',
    'audio/provider_convert.cpp',
    'audio/provider_ram.cpp',
    'audio/provider_lock.cpp',
    'audio/provider_dummy.cpp',

    'common/character_count.cpp',
    'common/charset.cpp',
    'common/charset_conv.cpp',
    'common/charset_6937.cpp',
    'common/charset_6937.h',
    'common/color.cpp',
    # Provide agi::format's writer<>::write specialisations, which the format
    # handlers instantiate.
    'common/file_mapping.cpp',
    'common/format.cpp',
    # The preference system.  The core reads OPT_GET() from the import/export
    # paths, so the real implementation is built; native/port/options_ohos.cpp
    # supplies the globals and the default configuration.
    'common/option.cpp',
    'common/option_value.cpp',
    'common/fs.cpp',
    'common/io.cpp',
    'common/json.cpp',
    'common/karaoke_matcher.cpp',
    'common/line_iterator.cpp',
    'common/log.cpp',
    'common/parser.cpp',
    'common/path.cpp',
    'common/unicode.cpp',
    'common/util.cpp',
    'common/vfr.cpp',
    'common/ycbcr.cpp',
    'common/cajun/elements.cpp',
    'common/cajun/reader.cpp',
    'common/cajun/writer.cpp',

    'unix/access.cpp',
    'unix/fs.cpp',
    'unix/log.cpp',
    'unix/path.cpp',
    'unix/util.cpp',

    'include/lagi_pre.h',
    'include/lagi_pre_c.h'
)

# --- include tree (headers only, always copied wholesale) -------------------
$includeTree = @(
    'include/libaegisub',
    'include/libaegisub/ass',
    'include/libaegisub/cajun'
)

# --- src/: the non-GUI subtitle core ---------------------------------------
$core = @(
    'ass_attachment.cpp', 'ass_attachment.h',
    'ass_dialogue.cpp', 'ass_dialogue.h',
    'ass_entry.cpp', 'ass_entry.h',
    'ass_file.cpp', 'ass_file.h',
    'ass_info.h',
    'ass_karaoke.cpp', 'ass_karaoke.h',
    'ass_override.cpp', 'ass_override.h',
    'ass_parser.cpp', 'ass_parser.h',
    'ass_style.cpp', 'ass_style.h',
    'subtitle_format.cpp', 'subtitle_format.h',
    'subtitle_format_ass.cpp', 'subtitle_format_ass.h',
    'subtitle_format_ebu3264.cpp', 'subtitle_format_ebu3264.h',
    'subtitle_format_encore.cpp', 'subtitle_format_encore.h',
    'subtitle_format_microdvd.cpp', 'subtitle_format_microdvd.h',
    'subtitle_format_srt.cpp', 'subtitle_format_srt.h',
    'subtitle_format_ssa.cpp', 'subtitle_format_ssa.h',
    'subtitle_format_transtation.cpp', 'subtitle_format_transtation.h',
    'subtitle_format_ttxt.cpp', 'subtitle_format_ttxt.h',
    'subtitle_format_txt.cpp', 'subtitle_format_txt.h',
    'text_file_reader.cpp', 'text_file_reader.h',
    'text_file_writer.cpp', 'text_file_writer.h',
    # Declares the version accessors; implemented by native/port/version_ohos.cpp.
    'version.h',
    'options.h'
)

function Copy-One([string]$rel, [string]$base, [string]$destRoot) {
    $src = Join-Path (Join-Path $Source $base) $rel
    $dst = Join-Path $destRoot $rel
    if (-not (Test-Path $src)) {
        Write-Warning "upstream file missing, skipped: $base/$rel"
        return
    }
    $dir = Split-Path -Parent $dst
    if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    if ((Test-Path $dst) -and -not $Force) {
        $same = (Get-FileHash $src).Hash -eq (Get-FileHash $dst).Hash
        if (-not $same) {
            Write-Warning "diverged from upstream, kept local: $base/$rel"
            return
        }
        return
    }
    Copy-Item -LiteralPath $src -Destination $dst -Force
}

$libDst = Join-Path $root 'native\libaegisub'
$coreDst = Join-Path $root 'native\core'

foreach ($f in $libaegisub) { Copy-One $f 'libaegisub' $libDst }
foreach ($f in $core) { Copy-One $f 'src' $coreDst }

foreach ($tree in $includeTree) {
    $src = Join-Path (Join-Path $Source 'libaegisub') $tree
    $dst = Join-Path $libDst $tree
    if (-not (Test-Path $dst)) { New-Item -ItemType Directory -Force -Path $dst | Out-Null }
    Copy-Item -Path (Join-Path $src '*') -Destination $dst -Recurse -Force
}

# --- remove headers that the port replaces ----------------------------------
# A header the port reimplements (native/port/libaegisub/<name>.h) must NOT also
# exist in the synced tree: `#include "libaegisub/..."` inside libaegisub's own
# translation units resolves relative to the including file first, so a stale
# upstream copy would silently win.  Deleting it makes the override unambiguous,
# and the build's include order then finds the port's version.
$replacedHeaders = @(
    'include\libaegisub\log.h',      # -> native/port/libaegisub/log.h (synchronous hilog sink)
    'include\libaegisub\unicode.h',  # -> native/port/libaegisub/unicode.h (ICU C API)
    'include\libaegisub\util.h',     # -> native/port/libaegisub/util.h (Boost.Range-free)
    'include\libaegisub\ycbcr.h'     # -> native/port/libaegisub/ycbcr.h (generated: adds a ctor)
)
foreach ($rel in $replacedHeaders) {
    $victim = Join-Path $libDst $rel
    if (Test-Path $victim) {
        Remove-Item $victim -Force
        Write-Host "removed upstream header replaced by the port: libaegisub/$rel"
    }
}

$n1 = (Get-ChildItem $libDst -Recurse -File | Measure-Object).Count
$n2 = (Get-ChildItem $coreDst -Recurse -File | Measure-Object).Count
Write-Host "synced libaegisub: $n1 files, core: $n2 files"


