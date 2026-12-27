# Aegisub on OHOS -- generate the minimal-diff forks of upstream sources.
#
# Three upstream files cannot be consumed verbatim on OHOS:
#
#   src/ass_style.cpp  -- includes <wx/intl.h> and defines
#                         AssStyle::GetEncodings(wxArrayString&), a GUI-only
#                         helper that needs wxArrayString.
#   src/ass_file.cpp   -- includes "async_video_provider.h" and "project.h"
#                         (video/GUI), uses OPT_GET() from the preferences
#                         system, and calls AssStyleStorage for the style
#                         catalogue.
#   src/subtitle_format.cpp -- pulls the MKV/EBU3264/TTXT handlers (Matroska
#                         parser, wxXmlDocument) and AskForFPS(), a modal dialog.
#
# Rather than hand-copying ~900 lines (and diverging silently on every upstream
# update), this script derives each fork from the upstream file automatically
# and records the exact transformation inline, so the delta is auditable with
# a normal diff.

[CmdletBinding()]
param(
    [string]$Source = "C:\Users\Lenovo\Downloads\Aegisub-3.5.0\Aegisub-3.5.0",
    [string]$OutDir = ''
)

$ErrorActionPreference = 'Stop'

# $PSScriptRoot is not reliably populated during parameter binding on
# Windows PowerShell 5.1, so resolve the default output directory here.
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $OutDir) { $OutDir = Join-Path (Split-Path -Parent $scriptDir) 'native\port' }

function Read-Upstream([string]$rel) {
    $p = Join-Path $Source $rel
    if (-not (Test-Path $p)) { throw "missing upstream file: $rel" }
    return [System.IO.File]::ReadAllText($p)
}

function Write-Port([string]$name, [string]$note, [string]$body) {
    $header = @"
// =============================================================================
//  GENERATED FILE -- do not edit by hand.
//  Produced by scripts/gen-forks.ps1 from upstream Aegisub 3.5.0.
//  Regenerate with:  powershell -ExecutionPolicy Bypass -File scripts/gen-forks.ps1
// =============================================================================
//
$note
//
// The upstream text below is reproduced verbatim except for the transformations
// marked with "AGI_OHOS" immediately after this banner.

#define AGI_OHOS 1

"@
    $dst = Join-Path $OutDir $name
    [System.IO.File]::WriteAllText($dst, $header + $body)
    Write-Host "wrote $dst"
}

# ---------------------------------------------------------------------------
# 1. src/ass_style.cpp
# ---------------------------------------------------------------------------
$assStyle = Read-Upstream 'src\ass_style.cpp'

# The wx include is only needed for GetEncodings(); replace it with the compat
# shim so the file has no wxWidgets dependency at all.
$assStyle = $assStyle.Replace("#include <wx/intl.h>", "#include <wx/string.h> // AGI_OHOS: was <wx/intl.h>")

# GetEncodings() builds a wxArrayString of translated labels for a GUI combo
# box.  OHOS presents encodings from ArkTS, so the function is compiled out
# rather than shimmed.
$getEnc = @'
void AssStyle::GetEncodings(wxArrayString &encodingStrings) {
'@
$guardOpen = @'
// AGI_OHOS: AssStyle::GetEncodings() is a GUI helper (a wxArrayString of
// translated labels for the style editor's encoding combo box).  The OHOS style
// editor is ArkTS and builds its own list from libaegisub/charsets.def, so this
// function is compiled out rather than shimmed.  See docs/PORTING.md.
#if !defined(AGI_OHOS)
void AssStyle::GetEncodings(wxArrayString &encodingStrings) {
'@
if ($assStyle.Contains($getEnc)) {
    $assStyle = $assStyle.Replace($getEnc, $guardOpen)

    # Find the end of the function body.  The body is a straight run of
    # encodingStrings.Add(...) calls plus one Clear(); the terminator is the
    # first line that is exactly "}" followed by the next function definition.
    $start = $assStyle.IndexOf($guardOpen)
    $tail = $assStyle.IndexOf("`nint AssStyle::AssToSsa(", $start)
    if ($tail -lt 0) { throw 'ass_style.cpp: GetEncodings end marker not found' }
    # Insert the #endif just before the blank line preceding AssToSsa().
    $closeIdx = $assStyle.LastIndexOf("`n}", $tail)
    if ($closeIdx -lt 0) { throw 'ass_style.cpp: GetEncodings closing brace not found' }
    $assStyle = $assStyle.Insert($closeIdx + 2, "`n#endif // !AGI_OHOS")
}

Write-Port 'ass_style_ohos.cpp' @'
//  Upstream: src/ass_style.cpp
//  Transformations:
//    * <wx/intl.h>  ->  <wx/string.h>   (the port's wx compatibility header)
//    * AssStyle::GetEncodings(wxArrayString&)  ->  #if !AGI_OHOS  (GUI only)
'@ $assStyle

# ---------------------------------------------------------------------------
# 2. src/ass_file.cpp
# ---------------------------------------------------------------------------
$assFile = Read-Upstream 'src\ass_file.cpp'

$dropIncludes = @(
    '#include "async_video_provider.h"',
    '#include "project.h"',
    '#include "include/aegisub/context.h"',
    '#include "ass_style_storage.h"'
)
foreach ($inc in $dropIncludes) {
    $assFile = $assFile.Replace("$inc`r`n", "// AGI_OHOS: dropped $inc (video/GUI/storage dependency)`r`n")
    $assFile = $assFile.Replace("$inc`n", "// AGI_OHOS: dropped $inc (video/GUI/storage dependency)`n")
}

# LoadDefault(): default PlayRes comes from the preferences system, which the
# core does not have.  Aegisub's shipped default is "auto" (i.e. no PlayRes
# written), so the port writes none -- byte-identical output for default
# settings.
$optBlock = @'
	if (!OPT_GET("Subtitle/Default Resolution/Auto")->GetBool()) {
		Info.emplace_back("PlayResX", std::to_string(OPT_GET("Subtitle/Default Resolution/Width")->GetInt()));
		Info.emplace_back("PlayResY", std::to_string(OPT_GET("Subtitle/Default Resolution/Height")->GetInt()));
	}
'@
$optBlockCrlf = $optBlock.Replace("`n", "`r`n")
$optReplacement = @'
	// AGI_OHOS: upstream reads Subtitle/Default Resolution/* from the
	// preferences system.  The OHOS core has no preferences store yet, and the
	// shipped default is "Auto" (write no PlayRes at all), so the port produces
	// exactly what a default-configured desktop build produces.  When the
	// ArkTS settings screen lands, this becomes a parameter of LoadDefault().
'@
if ($assFile.Contains($optBlock)) { $assFile = $assFile.Replace($optBlock, $optReplacement) }
elseif ($assFile.Contains($optBlockCrlf)) { $assFile = $assFile.Replace($optBlockCrlf, $optReplacement) }
else { throw 'ass_file.cpp: default-resolution block not found' }

# Style catalogue: AssStyleStorage reads .sty catalogues from disk.  Not part
# of the OHOS core yet, so the lookup becomes a no-op that preserves behaviour
# for the common case (no catalogue requested).
$catBlock = @'
	if (AssStyleStorage::CatalogExists(style_catalog)) {
		AssStyleStorage catalog;
		catalog.LoadCatalog(style_catalog);
		catalog.ReplaceIntoFile(*this);
	}
'@
$catBlockCrlf = $catBlock.Replace("`n", "`r`n")
$catReplacement = @'
	// AGI_OHOS: upstream loads a named style catalogue from disk via
	// AssStyleStorage.  That class is part of the desktop GUI layer and is not
	// built for OHOS yet (see docs/PORTING.md, phase 4).  Requesting a
	// catalogue is therefore ignored; the default style is still created above,
	// so a script opened on OHOS is valid.
	(void)style_catalog;
'@
if ($assFile.Contains($catBlock)) { $assFile = $assFile.Replace($catBlock, $catReplacement) }
elseif ($assFile.Contains($catBlockCrlf)) { $assFile = $assFile.Replace($catBlockCrlf, $catReplacement) }
else { throw 'ass_file.cpp: style catalogue block not found' }

# GetEffectiveLayoutResolution needs agi::Context + the video provider, i.e. the
# whole GUI context graph.
$layoutBlock = @'
void AssFile::GetEffectiveLayoutResolution(agi::Context *c, int &lw, int &lh) const {
	GetLayoutResolution(lw, lh);
	if (lw == 0 || lh == 0) {
		if (c->project->VideoProvider()) {
			lw = c->project->VideoProvider()->GetWidth();
			lh = c->project->VideoProvider()->GetHeight();
		} else {
			GetResolution(lw, lh);
		}
	}
}
'@
$layoutBlockCrlf = $layoutBlock.Replace("`n", "`r`n")
$layoutReplacement = @'
int AssFile::GetEffectiveLayoutResolution(int &lw, int &lh) const {
	// AGI_OHOS: upstream takes an agi::Context* and falls back to the loaded
	// video's dimensions.  The OHOS core is video-agnostic, so the effective
	// layout resolution is simply the script's LayoutRes, falling back to
	// PlayRes -- which is what upstream does when no video is loaded.
	GetLayoutResolution(lw, lh);
	if (lw == 0 || lh == 0)
		GetResolution(lw, lh);
	return 0;
}
'@
if ($assFile.Contains($layoutBlock)) { $assFile = $assFile.Replace($layoutBlock, $layoutReplacement) }
elseif ($assFile.Contains($layoutBlockCrlf)) { $assFile = $assFile.Replace($layoutBlockCrlf, $layoutReplacement) }
else { throw 'ass_file.cpp: GetEffectiveLayoutResolution block not found' }

Write-Port 'ass_file_ohos.cpp' @'
//  Upstream: src/ass_file.cpp
//  Transformations:
//    * dropped async_video_provider.h / project.h / context.h / ass_style_storage.h
//    * LoadDefault(): preferences-backed PlayRes block removed (shipped default
//      is "auto", i.e. no PlayRes, so output is unchanged)
//    * LoadDefault(): AssStyleStorage catalogue lookup removed
//    * GetEffectiveLayoutResolution(): agi::Context* parameter replaced by an
//      int return; see also the matching declaration in port/ass_file.h
'@ $assFile

Write-Host ''
Write-Host 'generated forks:'
Get-ChildItem $OutDir -Filter '*_ohos.cpp' | Select-Object Name, Length

# ---------------------------------------------------------------------------
# 3. src/ass_file.h
# ---------------------------------------------------------------------------
# GetEffectiveLayoutResolution() is declared with an `agi::Context *` that the
# OHOS core does not have (see the .cpp fork above), so the header is forked too
# and its declaration changed to match.  The wxString forward declaration is
# replaced by the port's compatibility definition, since AssFileCommit holds a
# reference to it.
$assFileH = Read-Upstream 'src\ass_file.h'

$fwd = 'class wxString;'
if (-not $assFileH.Contains($fwd)) { throw 'ass_file.h: wxString forward declaration not found' }
$assFileH = $assFileH.Replace($fwd, @'
// AGI_OHOS: upstream forward-declares wxString because only the desktop GUI
// includes <wx/string.h> here.  The OHOS core replaces wxWidgets with the
// compatibility type, which must be complete for AssFileCommit's reference
// member, so the shim is included instead.
#include <wx/string.h>
'@)

$ctxFwd = 'namespace agi { struct Context; }'
if ($assFileH.Contains($ctxFwd)) {
    $assFileH = $assFileH.Replace($ctxFwd, '// AGI_OHOS: agi::Context comes from the GUI context graph and is not used.')
}

$layoutDecl = @'
	/// @brief Get the effective layout resolution (i.e. falling back to the video resolution, if present)
	/// @param[out] w Width
	/// @param[in] h Height
	void GetEffectiveLayoutResolution(agi::Context *c, int &w,int &h) const;
'@
$layoutDeclCrlf = $layoutDecl.Replace("`n", "`r`n")
$layoutDeclNew = @'
	/// @brief Get the effective layout resolution
	/// @param[out] w Width
	/// @param[in] h Height
	/// @return AGI_OHOS: always 0.  Upstream takes an agi::Context* and falls
	///         back to the loaded video's resolution; the OHOS core is
	///         video-agnostic and falls back to the script resolution instead.
	int GetEffectiveLayoutResolution(int &w, int &h) const;
'@
if ($assFileH.Contains($layoutDecl)) { $assFileH = $assFileH.Replace($layoutDecl, $layoutDeclNew) }
elseif ($assFileH.Contains($layoutDeclCrlf)) { $assFileH = $assFileH.Replace($layoutDeclCrlf, $layoutDeclNew) }
else { throw 'ass_file.h: GetEffectiveLayoutResolution declaration not found' }

$dstH = Join-Path $OutDir 'ass_file.h'
[System.IO.File]::WriteAllText($dstH, @"
// =============================================================================
//  GENERATED FILE -- do not edit by hand.
//  Produced by scripts/gen-forks.ps1 from upstream Aegisub 3.5.0.
// =============================================================================
//
//  Upstream: src/ass_file.h
//  Transformations:
//    * 'class wxString;' forward declaration -> #include <wx/string.h> (compat)
//    * agi::Context forward declaration removed
//    * GetEffectiveLayoutResolution(): agi::Context* dropped, returns int
//
// The upstream text below is reproduced verbatim except for those changes.
//
// On the include guard: this file gains #pragma once.  Upstream ass_file.h has
// none, which is survivable there because every file reaches it the same way; in
// the port, agi_core_c_api.cpp includes it directly *and* transitively through
// context.h, which produced "redefinition of 'AssFile'" as soon as the second path
// appeared.  The guard is added here rather than to the copied file so that
// regeneration cannot lose it.

#pragma once

"@ + $assFileH)
Write-Host "wrote $dstH"

# ---------------------------------------------------------------------------
# 4. libaegisub/common/karaoke_matcher.cpp
# ---------------------------------------------------------------------------
# The Japanese karaoke matcher compares syllables with ICU's Collator at PRIMARY
# strength ("strcmp ignoring case and accents"), and iterates characters with
# agi::BreakIterator.  Only the *collation* call needs porting: the sysroot has
# ICU's C API (ucol_open / ucol_setAttribute / ucol_strcollUTF8) but not
# <unicode/coll.h>.  BreakIterator is already the port's own implementation.
$matcher = Read-Upstream 'libaegisub\common\karaoke_matcher.cpp'

$icuIncludes = @'
#include <unicode/brkiter.h>
#include <unicode/coll.h>
'@
$icuIncludesCrlf = $icuIncludes.Replace("`n", "`r`n")
$newIncludes = @'
// AGI_OHOS: upstream uses the ICU C++ API (<unicode/coll.h>).  The OHOS sysroot
// exports ICU's C API and a subset of its C headers, so collation goes through
// ucol_* instead.  Semantics are unchanged: PRIMARY strength, UTF-8 input.
#include <unicode/ucol.h>
#include <unicode/utypes.h>
'@
if ($matcher.Contains($icuIncludes)) { $matcher = $matcher.Replace($icuIncludes, $newIncludes) }
elseif ($matcher.Contains($icuIncludesCrlf)) { $matcher = $matcher.Replace($icuIncludesCrlf, $newIncludes) }
else { throw 'karaoke_matcher.cpp: ICU includes not found' }

$oldCompare = @'
// strcmp but ignoring case and accents
int compare(std::string_view a, std::string_view b) {
	UErrorCode err = U_ZERO_ERROR;
	thread_local std::unique_ptr<icu::Collator> collator(icu::Collator::createInstance(err));
	collator->setStrength(icu::Collator::PRIMARY);
	int result = collator->compareUTF8(a, b, err);
	if (U_FAILURE(err)) throw agi::InternalError(u_errorName(err));
	return result;
}
'@
$oldCompareCrlf = $oldCompare.Replace("`n", "`r`n")
$newCompare = @'
// strcmp but ignoring case and accents
int compare(std::string_view a, std::string_view b) {
	UErrorCode err = U_ZERO_ERROR;

	// Building a collator is expensive, so reuse it per thread exactly like
	// upstream did with its thread_local icu::Collator.
	thread_local struct CollatorHolder {
		UCollator *coll = nullptr;
		CollatorHolder() {
			UErrorCode init = U_ZERO_ERROR;
			coll = ucol_open("", &init);
			if (U_SUCCESS(init) && coll)
				ucol_setAttribute(coll, UCOL_STRENGTH, UCOL_PRIMARY, &init);
			if (U_FAILURE(init)) {
				if (coll) { ucol_close(coll); coll = nullptr; }
			}
		}
		~CollatorHolder() { if (coll) ucol_close(coll); }
	} holder;

	// A device without ICU collation data still gets a working (byte-wise)
	// comparison rather than a crash: fall back to the C locale ordering.
	if (!holder.coll)
		return a.compare(b);

	// ucol_strcollUTF8() is the C equivalent of Collator::compareUTF8().
	const UCollationResult result = ucol_strcollUTF8(
		holder.coll,
		a.data(), static_cast<int32_t>(a.size()),
		b.data(), static_cast<int32_t>(b.size()),
		&err);
	if (U_FAILURE(err)) throw agi::InternalError(u_errorName(err));
	return static_cast<int>(result);
}
'@
if ($matcher.Contains($oldCompare)) { $matcher = $matcher.Replace($oldCompare, $newCompare) }
elseif ($matcher.Contains($oldCompareCrlf)) { $matcher = $matcher.Replace($oldCompareCrlf, $newCompare) }
else { throw 'karaoke_matcher.cpp: compare() not found' }

Write-Port 'karaoke_matcher_ohos.cpp' @'
//  Upstream: libaegisub/common/karaoke_matcher.cpp
//  Transformations:
//    * <unicode/coll.h> -> <unicode/ucol.h> (ICU C API)
//    * icu::Collator -> UCollator via ucol_open/ucol_setAttribute/ucol_strcollUTF8
'@ $matcher

# ---------------------------------------------------------------------------
# 5. libaegisub/common/charset_6937.h
# ---------------------------------------------------------------------------
# Upstream's charset_6937.h has NO include guard -- it assumes it is included
# exactly once.  The port needs the class declaration from two places (once via
# charset_conv.cpp, once via charset_6937.cpp), so the generated copy gains a real
# guard.  native/port must precede native/libaegisub/common on the include path
# for the unqualified `#include "charset_6937.h"` inside those files to resolve
# to this copy.  Note: it is a header, so it must NOT contain `#define AGI_OHOS 1`
# (that macro is a per-translation-unit port marker, not a header guard).
$charset6937 = Read-Upstream 'libaegisub\common\charset_6937.h'
$guarded = "#ifndef AGI_OHOS_CHARSET_6937_H`r`n#define AGI_OHOS_CHARSET_6937_H`r`n`r`n" +
           $charset6937 +
           "`r`n#endif // AGI_OHOS_CHARSET_6937_H`r`n"

$dst6937 = Join-Path $OutDir 'charset_6937.h'
[System.IO.File]::WriteAllText($dst6937, @"
// =============================================================================
//  GENERATED FILE -- do not edit by hand.
//  Produced by scripts/gen-forks.ps1 from upstream Aegisub 3.5.0.
//  Regenerate with:  powershell -ExecutionPolicy Bypass -File scripts/gen-forks.ps1
// =============================================================================
//
//  Upstream: libaegisub/common/charset_6937.h
//  Transformations:
//    * added an include guard (upstream has none; the port includes it twice)
//
// The upstream text below is reproduced verbatim except for the guard.

"@ + $guarded)
Write-Host "wrote $dst6937"

# ---------------------------------------------------------------------------
# 6. libaegisub/common/charset_6937.cpp
# ---------------------------------------------------------------------------
# Same problem in the implementation file: it includes "charset_6937.h", which
# is the *unguarded* upstream header and resolves relative to the including file
# no matter what the include path says.  The port therefore generates a copy
# whose include is skipped when the class has already been declared (i.e. when
# native/port/charset_conv.cpp has already pulled in the generated guarded
# header).  This keeps both inclusion sites working in one translation unit.
$charset6937Cpp = Read-Upstream 'libaegisub\common\charset_6937.cpp'

foreach ($fileAndInclude in @(
    @{ Name = 'charset_conv.cpp';  Path = 'libaegisub\common\charset_conv.cpp' },
    @{ Name = 'charset_6937.cpp';  Path = 'libaegisub\common\charset_6937.cpp' }
)) {
    $body = Read-Upstream $fileAndInclude.Path

    $cppInclude = @'
#include "charset_6937.h"
'@
    $cppIncludeCrlf = $cppInclude.Replace("`n", "`r`n")
    $cppIncludeNew = @'
// AGI_OHOS: skipped when the generated guarded header has already been included.
// Upstream's charset_6937.h has no include guard, and this include resolves
// relative to this file, so the include path cannot be used to select a guarded
// copy.  native/port/charset_conv.cpp includes the generated guarded header
// first, which makes this one a no-op.
#ifndef AGI_OHOS_CHARSET_6937_H
#include "charset_6937.h"
#endif
'@
    if ($body.Contains($cppInclude)) { $body = $body.Replace($cppInclude, $cppIncludeNew) }
    elseif ($body.Contains($cppIncludeCrlf)) { $body = $body.Replace($cppIncludeCrlf, $cppIncludeNew) }
    else { throw "$($fileAndInclude.Name): header include not found" }

    $outName = ($fileAndInclude.Name -replace '\.cpp$', '_fork.cpp')
    $dst = Join-Path $OutDir $outName
    [System.IO.File]::WriteAllText($dst, @"
// =============================================================================
//  GENERATED FILE -- do not edit by hand.
//  Produced by scripts/gen-forks.ps1 from upstream Aegisub 3.5.0.
// =============================================================================
//
//  Upstream: $($fileAndInclude.Path)
//  Transformations:
//    * the `#include "charset_6937.h"` line is wrapped in
//      `#ifndef AGI_OHOS_CHARSET_6937_H` so that it is skipped when the guarded
//      copy has already been included
//
// The upstream text below is reproduced verbatim except for that change.
//
// NOTE: this file is *included* by a hand-written wrapper
// (native/port/charset_conv.cpp), not compiled directly, so that the wrapper can
// define the iconv feature macros first.

"@ + "`r`n" + $body)
    Write-Host "wrote $dst"
}

# ---------------------------------------------------------------------------
# 7. libaegisub/include/libaegisub/ycbcr.h
# ---------------------------------------------------------------------------
# header_colorspace is an aggregate whose members have no constructors, yet
# upstream's own ycbcr.cpp constructs it with two arguments --
# `header_colorspace(CM, CR)` and `return {a, b}` inside unspecified().  Clang 15
# rejects that.  The generated copy gains the constructor upstream's usage
# assumes; it initialises exactly the same two members in the same order.
$ycbcrH = Read-Upstream 'libaegisub\include\libaegisub\ycbcr.h'

$ycbcrOld = @'
struct header_colorspace {
	ycbcr_matrix matrix;
	ycbcr_range range;

	static header_colorspace unspecified() { return {ycbcr_matrix::Unspecified, ycbcr_range::Unspecified}; }
	EQOP(header_colorspace);
};
'@
$ycbcrOldCrlf = $ycbcrOld.Replace("`n", "`r`n")
$ycbcrNew = @'
struct header_colorspace {
	ycbcr_matrix matrix;
	ycbcr_range range;

	// AGI_OHOS: upstream relies on aggregate initialisation here (and on
	// `return {a, b}` in unspecified()), but its own ycbcr.cpp uses two-argument
	// construction, which clang 15 rejects for this aggregate.  The constructor
	// initialises exactly the same two members in the same order.
	header_colorspace() = default;
	header_colorspace(ycbcr_matrix m, ycbcr_range r) : matrix(m), range(r) { }

	static header_colorspace unspecified() { return {ycbcr_matrix::Unspecified, ycbcr_range::Unspecified}; }
	EQOP(header_colorspace);
};
'@
if ($ycbcrH.Contains($ycbcrOld)) { $ycbcrH = $ycbcrH.Replace($ycbcrOld, $ycbcrNew) }
elseif ($ycbcrH.Contains($ycbcrOldCrlf)) { $ycbcrH = $ycbcrH.Replace($ycbcrOldCrlf, $ycbcrNew) }
else { throw 'ycbcr.h: header_colorspace definition not found' }

$dstYcbcr = Join-Path (Join-Path $OutDir 'libaegisub') 'ycbcr.h'
[System.IO.File]::WriteAllText($dstYcbcr, @"
// =============================================================================
//  GENERATED FILE -- do not edit by hand.
//  Produced by scripts/gen-forks.ps1 from upstream Aegisub 3.5.0.
// =============================================================================
//
//  Upstream: libaegisub/include/libaegisub/ycbcr.h
//  Transformations:
//    * header_colorspace gained the two-argument constructor that upstream's own
//      ycbcr.cpp already uses
//
// The upstream text below is reproduced verbatim except for that change.

"@ + $ycbcrH)
Write-Host "wrote $dstYcbcr"

# ---------------------------------------------------------------------------
# 8. libaegisub/ass/dialogue_parser.cpp
# ---------------------------------------------------------------------------
# SyntaxHighlighter::SplitText() uses ICU's C++ *word* break iterator
# (icu::BreakIterator::createWordInstance + bi->getRuleStatusVec) and agi::UTextPtr.
# The OHOS sysroot has neither <unicode/brkiter.h> nor a complete <unicode/utext.h>,
# so the function is rewritten against the C API:
#
#   icu::BreakIterator        -> ubrk_open(UBRK_WORD, ...)
#   UTextPtr + utext_openUTF8 -> u_strFromUTF8 + ubrk_setText (UTF-16 buffer)
#   bi->next()                -> ubrk_next()
#   bi->current()             -> ubrk_current()
#   bi->getRuleStatusVec()    -> ubrk_getRuleStatus() + ubrk_getRuleStatusVec()
#
# Behaviour is unchanged: the same word-boundary rules and the same word/ideograph
# status test decide DialogueTokenType::WORD vs TEXT.
$dialogueParser = Read-Upstream 'libaegisub\ass\dialogue_parser.cpp'

$splitOld = @'
	void SplitText(size_t &i) {
		UErrorCode err = U_ZERO_ERROR;
		thread_local std::unique_ptr<icu::BreakIterator> bi(icu::BreakIterator::createWordInstance(icu::Locale::getDefault(), err));
		agi::UTextPtr ut(utext_openUTF8(nullptr, text.data() + pos, tokens[i].length, &err));
		bi->setText(ut.get(), err);
		if (U_FAILURE(err)) throw agi::InternalError(u_errorName(err));
		size_t pos = 0;
		while (bi->next() != UBRK_DONE) {
			auto len = bi->current() - pos;

			std::vector<int32_t> rules(8);
			int n = bi->getRuleStatusVec(rules.data(), rules.size(), err);
			if (err == U_BUFFER_OVERFLOW_ERROR) {
				err = U_ZERO_ERROR;
				bi->getRuleStatusVec(rules.data(), rules.size(), err);
			}

			if (U_FAILURE(err)) throw agi::InternalError(u_errorName(err));

			auto token_type = dt::TEXT;

			for (int i = 0; i < n; i++) {
				if (rules[i] >= UBRK_WORD_LETTER && rules[i] < UBRK_WORD_IDEO_LIMIT) {
					token_type = dt::WORD;
					break;
				}
			}
			SwitchTo(i, token_type, len);
			pos = bi->current();
		}
	}
'@
$splitOldCrlf = $splitOld.Replace("`n", "`r`n")
$splitNew = @'
	// AGI_OHOS: rewritten because HarmonyOS ships ICU *without* the
	// break-iteration resource data -- ubrk_open() fails with
	// U_MISSING_RESOURCE_ERROR for every break type and locale (measured on the
	// 2in1 emulator image; see docs/STATUS.md).
	//
	// The port's agi::BreakIterator does its own segmentation, in Word mode, using
	// the Unicode property data that IS present (u_charType).  The resulting spans
	// are then classified as WORD when they begin with a letter/digit/ideograph,
	// and as TEXT otherwise -- which is what upstream's
	// UBRK_WORD_LETTER..UBRK_WORD_IDEO_LIMIT test decided, and what the syntax
	// highlighter's spell-check tokenisation consumes.
	void SplitText(size_t &i) {
		// thread_local: building the segmentation table is not free, and upstream
		// likewise reused one break iterator per thread.
		thread_local agi::BreakIterator words(agi::BreakIterator::Mode::Word);

		const std::string_view fragment(text.data() + pos, tokens[i].length);
		words.set_text(fragment);

		while (!words.done()) {
			const std::string_view piece = words.current();

			// Classify by the first code point of the span.
			int32_t at = 0;
			UChar32 first = U_SENTINEL;
			U8_NEXT(piece.data(), at, static_cast<int32_t>(piece.size()), first);

			auto token_type = dt::TEXT;
			if (first != U_SENTINEL) {
				switch (u_charType(first)) {
					case U_UPPERCASE_LETTER:
					case U_LOWERCASE_LETTER:
					case U_TITLECASE_LETTER:
					case U_MODIFIER_LETTER:
					case U_OTHER_LETTER:
					case U_DECIMAL_DIGIT_NUMBER:
						token_type = dt::WORD;
						break;
					default:
						break;
				}
			}

			SwitchTo(i, token_type, piece.size());
			words.next();
		}
	}
'@
if ($dialogueParser.Contains($splitOld)) { $dialogueParser = $dialogueParser.Replace($splitOld, $splitNew) }
elseif ($dialogueParser.Contains($splitOldCrlf)) { $dialogueParser = $dialogueParser.Replace($splitOldCrlf, $splitNew) }
else { throw 'dialogue_parser.cpp: SplitText not found' }

$dpIncludesOld = @'
#include <unicode/brkiter.h>
#include <unicode/uchar.h>
#include <unicode/utf8.h>
'@
$dpIncludesOldCrlf = $dpIncludesOld.Replace("`n", "`r`n")
$dpIncludesNew = @'
// AGI_OHOS: no <unicode/brkiter.h> (the sysroot does not ship it); the C API
// headers below provide ubrk_* and u_strFromUTF8.
#include <unicode/ubrk.h>
#include <unicode/uchar.h>
#include <unicode/ustring.h>
#include <unicode/utypes.h>
#include <unicode/utf8.h>

#include <vector>
'@
if ($dialogueParser.Contains($dpIncludesOld)) {
    $dialogueParser = $dialogueParser.Replace($dpIncludesOld, $dpIncludesNew)
}
# dialogue_parser.cpp does not include the ICU headers directly -- they arrive via
# libaegisub/unicode.h (upstream's) and its ICU C++ dependency.  The port's unicode.h
# deliberately does not pull ICU in, so the C API headers are added to the top of
# the file instead, right after the existing includes.
else {
    $anchor = @'
#include "libaegisub/unicode.h"
'@
    $anchorCrlf = $anchor.Replace("`n", "`r`n")
    if ($dialogueParser.Contains($anchor)) {
        $dialogueParser = $dialogueParser.Replace($anchor, $anchor + "`r`n" + $dpIncludesNew)
    }
    elseif ($dialogueParser.Contains($anchorCrlf)) {
        $dialogueParser = $dialogueParser.Replace($anchorCrlf, $anchorCrlf + "`r`n" + $dpIncludesNew)
    }
    else {
        throw 'dialogue_parser.cpp: could not find an anchor for the ICU C API includes'
    }
}

Write-Port 'dialogue_parser_ohos.cpp' @'
//  Upstream: libaegisub/ass/dialogue_parser.cpp
//  Transformations:
//    * <unicode/brkiter.h> -> no ICU break-iterator dependency at all.
//      Two reasons, in order of discovery: the OHOS sysroot does not ship that
//      header, and -- more importantly -- HarmonyOS ships ICU *without the
//      break-iteration resource data*, so ubrk_open() fails with
//      U_MISSING_RESOURCE_ERROR for every break type and every locale including
//      "root" (measured on the 2in1 emulator).  The C API is therefore not a
//      usable fallback either.
//    * SplitText(): icu::BreakIterator::createWordInstance + getRuleStatusVec
//      -> the port's own agi::BreakIterator in Word mode, with each span
//      classified through u_charType.  See native/port/unicode_ohos.cpp.
'@ $dialogueParser

# ---------------------------------------------------------------------------
# 9. libaegisub/audio/provider_convert.cpp
# ---------------------------------------------------------------------------
# Upstream uses `std::views::reverse` in one place.  The OHOS NDK's libc++ (from
# clang 15) builds <ranges> without the views adaptors, so `std::views` is not
# declared and the file does not compile.
#
# The usage is a byte-order fold: on a little-endian host the bytes of one sample
# have to be accumulated most-significant-first, so the span is walked backwards.
# That is expressible with an index, which removes the dependency on the views
# machinery entirely rather than shimming it.
$providerConvert = Read-Upstream 'libaegisub\audio\provider_convert.cpp'

$viewsOld = @'
	const auto accumulate_bytes = [](auto view) {
		return std::accumulate(view.begin(), view.end(), int64_t{0},
			[](int64_t acc, uint8_t value) {
				return (acc << 8) + value;
			});
	};

	if (endian::IsBigEndian)
		return accumulate_bytes(data);

	return accumulate_bytes(data | std::views::reverse);
'@

$viewsNew = @'
	// AGI_OHOS: was `std::accumulate` over `data | std::views::reverse`, i.e. a fold
	// of the bytes in reverse order.
	//
	// The NDK's libc++ ships <ranges> without the views adaptors, so that expression
	// is not available.  The replacement walks the span by index and reads the bytes
	// back to front:
	//
	//     reverse order  <=>  index i reads bytes[size - 1 - i]
	//
	// An earlier version of this fork instead passed the bounds as (size, 0) to a
	// forward-counting loop.  That compiles, and it returns 0 for every input,
	// because `for (i = size; i < 0; ++i)` never runs -- so every 8-bit and 24-bit
	// sample decoded as silence while 16-bit (which skips this function entirely)
	// was fine.  Keeping the index range forward and reversing the *index* makes the
	// off-by-nothing explicit.
	int64_t acc = 0;
	for (size_t i = 0; i < data.size(); ++i)
		acc = (acc << 8) + data[data.size() - 1 - i];
	return acc;
'@

if (-not $providerConvert.Contains($viewsOld)) {
    throw 'provider_convert.cpp: the std::views::reverse block was not found'
}
$providerConvert = $providerConvert.Replace($viewsOld, $viewsNew)

# <ranges> was only included for that one view; drop it so the absence of the
# views machinery is visible rather than assumed.
$providerConvert = $providerConvert.Replace("#include <ranges>`r`n", "")
$providerConvert = $providerConvert.Replace("#include <ranges>`n", "")

Write-Port 'provider_convert_ohos.cpp' @'
//  Upstream: libaegisub/audio/provider_convert.cpp
//  Transformations:
//    * `std::views::reverse` (and the <ranges> include) -> an index-based fold.
//      The OHOS NDK's libc++ builds <ranges> without the views adaptors, and the
//      only use here was a byte-order reversal that an index expresses directly.
//
//  The rest of the file is untouched: this is Aegisub's format converter, which
//  normalises every audio provider to signed 16-bit mono at one sample rate.  It
//  is reused rather than rewritten because "convert any PCM layout to the one the
//  renderers expect" is exactly the kind of code that looks trivial and is not.
'@ $providerConvert

# ---------------------------------------------------------------------------
# 10. src/subtitle_format.cpp
# ---------------------------------------------------------------------------
# The format registry pulls in every handler.  Three of them cannot be built on
# OHOS and are excluded in native/CMakeLists.txt, so their handlers must not be
# registered here either:
#
#   subtitle_format_mkv.h    -- needs mkv_wrap.h + MatroskaParser (a bundled C
#                               demuxer plus zlib plumbing)
#   subtitle_format_ttxt.h   -- written against wxXmlDocument
#   subtitle_format_ebu3264  -- .stl export driven by a wxWidgets dialog
#
# Everything else (ASS, SSA, SRT, MicroDVD, Encore, TranStation, TXT) is kept and
# compiled from the unmodified upstream sources.
$subFormat = Read-Upstream 'src\subtitle_format.cpp'

# SubtitleFormat::GetWildcards() ends with `agi::Str(from_wx(...))`.  Upstream
# gets that declaration transitively; the port's compat.h only provides the
# translation macros, so the helper header is included explicitly.
$compatInclude = @'
#include "compat.h"
'@
$compatIncludeCrlf = $compatInclude.Replace("`n", "`r`n")
$compatIncludeNew = @'
#include "compat.h"
// AGI_OHOS: from_wx() is declared here; upstream picks it up transitively.
#include "utils.h"
'@
if ($subFormat.Contains($compatInclude)) { $subFormat = $subFormat.Replace($compatInclude, $compatIncludeNew) }
elseif ($subFormat.Contains($compatIncludeCrlf)) { $subFormat = $subFormat.Replace($compatIncludeCrlf, $compatIncludeNew) }
else { throw 'subtitle_format.cpp: compat.h include not found' }

foreach ($drop in @(
    @{ Line = '#include "subtitle_format_ebu3264.h"'; Why = 'EBU STL export needs a wxWidgets configuration dialog' },
    @{ Line = '#include "subtitle_format_mkv.h"';    Why = 'Matroska demuxing needs the bundled MatroskaParser' },
    @{ Line = '#include "subtitle_format_ttxt.h"';   Why = 'TTXT (MP4 timed text) is written against wxXmlDocument' }
)) {
    if ($subFormat.Contains($drop.Line)) {
        $subFormat = $subFormat.Replace($drop.Line, "// AGI_OHOS: $($drop.Why); handler not built (see docs/PORTING.md)")
    }
    else {
        throw "subtitle_format.cpp: '$($drop.Line)' not found"
    }
}

$registerOld = @'
		formats.emplace_back(std::make_unique<AssSubtitleFormat>());
		formats.emplace_back(std::make_unique<Ebu3264SubtitleFormat>());
		formats.emplace_back(std::make_unique<EncoreSubtitleFormat>());
		formats.emplace_back(std::make_unique<MKVSubtitleFormat>());
		formats.emplace_back(std::make_unique<MicroDVDSubtitleFormat>());
		formats.emplace_back(std::make_unique<SRTSubtitleFormat>());
		formats.emplace_back(std::make_unique<SsaSubtitleFormat>());
		formats.emplace_back(std::make_unique<TTXTSubtitleFormat>());
		formats.emplace_back(std::make_unique<TXTSubtitleFormat>());
		formats.emplace_back(std::make_unique<TranStationSubtitleFormat>());
'@
$registerOldCrlf = $registerOld.Replace("`n", "`r`n")
$registerNew = @'
		// AGI_OHOS: EBU3264 (.stl), Matroska and TTXT (MP4 timed text) are not
		// built on OHOS -- see the include list above and docs/PORTING.md.
		// Their absence means SubtitleFormat::GetReader()/GetWriter() simply will
		// not select them; nothing else changes.
		formats.emplace_back(std::make_unique<AssSubtitleFormat>());
		formats.emplace_back(std::make_unique<EncoreSubtitleFormat>());
		formats.emplace_back(std::make_unique<MicroDVDSubtitleFormat>());
		formats.emplace_back(std::make_unique<SRTSubtitleFormat>());
		formats.emplace_back(std::make_unique<SsaSubtitleFormat>());
		formats.emplace_back(std::make_unique<TXTSubtitleFormat>());
		formats.emplace_back(std::make_unique<TranStationSubtitleFormat>());
'@
if ($subFormat.Contains($registerOld)) { $subFormat = $subFormat.Replace($registerOld, $registerNew) }
elseif ($subFormat.Contains($registerOldCrlf)) { $subFormat = $subFormat.Replace($registerOldCrlf, $registerNew) }
else { throw 'subtitle_format.cpp: LoadFormats() registration list not found' }

Write-Port 'subtitle_format_ohos.cpp' @'
//  Upstream: src/subtitle_format.cpp
//  Transformations:
//    * dropped the EBU3264 / Matroska / TTXT handler includes
//    * LoadFormats(): dropped the matching registrations
'@ $subFormat

# ---------------------------------------------------------------------------
# 7. Header-only forks
# ---------------------------------------------------------------------------
# Four headers are consumed verbatim *except* that each needs an include guard,
# which upstream omits.  They were originally hand-copied with Copy-Item, which
# is why the guards went missing and produced "redefinition of 'TimeRange'" and
# "redefinition of 'AssFile'" as soon as a second include path reached them.
#
# Generating them here rather than copying by hand means the guard cannot be lost
# by a future regeneration, and makes the "verbatim + guard" claim checkable with
# a diff -- which is the same reason the .cpp forks are generated rather than
# hand-written.
#
# Guard names follow the OHOS convention used elsewhere in the port
# (AGI_OHOS_<FILE>_H) so they cannot collide with an upstream macro.
$headerForks = @(
    @{ Name = 'audio_rendering_style.h'; Upstream = 'src\audio_rendering_style.h'
       Note = 'pure interface; no transformation beyond the guard' },
    @{ Name = 'audio_timing.h';          Upstream = 'src\audio_timing.h'
       Note = 'pure interface; no transformation beyond the guard' },
    @{ Name = 'pen.h';                   Upstream = 'src\pen.h'
       Note = 'uses wxPen, which the port supplies as a compat shim' },
    @{ Name = 'selection_controller.h';  Upstream = 'src\selection_controller.h'
       Note = 'no transformation beyond the guard' },
    @{ Name = 'time_range.h';            Upstream = 'src\time_range.h'
       Note = 'no transformation beyond the guard' }
)

foreach ($fork in $headerForks) {
    $body = Read-Upstream $fork.Upstream
    if ($body -match '(?m)^#pragma once' -or $body -match '(?m)^#ifndef\s+AGI_OHOS') {
        throw "$($fork.Upstream): already guarded; drop it from headerForks"
    }

    # The guard name is derived from the file name, and "header.h" would give
    # AGI_OHOS_HEADER_H_H -- a doubled suffix, because the extension is itself part of
    # the sanitised name.  Harmless (the macro is never referenced elsewhere) but ugly
    # enough to be worth stripping.
    $stem = [System.IO.Path]::GetFileNameWithoutExtension($fork.Name)
    $macro = 'AGI_OHOS_' + ($stem -replace '[^A-Za-z0-9]', '_').ToUpper() + '_H'
    $guarded = "#ifndef $macro`r`n#define $macro`r`n`r`n" + $body + "`r`n#endif // $macro`r`n"

    # The banner names the upstream path relative to the checkout root, so the "src\"
    # that Read-Upstream needs is stripped back off for display.
    $display = $fork.Upstream -replace '^src\\', 'src/'

    Write-Port $fork.Name @"
//  Upstream: $display
//  Transformations:
//    * added an include guard (upstream has none)
//
//  $($fork.Note)
"@ $guarded
}

