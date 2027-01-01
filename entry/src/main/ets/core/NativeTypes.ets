/**
 * Aegisub on OHOS -- type declarations for the native subtitle core.
 *
 * These mirror native/api/agi_core_c_api.h exactly.  The header is the source
 * of truth for the C ABI; this file is the source of truth for ArkTS.
 */

/** Result envelope returned by every mutating native call. */
export interface NativeStatus {
  ok: boolean;
  /** agi_status value from agi_core_c_api.h; 0 means success. */
  code: number;
  /** Human readable failure description, empty on success. */
  error: string;
}

/** A single dialogue line. */
export interface NativeLine {
  /** Stable identifier, preserved across edits. */
  id: number;
  comment: boolean;
  layer: number;
  marginL: number;
  marginR: number;
  marginV: number;
  /** Start time in milliseconds. */
  start: number;
  /** End time in milliseconds. */
  end: number;
  style: string;
  actor: string;
  effect: string;
  /** Raw text field, including override blocks. */
  text: string;
}

/**
 * A line's contents as they were before an edit.
 *
 * The kernel records this at the moment a setter runs, because that is the only point at which the
 * old value exists.  `null` from `changePriors()` means there was **nothing** there before -- an
 * insertion -- which is a different inverse from restoring an empty line.
 */
export interface NativeLineState {
  comment: number;
  layer: number;
  marginL: number;
  marginR: number;
  marginV: number;
  start: number;
  end: number;
  style: string;
  actor: string;
  effect: string;
  text: string;
}

/** A style definition. */
export interface NativeStyle {
  name: string;
  font: string;
  fontsize: number;
  /** ASS colours packed as 0xAABBGGRR. */
  primary: number;
  secondary: number;
  outline: number;
  shadow: number;
  bold: boolean;
  italic: boolean;
  underline: boolean;
  strikeout: boolean;
  scalex: number;
  scaley: number;
  spacing: number;
  angle: number;
  borderstyle: number;
  outlineWidth: number;
  shadowWidth: number;
  alignment: number;
  marginL: number;
  marginR: number;
  marginV: number;
  encoding: number;
}

/** A `[Script Info]` entry. */
export interface NativeInfo {
  key: string;
  value: string;
}

/**
 * A font or graphic embedded in the script.
 *
 * `name` is the file name with the SSA font mangling removed, so it reads the way the user named the
 * file.  `entrySize` is the size of the stored uuencoded entry, not of the original file -- the two
 * differ by about a third, and the stored size is what the script's own size is made of.
 */
export interface NativeAttachment {
  name: string;
  entrySize: number;
  isFont: boolean;
}

/**
 * One line's worth of clipboard data.
 *
 * Field names mirror agi_clip_entry in agi_core_c_api.h.  The desktop
 * application puts a block of lines on the clipboard as both formatted text and
 * this full field set, so that pasting back into a script keeps style, timing,
 * actor, margins and comment flag.
 */
export interface NativeClipEntry {
  sourceId: number;
  comment: boolean;
  layer: number;
  marginL: number;
  marginR: number;
  marginV: number;
  start: number;
  end: number;
  style: string;
  actor: string;
  effect: string;
  text: string;
}

/** Outcome of a find or replace sweep. */
export interface NativeReplaceReport {
  /** Lines whose text changed (or would change, with a dry run). */
  linesChanged: number;
  /** Individual replacements performed. */
  replacements: number;
  /**
   * Sum of the caret advance at each replacement.  Aegisub's search-replace rule
   * is "the caret lands one character after the replacement, counting only
   * replaced text", so the UI adds this to the caret position.
   */
  caretAdvance: number;
}

/** Options controlling find/replace matching. */
export interface NativeSearchOptions {
  /** Treat the needle as a Boost/PCRE-style regular expression. */
  useRegex?: boolean;
  /** When false, matching ignores case. Defaults to true. */
  caseSensitive?: boolean;
  /**
   * Which lines to search: 0 = normal lines only, 1 = comments only,
   * 2 = both. Defaults to 2.
   */
  inComment?: number;
}

/** Syntax classes produced by Aegisub's dialogue lexer. */
export enum SyntaxStyle {
  NORMAL = 0,
  COMMENT = 1,
  DRAWING_CMD = 2,
  DRAWING_X = 3,
  DRAWING_Y = 4,
  DRAWING_ENDPOINT_X = 5,
  DRAWING_ENDPOINT_Y = 6,
  OVERRIDE = 7,
  PUNCTUATION = 8,
  TAG = 9,
  ERROR = 10,
  PARAMETER = 11,
  LINE_BREAK = 12,
  KARAOKE_TEMPLATE = 13,
  KARAOKE_VARIABLE = 14,
  /** Declared for completeness; never produced on OHOS (no spell-check data). */
  SPELLING = 32
}

/**
 * One run of text sharing a syntax style.
 *
 * IMPORTANT: `offset` and `length` are **byte** offsets into the UTF-8 form of the
 * text, because that is how the lexer and the core's flyweight storage work.
 * ArkTS strings are UTF-16, so a caller must convert before slicing -- see
 * AegisubCore.highlight, which does the conversion once and returns UTF-16 spans.
 */
export interface NativeToken {
  offset: number;
  length: number;
  style: number;
}

/** A styled run in UTF-16 indices, ready to be handed to an ArkUI Span. */
export interface HighlightSpan {
  /** UTF-16 offset. */
  offset: number;
  /** UTF-16 length. */
  length: number;
  style: SyntaxStyle;
}

/** Everything a list/detail screen needs in one round trip. */
export interface NativeSummary {
  lineCount: number;
  styleCount: number;
  infoCount: number;
  characterCount: number;
  resolutionWidth: number;
  resolutionHeight: number;
  scriptType: string;
  modified: boolean;
}

/** Opaque native document handle. */
export interface NativeDocument {
  // The handle carries no JS-visible state; the GC finalizer frees the C++
  // object when the last reference is dropped.
}

// ---------------------------------------------------------------------------
// Audio and playback
// ---------------------------------------------------------------------------

/**
 * Opaque handle to a decoded audio source.
 *
 * Wrapped natively with a finaliser, so dropping the last reference closes it. Call
 * `audioClose()` when the audio should be released *before* then -- a player keeps the
 * samples alive on purpose, so closing the source does not stop playback.
 */
export interface NativeAudio {
}

/** Opaque handle to a playback stream. */
export interface NativeAudioPlayer {
}

/** What a decoded source is, and how long. */
export interface NativeAudioInfo {
  sampleRate: number;
  /** Samples per channel; the source is normalised to mono, so this is the total. */
  numSamples: number;
  durationMs: number;
  /** Which decoder produced it: "wav" or "ohos-avcodec". */
  format: string;
}

/**
 * Waveform summary for a display.
 *
 * Both arrays hold `2 * columns` values, (min, max) per column, as a fraction of full
 * scale in [-1, 1]. They are `Float32Array` rather than number[] so a display can read
 * them per frame without allocating.
 */
export interface NativeWaveform {
  peaks: Float32Array;
  averages: Float32Array;
}

/**
 * One bounded step of a long-video waveform job.
 *
 * `peaks` holds (min, max) pairs finalised since the previous step, in column order;
 * `columns` is the total number of finalised columns, so after n steps
 * sum(peaks.length / 2) === columns.  `done` is true when the stream ended or every
 * column is full (possibly before `columns` when the audio is shorter than the video).
 * `cancelled` is true when waveCancel was observed.
 */
export interface NativeWaveStep {
  spectrum?: Uint8Array;
  done: boolean;
  cancelled: boolean;
  columns: number;
  peaks: Float32Array;
}

export interface NativeKeyStep {
  scannedMs: number;
  job: number;
  /** Sync PTS for this step only, in demux order. */
  times: Int32Array;
  /** Complete display order in ms on the final step; empty while pending or unavailable. */
  frames: Int32Array;
  /** MIME and nominal rate are for display only, never for seeking. */
  codec: string;
  fps: number;
  width: number;
  height: number;
}

/** A transport control's polled state. */
export interface NativePlayerState {
  playing: boolean;
  /** Next sample to send to the device; advances slightly ahead of what is audible. */
  position: number;
  /** End of the range being played, in samples. */
  end: number;
}

/**
 * A handle to the native waveform display.
 *
 * Opaque: the viewport, the decoded samples and the GL surface all live on the native side,
 * and this side only ever names it.  That is deliberate -- the renderer and the hit-testing
 * must agree about where a marker is, and they cannot disagree if there is only one copy of
 * the answer.
 */
export interface NativeWaveView {
}

/**
 * A subtitle line rendered to a layer the display can draw.
 *
 * `layer` is absent when there is nothing on screen at the requested timestamp, which is the common
 * case while scrubbing -- so a caller must treat a missing `layer` as "nothing to show" rather than
 * as an error.
 */
export interface SubtitleLayer {
  /** RGBA, `width` by `height`, colour in RGB and coverage in A. */
  layer?: Uint8Array;
  width: number;
  height: number;
  /**
   * libass images composited, which is **not** the glyph count: one glyph contributes separate
   * fill, outline and shadow entries.  Zero means nothing was on screen.
   */
  images: number;
  /** The family name of the font that served the line, for reporting. */
  family?: string;
  /**
   * Pixels with non-zero coverage, and their bounding box.
   *
   * Reported because a layer of the right size full of zeroes would satisfy every structural check
   * and show nothing: "there is a layer" and "there is text in it" are different claims.
   */
  covered: number;
  minX: number;
  minY: number;
  maxX: number;
  maxY: number;
}

/** A coloured span of time behind the waveform, as the timing controller reports them. */
export interface NativeWaveSpan {
  beginMs: number;
  endMs: number;
  /** 0 normal, 1 inactive, 2 selected, 3 primary; matches agi_audio_style. */
  style: number;
}

/** The viewport state, so ArkTS can size a gesture in the same space as the renderer. */
export interface NativeWaveViewport {
  startMs: number;
  msPerPixel: number;
}

/** Which end of a line a touch grabbed; matches agi_timing_handle_kind. */
export const enum HandleKind {
  None = 0,
  ActiveStart = 1,
  ActiveEnd = 2,
  Other = 3,
}

/**
 * A handle to the native timing controller.
 *
 * Opaque: the controller is upstream's own audio-timing logic, which owns the marker
 * bookkeeping, the pending-edit set and the selection coupling.  This side drives it and
 * reads ranges back; it never models any of that itself.
 */
export interface NativeTiming {
}

/** A coloured span of time, as the timing controller reports its line ranges. */
export interface NativeTimingSpan {
  beginMs: number;
  endMs: number;
  /** 0 normal, 1 inactive, 2 selected, 3 primary; matches agi_audio_style. */
  style: number;
}

/** What a touch grabbed, so a UI can draw a handle where the finger will move something. */
export interface NativeTimingHandle {
  /** 0 none, 1 active line's start, 2 active line's end, 3 something else. */
  kind: number;
  /** Index of the line the marker belongs to, or -1. */
  lineIndex: number;
  /** The marker's position in milliseconds, which is where a handle should be drawn. */
  positionMs: number;
}

/** A fitted size for drawing a video frame. */
export interface VideoSize {
  width: number;
  height: number;
}

/**
 * A handle to an open video.
 *
 * Opaque: the demuxer, the decoder and the frame cache all live on the native side, and this
 * side only ever names them.
 */
export interface NativeVideo {
}

/** A handle to a video position controller. */
export interface NativeVideoController {
}

/** The native module, as exported by libaegisub_ohos.so. */
export interface AegisubNative {  /** Core version, e.g. "3.5.0-ohos.1". */
  version(): string;

  /**
   * Why the last call that reports failure failed.
   *
   * The companion of every null or negative return in the C API.  Without it a refused open can only be
   * reported as "nothing happened" -- which is what a real device reported when a video would not open,
   * and it left no way to tell an unsupported codec from a bad descriptor.
   */
  lastError(): string;

  /** Create an empty script (Aegisub's default style, one blank line). */
  create(): NativeDocument;
  /** Deep copy, for undo. */
  clone(doc: NativeDocument): NativeDocument;

  /** Parse a script held in memory. `hint` only selects the reader. */
  load(text: string, hint?: string): NativeDocument;
  /** Parse a script from disk (with charset detection). */
  loadFile(path: string): NativeDocument;
  /** Write a script to disk, choosing the writer from the extension. */
  saveFile(doc: NativeDocument, path: string): NativeStatus;
  /** Render a script to a string. */
  serialize(doc: NativeDocument, hint?: string): string;

  /**
   * What the last edit touched, as a flat `Int32Array` of `[index, type, ...]` pairs.
   *
   * The document has always known this; before this binding there was no way to ask, so the front
   * end cloned the whole file on every edit and rebuilt every row afterwards.
   *
   * `type` carries the kernel COMMIT_* bits, so a caller can tell a text change from a time change.
   * `index` is -1 for a removal, which leaves no surviving line to name.
   */
  changes(doc: NativeDocument): Int32Array;

  /**
   * Whether the last change can be described as line indices at all.
   *
   * Must be consulted **before** acting on `changes()`: a reorder, a style edit or a bulk edit past
   * the record capacity cannot be applied incrementally, and a caller that only finds this out after
   * the fact has already refreshed the wrong rows.
   */
  changesAll(doc: NativeDocument): boolean;

  /**
   * The line each change held **before** the edit, or null for an insertion.
   *
   * This is the piece an incremental undo history needs and cannot obtain anywhere else: the old
   * value exists only inside the kernel, at the moment the setter runs.  One call for all changes,
   * because a single-line edit is the common case and a bulk edit would otherwise cost a crossing
   * per line.
   */
  changePriors(doc: NativeDocument): (NativeLineState | null)[];

  /**
   * Every COMMIT_* bit seen since the record was cleared, OR-ed together.
   *
   * Lets the front end skip fetching a derived value it would only discover had not changed.  It says
   * which **kind** of thing moved, not what it moved to, so it is only ever used to avoid work.
   */
  changeMask(doc: NativeDocument): number;

  /** Forget the record, so the next edit can be scoped to itself. */
  clearChanges(doc: NativeDocument): boolean;

  summary(doc: NativeDocument): NativeSummary;
  lines(doc: NativeDocument): NativeLine[];
  styles(doc: NativeDocument): NativeStyle[];
  info(doc: NativeDocument): NativeInfo[];

  /**
   * Set one `[Script Info]` entry, or add it when absent.
   *
   * The kernel has supported this from the start; only the binding and the screen were missing.
   */
  setInfo(doc: NativeDocument, key: string, value: string): NativeStatus;

  /**
   * Remove one `[Script Info]` entry.
   *
   * Distinct from writing an empty value, because the file distinguishes them: an empty `Title` is a
   * blank title, no `Title` line at all is absent.
   */
  removeInfo(doc: NativeDocument, key: string): NativeStatus;

  /** The fonts and graphics embedded in the script. */
  attachments(doc: NativeDocument): NativeAttachment[];

  /**
   * Embed the file at `path`.
   *
   * The group -- font or graphic -- comes from the extension, as upstream decides it, so the caller does
   * not choose.  A failure is normal rather than exceptional: the user can pick a file that has moved.
   */
  attachmentInsert(doc: NativeDocument, path: string): NativeStatus;

  /** Remove the attachment at `index`. */
  attachmentRemove(doc: NativeDocument, index: number): NativeStatus;

  /** Write the attachment at `index` to `path`, decoded. */
  attachmentExtract(doc: NativeDocument, index: number, path: string): NativeStatus;

  /**
   * The script's `Audio File` value, or "" when it has none.
   *
   * Read from the typed project properties, not by scanning `info()`: the parser routes
   * `Audio File` out of the `[Script Info]` list, so a scan finds nothing, always.
   */
  audioFilePath(doc: NativeDocument): string;

  /**
   * Absolute paths to try for that value, in order, computed by the core.
   *
   * A bare name resolves against the script's own directory; a relative subdirectory is kept;
   * a URL yields nothing.  All of those decisions fail silently when wrong, which is why they
   * live where they can be tested without an app.
   */
  audioCandidates(doc: NativeDocument): string[];

  // -------------------------------------------------------------------------
  // Audio timing controller
  // -------------------------------------------------------------------------
  // Upstream's timing logic, driving the same document.  The device-side checks in
  // probe/timing_checks.cpp exercise all of this; what these bindings add is only a way for
  // ArkTS to reach it.

  /** Create a dialogue timing controller over `doc`. */
  timingCreate(doc: NativeDocument): NativeTiming;
  /** Create a karaoke timing controller; requires an active line. */
  timingCreateKaraoke(doc: NativeDocument): NativeTiming;
  /** Release a controller. */
  timingDestroy(timing: NativeTiming): void;

  /** Point the controller at a different audio source (or null). */
  timingSetAudio(timing: NativeTiming, audio?: NativeAudio): boolean;

  /** Coloured spans for a time range, as the controller reports them. */
  timingStyleSpans(timing: NativeTiming, beginMs: number, endMs: number): NativeTimingSpan[];

  /** The active line's start and end, as {beginMs, endMs}. */
  timingActiveRange(timing: NativeTiming): NativeTimingSpan;

  /** Select a line by index and make it active. */
  timingSelectLine(timing: NativeTiming, lineIndex: number): boolean;
  /** The index of the active line, or -1. */
  timingActiveLine(timing: NativeTiming): number;

  /** Move to the next timing unit; `mode` 0 is the next line. */
  timingNext(timing: NativeTiming, mode: number): boolean;
  /** Move to the previous timing unit. */
  timingPrev(timing: NativeTiming): boolean;

  /** Apply pending edits to the document. */
  timingCommit(timing: NativeTiming): boolean;
  /** Discard pending edits, returning to the last committed state. */
  timingRevert(timing: NativeTiming): boolean;

  /**
   * Hit-test a touch and remember what it grabbed.
   *
   * `preferEnd` breaks a tie when both markers are within tolerance; the caller knows which
   * handle the user was aiming at because it drew them.
   */
  timingGrab(timing: NativeTiming, ms: number, toleranceMs: number,
             preferEnd: boolean): NativeTimingHandle;

  /**
   * Move the grabbed marker to `ms`.
   *
   * A drag from a marker is a deliberate retiming, so this applies immediately rather than
   * waiting for a commit -- the caller commits when the gesture ends.
   */
  timingDragTo(timing: NativeTiming, handle: NativeTimingHandle, ms: number,
               snapMs: number): boolean;

  /**
   * Shift the active line's start earlier by adding lead-in time.
   *
   * Takes no amount: the controller derives the nudge from the display's own scale, because
   * "one nudge" is a visual distance rather than a fixed number of milliseconds.
   */
  timingAddLeadIn(timing: NativeTiming): boolean;
  /** Shift the active line's end later by adding lead-out time. */
  timingAddLeadOut(timing: NativeTiming): boolean;
  /** Move the active line's start, keeping its end fixed. */
  timingModifyStart(timing: NativeTiming): boolean;
  /**
   * Change the active line's duration.
   *
   * `shiftFollowing` moves every later line by the same amount, keeping their gaps -- which
   * is what a user means when they stretch one line and expect the rest to stay aligned.
   */
  timingModifyLength(timing: NativeTiming, shiftFollowing: boolean): boolean;

  setLineText(doc: NativeDocument, index: number, text: string): NativeStatus;
  setLineTimes(doc: NativeDocument, index: number, startMs: number, endMs: number): NativeStatus;
  setLineStyle(doc: NativeDocument, index: number, style: string): NativeStatus;
  setLineComment(doc: NativeDocument, index: number, comment: number): NativeStatus;
  /**
   * The four fields that had no setter until the undo history needed to restore a whole line.
   *
   * Their absence meant a user could not edit an actor, an effect, a layer or a margin at all: the
   * kernel supported all four from the start, so the feature was silently missing rather than
   * visibly broken.
   */
  setLineActor(doc: NativeDocument, index: number, actor: string): NativeStatus;
  setLineEffect(doc: NativeDocument, index: number, effect: string): NativeStatus;
  setLineLayer(doc: NativeDocument, index: number, layer: number): NativeStatus;
  setLineMargins(doc: NativeDocument, index: number, l: number, r: number, v: number): NativeStatus;
  /**
   * One line, or null when the index is out of range.
   *
   * Kept beside `lines()` because the difference is the whole point: `lines()` builds an object per
   * line, which is right for the list and wrong for an edit, where the inverse needs one line and
   * reading the document to get it makes every edit O(document).
   */
  /** How many lines, without building an object per line. */
  lineCount(doc: NativeDocument): number;
  lineAt(doc: NativeDocument, index: number): NativeLine | null;
  insertLine(doc: NativeDocument, index: number): number;
  removeLine(doc: NativeDocument, index: number): NativeStatus;
  removeLinesWithText(doc: NativeDocument, text: string): number;

  shiftTimes(doc: NativeDocument, ms: number): NativeStatus;
  scaleTimes(doc: NativeDocument, factor: number): NativeStatus;
  sortLines(doc: NativeDocument): NativeStatus;
  stripTags(doc: NativeDocument): NativeStatus;
  stripComments(doc: NativeDocument): NativeStatus;
  mergeIdentical(doc: NativeDocument): NativeStatus;
  recombineOverlaps(doc: NativeDocument): NativeStatus;

  // --- selection and multi-line editing -------------------------------------
  /**
   * Remove several lines by id.  Unknown ids are ignored, so a stale selection is
   * safe to pass.  Returns how many lines were removed.
   */
  removeLines(doc: NativeDocument, ids: number[]): number;
  /** Move a line so it sits at `targetIndex`; returns its new index or -1. */
  moveLine(doc: NativeDocument, lineId: number, targetIndex: number): number;

  // --- clipboard ------------------------------------------------------------
  /** Read lines into a clipboard block, in document order. */
  copyLines(doc: NativeDocument, ids: number[]): NativeClipEntry[];
  /** Insert a clipboard block before `index`; returns how many lines were added. */
  pasteLines(doc: NativeDocument, index: number, entries: NativeClipEntry[]): number;

  // --- find and replace -----------------------------------------------------
  /** Count matches without changing anything. */
  find(doc: NativeDocument, needle: string, replacement: string,
       useRegex?: number, caseSensitive?: number, inComment?: number): NativeReplaceReport;
  /** Replace every match; `dryRun` non-zero reports without modifying. */
  replace(doc: NativeDocument, needle: string, replacement: string,
          useRegex?: number, caseSensitive?: number, inComment?: number,
          dryRun?: number): NativeReplaceReport;

  // --- styles ---------------------------------------------------------------
  /** Read one style, or null when the index is out of range. */
  getStyle(doc: NativeDocument, index: number): NativeStyle | null;
  /** Add a style, copying the other fields from `copyFrom` (-1 = Aegisub default). */
  addStyle(doc: NativeDocument, name: string, copyFrom?: number): number;
  /** Apply a whole style. Renaming re-points every line that used the old name. */
  updateStyle(doc: NativeDocument, index: number, style: NativeStyle): NativeStatus;
  /** Remove a style; returns how many lines fell back to the first remaining style. */
  removeStyle(doc: NativeDocument, index: number): number;
  /** Reorder styles; returns the new index. */
  moveStyle(doc: NativeDocument, index: number, targetIndex: number): number;

  // --- syntax highlighting --------------------------------------------------
  /**
   * Classify `text` as the body of a dialogue line.
   *
   * Not tied to a document: the lexer is a pure function of the text, so a line
   * that is not in the document yet can be highlighted too.
   */
  highlight(text: string, karaokeTemplater?: number): NativeToken[];

  // --- platform audio self-test --------------------------------------------
  /**
   * Encode a known tone to AAC with the platform encoder, decode it back through
   * the platform decoder, and report what happened.
   *
   * Only meaningful inside the application: the OHOS media stack depends on the
   * ArkTS runtime, so this is the one place the compressed-audio path can be
   * exercised.  `dir` receives the temporary fixture (use the app's cache dir).
   */
  audioSelftest(dir: string): string;

  /**
   * Encode a video fixture with the platform encoder and decode it back.
   *
   * Application-only, for the same reason as the audio self-test: the media stack needs the
   * ArkTS runtime, and a shell program that links it cannot start.
   */
  videoSelftest(dir: string): string;

  /**
   * Interrogate a video from a file descriptor and return the report.
   *
   * A descriptor rather than a path because a bundled resource has no readable path: a file in
   * `resources/rawfile/` lives inside the HAP archive, and `getRawFd` is what hands over a
   * descriptor plus the offset and length that delimit it there.
   *
   * `scratchDir` is where the native side writes its capture file, which must be somewhere the
   * app can write.
   */
  videoProbe(fd: number, offset: number, size: number, scratchDir: string): string;

  /**
   * Open the video as a provider, decode frames, and check their pixels.
   *
   * Distinct from `videoProbe`, which only asks the container what it says: this is the
   * difference between "the container describes a video" and "the video produces the right
   * pixels".
   */
  videoProviderProbe(fd: number, offset: number, size: number, scratchDir: string): string;

  /**
   * How the application can reach fonts, as a report.
   *
   * Runs inside the application because the answer depends on who is asking: `hdc shell` can read
   * the system font directory and the app sandbox cannot.
   */
  fontAccessReport(scratchDir: string, bundledFont: string): string;

  // -------------------------------------------------------------------------
  // Video controller
  // -------------------------------------------------------------------------
  // A position in the video, and the arithmetic between that position and time.  Separate from
  // the provider because the provider knows how to produce a frame while this knows *which*
  // frame is wanted -- and the position arithmetic is the part that can be wrong in ways a
  // picture cannot show.

  /** Open a video from a descriptor; the offset and length delimit it inside a HAP archive. */
  videoOpen(fd: number, offset: number, size: number): NativeVideo;
  /** The video's coded width and height, in pixels. */
  videoWidth(video: NativeVideo): number;
  videoHeight(video: NativeVideo): number;
  /** Frames per second, and how long the video runs. */
  videoFps(video: NativeVideo): number;
  videoDurationMs(video: NativeVideo): number;

  /** How many frames the video decodes to. */
  videoFrameCount(video: NativeVideo): number;

  /**
   * How long building the keyframe list took, in milliseconds, or -1 if it has not been built yet.
   *
   * The list is built on first use rather than at open; this is what that build costs.
   */
  videoKeyframesBuildMs(video: NativeVideo): number;

  /** Number of keyframes.  Builds the list on first call, which is why it is not used at open. */
  videoKeyframeCount(video: NativeVideo): number;
  /**
   * The cost of the last frame request: decode passes, and frames the decoder emitted.
   *
   * Two numbers because they separate the explanations for a slow preview -- many **passes** means this
   * code decoded the same range repeatedly, many **frames** with one pass means the requested frame sits
   * far from its keyframe.  See the C API for the full note.
   */
  videoLastFramePasses(video: NativeVideo): number;
  videoLastFrameDecoded(video: NativeVideo): number;
  /** Window hits and misses: how many frame requests were served from memory, and how many decoded a block. */
  videoWindowHits(video: NativeVideo): number;
  videoWindowMisses(video: NativeVideo): number;
  /** Close an open video. */
  videoClose(video: NativeVideo): void;

  /** A position controller over an open video. */
  videoControllerCreate(video: NativeVideo): NativeVideoController;
  /** Release a controller.  Does not close the video. */
  videoControllerDestroy(controller: NativeVideoController): void;

  /** The current frame number. */
  videoFrame(controller: NativeVideoController): number;
  /** Move to a frame, clamped into the video. */
  videoJumpToFrame(controller: NativeVideoController, frame: number): boolean;
  /** Move to a time, rounded to the nearest frame. */
  videoJumpToTime(controller: NativeVideoController, ms: number): boolean;
  /** Step one frame forward or back. */
  videoNextFrame(controller: NativeVideoController): boolean;
  videoPrevFrame(controller: NativeVideoController): boolean;
  /** The next or previous keyframe, or -1 at the ends. */
  videoNextKeyframe(controller: NativeVideoController): number;
  videoPrevKeyframe(controller: NativeVideoController): number;
  /** Decode a frame as packed RGB24, ready to hand to the waveform display. */
  videoFrameRgb(video: NativeVideo, frame: number): Uint8Array;

  /** A frame's start time, and the frame containing a time. */
  videoFrameStartMs(controller: NativeVideoController, frame: number): number;
  videoFrameAtMs(controller: NativeVideoController, ms: number): number;

  /** The size to draw a frame at, fitted inside a box without changing the aspect ratio. */
  videoDisplaySize(video: NativeVideo, maxWidth: number, maxHeight: number): VideoSize;
  /** A timecode as "h:mm:ss.cc", the form Aegisub writes. */
  videoTimecode(ms: number): string;

  /** The script's stored video position, or -1 when it has none. */
  docVideoPosition(doc: NativeDocument): number;
  /** Store a video position in the script. */
  docSetVideoPosition(doc: NativeDocument, frame: number): boolean;

  // --- audio and playback ---------------------------------------------------
  /**
   * Decode an audio file.
   *
   * WAV goes through Aegisub's own reader; everything else through the platform
   * decoder. Decoding is eager, so this returns once the whole file is in memory --
   * expect it to take longer for a long file than a streaming open would.
   *
   * Throws on failure with the reason in the message.
   */
  audioOpen(path: string): NativeAudio;
  /**
   * Synchronous one-shot peaks for small clips, kept for compatibility.  Long videos
   * must use waveStart/waveStep so no single TaskPool call decodes the whole track.
   * The descriptor is borrowed and duplicated by the job.
   */
  decodePeaks(fd: number, duration: number, columns: number): Float32Array;
  /**
   * Start an incremental waveform job.  Returns a positive native job id; duration
   * and columns must satisfy the same limits as waveColumns() (max 3h + 1 min, every
   * column at most 5 ms).  Throws when the media has no decodable audio track.
   */
  waveStart(fd: number, duration: number, columns: number, audioTrack?: number, spectrum?: boolean): number;
  keyStep(job: number, fd: number, track: number): NativeKeyStep;
  keyRelease(job: number): boolean;
  /**
   * Advance the job for at most `budgetMs` (50..2000).  Returns only newly finalised
   * peaks; finished/cancelled jobs release their native peak buffer before returning.
   */
  waveStep(job: number, budgetMs: number): NativeWaveStep;
  /** Request cancellation; safe from the UI thread while a worker is inside waveStep. */
  waveCancel(job: number): void;
  waveRelease(job: number): void;
  waveChecksum(buffer: ArrayBuffer): number;
  waveOverview(input: ArrayBuffer, output: ArrayBuffer): void;

  /** Release a source. A player created from it keeps working: they share ownership. */
  audioClose(audio: NativeAudio): void;

  /** Sample rate, length and which decoder was used. */
  audioInfo(audio: NativeAudio): NativeAudioInfo;

  /**
   * Waveform summary for a display.
   *
   * `msPerColumn` is the time each column covers, which the display derives from its
   * zoom; `amplitude` scales the result (1.0 is unmodified).
   */
  audioWaveform(audio: NativeAudio, startMs: number, msPerColumn: number,
                columns: number, amplitude?: number): NativeWaveform;

  /** The normalised 16-bit mono samples as an Int16Array, for closer inspection. */
  audioSamples(audio: NativeAudio, start: number, count: number): Int16Array;

  /** Create a playback stream for a source. Throws when the device has no audio output. */
  playerCreate(audio: NativeAudio): NativeAudioPlayer;

  /** Destroy a stream. Stops playback first. */
  playerDestroy(player: NativeAudioPlayer): void;

  /** Play `count` samples from `start`. The range is clamped to the end of the audio. */
  playerPlay(player: NativeAudioPlayer, start: number, count: number): boolean;

  /** Stop playback. Safe when already stopped. */
  playerStop(player: NativeAudioPlayer): void;

  /** Poll the transport state; a UI tick reads this to move its playhead. */
  playerState(player: NativeAudioPlayer): NativePlayerState;

  /** Volume as a multiplier: 1.0 unchanged, 0.0 silent. */
  playerSetVolume(player: NativeAudioPlayer, volume: number): boolean;

  // -------------------------------------------------------------------------
  // Waveform display
  // -------------------------------------------------------------------------
  // The display is native-side GL, so this side never sees the samples: it sets the
  // viewport, hands over decorations, and forwards gestures.  Coordinates are surface
  // pixels, which is why the viewport can be read back -- a gesture has to be measured in
  // the same space the renderer draws in.

  /** Create a view bound to `audio`, or to nothing when it is omitted. */
  waveCreate(audio?: NativeAudio): NativeWaveView;
  /** Release the view. Safe on null. */
  waveDestroy(view: NativeWaveView): void;

  /**
   * Bind the view to an ArkTS XComponentController.
   *
   * Must run after ArkUI has built the component: the controller carries the native
   * XComponent only once that has happened, and attaching earlier throws.
   */
  waveAttach(controller: object, view: NativeWaveView): boolean;

  /**
   * Bind the view to a surface id from `XComponentController.getXComponentSurfaceId()`.
   *
   * The surface-holder route above does not work on every API version, so this is the one
   * the UI actually uses.
   */
  waveAttachSurface(surfaceId: string, view: NativeWaveView): boolean;

  /** Set the visible time range and the viewport size, in surface pixels. */
  waveSetRange(view: NativeWaveView, startMs: number, msPerPixel: number,
               widthPx: number, heightPx: number): boolean;

  /** Read the viewport back, for gesture arithmetic. */
  waveView(view: NativeWaveView): NativeWaveViewport;

  /** Scroll by pixels; positive moves later in time. */
  waveScroll(view: NativeWaveView, dxPx: number): boolean;

  /** Zoom by `factor` about a pixel column, keeping the time under it fixed. */
  waveZoom(view: NativeWaveView, factor: number, anchorPx: number): boolean;

  /** Pixel column to milliseconds. */
  waveTimeAtPx(view: NativeWaveView, px: number): number;
  /** Milliseconds to pixel column. */
  wavePxAtTime(view: NativeWaveView, ms: number): number;

  /** Draw the playhead at `ms`; negative hides it. */
  waveSetCursor(view: NativeWaveView, ms: number): boolean;

  /** Repoint the display at different audio, or at nothing. */
  waveSetAudio(view: NativeWaveView, audio?: NativeAudio): boolean;

  /** Replace the style spans and the markers in one call, so a redraw cannot mix them. */
  waveSetDecorations(view: NativeWaveView, spans: NativeWaveSpan[], markers: number[]): boolean;

  /**
   * Draw a video frame behind the waveform.
   *
   * `rgb` is packed RGB24, as the video provider produces.  Drawn translucent and behind
   * everything else, because the picture is context for the timing work rather than the subject
   * of it.  A zero opacity hides it and needs no pixels.
   */
  waveSetVideoFrame(view: NativeWaveView, rgb: Uint8Array, width: number, height: number,
                    opacity: number): boolean;

  /**
   * Render a subtitle line with libass and return its layer.
   *
   * The whole chain is behind this call: the native side keeps the library, renderer and track
   * alive, picks a font, and flattens libass's overlapping image list into one RGBA layer.  Nothing
   * about libass crosses this boundary, which is deliberate -- its object lifetimes and its image
   * layout are not things ArkTS can check.
   */
  subtitleFontNames(): string;
  subtitleFontStore(filesDir: string, action: string, value: number): string;
  renderSubtitleLine(script: string, atMs: number, width: number, height: number): SubtitleLayer;

  /**
   * Show a rendered subtitle line: RGBA, colour in RGB and coverage in A.
   *
   * Drawn over the video and under the waveform.  A zero size clears the layer.
   */
  waveSetSubtitleLayer(view: NativeWaveView, rgba: Uint8Array, width: number,
                       height: number): boolean;

  /**
   * Write the last rendered layer to a PGM file, so it can be looked at on its own.
   *
   * Distinct from looking at the screen: the measurement proves text exists, but only the pixels
   * say whether it is white or black -- and a black layer would satisfy every count while drawing
   * nothing.
   */
  dumpSubtitleLayer(path: string): boolean;

  /**
   * Pick a diagnostic variant of the subtitle fragment stage: 1 = draw the layer ignoring the
   * texture, 2 = draw the texture coordinates as colour.
   *
   * These answer "is the rectangle rasterised at all", which the normal path cannot: a correct
   * layer and a correct rectangle look the same whether it was drawn and sampled to nothing, or
   * never drawn. Must run before the GL context is created.
   */
  setSubtitleVariant(solid: number, showUv: number): boolean;

  /**
   * Run a standalone GL texture test and return its report.
   *
   * Shares no code with the waveform renderer, so its result separates "the driver does not sample
   * textures here" from "the application sets some state that breaks sampling".
   */
  glProbe(): string;

  /**
   * This process resident set size in kilobytes, or -1 when it cannot be read.
   *
   * Used to measure what the undo snapshots actually cost, which timing alone cannot settle.
   */
  processRssKb(): number;

  /**
   * Run the in-context GL probe on frame `frame` only, or -1 for never.
   *
   * The frame is a parameter rather than a constant so the same binary can be run at several frames
   * while bisecting, which is the point: the recipe is proven good in this context and fails on
   * frame 7, so the frame where it starts failing names the operation responsible.
   */
  setProbeFrame(frame: number): boolean;

  /**
   * Draw the subtitle from its coverage mask as geometry instead of sampling it as a texture.
   *
   * The texture route resists every control tried; this one goes through the solid program and the
   * vertex array the waveform already uses.
   */
  setSubtitleGeometry(on: number): boolean;

  /**
   * Arm the in-context probe.  It runs the same recipe inside the renderer own GL context, where the
   * recipe currently fails; the standalone probe runs it on a pbuffer, where it works.
   */
  glProbeInContext(on: number): boolean;

  /**
   * Forward a touch; returns the time to seek to, or a negative value when the gesture was
   * not a tap.  action is 0 down, 1 move, 2 up, 3 cancel.
   */
  waveTouch(view: NativeWaveView, action: number, xPx: number, yPx: number,
            pointerCount: number): number;

  /** Draw now. Throws when no surface exists yet. */
  waveRender(view: NativeWaveView): boolean;

  /** Whether a GL surface exists yet. */
  waveReady(view: NativeWaveView): boolean;
}
