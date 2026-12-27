// Aegisub on OHOS -- flat C API of the subtitle core.
//
// This is the ABI boundary between the portable C++ core (libaegisub + the
// non-GUI src/ files) and the ArkTS-facing NAPI module in agi_napi_module.cpp.
//
// Design notes
// ------------
// * Everything is `extern "C"` with opaque handles and POD structs.  The NAPI
//   layer never sees a C++ type, so the two can be compiled independently and
//   the boundary stays inspectable with llvm-nm.
// * Strings crossing the boundary are UTF-8 `const char *`.  Ownership is
//   explicit in every signature:
//       - `agi_*_new*` / `agi_*_list_*` return caller-owned pointers that must
//         be released with the matching `agi_*_free*` function.
//       - string arguments are borrowed and must stay alive for the call only.
// * Functions never throw across the boundary; failures are reported through
//   `agi_last_error()` (thread-local) plus a NULL/negative return.
// * Time values are milliseconds as `int64_t`, matching `agi::Time`'s internal
//   representation so that no rounding is introduced at the boundary.

#ifndef AGI_NAPI_C_API_H
#define AGI_NAPI_C_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct agi_doc agi_doc;

/// What the last edit touched, so a caller can be incremental instead of cloning the document.
///
/// The document has always known this; before these, there was no way to ask, so the front end
/// snapshotted the whole file on every edit (1136 KB per step and 147 ms per list refresh, measured
/// on ten thousand lines).
///
/// **The contract is "clear, then edit".**  A caller wanting one mutation's changes calls
/// `agi_doc_clear_changes` first, and the record then describes exactly that mutation.  A caller that
/// does not clear gets everything since the last clear, which is also well defined -- and it is the
/// safer default, because an accumulated record still contains every change where a silently
/// restarting one would drop some.  The check section asserts this behaviour rather than leaving it
/// to be rediscovered.
///
/// `agi_doc_changes_all` returns non-zero when the change **cannot** be described as line indices --
/// a reorder, a style edit, a script-info edit, or a bulk edit past the record's capacity -- and the
/// caller must then resynchronise everything.  A truncated record would otherwise be acted on as
/// though it were complete, so it says so rather than being silently shortened.
int32_t agi_doc_changes_all(const agi_doc *doc);
int32_t agi_doc_change_count(const agi_doc *doc);
/// Index of the i-th changed line, or -1 when it has none (a removal names no surviving line).
int32_t agi_doc_change_index(const agi_doc *doc, int32_t i);
/// The `COMMIT_*` mask of the i-th change.
int32_t agi_doc_change_type(const agi_doc *doc, int32_t i);
/// Every `COMMIT_*` bit seen since the record was last cleared, OR-ed together.
///
/// Answers "was anything of this kind touched" without walking the record, so a caller can decide
/// whether a derived value -- a line count, a style count, a resolution -- needs recomputing.  On the
/// hot path this replaces fetching that value on every refresh just to discover it had not changed.
int32_t agi_doc_changes_mask(const agi_doc *doc);
/// Forget the record.  Call it before a mutation to scope the record to that mutation.
void agi_doc_clear_changes(agi_doc *doc);

/// A line's contents before an edit, so an undo step can put them back.
///
/// **Only the kernel can supply this.**  A first attempt at the incremental history tried to read the
/// old values from the front end after each edit and found them already overwritten: every step came
/// out empty and the history recorded nothing.  The setters therefore capture the value before they
/// mutate, which is the only moment it exists.
typedef struct agi_change_prior {
	int32_t comment;
	int32_t layer;
	int32_t margin_l;
	int32_t margin_r;
	int32_t margin_v;
	int64_t start_ms;
	int64_t end_ms;
	char *style;
	char *actor;
	char *effect;
	char *text;
} agi_change_prior;

/// The i-th change's prior value, or NULL when the change has none (an insertion).
/// Free with agi_doc_free_prior; valid until the next mutation.
agi_change_prior *agi_doc_change_prior(const agi_doc *doc, int32_t i);
void agi_doc_free_prior(agi_change_prior *prior);

/// Opaque handle to an in-memory subtitle document (an `AssFile`).


/// Result codes returned by most entry points.
typedef enum agi_status {
    AGI_OK = 0,
    /// The file could not be parsed by any registered subtitle format.
    AGI_ERR_UNKNOWN_FORMAT = -1,
    /// No registered writer can represent the current document.
    AGI_ERR_UNSUPPORTED_WRITE = -2,
    /// Filesystem level failure (missing file, permission denied, ...).
    AGI_ERR_IO = -3,
    /// The document was not produced by this library version.
    AGI_ERR_BAD_HANDLE = -4,
    /// Caller passed a NULL/invalid argument, or an index out of range.
    AGI_ERR_INVALID_ARG = -5,
    /// The operation is not implemented on OHOS yet (see docs/PORTING.md).
    AGI_ERR_NOT_IMPLEMENTED = -6,
    /// Anything else.
    AGI_ERR_INTERNAL = -7,
} agi_status;

/// A single dialogue line, as exposed to ArkTS.
typedef struct agi_line {
    /// Stable identifier, preserved across edits.
    int32_t id;
    /// Non-zero when the line is a `Comment:` line.
    int32_t comment;
    /// Layer number.
    int32_t layer;
    /// Left/right/vertical margins.
    int32_t margin_l;
    int32_t margin_r;
    int32_t margin_v;
    /// Start and end time in milliseconds.
    int64_t start_ms;
    int64_t end_ms;
    /// Style, actor and effect names (UTF-8, borrowed, owned by the document).
    const char *style;
    const char *actor;
    const char *effect;
    /// Raw text field, exactly as stored in the file.
    const char *text;
    /// Text with all `{...}` override blocks removed (owned by the caller's
    /// list; see agi_doc_free_lines).
    const char *stripped_text;
} agi_line;

/// A style definition, as exposed to ArkTS.
typedef struct agi_style {
    const char *name;
    const char *font;
    double fontsize;
    /// ASS colours packed as 0xAABBGGRR helpers so ArkTS can pass them
    /// straight to a colour converter.
    uint32_t primary;
    uint32_t secondary;
    uint32_t outline;
    uint32_t shadow;
    int32_t bold;
    int32_t italic;
    int32_t underline;
    int32_t strikeout;
    double scalex;
    double scaley;
    double spacing;
    double angle;
    int32_t borderstyle;
    double outline_w;
    double shadow_w;
    int32_t alignment;
    int32_t margin_l;
    int32_t margin_r;
    int32_t margin_v;
    int32_t encoding;
} agi_style;

/// A `[Script Info]` entry.
typedef struct agi_info {
    const char *key;
    const char *value;
} agi_info;

/// A font or graphic embedded in the script.
///
/// `name` is the file name as the script records it with the SSA font mangling removed --
/// `GetFileName(false)` -- because that is what a user recognises.  A font stored as
/// `_0_Times_New_Roman_0.ttf` is shown as `Times New Roman.ttf`; the mangled form is still what the file
/// contains.
///
/// `entry_size` is the size of the stored uuencoded entry, not of the file it represents.  The two differ
/// by about a third, and the stored size is what the script's own size is made of -- which is usually what
/// a list of attachments is being read for.
typedef struct agi_attachment {
    const char *name;
    int32_t entry_size;
    /// 0 for a font, 1 for a graphic.  Matches `AssEntryGroup`.
    int32_t group;
} agi_attachment;

/// One line's worth of clipboard data.
///
/// The desktop application copies lines as a formatted text block *and* keeps the
/// full field set, so that pasting into the same script preserves style, timing
/// offsets and actor.  ArkTS owns the system clipboard, but the field set is
/// produced and consumed by the core, so it crosses the boundary as this struct.
///
/// Memory: `text`, `style`, `actor` and `effect` are UTF-8.  The core never frees
/// or retains them; a caller filling this in owns them for the duration of the
/// call, and a caller receiving it owns them until the matching
/// `agi_clip_entry_free` (see agi_doc_line_copy).
typedef struct agi_clip_entry {
    /// Source line id, for diagnostics only.
    int32_t source_id;
    int32_t comment;
    int32_t layer;
    int32_t margin_l;
    int32_t margin_r;
    int32_t margin_v;
    int64_t start_ms;
    int64_t end_ms;
    const char *style;
    const char *actor;
    const char *effect;
    const char *text;
} agi_clip_entry;

/// A clipboard block: a contiguous run of lines.
typedef struct agi_clip {
    agi_clip_entry *entries;
    int32_t count;
} agi_clip;

/// Syntax classes produced by Aegisub's dialogue lexer.
///
/// These mirror agi::ass::SyntaxStyle from
/// libaegisub/include/libaegisub/ass/dialogue_parser.h, so the numbering is
/// upstream's and the ArkTS palette can key off the same values.
///
/// The colours themselves are a *front-end* decision and live in ArkTS: the
/// desktop application takes its palette from the theme, and the core has no
/// opinion about pixels.
typedef enum agi_syntax_style {
    AGI_STYLE_NORMAL = 0,
    AGI_STYLE_COMMENT = 1,
    AGI_STYLE_DRAWING_CMD = 2,
    AGI_STYLE_DRAWING_X = 3,
    AGI_STYLE_DRAWING_Y = 4,
    AGI_STYLE_DRAWING_ENDPOINT_X = 5,
    AGI_STYLE_DRAWING_ENDPOINT_Y = 6,
    AGI_STYLE_OVERRIDE = 7,
    AGI_STYLE_PUNCTUATION = 8,
    AGI_STYLE_TAG = 9,
    AGI_STYLE_ERROR = 10,
    AGI_STYLE_PARAMETER = 11,
    AGI_STYLE_LINE_BREAK = 12,
    AGI_STYLE_KARAOKE_TEMPLATE = 13,
    AGI_STYLE_KARAOKE_VARIABLE = 14,
    /// Bit 5 (32) in upstream; spell checking is unavailable on OHOS, so this is
    /// declared for completeness and never produced.
    AGI_STYLE_SPELLING = 32
} agi_syntax_style;

/// One run of text sharing a single syntax style.
///
/// `offset` and `length` are **byte** offsets into the string that was passed in,
/// which is how the lexer and the flyweight text storage both work.  ArkTS
/// converts to UTF-16 indices when it builds spans, so the conversion lives in
/// exactly one place (AegisubCore.highlight).
typedef struct agi_token {
    int32_t offset;
    int32_t length;
    /// One of agi_syntax_style.
    int32_t style;
} agi_token;

/// A typed error in the dialogue text, for underlining.
typedef struct agi_parse_error {
    /// One of agi_syntax_style, always AGI_STYLE_ERROR for now.
    int32_t style;
    int32_t offset;
    int32_t length;
    /// Stable identifier so the UI can show a translated message later.
    int32_t code;
} agi_parse_error;

/// Number of tokens produced by the most recent agi_doc_highlight call.
/// Valid only until the next call from this thread.
int32_t agi_last_token_count(void);
/// Fetch the tokens from the most recent agi_doc_highlight call.
/// Returns the number of tokens written, which is at most `max`.
int32_t agi_last_tokens(agi_token *out, int32_t max);
/// Release the token buffer.  Optional; the next highlight call reuses it.
void agi_last_tokens_free(void);

/// Check the token offsets from the most recent agi_doc_highlight call.
///
/// `codes[i]` is AGI_OK when token i's offset equals the running sum of the
/// preceding token lengths, i.e. when the core's own offsets are consistent and
/// the tokens account for `text` exactly.
///
/// This is a consistency check on the core's output.  The ArkTS byte->UTF-16
/// conversion is checked from the other direction: ArkTS slices its UTF-16 span,
/// re-encodes it to UTF-8, and requires the byte count to equal the token length
/// reported here.  A span that is shifted or that splits a multi-byte character
/// fails one of the two, which neither check would catch alone.
///
/// Returns the number of tokens checked, or -1 when there are none.
int32_t agi_last_tokens_verify(const char *text, int32_t *codes, int32_t max);

/// Tokenize and classify `text` as the body of a dialogue line.
///
/// This is Aegisub's own lexer (TokenizeDialogueBody + optional drawing marking
/// + word splitting + SyntaxHighlight), so a construct that highlights a
/// particular way on the desktop highlights the same way here.  The result is
/// retrieved with agi_last_tokens().
///
/// `karaoke_templater` selects the karaoke-template grammar.
agi_status agi_doc_highlight(const char *text, int32_t karaoke_templater);

// ---------------------------------------------------------------------------
// Audio (phase 2)
//
// The decoding and normalisation layer is Aegisub's own (libaegisub/audio/), so
// every provider is normalised to signed 16-bit mono at one sample rate before it
// reaches this API.  That is why the functions below can assume `int16_t` without
// a format negotiation step -- the same assumption the desktop waveform renderer
// makes (it asserts bytes_per_sample == 2 and channels == 1).
// ---------------------------------------------------------------------------

/// An open audio source.
typedef struct agi_audio agi_audio;

/// Open an audio file and decode it.
///
/// WAV is handled by Aegisub's own RIFF parser.  Other containers/codecs are
/// handed to the platform decoder and normalised the same way, so the caller does
/// not need to know which path was taken (see agi_audio_format for diagnostics).
///
/// Returns nullptr on failure; agi_last_error() explains why.  Decoding is eager:
/// the whole file is decoded up front because agi::AudioProvider is a synchronous
/// random-access interface and the desktop version relies on a background cache
/// thread that does not exist here.
agi_audio *agi_audio_open(const char *path);

/// Close an audio source opened with agi_audio_open().
void agi_audio_close(agi_audio *audio);

/// Sample rate in Hz (e.g. 48000).
int32_t agi_audio_sample_rate(const agi_audio *audio);
/// Number of samples per channel.  Because providers are normalised to mono, this
/// is also the total number of `int16_t` values.
int64_t agi_audio_num_samples(const agi_audio *audio);
/// How long the audio is, in milliseconds.
int64_t agi_audio_duration_ms(const agi_audio *audio);
/// Which decoder produced this source: "wav" or "ohos-avcodec".
const char *agi_audio_format(const agi_audio *audio);

/// Format of the audio as the decoder produced it, BEFORE normalisation.
///
/// The public API promises 16-bit mono, which is what the renderers need, but when
/// a decode goes wrong the interesting question is what the decoder actually
/// reported -- a normaliser that has already hidden the input format cannot answer
/// it.  These report the raw values and exist for diagnostics and tests.
int32_t agi_audio_raw_bytes_per_sample(const agi_audio *audio);
int32_t agi_audio_raw_channels(const agi_audio *audio);
int32_t agi_audio_raw_is_float(const agi_audio *audio);
/// Copy `count` samples straight from the decoder, skipping normalisation.
/// The element size is agi_audio_raw_bytes_per_sample().
int64_t agi_audio_raw_samples(const agi_audio *audio, int64_t start, int64_t count, void *out);

/// Copy `count` samples starting at `start` into `out`.
/// Returns the number of samples written.  Samples before the beginning or after
/// the end are silent rather than an error, matching AudioProvider::GetAudio.
int64_t agi_audio_samples(const agi_audio *audio, int64_t start, int64_t count, int16_t *out);

/// Copy `count` samples with a volume multiplier applied, matching
/// AudioProvider::GetAudioWithVolume.  `volume` of 1.0 is unity gain.
int64_t agi_audio_samples_with_volume(const agi_audio *audio, int64_t start, int64_t count,
                                     double volume, int16_t *out);

/// Waveform summary for the columns of a display.
///
/// `out_peaks` and `out_averages` each receive 2 * `columns` values, holding
/// (min, max) per column as a fraction of full scale in [-1, 1]; pass nullptr for
/// `out_averages` to skip the averages.  `amplitude` is the display's amplitude
/// scale and `start_ms` is the leftmost displayed time.
///
/// The computation is Aegisub's: for each column it takes the extreme negative and
/// positive sample, and separately the mean of the negative and of the positive
/// samples.  Both are reported because the desktop waveform draws the peak as a
/// thin line and the average as a filled band, and a display that only had peaks
/// could not reproduce that.
agi_status agi_audio_waveform(const agi_audio *audio, int64_t start_ms,
                             double ms_per_column, int32_t columns, double amplitude,
                             float *out_peaks, float *out_averages);

// ---------------------------------------------------------------------------
// Playback
// ---------------------------------------------------------------------------
// A streaming renderer rather than a file player, because the timing UI needs to
// play an arbitrary sample range ("just this line"), which a file player cannot
// express.  Playback is range-based for the same reason Aegisub's own player is:
// the interesting unit is a subtitle line, not a track.
//
// The player keeps the decoded audio alive itself, so closing the agi_audio it was
// created from is safe, but stopping it first is still the caller's job -- a player
// outliving its source would be a leak rather than a crash.

/// A playback stream over a decoded agi_audio.
typedef struct agi_audio_player agi_audio_player;

/// Create a playback stream for `audio`.
///
/// Returns nullptr if the platform refuses to create a renderer; agi_last_error()
/// explains why.  The stream is created stopped.
agi_audio_player *agi_audio_player_create(const agi_audio *audio);

/// Destroy a player.  Stops playback first.
void agi_audio_player_destroy(agi_audio_player *player);

/// Play `count` samples starting at sample `start`.
///
/// `count` is clamped to the end of the audio.  Playing beyond the end is not an
/// error.  Returns AGI_ERR_INVALID_ARG if the range is empty or the player is null.
agi_status agi_audio_player_play(agi_audio_player *player, int64_t start, int64_t count);

/// Stop playback.  Safe to call when already stopped.
agi_status agi_audio_player_stop(agi_audio_player *player);

/// Non-zero while audio is being played.
///
/// Reports zero once the requested range has been fully delivered, even if the
/// underlying stream has not been stopped yet, so a UI polling this sees the end of
/// playback immediately.
int32_t agi_audio_player_is_playing(const agi_audio_player *player);

/// Current playback position in samples.
///
/// This is the position of the next sample to be sent to the device, so it advances
/// slightly ahead of what is audible (by the output buffer).  That is the same
/// granularity the desktop player reports and is what the timing display follows.
int64_t agi_audio_player_position(const agi_audio_player *player);

/// End of the range being played, in samples.
int64_t agi_audio_player_end(const agi_audio_player *player);

/// Set the playback volume as a multiplier; 1.0 is unchanged, 0.0 is silent.
///
/// This is applied to the samples as they are mixed, not through a platform volume
/// control, so it is independent of the system volume and works on every device.
agi_status agi_audio_player_set_volume(agi_audio_player *player, double volume);

// ---------------------------------------------------------------------------
// Waveform view
// ---------------------------------------------------------------------------
// The audio display is drawn with OpenGL rather than with ArkUI widgets, for a reason
// that is not preference: a waveform is a few thousand vertical spans whose geometry
// depends on the viewport, so expressing it as ArkUI nodes would mean thousands of
// nodes rebuilt on every zoom step, and expressing it as a Canvas would mean
// re-uploading the same vertices on the CPU.  GL keeps the geometry on the GPU and
// makes zoom a uniform change.
//
// This is also the surface the video frames arrive on: OH_NativeImage hands decoded
// frames over as an OES texture, so both share one GL context.  Upstream structures its
// display the same way (src/audio_renderer*.cpp write into a GL surface that the video
// frame is composited onto).
//
// The view state lives here rather than in ArkTS because the renderer needs it on the
// render side and ArkTS needs it for hit-testing; keeping one copy makes it impossible
// for the two to disagree about where a marker is.
// ---------------------------------------------------------------------------

/// Opaque handle to the waveform display.
typedef struct agi_wave_view agi_wave_view;

/// Create a waveform view bound to `audio` (which may be null).
///
/// The view owns no audio.  A null source gives an empty display that still pans and
/// zooms, which is what a script with no audio loaded should show.
agi_wave_view *agi_wave_view_create(agi_audio *audio);

/// Destroy a view.  Safe on null.
void agi_wave_view_destroy(agi_wave_view *view);

/// Point the view at a different audio source, or null to detach.
agi_status agi_wave_view_set_audio(agi_wave_view *view, agi_audio *audio);

/// Set the visible time range and the viewport size in pixels.
///
/// `start_ms` is the left edge and `ms_per_pixel` is the zoom.  Both are doubles because
/// a zoom step is a division, and rounding it to whole milliseconds per pixel makes fine
/// zooms unreachable.
agi_status agi_wave_view_set_range(agi_wave_view *view, double start_ms, double ms_per_pixel,
                                   int32_t width_px, int32_t height_px);

/// Current visible start time, in milliseconds.
double agi_wave_view_start_ms(const agi_wave_view *view);

/// Current zoom, in milliseconds per pixel.
double agi_wave_view_ms_per_pixel(const agi_wave_view *view);

/// Scroll by a number of pixels; positive scrolls later in time.
agi_status agi_wave_view_scroll_px(agi_wave_view *view, double dx_px);

/// Zoom about a pixel column, keeping the time under it fixed.
///
/// `factor` multiplies the current ms-per-pixel, so values above 1 zoom out.  The anchor
/// is what makes a pinch feel attached to the fingers rather than to the left edge.
agi_status agi_wave_view_zoom_at_px(agi_wave_view *view, double factor, double anchor_px);

/// Convert a pixel column to a time in milliseconds.
double agi_wave_view_time_at_px(const agi_wave_view *view, double px);
/// Convert a time in milliseconds to a pixel column.
double agi_wave_view_px_at_time(const agi_wave_view *view, double ms);

/// Draw the playback cursor at `ms`; pass a negative value to hide it.
agi_status agi_wave_view_set_cursor_ms(agi_wave_view *view, double ms);

/// A coloured span of time, as produced by the timing controller's style ranges.
typedef struct agi_wave_span {
	double begin_ms;
	double end_ms;
	int32_t style;
} agi_wave_span;

/// Replace the style spans the view draws behind the waveform.
///
/// Copied, so the caller may free its array immediately.  Pass count 0 to clear.
agi_status agi_wave_view_set_spans(agi_wave_view *view, const agi_wave_span *spans, int32_t count);

/// Replace the marker positions the view draws as vertical lines.
agi_status agi_wave_view_set_markers(agi_wave_view *view, const double *positions_ms,
                                     int32_t count);

/// Show a video frame behind the waveform.
///
/// `rgb` is packed RGB24, `width` by `height`, as `agi_video_frame_rgb` produces.  The frame is
/// drawn translucent and behind everything else, because it is context for the timing work
/// rather than the subject of it -- an opaque picture would hide the waveform and the markers
/// the user is lining the subtitle up against.
///
/// `opacity` is 0 to hide, up to 1 for fully opaque.  The frame is re-uploaded only when it
/// changes, since a redraw happens on every gesture and an upload per redraw would be wasted
/// work on the one path that has to stay smooth.
agi_status agi_wave_view_set_video_frame(agi_wave_view *view, const uint8_t *rgb, int32_t width,
                                         int32_t height, float opacity);

/// Show a rendered subtitle line: RGBA, `width` by `height`, colour in RGB and coverage in A.
///
/// **Already composited.**  libass hands back a *list* of images that overlap -- fill, outline and
/// shadow of one glyph are separate entries covering much of the same area -- and merging them is
/// not something a caller should have to get right.  Overlaps resolve by maximum coverage, not by
/// summing, and getting that wrong makes outlines show through fills.  The merging is done in C++
/// by `agi_wave_view_set_subtitle_lines`, which takes libass's list directly; this entry point
/// exists for callers that already hold a finished layer.
///
/// The layer is drawn over the video and under the waveform: a subtitle is read against its frame,
/// but the waveform and markers are what the user is working with.
///
/// The layer is re-uploaded only when it changes, for the same reason as the video frame.
agi_status agi_wave_view_set_subtitle_layer(agi_wave_view *view, const uint8_t *rgba, int32_t width,
                                            int32_t height);

/// Clear the subtitle layer.  Equivalent to submitting a zero-sized one, and named separately
/// because "there is no line at this timestamp" is the common case rather than an edge case.
void agi_wave_view_set_subtitle_layer_empty(agi_wave_view *view);

/// Draw a frame.
///
/// Must be called with the GL context current -- from the surface callback, or from a
/// NAPI call that has made it current.  Returns AGI_ERR_IO when no surface exists yet,
/// which is the normal state before the XComponent has been created.
agi_status agi_wave_view_render(agi_wave_view *view);

/// Non-zero once a GL surface exists and the view can render.
int32_t agi_wave_view_ready(const agi_wave_view *view);

/// Attach the XComponent the view draws into.
///
/// `void *` rather than a framework type so this public header stays free of
/// <ace/xcomponent/...>; the whole ArkUI surface dependency then lives in one
/// translation unit.  The caller passes the native XComponent it received from the ArkUI
/// surface-holder callback.
///
/// The surface callbacks are registered here, because the "created" callback is where a
/// surface first exists and therefore where the EGL surface is built.
agi_status agi_wave_view_attach_xcomponent(agi_wave_view *view, void *native_xcomponent);

/// Attach by XComponent surface id, as returned by `getXComponentSurfaceId()`.
///
/// This is the route the UI uses, because the surface-holder route above needs
/// `OH_ArkUI_SurfaceHolder`, which ArkTS cannot reach on this API version --
/// `getXComponentContext()` returns undefined after `onLoad`.
///
/// Returns AGI_ERR_IO while the surface is not yet usable, which is a normal state during
/// layout rather than a fault, so the caller is expected to retry briefly.
agi_status agi_wave_view_attach_surface(agi_wave_view *view, uint64_t surface_id);

// ---------------------------------------------------------------------------
// Video
// ---------------------------------------------------------------------------
// Upstream's `VideoProvider` interface, over OHOS's demuxer and decoder: random access to RGB
// frames by frame number, plus the facts the timeline needs (size, frame rate, duration,
// keyframes).
//
// Random access is the substantive part.  A decoder is forward-only, so producing frame `n`
// means finding a keyframe at or before `n`, feeding from there, and counting forward -- and
// getting that arithmetic wrong yields a provider that decodes correctly and still shows the
// wrong picture at a given time.
//
// Opened from a file descriptor rather than a path because a bundled resource has no readable
// path inside the HAP: `resourceManager.getRawFd` supplies a descriptor with the offset and
// length that delimit it there.
// ---------------------------------------------------------------------------

/// An open video.
typedef struct agi_video agi_video;

/// Open a video from a file descriptor plus the offset and length that delimit it.
///
/// Returns null and sets the error when the media is not a video this device can decode.
agi_video *agi_video_open_fd(int32_t fd, int64_t offset, int64_t size);
/// Close an open video.  Safe on null.
void agi_video_close(agi_video *video);

/// Coded dimensions, in pixels.
int32_t agi_video_width(const agi_video *video);
int32_t agi_video_height(const agi_video *video);
/// Display aspect ratio, as width divided by height.
double agi_video_dar(const agi_video *video);
/// Frames per second.
double agi_video_fps(const agi_video *video);
/// Total frames, derived from the duration and the frame rate.
int32_t agi_video_frame_count(const agi_video *video);
/// Duration in milliseconds.
int64_t agi_video_duration_ms(const agi_video *video);

/// How many keyframes the stream has, and their frame numbers.
/// How long building the keyframe list took, in milliseconds, or -1 if it has not been built.
///
/// The list is built on first use rather than at open, because building it at open cost over twenty
/// seconds on a 94 MB file and blocked the caller long enough to be reported as an application freeze.
/// The work is unchanged; this reports what it costs so the decision stays checkable.
int64_t agi_video_keyframes_build_ms(const agi_video *video);

/// Number of keyframes.  **Builds the list on first call** -- see the note above.
int32_t agi_video_keyframe_count(const agi_video *video);

/// How much work the last `agi_video_frame_rgb` cost: how many decode passes it took, and how many frames
/// the decoder emitted along the way.
///
/// Two numbers because they separate the two explanations for a slow preview: many **passes** means this
/// code decoded the same range repeatedly (the fallback loop), while many **frames** with one pass means
/// the requested frame genuinely sits far from its keyframe -- the file's shape, not a fault here.
int32_t agi_video_last_frame_passes(const agi_video *video);
int32_t agi_video_last_frame_decoded(const agi_video *video);

/// How many frame requests the decoded window served without touching the decoder, and how many times it
/// had to decode a block.  The pair is what makes "playback is smooth" checkable rather than claimed.
int32_t agi_video_window_hits(const agi_video *video);
int32_t agi_video_window_misses(const agi_video *video);
int32_t agi_video_keyframes(const agi_video *video, int32_t *out, int32_t max);
/// The keyframe at or before `frame`, which is where a decode pass for it must start.
int32_t agi_video_keyframe_at_or_before(const agi_video *video, int32_t frame);

/// Decode one frame into `out` as packed RGB24.
///
/// `capacity` must be at least `width * height * 3`.  The frame number is clamped to the valid
/// range, because a preview asking for one frame past the end should show the last frame rather
/// than fail.  The result is remembered, so asking twice for the same frame decodes once.
agi_status agi_video_frame_rgb(agi_video *video, int32_t frame, uint8_t *out, int32_t capacity,
                               int32_t *out_width, int32_t *out_height);

/// A trace of the most recent decode attempt: what each step returned.
///
/// Borrowed storage, valid until the next decode.  A diagnostic rather than part of the
/// contract: a decode that produces nothing has to say *which* step failed, and inside an
/// application a print says nothing at all.
const char *agi_video_last_trace();

// ---------------------------------------------------------------------------
// Video controller
// ---------------------------------------------------------------------------
// Upstream's `VideoController` (src/video_controller.h): a position in the video, the
// conversions between that position and time, and the navigation a timing session needs.
//
// Separate from the provider because the two answer different questions.  The provider knows how
// to produce a frame; the controller knows *which* frame is wanted, and why.  Keeping them apart
// is what makes the position arithmetic -- the part that can be wrong in ways a picture cannot
// show -- testable without decoding anything.
// ---------------------------------------------------------------------------

/// A video position controller over an open video.
typedef struct agi_video_controller agi_video_controller;

/// Create a controller for `video`, which it borrows.
agi_video_controller *agi_video_controller_create(agi_video *video);
/// Destroy a controller.  Safe on null.  Does not close the video.
void agi_video_controller_destroy(agi_video_controller *controller);

/// The current frame number, or -1 when there is no position yet.
int32_t agi_video_controller_frame(const agi_video_controller *controller);

/// Move to a frame number, clamped to the video.
agi_status agi_video_controller_jump_to_frame(agi_video_controller *controller, int32_t frame);
/// Move to a time, rounded to the nearest frame.
agi_status agi_video_controller_jump_to_time(agi_video_controller *controller, int64_t ms);

/// Step one frame forward or back.
agi_status agi_video_controller_next_frame(agi_video_controller *controller);
agi_status agi_video_controller_prev_frame(agi_video_controller *controller);

/// The next keyframe after the current position, and the previous one.
///
/// Answers -1 when there is none in that direction, which is different from "the same frame": a
/// caller stepping through keyframes needs to know when it has reached an end.
int32_t agi_video_controller_next_keyframe(const agi_video_controller *controller);
int32_t agi_video_controller_prev_keyframe(const agi_video_controller *controller);

/// The start time of a frame, in milliseconds, and the frame containing a time.
///
/// The round trip is not the identity -- several times map to one frame -- which is why both
/// directions are provided rather than one being derived from the other by the caller.
int64_t agi_video_controller_frame_start_ms(const agi_video_controller *controller, int32_t frame);
int32_t agi_video_controller_frame_at_ms(const agi_video_controller *controller, int64_t ms);

/// A timecode as "h:mm:ss.cc", which is the form Aegisub shows and writes.
///
/// Returns the number of characters written, excluding the terminator, or -1 when the buffer is
/// too small.  A negative time keeps its leading '-', because the video position is set from the
/// script's timing and a negative value there is a real state rather than an error.
int32_t agi_video_timecode(int64_t ms, char *out, int32_t capacity);

/// The size to draw a frame at, fitted inside the given box without changing the aspect ratio.
///
/// The aspect ratio comes from the video, so the caller can letterbox without repeating the
/// arithmetic -- and getting it wrong is the classic "the picture is stretched" bug.
agi_status agi_video_display_size(const agi_video *video, int32_t max_width, int32_t max_height,
                                  int32_t *out_width, int32_t *out_height);

/// The script-level video position, which Aegisub stores in the file's own properties.
///
/// Read from and written to the document rather than kept in the controller, so the position
/// travels with the script the way it does on the desktop: reopening a script resumes where it
/// was left.  -1 means the property is absent or unreadable.
int32_t agi_doc_video_position(const agi_doc *doc);
agi_status agi_doc_set_video_position(agi_doc *doc, int32_t frame);

// ---------------------------------------------------------------------------
// Spectrum
// ---------------------------------------------------------------------------
// Frequency-power data for the audio display, reproduced from Aegisub's
// `AudioSpectrumRenderer`.  Only the derivation is here: upstream draws into a `wxBitmap`, and
// that half is not ported because the desktop GUI never is.  What is ported is the part that is
// easy to get subtly wrong -- which samples a column covers and how the magnitudes are scaled.
// ---------------------------------------------------------------------------

/// The magnitudes of one block of audio, lowest frequency first.
///
/// `samples` is mono and `count` long, and `count` must be a power of two: this is the FFT window,
/// so its length sets the frequency resolution.  `out` receives `count / 2` values, already
/// normalised to roughly 0..1 by the same log scaling the desktop uses.
///
/// Returns how many magnitudes were written, or -1 on a bad argument.
int32_t agi_spectrum_magnitudes(const float *samples, int32_t count, float *out, int32_t capacity);

/// The spectrum of the view's audio at a time, as `fft_size / 2` magnitudes.
///
/// `fft_size` must be a power of two and is the FFT window, so it sets the frequency resolution.
/// The window is centred on `at_ms`, so the result describes the moment rather than the moment
/// after it.
///
/// Exists so the derivation is reachable from the application, where the real audio is -- the
/// checks assert on a known frequency rather than on a picture, because a wrong transform still
/// draws something that looks like a spectrum.
///
/// Returns the number of magnitudes written, or -1 on a bad argument.
int32_t agi_wave_view_spectrum(agi_wave_view *view, int64_t at_ms, int32_t fft_size, float *out,
                               int32_t capacity);
/// How many magnitudes a derivation size produces (`1 << derivation_size`).
int32_t agi_spectrum_bin_count(int32_t derivation_size);

/// The derivation size used when a caller has no reason to choose one.
int32_t agi_spectrum_default_derivation_size();
/// Handle a touch, in surface-local pixels.
///
/// The view owns the gesture arithmetic (pan, pinch, tap-to-seek) because it owns the
/// coordinate transform.  `action` is 0 = down, 1 = move, 2 = up, 3 = cancel.
///
/// Returns the time in milliseconds when the gesture means "seek here", or a negative
/// value when it does not -- so a UI can tell a drag from a tap without reimplementing
/// the thresholds.
double agi_wave_view_touch(agi_wave_view *view, int32_t action, double x_px, double y_px,
                           int32_t pointer_count);

// ---------------------------------------------------------------------------
// Audio timing controller
// ---------------------------------------------------------------------------
// The timing controller is the object that decides *what* a timing action changes:
// which line is active, where its start and end markers sit, how dragging one marker
// affects the syllables after it, and what the whole thing looks like as coloured
// ranges.  It is Aegisub's own implementation (src/audio_timing_dialogue.cpp), not a
// reimplementation -- the port only replaces the input model.
//
// ## Why the input model is different from the desktop
//
// Upstream's interface is written for a mouse:
//
//     OnLeftClick(ms, ctrl_down, alt_down, sensitivity, snap_range)
//     OnRightClick(ms, ctrl_down, sensitivity, snap_range)
//     IsNearbyMarker(ms, sensitivity, alt_down)
//     OnMarkerDrag(markers, new_position, snap_range)
//
// Three modifier keys, a "sensitivity" in milliseconds that only makes sense for a
// hover cursor, and a right button.  A touchscreen has none of those: there is no
// hover at all, so hit-testing has to happen when the finger lands rather than before
// it, and there is no way to express "hold alt while dragging".
//
// The port therefore exposes *gestures* (tap, long press, drag) and does the
// hit-testing itself, with the tolerance as a parameter the UI supplies from its own
// scale.  See the comment on agi_timing_grab() for the mapping.
// ---------------------------------------------------------------------------

/// An open timing controller over a document.
typedef struct agi_timing agi_timing;

/// Which marker a gesture grabbed.
///
/// The desktop returns a raw `std::vector<AudioMarker*>`; that is not expressible
/// across a C ABI, and it is also more than the UI needs.  What a touch UI must know is
/// which end of which line is being moved, so that it can draw a handle there.
///
/// The kinds are those this API can actually determine.  Markers belonging to selected
/// or inactive lines are draggable -- a grab collects every marker at the touched
/// position, exactly as upstream's OnLeftClick does -- but the controllers do not
/// expose which line a marker belongs to, so the UI is not told; it colours the handle
/// from the range queries instead of from the kind.
typedef enum agi_timing_handle_kind {
	/// Nothing was grabbed; the gesture missed every marker.
	AGI_HANDLE_NONE = 0,
	/// The start marker of the active line.
	AGI_HANDLE_ACTIVE_START,
	/// The end marker of the active line.
	AGI_HANDLE_ACTIVE_END,
	/// Some other line's marker, at a position that is not the active line's boundary.
	///
	/// The grabbed set may still include the active line's own marker; this kind only
	/// means the touched position was not one of its two boundaries.
	AGI_HANDLE_OTHER,
} agi_timing_handle_kind;

/// A line whose marker a gesture grabbed.
typedef struct agi_timing_handle {
	agi_timing_handle_kind kind;
	/// Index of the active line in the document, or -1 when there is none.
	///
	/// Always the *active* line's index, never the grabbed marker's: see the note on
	/// agi_timing_handle_kind for why the grabbed marker's owner is not reported.
	int32_t line_index;
	/// The marker's current position in milliseconds.
	int64_t position_ms;
} agi_timing_handle;

/// A range of time in milliseconds.  Half-open: [begin, end).
typedef struct agi_time_range {
	int64_t begin_ms;
	int64_t end_ms;
} agi_time_range;

/// One coloured span of the audio display.
///
/// `style` is an `agi_audio_style` value (see the enum below); the UI maps it to a
/// colour.  Spans are returned in priority order -- later entries should be drawn on
/// top -- because that is the order upstream produces them in and reordering them
/// would change which highlight wins where they overlap.
typedef struct agi_timing_span {
	int64_t begin_ms;
	int64_t end_ms;
	int32_t style;
} agi_timing_span;

/// Rendering styles, ordered by priority (highest last), matching upstream's
/// AudioRenderingStyle.
typedef enum agi_audio_style {
	AGI_AUDIO_STYLE_NORMAL = 0,
	AGI_AUDIO_STYLE_INACTIVE = 1,
	AGI_AUDIO_STYLE_SELECTED = 2,
	AGI_AUDIO_STYLE_PRIMARY = 3,
} agi_audio_style;

/// Create a timing controller for `doc`, in dialogue (line-timing) mode.
///
/// The document gains a companion context on first use (see agi_internal.h), because
/// the timing controllers reach through a context for the file, the selection and the
/// audio controller.  That is an internal detail; a document that is only edited never
/// builds one.
///
/// An audio source is *not* required: markers, ranges and style spans all work without
/// one, which is what makes the controller testable on a machine with no audio
/// hardware.  Playback through the controller is a no-op until audio is set.
///
/// Returns nullptr on failure; agi_last_error() explains why.
agi_timing *agi_timing_create(agi_doc *doc);

/// Create a karaoke timing controller, which times syllables rather than whole lines.
///
/// Fails if the active line has no karaoke syllables, because there is nothing to
/// time.  `doc` must already have an active line selected.
agi_timing *agi_timing_create_karaoke(agi_doc *doc);

/// Destroy a timing controller.
void agi_timing_destroy(agi_timing *timing);

/// Give the controller an audio source to play from.
///
/// Borrowed, not owned: the caller keeps the agi_audio alive for as long as the
/// controller may play.  Passing nullptr detaches it.
agi_status agi_timing_set_audio(agi_timing *timing, agi_audio *audio);

// --- queries ---------------------------------------------------------------
/// The time range the user most likely wants to see, in milliseconds.
agi_status agi_timing_ideal_range(const agi_timing *timing, agi_time_range *out);
/// The range that should play when the user hits play.
agi_status agi_timing_primary_range(const agi_timing *timing, agi_time_range *out);
/// The active line's range, including any pending uncommitted edits.
agi_status agi_timing_active_range(const agi_timing *timing, agi_time_range *out);

/// A warning to show in the audio display, or an empty string when there is none.
///
/// Returns a borrowed pointer valid until the next call on this controller; it is the
/// controller's own storage, so the caller must not free it.
const char *agi_timing_warning(const agi_timing *timing);

/// Coloured spans for a time range.
///
/// Fills `out` with up to `capacity` spans and returns how many were written.  When
/// the return value equals `capacity` there may be more, so call again with a larger
/// buffer; when it is less, all of them were written.
int32_t agi_timing_style_spans(const agi_timing *timing, int64_t begin_ms, int64_t end_ms,
                               agi_timing_span *out, int32_t capacity);

// --- navigation and edits --------------------------------------------------
/// Commit pending edits to the document.
agi_status agi_timing_commit(agi_timing *timing);
/// Throw away pending edits, returning to the last committed state.
agi_status agi_timing_revert(agi_timing *timing);
/// Select a line by index and make it active.
agi_status agi_timing_select_line(agi_timing *timing, int32_t line_index);
/// The index of the active line, or -1 when there is none.
int32_t agi_timing_active_line(const agi_timing *timing);

/// Move to the next timing unit.  `mode` is 0 for the next line, 1 for the next line
/// with default timing; both are the same thing in the port because creating lines
/// from the timing UI is not implemented (see docs/STATUS.md).
agi_status agi_timing_next(agi_timing *timing, int32_t mode);
/// Move to the previous timing unit.
agi_status agi_timing_prev(agi_timing *timing);

/// Shift the active line's start earlier by adding lead-in time.
///
/// Takes no amount: upstream's `AddLeadIn()` derives the nudge from the display's own scale,
/// because "one nudge" is a visual distance rather than a fixed number of milliseconds.  An
/// earlier version of this header declared an `int64_t ms` parameter for it, which was never
/// implemented and could not have been honoured -- the controller has nowhere to put it.
agi_status agi_timing_add_lead_in(agi_timing *timing);
/// Shift the active line's end later by adding lead-out time.
agi_status agi_timing_add_lead_out(agi_timing *timing);

/// Change the active line's duration.
///
/// `shift_following` moves every later line by the same amount, keeping their gaps -- which
/// is what a user means when they stretch one line and expect the rest to stay aligned to the
/// audio.
///
/// The size of the change is the controller's decision, for the same reason as the lead-in
/// and lead-out above.
agi_status agi_timing_modify_length(agi_timing *timing, int32_t shift_following);
/// Move the active line's start, keeping its end fixed.
agi_status agi_timing_modify_start(agi_timing *timing);

// --- touch interaction -----------------------------------------------------
/// Hit-test for a draggable marker near `ms`, and grab it if there is one.
///
/// This replaces the desktop's "hover, then press" pair.  On a touchscreen there is no
/// hover, so the hit test happens when the finger lands:
///
///   * `tolerance_ms` is how close the touch has to be, converted from a pixel
///     distance by the caller (the display knows its scale, this layer does not).
///   * `prefer_end` breaks ties between a start and an end marker at the same
///     position.  With a finger there is no way to say "the other one", so the UI
///     decides once, from where on the marker's height the touch landed.
///
/// Returns the handle that was grabbed, or AGI_HANDLE_NONE when nothing was close
/// enough.  `*out` is always written.
agi_status agi_timing_grab(agi_timing *timing, int64_t ms, int64_t tolerance_ms,
                           int32_t prefer_end, agi_timing_handle *out);

/// Drag the marker previously returned by agi_timing_grab() to `ms`.
///
/// `snap_ms` is the maximum distance over which the marker snaps to another marker;
/// pass 0 to disable snapping.  Snapping exists because a touchscreen cannot land on
/// an exact millisecond, and lining two lines up by eye is the common case.
agi_status agi_timing_drag_to(agi_timing *timing, const agi_timing_handle *handle,
                              int64_t ms, int64_t snap_ms);

/// Play the primary range through the controller's audio source.
///
/// A no-op that reports AGI_OK when no audio is attached: the timing UI is usable
/// without audio, and "nothing to play" is not an error.
agi_status agi_timing_play_primary(agi_timing *timing);

/// Result of a search or replace sweep.
typedef struct agi_replace_report {
    /// Number of lines whose text changed (or would change, with dry_run).
    int32_t lines_changed;
    /// Total number of individual replacements performed.
    int32_t replacements;
    /// Sum of the caret advance at the end of each replacement: the input to
    /// Aegisub's "+1 character after replacement" caret rule.  ArkTS decides where
    /// the caret lands, because that is a UI policy.
    int32_t caret_advance;
} agi_replace_report;

/// Errors as *data* rather than a dialog: the ArkTS side decides how to present
/// a malformed script, which is why the core never opens a window.
typedef struct agi_load_report {
    /// Number of lines that looked like dialogue entries but failed to parse.
    int32_t malformed_lines;
    /// Number of lines preserved verbatim because their section is unknown.
    int32_t unknown_sections;
    /// Detected source encoding name ("" when the input was already UTF-8).
    const char *source_encoding;
} agi_load_report;

// ---------------------------------------------------------------------------
// Diagnostics
// ---------------------------------------------------------------------------
/// Human readable description of the last failure on this thread, or "" if the
/// last call succeeded.  The pointer stays valid until the next call on the
/// same thread.
const char *agi_last_error(void);
/// Library version, e.g. "3.5.0-ohos.1".
const char *agi_version(void);

// ---------------------------------------------------------------------------
// Document lifetime
// ---------------------------------------------------------------------------
/// Create an empty document containing Aegisub's default style and script info.
agi_doc *agi_doc_new(void);
/// Deep-copy a document (used by the ArkTS undo stack).
agi_doc *agi_doc_clone(const agi_doc *doc);
void agi_doc_free(agi_doc *doc);

// ---------------------------------------------------------------------------
// Load / save
// ---------------------------------------------------------------------------
/// Parse `text` (UTF-8, length in bytes) into a fresh document.
/// @param hint_filename Optional original filename; only its extension is used
///                      to pick the reader.  Pass NULL to auto-detect.
agi_doc *agi_doc_load(const char *text, size_t len, const char *hint_filename);

/// Load a document from disk.  Encoding detection and decoding are performed
/// by libaegisub's charset layer (ICU on OHOS), so non-UTF-8 scripts work.
agi_doc *agi_doc_load_file(const char *utf8_path);

/// Serialize the document to disk, choosing the writer from the extension.
agi_status agi_doc_save_file(const agi_doc *doc, const char *utf8_path);

/// Serialize the document to a UTF-8 string.  The result must be released with
/// agi_string_free().  `filename_hint` selects the writer, as above.
char *agi_doc_serialize(const agi_doc *doc, const char *filename_hint);

// ---------------------------------------------------------------------------
// Script info
// ---------------------------------------------------------------------------
/// Number of `[Script Info]` entries.
int32_t agi_doc_info_count(const agi_doc *doc);
/// Fill `out` with at most `max` entries; returns the number written.
int32_t agi_doc_info_list(const agi_doc *doc, agi_info *out, int32_t max);/// Value of a script info key, or NULL when absent (borrowed).
const char *agi_doc_info_get(const agi_doc *doc, const char *key);
agi_status agi_doc_info_set(agi_doc *doc, const char *key, const char *value);
/// Remove one `[Script Info]` entry.  Removing an absent key succeeds and changes nothing.
///
/// Separate from "set it to empty", because the two differ in the file: an empty `Title` is a blank
/// title, no `Title` line at all is absent.
agi_status agi_doc_info_remove(agi_doc *doc, const char *key);

// Attachments

/// Number of embedded fonts and graphics.
int32_t agi_doc_attachment_count(const agi_doc *doc);

/// Fill `out` with up to `max` attachments, returning how many were written.
int32_t agi_doc_attachment_list(const agi_doc *doc, agi_attachment *out, int32_t max);

/// Raw uuencoded entry data for attachment `index`, or NULL when the index is out of range.
const char *agi_doc_attachment_data(const agi_doc *doc, int32_t index);

/// Embed the file at `path`.  The group -- font or graphic -- is chosen from the extension, as upstream
/// does.  Fails when the file cannot be read.
agi_status agi_doc_attachment_insert(agi_doc *doc, const char *path);

/// Remove attachment `index`.
agi_status agi_doc_attachment_remove(agi_doc *doc, int32_t index);

/// Write attachment `index` to `path`, decoding it.
agi_status agi_doc_attachment_extract(const agi_doc *doc, int32_t index, const char *path);

/// Script resolution from `PlayResX`/`PlayResY` (0/0 when unset).
void agi_doc_resolution(const agi_doc *doc, int32_t *width, int32_t *height);
/// `ScriptType` as reported by the file ("v4.00+", "v4.00", ...).
const char *agi_doc_script_type(const agi_doc *doc);

// ---------------------------------------------------------------------------
// Styles
// ---------------------------------------------------------------------------
int32_t agi_doc_style_count(const agi_doc *doc);
/// Fill `out` with at most `max` styles; returns the number written.
/// Strings in the result are borrowed from the document.
int32_t agi_doc_style_list(const agi_doc *doc, agi_style *out, int32_t max);
/// Name of the nth style, or NULL when out of range (borrowed).
const char *agi_doc_style_name(const agi_doc *doc, int32_t index);
/// Index of a style by name, or -1.
int32_t agi_doc_style_find(const agi_doc *doc, const char *name);

/// The script's `Audio File` property, or nullptr when it has none.
///
/// Case-insensitive on the key, because the name is hand-written in a script file: Aegisub
/// writes `Audio File`, but files edited elsewhere carry `Audio file`, and rejecting those
/// would silently lose the association between a script and its audio.
const char *agi_doc_audio_file(const agi_doc *doc);

/// Candidate absolute paths for the script's `Audio File`, in the order to try them.
///
/// The property is nearly always a bare name or a path relative to the script -- that is what
/// Aegisub writes -- and the sandbox has no working directory to resolve against, so the
/// script's own directory is the only sensible anchor.  A URL (a subtitle database field)
/// yields no candidates, because it is not a path and cannot be opened with file IO.
///
/// Returned as a list rather than one path because "relative to what" has more than one
/// plausible answer, and trying them in order is cheaper than guessing wrong.  The strings
/// are owned by the document and are valid until it is modified.
int32_t agi_doc_audio_candidates(const agi_doc *doc, const char **out, int32_t max);

/// How many candidates `agi_doc_audio_candidates` would produce.
int32_t agi_doc_audio_candidate_count(const agi_doc *doc);

/// Read one whole style.
///
/// This is the read half of the style editor: `agi_doc_style_list` fills an array
/// but there was no way to fetch a single style, so an editor would have had to
/// read the entire list to change one entry.  String members point into the
/// document and are only valid until the document is next modified.
agi_status agi_doc_style_get(const agi_doc *doc, int32_t index, agi_style *out);

/// Add a style with the given name, copying every other field from the style at
/// `copy_from` (or from Aegisub's default style when `copy_from` is negative).
/// Returns the new style's index, or -1 on failure (duplicate name, bad index).
int32_t agi_doc_style_add(agi_doc *doc, const char *name, int32_t copy_from);

/// Apply `style` to the style at `index`.
///
/// When `style->name` differs from the current name, every dialogue line that
/// referenced the old name is re-pointed at the new one -- otherwise renaming a
/// style would silently orphan its lines.  A rename that collides with another
/// style is rejected.
agi_status agi_doc_style_update(agi_doc *doc, int32_t index, const agi_style *style);

/// Remove the style at `index`.  Refused when it is the only style, since a
/// script cannot be valid without one.  Returns the number of dialogue lines
/// whose style became "Default" as a result.
int32_t agi_doc_style_remove(agi_doc *doc, int32_t index);
/// Move a style to a new position, so the style list can be reordered.  Returns
/// its new index, or -1.
int32_t agi_doc_style_move(agi_doc *doc, int32_t index, int32_t target_index);

// ---------------------------------------------------------------------------
// Dialogue lines
// ---------------------------------------------------------------------------
int32_t agi_doc_line_count(const agi_doc *doc);
/// Allocate an array of `agi_doc_line_count()` entries describing every line.
/// Release with agi_doc_free_lines().  Only valid until the document changes.
agi_line *agi_doc_line_list(const agi_doc *doc);
/// Release an array returned by agi_doc_line_list().
void agi_doc_free_lines(agi_line *lines);
/// Copy one line's fields into `out`.  Returns AGI_OK or AGI_ERR_INVALID_ARG.
agi_status agi_doc_line_get(const agi_doc *doc, int32_t index, agi_line *out);
/// Borrowed raw text of one line (valid until the line is edited).
const char *agi_doc_line_text(const agi_doc *doc, int32_t index);

/// @name Line editing
/// All edit operations mark the document dirty and return AGI_OK on success.
/// Indexes are positions in the current line order (0-based).
///@{
agi_status agi_doc_line_set_text(agi_doc *doc, int32_t index, const char *utf8_text);
agi_status agi_doc_line_set_times(agi_doc *doc, int32_t index, int64_t start_ms, int64_t end_ms);
agi_status agi_doc_line_set_style(agi_doc *doc, int32_t index, const char *style_name);
agi_status agi_doc_line_set_actor(agi_doc *doc, int32_t index, const char *actor);
agi_status agi_doc_line_set_effect(agi_doc *doc, int32_t index, const char *effect);
agi_status agi_doc_line_set_comment(agi_doc *doc, int32_t index, int32_t is_comment);
agi_status agi_doc_line_set_layer(agi_doc *doc, int32_t index, int32_t layer);
agi_status agi_doc_line_set_margins(agi_doc *doc, int32_t index, int32_t l, int32_t r, int32_t v);
/// Insert a blank line at `index` (clamped to the end) and return its index.
int32_t agi_doc_line_insert(agi_doc *doc, int32_t index);
/// Remove the line at `index`.
agi_status agi_doc_line_remove(agi_doc *doc, int32_t index);
/// Remove every line whose text matches after tag stripping ("" = empty lines).
int32_t agi_doc_line_remove_text(agi_doc *doc, const char *utf8_text);
/// Remove several lines by id.  Ids that are not present are ignored, which makes
/// this safe to drive straight from a UI selection that may be stale.  Returns
/// the number of lines removed.
int32_t agi_doc_line_remove_ids(agi_doc *doc, const int32_t *ids, int32_t count);
/// Move the line identified by `line_id` so that it sits at `target_index`.
/// Returns the line's new index, or -1 when the id is unknown.
int32_t agi_doc_line_move(agi_doc *doc, int32_t line_id, int32_t target_index);
///@}

/// @name Clipboard
/// The core produces and consumes clipboard blocks; ArkTS owns the actual system
/// clipboard.
///@{
/// Copy the lines named by `ids` into a newly allocated block.
/// Release it with agi_clip_free().  Returns nullptr on failure (see
/// agi_last_error()).
agi_clip *agi_doc_line_copy(agi_doc *doc, const int32_t *ids, int32_t count);
/// Insert `clip` before `index`, preserving each entry's relative timing offset
/// from the clip's first line, and return the number of lines inserted.
int32_t agi_doc_line_paste(agi_doc *doc, int32_t index, const agi_clip *clip);
void agi_clip_free(agi_clip *clip);
///@}

/// @name Find and replace
/// The matching rules are Aegisub's search-replace dialog semantics: a plain
/// substring match or a regular expression, optionally case insensitive, applied
/// to the raw text field.
///@{
/// Count matches without modifying anything.  Pass `dry_run` through
/// agi_doc_replace for the same effect.
agi_status agi_doc_find(agi_doc *doc, const char *needle, const char *replacement,
                        int32_t use_regex, int32_t case_sensitive, int32_t in_comment,
                        agi_replace_report *report);
/// Replace every match.  With `dry_run` non-zero nothing is modified and
/// `report` describes what *would* change.
agi_status agi_doc_replace(agi_doc *doc, const char *needle, const char *replacement,
                           int32_t use_regex, int32_t case_sensitive, int32_t in_comment,
                           int32_t dry_run, agi_replace_report *report);
///@}

/// @name Bulk operations (Aegisub's "Timing" post-processing menu)
///@{
/// Shift every line's times by `ms` (may be negative).
agi_status agi_doc_shift_times(agi_doc *doc, int64_t ms);
/// Scale line times around the first line's start time by `factor`.
agi_status agi_doc_scale_times(agi_doc *doc, double factor);
/// Sort lines by start time.
agi_status agi_doc_sort(agi_doc *doc);
/// Strip all override tags from every line's text.
agi_status agi_doc_strip_tags(agi_doc *doc);
/// Remove commented and empty lines.
agi_status agi_doc_strip_comments(agi_doc *doc);
/// Merge consecutive lines with identical text and style.
agi_status agi_doc_merge_identical(agi_doc *doc);
/// Split/merge overlapping lines so that no two lines overlap in time.
agi_status agi_doc_recombine_overlaps(agi_doc *doc);
///@}

// ---------------------------------------------------------------------------
// Analysis
// ---------------------------------------------------------------------------
/// Character count of the document, using Aegisub's own counting rules
/// (whitespace and override tags excluded, CJK counted per character).
int32_t agi_doc_character_count(const agi_doc *doc);
/// Number of characters in one line.
int32_t agi_doc_line_character_count(const agi_doc *doc, int32_t index);
/// True when the document has unsaved modifications.
int32_t agi_doc_is_modified(const agi_doc *doc);
/// Clear the modified flag (called after a successful save).
void agi_doc_mark_saved(agi_doc *doc);

// ---------------------------------------------------------------------------
// Memory helpers
// ---------------------------------------------------------------------------
void agi_string_free(char *s);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AGI_NAPI_C_API_H
