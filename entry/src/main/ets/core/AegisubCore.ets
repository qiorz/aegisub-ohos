/**
 * Aegisub on OHOS -- ArkTS facade over the native subtitle core.
 *
 * Why this layer exists
 * ---------------------
 * The NAPI module is a thin, untyped C ABI bridge.  Putting it behind a small
 * ArkTS wrapper gives the UI:
 *
 *   * a compile-time checked surface (see core/NativeTypes.ets),
 *   * one place to turn `NativeStatus` failures into exceptions,
 *   * undo/redo, which is a *front-end* concern: the core is a plain document
 *     model, and `clone()` exists precisely so the UI can keep history.
 *
 * It is a singleton because the native core has no internal synchronisation and
 * the app edits exactly one script at a time.
 */

import nativeAegisub from 'libaegisub_ohos.so';
import { AegisubNative, HighlightSpan, NativeAttachment, NativeAudio, NativeAudioInfo, NativeAudioPlayer, NativeClipEntry, NativeDocument, NativeInfo, NativeLine, NativePlayerState, NativeReplaceReport, NativeSearchOptions, NativeStatus, NativeStyle, NativeSummary, NativeToken, SubtitleLayer, NativeWaveSpan, NativeWaveView, NativeWaveViewport, NativeTiming, NativeTimingHandle, NativeTimingSpan, NativeLineState, NativeVideo, NativeVideoController, VideoSize, NativeWaveform, SyntaxStyle } from './NativeTypes';
import { hilog } from '@kit.PerformanceAnalysisKit';

const DOMAIN = 0xA361;
const TAG = 'Aegisub';

/** Thrown when a native call reports a failure. */
export class AegisubError extends Error {
  readonly code: number;

  constructor(code: number, message: string) {
    super(message);
    this.name = 'AegisubError';
    this.code = code;
  }
}

/** Legacy exported types retained for API compatibility. */
export interface UndoStep {
  label: string;
  edits: UndoEdit[];
  /** Present only for an edit whose change set cannot be described as line indices. */
  snapshot: NativeDocument | null;
}

/** One reversible change: put a saved line back, or take an inserted one out again. */
export interface UndoEdit {
  index: number;
  /** The line as it was before the edit.  Null means the edit inserted it, so undo removes it. */
  line: NativeLine | null;
}

const MAX_UNDO = 32;

/** The native module, typed. */
const native: AegisubNative = nativeAegisub as AegisubNative;

interface TimingDraft {
  doc: NativeDocument;
  revision: number;
}

interface HistoryFrame {
  label: string;
  snapshot: NativeDocument;
  revision: number;
}

function requireDocument(doc: NativeDocument | null | undefined): NativeDocument {
  if (doc === null || doc === undefined) {
    const reason = native.lastError();
    throw new AegisubError(-1, reason.length > 0 ? reason : '无法创建字幕文档');
  }
  return doc;
}

/**
 * Aegisub's subtitle core, wrapped for ArkTS.
 *
 * Typical use:
 *
 *     const core = AegisubCore.instance();
 *     await core.openFile(uri);
 *     core.setLineText(0, '{\\i1}Hello{\\i0}');
 *     await core.save();
 */
export class AegisubCore {
  private static shared: AegisubCore | undefined = undefined;

  private doc: NativeDocument;
  private path: string = '';
  private undoStack: HistoryFrame[] = [];
  private redoStack: HistoryFrame[] = [];

  private currentRevision: number = 0;
  private savedRevision: number = 0;
  private nextRevision: number = 0;
  private refreshAll: boolean = false;
  private timingDrafts: Map<NativeTiming, TimingDraft> = new Map<NativeTiming, TimingDraft>();

  private constructor() {
    this.doc = requireDocument(native.create());
  }

  static isolated(): AegisubCore {
    return new AegisubCore();
  }

  /** The process-wide core. The first call creates an empty script. */
  static instance(): AegisubCore {
    if (AegisubCore.shared === undefined) {
      AegisubCore.shared = new AegisubCore();
    }
    return AegisubCore.shared;
  }

  /** Version of the underlying Aegisub core, e.g. "3.5.0-ohos.1". */
  /** Why the last failing native call failed. */
  lastError(): string {
    return native.lastError();
  }

  get version(): string {
    return native.version();
  }

  /** Path of the currently open script, or "" for an unsaved one. */
  get currentPath(): string {
    return this.path;
  }

  // -------------------------------------------------------------------------
  // Loading and saving
  // -------------------------------------------------------------------------

  /** Replace the current script with a new, empty one. */
  newScript(): void {
    this.replaceDocument(native.create(), '');
  }

  /** Parse a script supplied as text (paste, share intent, preview). */
  openText(text: string, hint: string = 'untitled.ass'): void {
    this.replaceDocument(native.load(text, hint), '');
  }

  /**
   * Parse a script supplied as text, but remember `path` as its location.
   *
   * Distinct from `openText` because the path is what a relative `Audio File` resolves
   * against, and a document loaded from text otherwise has none.  `openFile` gets this for
   * free by actually reading the file; this exists for a caller that already has the contents.
   */
  openTextAt(text: string, path: string): void {
    this.replaceDocument(native.load(text, path), path);
  }

  /**
   * Read a script from disk.  Non-UTF-8 scripts are decoded by the native
   * charset layer, so Shift_JIS/GB18030/UTF-16 .ass files open correctly.
   */
  openFile(path: string): void {
    this.replaceDocument(native.loadFile(path), path);
  }

  /**
   * Write the script back to `path` (or to the path it was opened from).
   * The writer is chosen from the extension, so ".ass", ".ssa", ".srt",
   * ".sub", ".txt" and ".transtation" all work.
   */
  save(path?: string): void {
    const target = path !== undefined && path.length > 0 ? path : this.path;
    if (target.length === 0) {
      throw new AegisubError(-5, 'no path to save to');
    }
    const status: NativeStatus = native.saveFile(this.doc, target);
    if (!status.ok) {
      throw new AegisubError(status.code, status.error);
    }
    this.path = target;
    this.markPersisted();
  }

  /** Render the script to a string without touching the filesystem. */
  /**
   * The lines the last edit touched, as `[index, type, ...]` pairs, and whether that set is complete.
   *
   * Intended for incremental UI refresh only; history never relies on this log.
   */
  lastChanges(): Int32Array {
    return this.refreshAll ? new Int32Array(0) : native.changes(this.doc);
  }

  /** Whether the last change is expressible as line indices; false means resynchronise everything. */
  lastChangesComplete(): boolean {
    return !this.refreshAll && !native.changesAll(this.doc);
  }

  /** Scope the change record to the next mutation. */
  clearChanges(): void {
    native.clearChanges(this.doc);
    this.refreshAll = false;
  }

  serialize(hint: string = 'untitled.ass'): string {
    return native.serialize(this.doc, hint);
  }

  // -------------------------------------------------------------------------
  // Reading
  // -------------------------------------------------------------------------

  summary(): NativeSummary {
    const summary = native.summary(this.doc);
    summary.modified = this.isDirty();
    return summary;
  }

  lines(): NativeLine[] {
    return native.lines(this.doc);
  }

  styles(): NativeStyle[] {
    return native.styles(this.doc);
  }

  /**
   * Set one `[Script Info]` entry and record an undo step.
   *
   * Goes through `mutate`, so it behaves like every other edit: the kernel commits it as
   * `COMMIT_SCRIPTINFO`, the change record reports "all lines" (a resolution change is not a row change),
   * and undo restores the whole document from a snapshot rather than a line list.
   */
  setInfo(key: string, value: string): void {
    this.mutate('edit script info', (doc: NativeDocument): NativeStatus => native.setInfo(doc, key, value));
  }

  /**
   * Remove one `[Script Info]` entry.
   *
   * Removing an absent key is a no-op in the kernel and records nothing, so it also creates no undo step
   * -- which is why this does not need to check first.
   */
  removeInfo(key: string): void {
    if (!this.info().some((item: NativeInfo): boolean => item.key === key)) {
      return;
    }
    this.mutate('remove script info', (doc: NativeDocument): NativeStatus => native.removeInfo(doc, key));
  }

  info(): NativeInfo[] {
    return native.info(this.doc);
  }

  // -------------------------------------------------------------------------
  // Attachments
  // -------------------------------------------------------------------------

  /** The fonts and graphics embedded in the script. */
  attachments(): NativeAttachment[] {
    return native.attachments(this.doc);
  }

  /** Embed a file. */
  attachFile(path: string): void {
    this.mutate('attach file', (doc: NativeDocument): NativeStatus => native.attachmentInsert(doc, path));
  }

  /** Remove the attachment at `index`. */
  removeAttachment(index: number): void {
    this.mutate(`remove attachment ${index}`,
      (doc: NativeDocument): NativeStatus => native.attachmentRemove(doc, index));
  }

  /**
   * Write an attachment out.
   *
   * Not an edit: it reads the script and writes a file beside it, so it creates no undo step.  Going
   * through `mutate` would put an entry in the history that undo cannot reverse in any meaningful sense.
   */
  extractAttachment(index: number, path: string): NativeStatus {
    return native.attachmentExtract(this.doc, index, path);
  }

  /**
   * The script's `Audio File` property, or "" when it has none.
   *
   * Read from the core rather than by scanning `info()`, because the parser does not leave
   * every header line in the info list: `Audio File`, `Video File`, `Timecodes File` and
   * `Keyframes File` are routed into typed project properties and never appear there.  A
   * scan of `info()` therefore finds nothing on every script, always -- which is how this
   * was first written, and why the display stayed empty.
   */
  audioFilePath(): string {
    return native.audioFilePath(this.doc);
  }

  /**
   * Absolute paths to try for the script's `Audio File`, in order.
   *
   * Computed by the core so that the arithmetic is testable without an app: resolving a bare
   * name against the script's directory, keeping a relative subdirectory, and skipping a URL
   * are all decisions that fail silently when wrong.
   */
  audioCandidates(): string[] {
    return native.audioCandidates(this.doc);
  }

  /** True when the native document has unsaved changes. */
  get modified(): boolean {
    return this.isDirty();
  }

  // -------------------------------------------------------------------------
  // Editing (each call records an undo step)
  // -------------------------------------------------------------------------

  private updateFields(doc: NativeDocument, index: number, current: NativeLine, line: NativeLine): void {
    const times = current.start !== line.start || current.end !== line.end;
    const margins = current.marginL !== line.marginL || current.marginR !== line.marginR ||
      current.marginV !== line.marginV;
    if (current.text !== line.text) {
      this.check(native.setLineText(doc, index, line.text));
    }
    if (times) {
      this.check(native.setLineTimes(doc, index, line.start, line.end));
    }
    if (current.style !== line.style) {
      this.check(native.setLineStyle(doc, index, line.style));
    }
    if (current.actor !== line.actor) {
      this.check(native.setLineActor(doc, index, line.actor));
    }
    if (current.effect !== line.effect) {
      this.check(native.setLineEffect(doc, index, line.effect));
    }
    if (current.layer !== line.layer) {
      this.check(native.setLineLayer(doc, index, line.layer));
    }
    if (current.comment !== line.comment) {
      this.check(native.setLineComment(doc, index, line.comment ? 1 : 0));
    }
    if (margins) {
      this.check(native.setLineMargins(doc, index, line.marginL, line.marginR, line.marginV));
    }
  }

  /** Publish one atomic ordered edit. Existing ids must stay in order; negative ids are new cues. */
  commitBatch(next: NativeLine[], label: string): boolean {
    const before = this.lines();
    const kept = new Set<number>();
    let cursor = 0;
    let changed = before.length !== next.length;
    for (const row of next) {
      if (row.id < 0) { changed = true; continue; }
      while (cursor < before.length && before[cursor].id !== row.id) { ++cursor; }
      if (cursor === before.length) { throw new Error('字幕行已变化，请重新选择'); }
      if (!Index_lineEquals(before[cursor], row)) { changed = true; }
      kept.add(row.id);
      ++cursor;
    }
    if (!changed) { return false; }
    const doc = this.candidate();
    const drop = before.filter((row: NativeLine) => !kept.has(row.id)).map((row: NativeLine) => row.id);
    if (drop.length && native.removeLines(doc, drop) !== drop.length) {
      throw new Error('删除行数不符，已取消整个操作');
    }
    cursor = 0;
    for (let index = 0; index < next.length; ++index) {
      const row = next[index];
      if (row.id < 0) {
        if (native.insertLine(doc, index) !== index) { throw new Error('无法插入拆分后的字幕'); }
        const blank = native.lineAt(doc, index);
        if (blank === null) { throw new Error('无法读取新增行'); }
        this.updateFields(doc, index, blank, row);
      } else {
        while (before[cursor].id !== row.id) { ++cursor; }
        this.updateFields(doc, index, before[cursor++], row);
      }
    }
    this.publish(label, doc);
    this.refreshAll = true;
    return true;
  }

  /** Commit the edited fields and optional trailing cue as one undoable operation. */
  commitLine(index: number, line: NativeLine, advance: boolean): number {
    const current = this.lineAt(index);
    if (current === null || !Number.isInteger(index)) {
      throw new AegisubError(-1, '字幕行不存在');
    }
    const target = advance ? index + 1 : index;
    const append = advance && target === this.lineCount();
    if (!append && Index_lineEquals(current, line)) {
      return target;
    }
    return this.mutateValue('编辑字幕', (doc: NativeDocument): number => {
      this.updateFields(doc, index, current, line);
      if (append) {
        if (native.insertLine(doc, target) !== target) {
          throw new AegisubError(-1, '追加字幕行失败');
        }
        const start = Math.max(0, line.end);
        this.check(native.setLineTimes(doc, target, start, start + 2000));
        // Imported ASS can reference a missing style. Keep that reference on the original only.
        if (line.style !== 'Default' && native.styles(doc).some((s: NativeStyle): boolean => s.name === line.style)) {
          this.check(native.setLineStyle(doc, target, line.style));
        }
      }
      return target;
    });
  }

  setLineText(index: number, text: string): void {
    const current = this.lineAt(index);
    if (current !== null && current.text === text) {
      return;
    }
    this.mutate('edit text', (doc: NativeDocument): NativeStatus => native.setLineText(doc, index, text));
  }

  setLineTimes(index: number, startMs: number, endMs: number): void {
    const current = this.lineAt(index);
    if (current !== null && current.start === startMs && current.end === endMs) {
      return;
    }
    this.mutate('edit times', (doc: NativeDocument): NativeStatus => native.setLineTimes(doc, index, startMs, endMs));
  }

  setLineStyle(index: number, style: string): void {
    const current = this.lineAt(index);
    if (current !== null && current.style === style) {
      return;
    }
    this.mutate('edit style', (doc: NativeDocument): NativeStatus => native.setLineStyle(doc, index, style));
  }

  setLineComment(index: number, comment: boolean): void {
    const current = this.lineAt(index);
    if (current !== null && current.comment === comment) {
      return;
    }
    this.mutate('toggle comment', (doc: NativeDocument): NativeStatus => native.setLineComment(doc, index, comment ? 1 : 0));
  }

  /** Insert a blank line and return its index. */
  insertLine(index: number): number {
    return this.mutateValue('insert line', (doc: NativeDocument): number => native.insertLine(doc, index));
  }

  removeLine(index: number): void {
    this.mutate('remove line', (doc: NativeDocument): NativeStatus => native.removeLine(doc, index));
  }

  /** Remove every line whose tag-stripped text equals `text`. */
  removeLinesWithText(text: string): number {
    return this.mutateValue('remove lines', (doc: NativeDocument): number => native.removeLinesWithText(doc, text), true);
  }

  // -------------------------------------------------------------------------
  // Multi-line editing (the UI drives these from a selection)
  // -------------------------------------------------------------------------

  /**
   * Remove a set of lines by id.
   *
   * Ids, not indices: a selection made before an edit can be stale, and ids stay
   * valid across sorting and deletion.  Unknown ids are ignored by the core.
   */
  removeLines(ids: number[]): number {
    if (ids.length === 0) {
      return 0;
    }
    return this.mutateValue('remove lines', (doc: NativeDocument): number => native.removeLines(doc, ids), true);
  }

  /** Move one line to a new position; returns its new index or -1. */
  moveLine(lineId: number, targetIndex: number): number {
    return this.mutateValue('move line', (doc: NativeDocument): number => native.moveLine(doc, lineId, targetIndex));
  }

  // -------------------------------------------------------------------------
  // Clipboard
  // -------------------------------------------------------------------------

  /**
   * Read lines into a clipboard block, in document order.
   *
   * This does not touch the system clipboard: ArkTS owns that, and keeping the
   * two separate means the block can also be used for internal drag-and-drop
   * without clobbering whatever the user last copied elsewhere.
   */
  copyLines(ids: number[]): NativeClipEntry[] {
    if (ids.length === 0) {
      return [];
    }
    return native.copyLines(this.doc, ids);
  }

  /** Insert a clipboard block before `index`; returns how many lines were added. */
  pasteLines(index: number, entries: NativeClipEntry[]): number {
    if (entries.length === 0) {
      return 0;
    }
    return this.mutateValue('paste lines', (doc: NativeDocument): number => native.pasteLines(doc, index, entries), true);
  }

  // -------------------------------------------------------------------------
  // Find and replace
  // -------------------------------------------------------------------------

  /** Count matches without changing anything. */
  find(needle: string, replacement: string = '', options?: NativeSearchOptions): NativeReplaceReport {
    return native.find(this.doc, needle, replacement,
                       options !== undefined && options.useRegex === true ? 1 : 0,
                       options !== undefined && options.caseSensitive === false ? 0 : 1,
                       options !== undefined && options.inComment !== undefined ? options.inComment : 2);
  }

  /**
   * Replace every match.  Returns the report describing what changed.
   *
   * The undo snapshot is only recorded when something actually changed, so a
   * no-op "Replace All" does not push a useless history entry -- Aegisub behaves
   * the same way.
   */
  replaceAll(needle: string, replacement: string, options?: NativeSearchOptions): NativeReplaceReport {
    const useRegex = options !== undefined && options.useRegex === true ? 1 : 0;
    const caseSensitive = options !== undefined && options.caseSensitive === false ? 0 : 1;
    const inComment = options !== undefined && options.inComment !== undefined ? options.inComment : 2;

    const doc = this.candidate();
    const result = native.replace(doc, needle, replacement, useRegex, caseSensitive, inComment, 0);
    if (result.linesChanged > 0) {
      this.publish('replace all', doc);
    }
    return result;
  }

  // -------------------------------------------------------------------------
  // Styles
  // -------------------------------------------------------------------------

  /** Read one style, or null when the index is out of range. */
  getStyle(index: number): NativeStyle | null {
    return native.getStyle(this.doc, index);
  }

  /** Add a style, copying the remaining fields from `copyFrom` (-1 = default). */
  addStyle(name: string, copyFrom: number = -1): number {
    return this.mutateValue('add style', (doc: NativeDocument): number => native.addStyle(doc, name, copyFrom));
  }

  /**
   * Apply a whole style.
   *
   * A name change re-points every line that referenced the old name, which is
   * what makes renaming safe; see agi_doc_style_update.
   */
  updateStyle(index: number, style: NativeStyle): void {
    this.mutate('edit style', (doc: NativeDocument): NativeStatus => native.updateStyle(doc, index, style));
  }

  /** Publish the complete new style in one undo step. A failed update never leaves a placeholder. */
  createStyle(style: NativeStyle): void {
    this.mutate('create style', (doc: NativeDocument): NativeStatus => {
      const index = native.addStyle(doc, style.name, -1);
      if (index < 0) { throw new AegisubError(-1, native.lastError() || '无法添加样式'); }
      return native.updateStyle(doc, index, style);
    });
  }

  /** Remove a style; returns how many lines fell back to another style. */
  removeStyle(index: number): number {
    return this.mutateValue('remove style', (doc: NativeDocument): number => native.removeStyle(doc, index));
  }

  /** Reorder styles; returns the new index. */
  moveStyle(index: number, targetIndex: number): number {
    return this.mutateValue('reorder styles', (doc: NativeDocument): number => native.moveStyle(doc, index, targetIndex));
  }

  // -------------------------------------------------------------------------
  // Bulk operations (Aegisub's "Timing" post-processing)
  // -------------------------------------------------------------------------

  shiftTimes(milliseconds: number): void {
    if (milliseconds === 0) {
      return;
    }
    this.mutate('shift times', (doc: NativeDocument): NativeStatus => native.shiftTimes(doc, milliseconds));
  }

  /** Scale line times around the first line's start time. */
  scaleTimes(factor: number): void {
    if (factor === 1) {
      return;
    }
    this.mutate('scale times', (doc: NativeDocument): NativeStatus => native.scaleTimes(doc, factor));
  }

  sortLines(): void {
    this.mutate('sort lines', (doc: NativeDocument): NativeStatus => native.sortLines(doc));
  }

  /** Remove all `{...}` override blocks from every line. */
  stripTags(): void {
    this.mutate('strip tags', (doc: NativeDocument): NativeStatus => native.stripTags(doc));
  }

  stripComments(): void {
    this.mutate('strip comments', (doc: NativeDocument): NativeStatus => native.stripComments(doc));
  }

  mergeIdentical(): void {
    this.mutate('merge identical lines', (doc: NativeDocument): NativeStatus => native.mergeIdentical(doc));
  }

  recombineOverlaps(): void {
    this.mutate('recombine overlaps', (doc: NativeDocument): NativeStatus => native.recombineOverlaps(doc));
  }

  // -------------------------------------------------------------------------
  // Undo / redo
  // -------------------------------------------------------------------------

  /** How many steps are on the undo stack.  Reported by the scale probe, which needs the size of
   *  the history it is paying for. */
  get undoDepth(): number {
    return this.undoStack.length;
  }

  get canUndo(): boolean {
    return this.undoStack.length > 0;
  }

  get canRedo(): boolean {
    return this.redoStack.length > 0;
  }

  /** Description of the edit that undo would reverse, or "". */
  get undoLabel(): string {
    return this.undoStack.length > 0 ? this.undoStack[this.undoStack.length - 1].label : '';
  }

  undo(): boolean {
    return this.restore(this.undoStack, this.redoStack);
  }

  redo(): boolean {
    return this.restore(this.redoStack, this.undoStack);
  }

  revision(): number {
    return this.currentRevision;
  }

  isDirty(): boolean {
    return this.currentRevision !== this.savedRevision;
  }

  markPersisted(): void {
    this.savedRevision = this.currentRevision;
  }

  lineCount(): number {
    return native.lineCount(this.doc);
  }

  lineAt(index: number): NativeLine | null {
    return native.lineAt(this.doc, index);
  }

  private restore(from: HistoryFrame[], to: HistoryFrame[]): boolean {
    if (from.length === 0) {
      return false;
    }
    const frame = from[from.length - 1];
    to.push({ label: frame.label, snapshot: this.doc, revision: this.currentRevision });
    from.pop();
    this.doc = frame.snapshot;
    this.currentRevision = frame.revision;
    // The restored handle carries the change log of an unrelated earlier operation.
    this.refreshAll = true;
    return true;
  }

  private check(status: NativeStatus): void {
    if (!status.ok) {
      throw new AegisubError(status.code, status.error);
    }
  }

  private candidate(): NativeDocument {
    const doc = requireDocument(native.clone(this.doc));
    native.clearChanges(doc);
    return doc;
  }

  private mutate(label: string, action: (doc: NativeDocument) => NativeStatus): void {
    const doc = this.candidate();
    this.check(action(doc));
    this.publish(label, doc);
  }

  private mutateValue(label: string, action: (doc: NativeDocument) => number, countOnly: boolean = false): number {
    const doc = this.candidate();
    const result = action(doc);
    if (result < 0) {
      const reason = native.lastError();
      throw new AegisubError(-1, reason.length > 0 ? reason : '字幕操作失败');
    }
    // Zero is a valid index; even removing a style may reassign zero lines.
    if (!countOnly || result > 0) {
      this.publish(label, doc);
    }
    return result;
  }

  // The old handle remains untouched until all native calls succeed. Dropping a
  // candidate on failure preserves ids, the last change log and the redo branch.
  private publish(label: string, candidate: NativeDocument): void {
    this.undoStack.push({ label: label, snapshot: this.doc, revision: this.currentRevision });
    if (this.undoStack.length > MAX_UNDO) {
      this.undoStack.shift();
    }
    this.redoStack = [];
    this.doc = candidate;
    this.refreshAll = false;
    this.currentRevision = ++this.nextRevision;
  }

  private replaceDocument(doc: NativeDocument, path: string): void {
    this.doc = requireDocument(doc);
    this.path = path;
    this.undoStack = [];
    this.redoStack = [];
    this.refreshAll = true;
    this.currentRevision = ++this.nextRevision;
    this.markPersisted();
  }

  // -------------------------------------------------------------------------
  // Selection-aware convenience operations
  //
  // These operate on a *set of line indices* as the UI presents them, looking the
  // stable ids up internally.  The UI never has to remember ids, and the ids it
  // does not have cannot go stale underneath it.
  // -------------------------------------------------------------------------

  /** Ids for a set of row indices, in document order.  Unknown indices are ignored. */
  idsForIndices(indices: number[]): number[] {
    const lines: NativeLine[] = this.lines();
    const wanted: number[] = [];
    for (const i of indices) {
      if (i >= 0 && i < lines.length) {
        wanted.push(lines[i].id);
      }
    }
    return wanted;
  }

  /** Remove the rows at the given indices.  Returns how many were removed. */
  deleteRows(indices: number[]): number {
    return this.removeLines(this.idsForIndices(indices));
  }

  /**
   * Collect the rows at `indices` as a clipboard block.
   *
   * Also returns the block as ASS text, which is what goes on the *system*
   * clipboard so that pasting into another application produces something
   * readable -- a bare JSON dump of the field set would be useless there.
   */
  copyRows(indices: number[]): ClipboardPayload {
    const ids = this.idsForIndices(indices);
    const entries = this.copyLines(ids);
    return { entries: entries, text: Index_dumpClip(entries) };
  }

  /** Insert a clipboard block after `afterIndex`.  Returns how many lines were added. */
  pasteRows(afterIndex: number, payload: ClipboardPayload): number {
    if (payload.entries.length === 0) {
      return 0;
    }
    return this.pasteLines(afterIndex + 1, payload.entries);
  }

  /**
   * Move a row by one position (negative = up) and return its new index.
   *
   * Swapping with a neighbour through `moveLine` rather than a dedicated "swap"
   * call keeps one code path in the core, and ids make the index arithmetic safe
   * when the row is already at an end.
   */
  moveRow(index: number, delta: number): number {
    const lines: NativeLine[] = this.lines();
    const target = index + delta;
    if (index < 0 || index >= lines.length || target < 0 || target >= lines.length) {
      return index;
    }
    return this.moveLine(lines[index].id, target);
  }

  // -------------------------------------------------------------------------
  // Syntax highlighting
  // -------------------------------------------------------------------------

  /**
   * Classify the body of a dialogue line into styled runs.
   *
   * The lexer is upstream's (see agi_doc_highlight), so a construct that
   * highlights a particular way on the desktop highlights the same way here.
   *
   * The one piece of real work done on this side is the offset conversion: the
   * core reports **byte** offsets into UTF-8, while ArkTS strings and ArkUI spans
   * are indexed in **UTF-16 code units**.  For ASCII the two coincide, which is
   * exactly why an off-by-N here survives casual testing and then mangles every
   * line containing CJK or an emoji.
   */
  highlight(text: string, karaokeTemplater: boolean = false): HighlightSpan[] {
    const tokens: NativeToken[] = native.highlight(text, karaokeTemplater ? 1 : 0);
    if (tokens.length === 0) {
      return [];
    }

    const byteToUnit = utf8ByteToUtf16Index(text);
    const spans: HighlightSpan[] = [];

    for (const token of tokens) {
      const startUnit = byteToUnit(token.offset);
      // The end is looked up rather than computed by adding a converted length:
      // anchoring both ends to the same table keeps a token whose boundary lands
      // inside a surrogate pair from shifting everything after it.
      const endUnit = byteToUnit(token.offset + token.length);
      if (endUnit <= startUnit) {
        continue;
      }
      spans.push({
        offset: startUnit,
        length: endUnit - startUnit,
        style: token.style as SyntaxStyle
      });
    }
    return spans;
  }

  // -------------------------------------------------------------------------
  // Platform audio self-test
  // -------------------------------------------------------------------------

  /**
   * Run the platform decoder self-test, writing its temporary fixture into `dir`.
   *
   * This exists because the OHOS media stack needs the ArkTS runtime, so the
   * compressed-audio path cannot be exercised from a shell harness -- only from
   * inside the application, which is here.
   */
  audioSelftest(dir: string): string {
    return native.audioSelftest(dir);
  }

  /**
   * Encode a video fixture and decode it back, inside the application.
   *
   * Application-only for the same reason as the audio self-test: the media stack needs the
   * ArkTS runtime, and a shell program that links it cannot start.
   */
  videoSelftest(dir: string): string {
    return native.videoSelftest(dir);
  }

  /**
   * Interrogate a video and report what the container says about it.
   *
   * The descriptor, offset and length come from `resourceManager.getRawFd` for a bundled
   * sample: a rawfile has no readable path inside the HAP.  `scratchDir` is where the native
   * side writes its capture file, which the sandbox requires to be an app directory.
   */
  videoProbe(fd: number, offset: number, size: number, scratchDir: string): string {
    return native.videoProbe(fd, offset, size, scratchDir);
  }

  /**
   * Decode frames through the provider and check their pixels.
   *
   * Separate from `videoProbe`: that one asks the container what it says, and this asks whether
   * frames come out and whether their contents are right.
   */
  videoProviderProbe(fd: number, offset: number, size: number, scratchDir: string): string {
    return native.videoProviderProbe(fd, offset, size, scratchDir);
  }

  // -------------------------------------------------------------------------
  // Video controller
  // -------------------------------------------------------------------------
  // Thin pass-throughs.  The position arithmetic lives in the core so it is testable without
  // decoding anything: it is the part that can be wrong in ways a picture cannot show.

  /** Open a video from a descriptor, with the offset and length that delimit it. */
  openVideo(fd: number, offset: number, size: number): NativeVideo {
    return native.videoOpen(fd, offset, size);
  }

  /** The video's coded dimensions, in pixels. */
  videoWidth(video: NativeVideo): number {
    return native.videoWidth(video);
  }

  videoHeight(video: NativeVideo): number {
    return native.videoHeight(video);
  }

  /** Frames per second, and how long the video runs. */
  videoFps(video: NativeVideo): number {
    return native.videoFps(video);
  }

  videoDurationMs(video: NativeVideo): number {
    return native.videoDurationMs(video);
  }
  /** How many frames the video decodes to. */
  videoFrameCount(video: NativeVideo): number {
    return native.videoFrameCount(video);
  }

  /** How long building the keyframe list took, or -1 if it has not been built. */
  videoKeyframesBuildMs(video: NativeVideo): number {
    return native.videoKeyframesBuildMs(video);
  }

  /**
   * What the last frame request cost: passes, and frames the decoder emitted.
   *
   * Reported so "the preview is slow" can be attributed instead of guessed at -- see the C API.
   */
  videoLastFramePasses(video: NativeVideo): number {
    return native.videoLastFramePasses(video);
  }

  videoLastFrameDecoded(video: NativeVideo): number {
    return native.videoLastFrameDecoded(video);
  }

  /** Window hits and misses -- see the C API for why the pair matters. */
  videoWindowHits(video: NativeVideo): number {
    return native.videoWindowHits(video);
  }

  videoWindowMisses(video: NativeVideo): number {
    return native.videoWindowMisses(video);
  }

  /** Number of keyframes.  Builds the list on first call -- see the note on the C API. */
  videoKeyframeCount(video: NativeVideo): number {
    return native.videoKeyframeCount(video);
  }

  /** Probe how the application can reach fonts.  Returns the report. */
  fontAccessReport(scratchDir: string, bundledFont: string): string {
    return native.fontAccessReport(scratchDir, bundledFont);
  }
  /** Close an open video. */
  closeVideo(video: NativeVideo): void {
    native.videoClose(video);
  }

  /** A position controller over an open video. */
  createVideoController(video: NativeVideo): NativeVideoController {
    return native.videoControllerCreate(video);
  }

  /** Release a video controller.  Does not close the video. */
  destroyVideoController(controller: NativeVideoController): void {
    native.videoControllerDestroy(controller);
  }

  /** The current frame number. */
  videoFrame(controller: NativeVideoController): number {
    return native.videoFrame(controller);
  }

  /** Move to a frame, clamped into the video. */
  jumpToFrame(controller: NativeVideoController, frame: number): boolean {
    return native.videoJumpToFrame(controller, frame);
  }

  /** Move to a time, rounded to the nearest frame. */
  jumpToTime(controller: NativeVideoController, ms: number): boolean {
    return native.videoJumpToTime(controller, ms);
  }

  /** Step one frame forward or back. */
  stepFrame(controller: NativeVideoController, forward: boolean): boolean {
    return forward ? native.videoNextFrame(controller) : native.videoPrevFrame(controller);
  }

  /** The next or previous keyframe, or -1 at the ends. */
  stepKeyframe(controller: NativeVideoController, forward: boolean): number {
    return forward ? native.videoNextKeyframe(controller) : native.videoPrevKeyframe(controller);
  }

  /** Decode a frame as packed RGB24, ready for the waveform display. */
  videoFrameRgb(video: NativeVideo, frame: number): Uint8Array {
    return native.videoFrameRgb(video, frame);
  }
  /** A frame's start time, in milliseconds. */
  frameStartMs(controller: NativeVideoController, frame: number): number {
    return native.videoFrameStartMs(controller, frame);
  }

  /** The frame containing a time. */
  frameAtMs(controller: NativeVideoController, ms: number): number {
    return native.videoFrameAtMs(controller, ms);
  }

  /** The size to draw a frame at, fitted inside a box. */
  videoDisplaySize(video: NativeVideo, maxWidth: number, maxHeight: number): VideoSize {
    return native.videoDisplaySize(video, maxWidth, maxHeight);
  }

  /** A timecode as "h:mm:ss.cc", the form Aegisub writes. */
  timecode(ms: number): string {
    return native.videoTimecode(ms);
  }

  /** The script's stored video position, or -1. */
  videoPosition(): number {
    return native.docVideoPosition(this.doc);
  }

  /** Store a video position in the script, so it travels with the file. */
  setVideoPosition(frame: number): boolean {
    return native.docSetVideoPosition(this.doc, frame);
  }

  // -------------------------------------------------------------------------
  // Audio playback
  // -------------------------------------------------------------------------

  /**
   * Decode an audio file and return a handle to it.
   *
   * The caller owns the handle and must pass it to `closeAudio()`; nothing here
   * tracks it. Decoding is eager, so this blocks until the whole file is in memory.
   */
  openAudio(path: string): NativeAudio {
    return native.audioOpen(path);
  }

  /**
   * Release an audio handle.
   *
   * A player created from the same audio keeps working: the two share ownership of the
   * decoded samples on the native side, which is what makes the order of "close the
   * audio" and "destroy the player" irrelevant.
   */
  closeAudio(audio: NativeAudio): void {
    native.audioClose(audio);
  }

  /** Sample rate, length and decoder name for an open audio handle. */
  audioInfo(audio: NativeAudio): NativeAudioInfo {
    return native.audioInfo(audio);
  }

  /** Waveform summary for one screenful of audio. */
  waveform(audio: NativeAudio, startMs: number, msPerColumn: number, columns: number,
           amplitude: number = 1.0): NativeWaveform {
    return native.audioWaveform(audio, startMs, msPerColumn, columns, amplitude);
  }

  /** Create a playback stream. Throws on a device with no audio output. */
  createPlayer(audio: NativeAudio): NativeAudioPlayer {
    return native.playerCreate(audio);
  }

  /** Destroy a playback stream. */
  destroyPlayer(player: NativeAudioPlayer): void {
    native.playerDestroy(player);
  }

  /**
   * Play a range in *milliseconds*, converting to samples here.
   *
   * The native API counts samples because that is what the renderer needs, while every
   * time in Aegisub's document model is milliseconds. Doing the conversion in this one
   * place keeps the two units from meeting anywhere else -- which is where the 10x time
   * bug came from in the first place (see the porting notes).
   */
  playRange(player: NativeAudioPlayer, audio: NativeAudio, startMs: number, endMs: number): boolean {
    const info = native.audioInfo(audio);
    if (info.sampleRate <= 0 || endMs <= startMs) {
      return false;
    }
    const start = Math.floor(startMs * info.sampleRate / 1000);
    const count = Math.floor((endMs - startMs) * info.sampleRate / 1000);
    return native.playerPlay(player, start, count);
  }

  /** Stop playback. */
  stopPlayback(player: NativeAudioPlayer): void {
    native.playerStop(player);
  }

  /** Poll the transport state. */
  playerState(player: NativeAudioPlayer): NativePlayerState {
    return native.playerState(player);
  }

  /** Set the playback volume as a multiplier. */
  setVolume(player: NativeAudioPlayer, volume: number): boolean {
    return native.playerSetVolume(player, volume);
  }

  /**
   * The playback position in milliseconds, or -1 when not playing.
   *
   * Converted from samples for the same reason `playRange` converts the other way.
   */
  playbackPositionMs(player: NativeAudioPlayer, audio: NativeAudio): number {
    const state = native.playerState(player);
    if (!state.playing) {
      return -1;
    }
    const info = native.audioInfo(audio);
    if (info.sampleRate <= 0) {
      return -1;
    }
    return Math.floor(state.position * 1000 / info.sampleRate);
  }

  // -------------------------------------------------------------------------
  // Audio timing controller
  // -------------------------------------------------------------------------
  // Thin pass-throughs.  The controller is upstream's own timing logic and the device-side
  // checks already cover it; re-deriving any of it here would create a second answer.

  /** Create a dialogue timing controller over the open document. */
  createTiming(): NativeTiming {
    return this.startTiming(false);
  }

  /** Create a karaoke timing controller; needs an active line. */
  createKaraokeTiming(): NativeTiming {
    return this.startTiming(true);
  }

  // The controller borrows its document. Keep a private draft alive until destroyTiming;
  // even an auto-commit while dragging must not mutate a stored history frame.
  private startTiming(karaoke: boolean): NativeTiming {
    const doc = this.candidate();
    const timing = karaoke ? native.timingCreateKaraoke(doc) : native.timingCreate(doc);
    this.timingDrafts.set(timing, { doc: doc, revision: this.currentRevision });
    return timing;
  }

  /** Release a controller. */
  destroyTiming(timing: NativeTiming): void {
    native.timingDestroy(timing);
    this.timingDrafts.delete(timing);
  }

  /** Point the controller at audio, so its play operations have something to play. */
  setTimingAudio(timing: NativeTiming, audio?: NativeAudio): boolean {
    return audio === undefined ? native.timingSetAudio(timing) : native.timingSetAudio(timing, audio);
  }

  /** Coloured spans for a time range, as the controller reports its line styles. */
  timingSpans(timing: NativeTiming, beginMs: number, endMs: number): NativeTimingSpan[] {
    return native.timingStyleSpans(timing, beginMs, endMs);
  }

  /** The active line's start and end. */
  activeRange(timing: NativeTiming): NativeTimingSpan {
    return native.timingActiveRange(timing);
  }

  /** Select a line by index and make it active. */
  selectLine(timing: NativeTiming, lineIndex: number): boolean {
    return native.timingSelectLine(timing, lineIndex);
  }

  /** The index of the active line, or -1. */
  activeLine(timing: NativeTiming): number {
    return native.timingActiveLine(timing);
  }

  /** Move to the next line. */
  nextLine(timing: NativeTiming): boolean {
    return native.timingNext(timing, 0);
  }

  /** Move to the previous line. */
  prevLine(timing: NativeTiming): boolean {
    return native.timingPrev(timing);
  }

  /** Apply pending timing edits to the document. */
  commitTiming(timing: NativeTiming): boolean {
    const draft = this.timingDrafts.get(timing);
    if (draft === undefined || draft.revision !== this.currentRevision || !native.timingCommit(timing)) {
      return false;
    }
    const before = this.lines();
    const after = native.lines(draft.doc);
    if (before.length !== after.length || before.some((row: NativeLine, i: number): boolean =>
      !Index_lineEquals(row, after[i]))) {
      this.publish('调整时间轴', requireDocument(native.clone(draft.doc)));
      this.refreshAll = true;
      draft.revision = this.currentRevision;
    }
    return true;
  }

  /** Discard pending timing edits. */
  revertTiming(timing: NativeTiming): boolean {
    return native.timingRevert(timing);
  }

  /** Hit-test a touch; the returned handle is what a UI draws a grip on. */
  grabMarker(timing: NativeTiming, ms: number, toleranceMs: number,
             preferEnd: boolean): NativeTimingHandle {
    return native.timingGrab(timing, ms, toleranceMs, preferEnd);
  }

  /** Move the grabbed marker to `ms`; snapping pulls it onto a nearby marker. */
  dragMarkerTo(timing: NativeTiming, handle: NativeTimingHandle, ms: number,
               snapMs: number): boolean {
    return native.timingDragTo(timing, handle, ms, snapMs);
  }

  /** Nudges, whose size the controller derives from the display scale. */
  addLeadIn(timing: NativeTiming): boolean {
    return native.timingAddLeadIn(timing);
  }

  addLeadOut(timing: NativeTiming): boolean {
    return native.timingAddLeadOut(timing);
  }

  modifyTimingStart(timing: NativeTiming): boolean {
    return native.timingModifyStart(timing);
  }

  modifyTimingLength(timing: NativeTiming, shiftFollowing: boolean): boolean {
    return native.timingModifyLength(timing, shiftFollowing);
  }
  // -------------------------------------------------------------------------
  // Waveform display
  // -------------------------------------------------------------------------
  // Thin pass-throughs, deliberately: the viewport arithmetic and the gesture
  // classification live on the native side so that the renderer and the hit-testing read
  // one copy of the state.  Re-deriving either here would create a second answer that can
  // disagree with what is drawn.

  /** Create a native waveform display, optionally bound to some audio. */
  createWaveView(audio?: NativeAudio): NativeWaveView {
    return audio === undefined ? native.waveCreate() : native.waveCreate(audio);
  }

  /** Release a waveform display. */
  destroyWaveView(view: NativeWaveView): void {
    native.waveDestroy(view);
  }

  /**
   * Bind a waveform display to an XComponent surface.
   *
   * `surfaceId` comes from `XComponentController.getXComponentSurfaceId()`: the surface
   * holder route (`getXComponentContext`) returns undefined after `onLoad` on this API
   * version, so the id is the only handle that exists.
   *
   * Returns false instead of throwing when the surface is not usable yet, because that is a
   * normal race on first layout rather than a bug in the caller.
   */
  attachWaveSurface(surfaceId: string, view: NativeWaveView): boolean {
    try {
      return native.waveAttachSurface(surfaceId, view);
    } catch (error) {
      // The thrown text is the whole diagnostic value here, so it is logged rather than
      // swallowed: "attach failed" alone cannot tell a wrong argument apart from a surface
      // the framework refused.
      const detail = error instanceof Error ? error.message : `${error}`;
      hilog.warn(DOMAIN, TAG, 'waveAttachSurface failed: %{public}s', detail);
      return false;
    }
  }

  /**
   * Bind a waveform display to an ArkTS XComponentController.
   *
   * Kept for the surface-holder path, which is the documented one and may work on other API
   * versions even though it does not here.
   */
  attachWaveView(controller: object, view: NativeWaveView): boolean {
    try {
      return native.waveAttach(controller, view);
    } catch (error) {
      const detail = error instanceof Error ? error.message : `${error}`;
      hilog.warn(DOMAIN, TAG, 'waveAttach failed: %{public}s', detail);
      return false;
    }
  }

  /** Set the visible time range and viewport size, in surface pixels. */
  setWaveRange(view: NativeWaveView, startMs: number, msPerPixel: number,
               widthPx: number, heightPx: number): boolean {
    return native.waveSetRange(view, startMs, msPerPixel, widthPx, heightPx);
  }

  /** The viewport state, for measuring a gesture in the renderer's own space. */
  waveViewport(view: NativeWaveView): NativeWaveViewport {
    return native.waveView(view);
  }

  /** Pan by pixels; positive moves later in time. */
  scrollWave(view: NativeWaveView, dxPx: number): boolean {
    return native.waveScroll(view, dxPx);
  }

  /** Zoom about a pixel column, keeping the time under it fixed. */
  zoomWave(view: NativeWaveView, factor: number, anchorPx: number): boolean {
    return native.waveZoom(view, factor, anchorPx);
  }

  /** Forward a touch; the result is the time to seek to, or negative when not a tap. */
  touchWave(view: NativeWaveView, action: number, xPx: number, yPx: number,
            pointerCount: number): number {
    return native.waveTouch(view, action, xPx, yPx, pointerCount);
  }

  /** Move the playhead line; a negative value hides it. */
  setWaveCursor(view: NativeWaveView, ms: number): boolean {
    return native.waveSetCursor(view, ms);
  }

  /** Repoint the display at different audio. */
  setWaveAudio(view: NativeWaveView, audio?: NativeAudio): boolean {
    return audio === undefined ? native.waveSetAudio(view) : native.waveSetAudio(view, audio);
  }

  /** Replace the spans and markers together, so one redraw cannot mix old and new. */
  setWaveDecorations(view: NativeWaveView, spans: NativeWaveSpan[], markers: number[]): boolean {
    return native.waveSetDecorations(view, spans, markers);
  }

  /** Show a video frame behind the waveform.  A zero opacity hides it. */
  setWaveVideoFrame(view: NativeWaveView, rgb: Uint8Array, width: number, height: number,
                    opacity: number): boolean {
    return native.waveSetVideoFrame(view, rgb, width, height, opacity);
  }

  /**
   * Render a subtitle line with libass and return its layer, ready to display.
   *
   * One call for the whole chain: the C++ side keeps the library, renderer and track alive, chooses
   * a font and flattens libass's overlapping image list.  ArkTS never holds a libass object.
   *
   * `images` is the number of libass images composited, which is not the glyph count -- a glyph
   * contributes separate fill, outline and shadow entries.  Zero means nothing is on screen at that
   * timestamp, which is a normal state rather than a failure.
   */
  renderSubtitleLine(script: string, atMs: number, width: number, height: number): SubtitleLayer {
    return native.renderSubtitleLine(script, atMs, width, height) as SubtitleLayer;
  }

  /// Write the last rendered subtitle layer to a PGM file, for inspecting it directly.
  /// Run the standalone GL texture test; see the declaration for why it is separate.
  /// Arm the in-context GL probe; see the declaration.
  glProbeInContext(on: number): boolean {
    return native.glProbeInContext(on);
  }

  /// Run the in-context GL probe on one frame only; see the declaration.
  /// Draw the subtitle as geometry rather than as a sampled texture; see the declaration.
  setSubtitleGeometry(on: number): boolean {
    return native.setSubtitleGeometry(on);
  }

  setProbeFrame(frame: number): boolean {
    return native.setProbeFrame(frame);
  }

  /// This process resident set size in kilobytes, or -1; see the declaration.
  processRssKb(): number {
    return native.processRssKb();
  }

  glProbe(): string {
    return native.glProbe();
  }

  /// Choose a diagnostic variant of the subtitle fragment stage (see the declaration).
  setSubtitleVariant(solid: number, showUv: number): boolean {
    return native.setSubtitleVariant(solid, showUv);
  }

  dumpSubtitleLayer(path: string): boolean {
    return native.dumpSubtitleLayer(path);
  }

  /** Show a rendered subtitle line over the video and under the waveform. */
  setWaveSubtitleLayer(view: NativeWaveView, rgba: Uint8Array, width: number,
                       height: number): boolean {
    return native.waveSetSubtitleLayer(view, rgba, width, height);
  }

  /**
   * Redraw, tolerating the not-ready state.
   *
   * Callers redraw from a poll or a gesture and cannot know whether the surface exists yet
   * -- it is created and destroyed by ArkUI, not by them -- so "no surface" is reported as
   * false rather than thrown.
   */
  renderWave(view: NativeWaveView): boolean {
    try {
      return native.waveRender(view);
    } catch (error) {
      return false;
    }
  }

  /** Whether the display has a surface to draw into yet. */
  waveReady(view: NativeWaveView): boolean {
    return native.waveReady(view);
  }

  /**
   * Audit `highlight()` for one line and return a human-readable report.
   *
   * Why this is not a unit test: the conversion it checks is byte->UTF-16, and the
   * failure mode is "ASCII lines look fine, every CJK or emoji line is coloured
   * one span off".  A mis-conversion cannot be caught by any check that only uses
   * the ArkTS side, because the ArkTS side is the thing under suspicion -- so the
   * audit re-encodes each UTF-16 slice back to UTF-8 and compares the byte count
   * with what the core reported for that token.
   *
   * Returns "" when everything agrees, or a description of the first disagreement.
   */
  auditHighlight(text: string, karaokeTemplater: boolean = false): string {
    const tokens: NativeToken[] = native.highlight(text, karaokeTemplater ? 1 : 0);
    const spans: HighlightSpan[] = this.highlight(text, karaokeTemplater);

    // The spans must cover the whole string exactly: every code unit accounted
    // for, in order, with no gaps and no overlaps.
    let covered = 0;
    for (const span of spans) {
      if (span.offset !== covered) {
        return `span gap/overlap at unit ${covered}: next span starts at ${span.offset}`;
      }
      covered += span.length;
    }
    if (covered !== text.length) {
      return `spans cover ${covered} units but the text is ${text.length}`;
    }

    // Now the real check: re-encode each slice and compare byte counts.
    for (let i = 0; i < spans.length && i < tokens.length; i++) {
      const slice = text.substring(spans[i].offset, spans[i].offset + spans[i].length);
      const bytes = utf8Length(slice);
      if (bytes !== tokens[i].length) {
        return `token ${i} (${syntaxNameOf(tokens[i].style)}): slice is ${bytes} UTF-8 bytes `
             + `but the core reported ${tokens[i].length}`
             + ` [unit ${spans[i].offset}+${spans[i].length}]`;
      }
    }

    // Token count must match too, otherwise the loop above stopped early.
    if (spans.length !== tokens.length) {
      return `produced ${spans.length} spans from ${tokens.length} tokens`;
    }
    return '';
  }
}

/** UTF-8 length in bytes of an ArkTS (UTF-16) string. */
export function utf8Length(text: string): number {
  let bytes = 0;
  let i = 0;
  while (i < text.length) {
    const code = text.charCodeAt(i);
    if (code < 0x80) {
      bytes += 1;
      i += 1;
    } else if (code < 0x800) {
      bytes += 2;
      i += 1;
    } else if (code >= 0xD800 && code <= 0xDBFF && i + 1 < text.length) {
      const next = text.charCodeAt(i + 1);
      if (next >= 0xDC00 && next <= 0xDFFF) {
        bytes += 4;
        i += 2;
        continue;
      }
      bytes += 3;
      i += 1;
    } else {
      bytes += 3;
      i += 1;
    }
  }
  return bytes;
}

/** Stable name for a syntax class, for audit messages. */
function syntaxNameOf(style: number): string {
  return SyntaxStyle[style] !== undefined ? SyntaxStyle[style] : `style ${style}`;
}

/**
 * Build a lookup from UTF-8 byte offset to UTF-16 index for `text`.
 *
 * The returned function is exact for any offset that falls on a UTF-8 character
 * boundary, which is the only kind the lexer produces.  For an offset inside a
 * multi-byte sequence it returns the index of the character that contains it,
 * which is the sane answer for a malformed boundary.
 *
 * Walks by code point rather than by code unit so that astral characters (emoji,
 * rare CJK) advance the byte count by 4 and the unit count by 2.  Both units of a
 * surrogate pair are recorded with the *same* byte offset, since they share a
 * starting position; advancing the byte count between them shifts every following
 * span by one unit.
 */
function utf8ByteToUtf16Index(text: string): (byteOffset: number) => number {
  // byteAt[unit] = number of UTF-8 bytes before this UTF-16 index.
  const bytesBefore: number[] = [];
  let bytes = 0;
  let i = 0;

  while (i < text.length) {
    bytesBefore.push(bytes);
    const code = text.charCodeAt(i);

    if (code < 0x80) {
      bytes += 1;
      i += 1;
    } else if (code < 0x800) {
      bytes += 2;
      i += 1;
    } else if (code >= 0xD800 && code <= 0xDBFF && i + 1 < text.length) {
      const next = text.charCodeAt(i + 1);
      if (next >= 0xDC00 && next <= 0xDFFF) {
        // Surrogate pair: ONE code point, 4 bytes, 2 UTF-16 units.
        //
        // The byte count must be recorded the same for BOTH units, because both
        // start at the same byte position.  Advancing the count before recording
        // the trailing unit (which an earlier version did) made every astral
        // character one unit too wide, so a span list that should tile the string
        // exactly fell one unit short -- caught by the startup audit on an emoji
        // sample, and invisible on any ASCII-only test.
        bytesBefore.push(bytes);
        bytes += 4;
        i += 2;
        continue;
      }
      bytes += 3;
      i += 1;
    } else {
      bytes += 3;
      i += 1;
    }
  }
  bytesBefore.push(bytes);

  return (byteOffset: number): number => {
    if (byteOffset <= 0) {
      return 0;
    }
    // Linear scan: dialogue lines are short, and a binary search would add more
    // code than it saves.  The array is ascending by construction.
    for (let unit = 0; unit < bytesBefore.length; unit++) {
      if (bytesBefore[unit] >= byteOffset) {
        return unit;
      }
    }
    return text.length;
  };
}

/** What a copy produces: the structured block plus a text form for the OS clipboard. */
export interface ClipboardPayload {
  entries: NativeClipEntry[];
  text: string;
}

/**
 * Render clipboard entries as ASS dialogue lines.
 *
 * The format matches what Aegisub writes to the clipboard for "Copy lines", so
 * pasting into a desktop Aegisub (or into a text editor, where it is at least
 * readable) behaves as expected.
 */
export function Index_dumpClip(entries: NativeClipEntry[]): string {
  let out = '';
  for (const e of entries) {
    out += e.comment ? 'Comment: ' : 'Dialogue: ';
    out += `${e.layer},${formatClipTime(e.start)},${formatClipTime(e.end)},`;
    out += `${e.style},${e.actor},${e.marginL},${e.marginR},${e.marginV},${e.effect},${e.text}`;
    out += '\n';
  }
  return out;
}

/**
 * Whether two lines hold the same values in every field the undo history restores.
 *
 * Used to tell "this line changed" from "the edit cancelled out".  The distinction matters because a
 * recorded step whose inverse does nothing is worse than no step at all: the user presses undo, the
 * document does not move, and there is no way to tell that anything happened.
 *
 * The stable `id` is deliberately **not** compared.  Two lines with the same text and different ids
 * are the same picture on screen, and an edit that only moved an id is not one the user can see.
 */
export function Index_lineEquals(a: NativeLine, b: NativeLine): boolean {
  return a.comment === b.comment
    && a.layer === b.layer
    && a.marginL === b.marginL
    && a.marginR === b.marginR
    && a.marginV === b.marginV
    && a.start === b.start
    && a.end === b.end
    && a.style === b.style
    && a.actor === b.actor
    && a.effect === b.effect
    && a.text === b.text;
}

/**
 * Turn a line's recorded prior state back into a line the undo path can write.
 *
 * The `id` is 0 because the kernel assigns identity, not the caller: the restored line is a new line
 * as far as the document is concerned, and pretending otherwise would let a stale id outlive the line
 * it named.
 */
export function Index_lineFromState(state: NativeLineState): NativeLine {
  return {
    id: 0,
    comment: state.comment !== 0,
    layer: state.layer,
    marginL: state.marginL,
    marginR: state.marginR,
    marginV: state.marginV,
    start: state.start,
    end: state.end,
    style: state.style,
    actor: state.actor,
    effect: state.effect,
    text: state.text
  };
}

/** h:mm:ss.cc, the ASS time format. */
function formatClipTime(ms: number): string {
  const total = Math.max(0, Math.floor(ms));
  const hours = Math.floor(total / 3600000);
  const minutes = Math.floor((total % 3600000) / 60000);
  const seconds = Math.floor((total % 60000) / 1000);
  const centis = Math.floor((total % 1000) / 10);
  const pad = (n: number, width: number): string => {
    let s = `${n}`;
    while (s.length < width) {
      s = `0${s}`;
    }
    return s;
  };
  return `${hours}:${pad(minutes, 2)}:${pad(seconds, 2)}.${pad(centis, 2)}`;
}
