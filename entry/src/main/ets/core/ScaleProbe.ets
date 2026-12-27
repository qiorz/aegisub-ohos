// Aegisub on OHOS -- the scale probe, moved out of the page.
//
// ## Why this is its own file
//
// `Index.ets` had grown to four thousand lines and a hundred and eight methods, and the probe was the
// part being edited most often -- every measurement in this work touched it.  That combination is what
// produced a real accident: a "delete from this marker to that marker" cleanup, whose end marker
// occurred many times in the file, removed three thousand lines including `build()`.  The source was
// recovered from the ArkTS compiler cache, but the lesson is that **a file which is only ever edited
// surgically should not be four thousand lines long**.
//
// So the probe lives here.  It has no UI: it drives the core and the page through `ScaleProbeHost`,
// which is the small surface it actually needs, and it can therefore be read and changed without
// going near the page's layout code.
//
// ## What it measures, and why each number is here
//
//   * the **refresh curve** (1000 / 2000 / 4000 / 8000 lines) -- a linear cost and a constant one are
//     different problems, and only the curve says which;
//   * **edit + refresh**, which is what a user actually feels while typing;
//   * which **path** the refresh took, asserted rather than inferred from a time -- a fast machine
//     makes the expensive path look cheap;
//   * the **undo history's memory**, which time alone hid: one to two milliseconds per step looked
//     healthy while the cost was 1136 KB per step;
//   * whether **undo still restores** what it claims, on the edits a user makes.
//
// Every one of those is a claim that has been wrong at least once in this port, and every one is
// checked rather than described.

import { hilog } from '@kit.PerformanceAnalysisKit';
import { fileIo } from '@kit.CoreFileKit';
import { NativeLine, NativeStyle, NativeInfo, NativeSummary } from './NativeTypes';

const DOMAIN = 0xA361;
const TAG = 'Aegisub';

/// What the probe needs from the page it is measuring.
///
/// Deliberately narrow and mostly read-only: the probe drives the document and then **asks** what
/// happened, rather than reaching into the page.  The three mutable members are the page's own
/// bookkeeping about the last refresh -- which path it took and how many whole-document fetches it has
/// made -- and they exist because a timing figure alone cannot say which path ran.
export interface ScaleProbeHost {
  /// ---------------------------------------------------------------------------
  /// Methods, not `readonly` properties, and that is the fix for a real fault.
  /// ---------------------------------------------------------------------------
  /// The members below were `readonly x: T` properties, and the adapter implemented them as getters.
  /// ArkTS then treated the interface member as a **data field**: the getter was never invoked and reads
  /// returned an unassigned field instead of the page's value.  The page's flag read `1` while the probe
  /// read `0`, and two numeric arguments printed as nothing -- two unrelated-looking faults with one
  /// cause.
  ///
  /// A read counter on the page's accessor proved it: the probe read the flag twice and the accessor ran
  /// **zero** times.  Renaming the members did not help, which ruled out a name collision and left the
  /// property-vs-field distinction as the remaining explanation.
  ///
  /// A **method** cannot be satisfied by an unassigned field, so this design makes the fault impossible
  /// rather than fixing this instance of it.  Everything it returns is the page's value at the moment of
  /// the call -- which is what a probe needs anyway, since it reads these *after* asking for a refresh.
  core(): ScaleProbeCore;
  /// Where the fixture scripts are written: the page's cache directory.
  cacheDir(): string;
  /// How many rows the list currently holds; the probe checks this against what it asked for.
  rowCount(): number;
  /// True when the last `refresh()` rebuilt from the whole document rather than incrementally.
  lastRefreshFull(): boolean;
  /// How many whole-document fetches have happened; a counter, so "from the cache" is provable.
  refreshFetches(): number;
  /// How many rows the shadow index holds.  Compared against the line count to decide the refresh path.
  cachedRowCount(): number;
  /// Whether the kernel's change record can describe the last edit as line indices.
  changesComplete(): boolean;
  /// Ask the page to resynchronise.  The thing under test.
  refresh(): void;
  /// Strip override tags from a line, as the list renders it.
  ///
  /// Passed in rather than imported: the page imports this file, so reaching back the other way would
  /// make a cycle.  It also lets the probe compare the current implementation with the one it replaced
  /// without this file knowing either of them by name.
  stripTags(text: string): string;
  /// The implementation `stripTags` replaced, kept for that comparison only.
  stripTagsReference(text: string): string;
}

/// The `AegisubCore` surface the probe uses.  Declared structurally so this file does not depend on
/// the page's imports.
export interface ScaleProbeCore {
  openFile(path: string): void;
  lines(): NativeLine[];
  lineCount(): number;
  setLineText(index: number, text: string): void;
  insertLine(index: number): number;
  removeLine(index: number): void;
  removeLines(ids: number[]): number;
  undo(): boolean;
  redo(): boolean;
  styles(): NativeStyle[];
  info(): NativeInfo[];
  summary(): NativeSummary;
  processRssKb(): number;
  readonly undoDepth: number;
  readonly canUndo: boolean;
  readonly canRedo: boolean;
}

/// The scale probe.  One instance per run; it holds no state between runs.
export class ScaleProbe {
  private readonly host: ScaleProbeHost;

  constructor(host: ScaleProbeHost) {
    this.host = host;
  }

  /// Two digits, for building ASS timestamps in the scale fixture.
  ///
  /// Kept tiny and separate because the fixture writes ten thousand of them: string padding through
  /// `padStart` would be fine, but this makes the formatter's cost visible if it ever matters.
  private static twoDigits(n: number): string {
    return n < 10 ? `0${n}` : `${n}`;
  }

  /// Write a script of `count` dialogue lines and open it.
  ///
  /// The fixture is built by **writing a script and opening it**, not by pasting line after line.
  ///
  /// Pasting was the first approach and it was a mistake worth recording: it exercises the edit path
  /// ten thousand times to create data that only needs to exist, so the setup was far more expensive
  /// than anything being measured -- and when it appeared to hang, the cause was ambiguous between the
  /// paste path and the measurement, which cost several rounds to untangle.
  ///
  /// Opening a file is also what a user does, and it goes through the parser the rest of the suite
  /// already covers.
  buildLines(count: number): void {
    let text = '[Script Info]\nScriptType: v4.00+\nPlayResX: 1280\nPlayResY: 160\n\n' +
      '[V4+ Styles]\n' +
      'Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, ' +
      'BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, ' +
      'BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n' +
      'Style: Default,Arial,72,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,' +
      '0,0,0,0,100,100,0,0,1,2,0,2,10,10,8,1\n\n' +
      '[Events]\n' +
      'Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n';
    for (let i = 0; i < count; i++) {
      // Override tags in the text, so the row build has real work to do: `stripTags` runs per line.
      text += `Dialogue: 0,0:00:${ScaleProbe.twoDigits(i % 60)}.00,0:00:${ScaleProbe.twoDigits((i + 1) % 60)}.90,`
        + `Default,,0,0,0,,{\\i1}line ${i}{\\i0} of the scale fixture\n`;
    }

    const path = `${this.host.cacheDir()}/scale-fixture.ass`;
    const start = Date.now();
    try {
      const file = fileIo.openSync(path,
        fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
      try {
        fileIo.writeSync(file.fd, text);
      } finally {
        fileIo.closeSync(file);
      }
      this.host.core().openFile(path);
      // The line count is the assertion that the fixture is what was asked for: a script that opened
      // and parsed to nothing would otherwise look like a very fast measurement.
      hilog.info(DOMAIN, TAG,
                 'scale: built %{public}d lines by writing and opening a script in %{public}d ms (document has %{public}d)',
                 count, Date.now() - start, this.host.core().lines().length);
    } catch (error) {
      const detail = error instanceof Error ? error.message : `${error}`;
      hilog.error(DOMAIN, TAG, 'scale: could not build the fixture: %{public}s', `${detail}`);
    }
  }

  /// Measure `refresh()` at increasing sizes and report the shape of the curve.
  ///
  /// Reported as a curve rather than a single number on purpose: a cost that grows linearly with the
  /// line count is a different problem from one that is constant, and only the curve says which.
  measure(): void {
    this.measureRefreshCurve();
    this.measureInteraction();
    this.assertRefreshPaths();
    this.measureUndoMemory();
    // -------------------------------------------------------------------------
    // Does undo still work?  Measured, not assumed.
    // -------------------------------------------------------------------------
    // The history changed from "a copy of the document" to "a list of the lines that moved", which is a
    // different mechanism and needs its own evidence.  A wrong inverse restores the wrong text, and that
    // looks like a refresh fault rather than a history fault -- so each case states what should come back
    // and then reads it.
    this.assertStripTagsUnchanged();
    this.assertUndoCorrectness();
  }

  /// The refresh curve, one document per size.
  private measureRefreshCurve(): void {
    // ---------------------------------------------------------------------
    // From small to large, measuring at each size.
    // ---------------------------------------------------------------------
    // The first version **grew** the document -- build 1000, then 4000, then 10000 -- and that was wrong
    // twice over.  `buildLines` writes a script and opens it, which *replaces* the document, so asking it
    // for a further three thousand lines produced a document of three thousand; the run reported
    // `refresh with 4000 lines ... (rows 3000)`.  The row count disagreed with the label, which is the
    // only reason the mistake was visible at all.
    //
    // Measuring the same document at four sizes is not possible, so the curve is built the honest way:
    // one document per size, each measured on its own.
    const sizes = [1000, 2000, 4000, 8000];
    for (const size of sizes) {
      const buildStart = Date.now();
      this.buildLines(size);
      const buildMs = Date.now() - buildStart;

      // Three runs, and the smallest is reported: the first call after a build carries whatever
      // allocation the runtime has not finished, and a mean would hide the steady state.  The same rule
      // applies on both sides of the change being made.
      let best = Number.MAX_SAFE_INTEGER;
      for (let run = 0; run < 3; run++) {
        const start = Date.now();
        this.host.refresh();
        const elapsed = Date.now() - start;
        if (elapsed < best) { best = elapsed; }
      }

      // The row count is printed **and checked**: a measurement whose label and content disagree is how
      // the growth bug above stayed plausible for a run.
      const rows = this.host.rowCount();
      const consistent = rows === size;
      // One conversion per value, and **one argument per placeholder**.
      //
      // The previous version of this line declared five placeholders and passed four arguments.  The call
      // threw, the throw landed in the loop that had just made the measurement, and `refresh()` -- the
      // thing being measured -- never ran at all.  The run then reported "rows 0, refresh 0 ms", which
      // reads like a broken incremental branch and was a broken log statement.  It cost several rounds to
      // tell those apart, which is the whole argument for checking argument counts.
      const mismatch = consistent ? '' : ' MISMATCH';
      hilog.info(DOMAIN, TAG,
                 'scale: %{public}d lines, built %{public}d ms, rows %{public}d%{public}s, refresh %{public}d ms',
                 size, buildMs, rows, mismatch, best);
      if (!consistent) {
        hilog.error(DOMAIN, TAG,
                    'scale: CHECK FAILED -- the fixture has %{public}d lines but %{public}d were asked for, so this measurement is not of what it claims',
                    rows, size);
      }
    }
  }

  /// One edit, then the screen catching up -- the pair a user actually feels.
  private measureInteraction(): void {
    // -------------------------------------------------------------------------
    // The number the user actually feels: one edit, then the screen catching up.
    // -------------------------------------------------------------------------
    // `refresh()` on its own is a component of that, not the thing itself.  What a person experiences
    // while typing is "change a line, see the list change", so that pair is what is measured here -- and
    // it is the pair the incremental path is supposed to improve.
    const rows = this.host.rowCount();
    hilog.info(DOMAIN, TAG, 'scale: measuring edit+refresh at %{public}d lines', rows);
    const rounds = 20;
    const interactionStart = Date.now();
    for (let i = 0; i < rounds; i++) {
      // A different line each time, spread through the document, so the row being changed is never the
      // same one twice and no cache can make the measurement flattering.
      this.host.core().setLineText((i * 397) % rows, `{\\i1}typed ${i}{\\i0}`);
      this.host.refresh();
    }
    const interactionMs = Date.now() - interactionStart;
    hilog.info(DOMAIN, TAG,
               'scale: %{public}d edit+refresh rounds took %{public}d ms (%{public}d ms each)',
               rounds, interactionMs, Math.round(interactionMs / rounds));
  }

  /// Which path the refresh took, asserted rather than inferred.
  private assertRefreshPaths(): void {
    // ---------------------------------------------------------------------
    // Which path the refresh took, asserted rather than assumed.
    // ---------------------------------------------------------------------
    // The whole point of the cache is that a one-line edit does **not** fetch the document.  A timing
    // figure alone cannot show that: a fast machine makes the expensive path look cheap, and the earlier
    // version of this work produced a number that looked fine while the cost had not moved at all.  So
    // the path is checked directly, on the same edit the timing measured.
    this.host.core().setLineText(4, '{\\i1}path check{\\i0}');
    this.host.refresh();
    if (this.host.lastRefreshFull()) {
      hilog.error(DOMAIN, TAG,
        'scale: CHECK FAILED -- a one-line edit took the whole-document path, so the cache is not being used');
    }
    else {
      hilog.info(DOMAIN, TAG,
        'scale: a one-line edit refreshed without reading the document (incremental path)');
    }

    // And the negative: a change that moves lines **must** take the whole-document path, because the row
    // indices no longer mean what the cache says they mean.
    //
    // Two independent readings, because either alone can be satisfied for the wrong reason:
    //
    //   * the **flag**, which says which path `refresh()` took -- restored now that the adapter can read
    //     it.  It was unreadable for a while: a getter read as a property across a class boundary comes
    //     back `undefined` in ArkTS, so the flag read false while the page itself read true.  Two wrong
    //     explanations (a name collision, and the interface treating members as fields) were ruled out by
    //     experiment before that one was found; see the note on `Index`'s accessors.
    //   * the **rows**, which are the consequence: the list must end up agreeing with the document about
    //     how many lines there are.  Had the incremental path been taken it would still hold the old
    //     count.
    //
    // If the two ever disagree again, that is itself the finding -- it would mean the flag no longer
    // describes what the refresh did.
    const rows = this.host.rowCount();
    const removedId = this.host.core().lines()[10].id;
    this.host.core().removeLines([removedId]);
    this.host.refresh();
    const tookWholeDocument = this.host.lastRefreshFull();
    const rowsAfterRemoval = this.host.rowCount();
    const linesAfterRemoval = this.host.core().lineCount();
    if (rowsAfterRemoval !== linesAfterRemoval) {
      hilog.error(DOMAIN, TAG,
        'scale: CHECK FAILED -- after a removal the list holds %{public}d rows but the document has %{public}d lines, so the refresh did not rebuild it',
        rowsAfterRemoval, linesAfterRemoval);
    }
    else if (rowsAfterRemoval !== rows - 1) {
      // Named, so "the assertion did not run" cannot pass as "the assertion held".
      hilog.error(DOMAIN, TAG,
        'scale: CHECK UNVERIFIED -- the list agrees with the document (%{public}d) but the removal did not register, so this assertion was not exercised',
        rowsAfterRemoval);
    }
    else if (!tookWholeDocument) {
      hilog.error(DOMAIN, TAG,
        'scale: CHECK FAILED -- the list rebuilt correctly (%{public}d rows) but the refresh reported the incremental path, so the flag no longer describes what happened',
        rowsAfterRemoval);
    }
    else {
      hilog.info(DOMAIN, TAG,
        'scale: a removal correctly took the whole-document path (%{public}d rows, matching the document)',
        rowsAfterRemoval);
    }
    this.host.core().undo();
    this.host.refresh();
    this.host.refresh();

    // ---------------------------------------------------------------------
    // The cached path on its own, measured against the whole-document path.
    // ---------------------------------------------------------------------
    // The curve above is the **whole-document** path, because each fixture has a different line count and
    // the cache is therefore rebuilt every time.  That is the right thing to publish as "the list refresh
    // cost", but it is not the path a keystroke takes.  Measuring them side by side is what makes the
    // difference a number rather than a claim.
    const fullStart = Date.now();
    this.host.refresh();
    const fullMs = Date.now() - fullStart;

    // An edit, then the refresh the UI would do for it.
    this.host.core().setLineText(6, '{\\i1}cache probe{\\i0}');
    const incrementalStart = Date.now();
    this.host.refresh();
    const incrementalMs = Date.now() - incrementalStart;

    // A refresh with no edit at all: the cache should make this nearly free, and if it does not, the
    // cache is being rebuilt for no reason.
    const idleStart = Date.now();
    this.host.refresh();
    const idleMs = Date.now() - idleStart;

    const rowsNow = this.host.rowCount();
    hilog.info(DOMAIN, TAG,
      'scale: at %{public}d lines -- whole document %{public}d ms, after an edit %{public}d ms, with no edit %{public}d ms',
      rowsNow, fullMs, incrementalMs, idleMs);

    // ---------------------------------------------------------------------
    // Where the incremental path's remaining time goes, measured part by part.
    // ---------------------------------------------------------------------
    // "37 ms after an edit" is a total, and a total does not say what to change.  `refreshChrome()` is
    // called by both paths and fetches six things unconditionally.  Timing each of them separately is
    // what turned "make the chrome lazy" from a guess into a target -- and it showed the guess was
    // wrong: five of the six cost 0 ms and one, `summary()`, cost 32 ms because it recomputed the
    // character count by walking every character of every line.
    //
    // Reported for the same document, in the same run, so the numbers can be compared with each other --
    // cross-run absolute times on this emulator are not comparable, which an earlier round established
    // the hard way.
    const t0 = Date.now();
    const styleCount = this.host.core().styles().length;
    const t1 = Date.now();
    const infoCount = this.host.core().info().length;
    const t2 = Date.now();
    this.host.core().summary();
    const t3 = Date.now();
    const undoFlags = (this.host.core().canUndo ? 1 : 0) + (this.host.core().canRedo ? 1 : 0);
    const t4 = Date.now();
    // Read twice and print both, because a single read here printed **nothing** while the same member
    // read correctly a few lines later in the same run -- the removal check compares two reads of it and
    // passes, so the value is certainly reachable.  The difference between the working read and this one
    // is that this is the *first* read of that member in the run.
    //
    // Printing both readings is the honest way to record that: the first number states the observation,
    // and the second says whether "first read" really is the difference, rather than leaving a comment to
    // be believed.  If they agree, the cause is something else and this line will show it.
    const fetchesFirst = this.host.refreshFetches();
    const fetchesAgain = this.host.refreshFetches();
    hilog.info(DOMAIN, TAG,
      'scale: whole-document fetches so far: %{public}d (read again: %{public}d)',
      fetchesFirst, fetchesAgain);
    hilog.info(DOMAIN, TAG,
      'scale: chrome at %{public}d lines -- styles(%{public}d) %{public}d ms, info(%{public}d) %{public}d ms, summary %{public}d ms, undo flags %{public}d',
      rowsNow, styleCount, t1 - t0, infoCount, t2 - t1, t3 - t2, t4 - t3);
    // Read so the compiler does not treat the measurement as dead code.
    void undoFlags;

    // -----------------------------------------------------------------
    // What remains after the chrome, and why it is not the chrome.
    // -----------------------------------------------------------------
    // `summary` itself is 0 ms now that the kernel caches the character count.  What is left after an
    // edit is **ArkUI's reactivity, not the kernel**: a refresh with nothing to do takes 2-3 ms, while
    // the same `refreshChrome` costs 24-28 ms the moment an edit makes `modified` change.  That was
    // established by measuring the six reads (0 ms), the six `@State` assignments (0 ms) and the
    // function as a whole (24 ms) separately -- the difference is the framework reacting to a state
    // change that really happened.  It is recorded here because a later reader will otherwise assume
    // the remaining time is in the kernel, where it is not.
    if (this.host.lastRefreshFull() === false && incrementalMs >= fullMs && fullMs > 1) {
      hilog.error(DOMAIN, TAG,
        'scale: CHECK FAILED -- the incremental refresh (%{public}d ms) was not faster than the whole-document one (%{public}d ms)',
        incrementalMs, fullMs);
    }

    void rows;
  }

  /// What the undo history costs in memory, which time alone hid.
  private measureUndoMemory(): void {
    // -------------------------------------------------------------------------
    // What the undo history costs, which time alone hid.
    // -------------------------------------------------------------------------
    // The baseline measured 1136 KB **per step** on a ten-thousand-line script, because every step was a
    // full `native.clone`.  Time said one to two milliseconds and looked healthy, which is why memory is
    // the measurement that decides this.
    const before = this.host.core().processRssKb();
    const edits = 50;
    const rows = this.host.rowCount();
    for (let i = 0; i < edits; i++) {
      this.host.core().setLineText((i * 131) % rows, `{\\i1}churn ${i}{\\i0}`);
    }
    const after = this.host.core().processRssKb();
    const perEdit = before > 0 && after > 0 ? Math.round((after - before) / edits) : -1;
    hilog.info(DOMAIN, TAG,
               'scale: %{public}d edits changed RSS by %{public}d KB (%{public}d KB per step), stack %{public}d',
               edits, after - before, perEdit, this.host.core().undoDepth);
    if (before <= 0 || after <= 0) {
      // Named, so an unreadable RSS cannot arrive looking like a zero cost.
      hilog.warn(DOMAIN, TAG,
                 'scale: RSS NOT AVAILABLE (%{public}d -> %{public}d KB), the memory cost was not measured',
                 before, after);
    }
    else if (perEdit === 0) {
      // Zero growth is a real and expected result for an incremental history, but it must be stated as a
      // measurement rather than left to look like a failure to measure.
      hilog.info(DOMAIN, TAG,
                 'scale: the undo history grew by less than one kilobyte per step, so it is storing the changed lines and not the document');
    }

    this.host.refresh();
    hilog.info(DOMAIN, TAG, 'scale: SCALE PROBE DONE with %{public}d rows', this.host.rowCount());
  }

  /// Check the rewritten `stripTags` against the version it replaced, on real lines.
  ///
  /// The rewrite was made because `stripTags` turned out to be most of the whole-document refresh's cost
  /// -- 140-230 ms of ~250 ms at eight thousand lines -- and a faster text function is exactly the kind of
  /// change that silently alters behaviour.  Comparing against the old implementation on the document's
  /// own lines is what makes "equivalent" a measurement rather than a claim.
  ///
  /// The awkward cases are included deliberately: an escape **before** a tag, one **inside** a tag (where
  /// the two implementations could plausibly differ), an unmatched brace, and a trailing backslash.
  assertStripTagsUnchanged(): void {
    const cases: string[] = [
      'plain text with no markup at all',
      '{\\i1}italicised{\\i0} text',
      'a line\\Nbroken in two',
      'a\\hhard space',
      '{\\i1}both{\\i0} kinds\\Nof thing',
      '\\N before any tag',
      '{\\i1\\N}escape inside a tag',
      'unmatched { brace',
      'unmatched } brace',
      'trailing backslash \\',
      '{}',
      '{\\i1}',
      '',
    ];
    // And the document's own lines, which are the ones the list actually renders.
    const lines = this.host.core().lines();
    for (let i = 0; i < lines.length && i < 200; i += 7) {
      cases.push(lines[i].text);
    }

    let mismatches = 0;
    for (const text of cases) {
      const now = this.host.stripTags(text);
      const before = this.host.stripTagsReference(text);
      if (now !== before) {
        ++mismatches;
        hilog.error(DOMAIN, TAG, 'scale: stripTags differs -- in "%{public}s"', text);
        hilog.error(DOMAIN, TAG, 'scale: new "%{public}s" vs old "%{public}s"', now, before);
      }
    }
    if (mismatches === 0) {
      hilog.info(DOMAIN, TAG,
        'scale: stripTags CHECK PASSED -- identical to the version it replaced on %{public}d cases, including the own lines of the document',
        cases.length);
    }
    else {
      hilog.error(DOMAIN, TAG,
        'scale: stripTags CHECK FAILED -- %{public}d of %{public}d cases differ, so the rewrite changed behaviour',
        mismatches, cases.length);
    }

    // ---------------------------------------------------------------------
    // And which one is **faster**, measured rather than assumed.
    // ---------------------------------------------------------------------
    // The rewrite was made on the reasoning that per-character string concatenation is quadratic.  That
    // reasoning is sound and was still not enough to know the outcome: the whole-document build measured
    // **slower** after the change on the first run, which is why the two are timed side by side here
    // instead of trusting the argument.  Both run over the same real lines, several passes, and the
    // smallest of each is reported so a scheduling hiccup does not decide it.
    const sample: string[] = [];
    for (let i = 0; i < lines.length && i < 2000; i++) {
      sample.push(lines[i].text);
    }
    let bestNew = Number.MAX_SAFE_INTEGER;
    let bestOld = Number.MAX_SAFE_INTEGER;
    for (let pass = 0; pass < 5; pass++) {
      const newStart = Date.now();
      for (const text of sample) {
        this.host.stripTags(text);
      }
      const newMs = Date.now() - newStart;
      if (newMs < bestNew) { bestNew = newMs; }

      const oldStart = Date.now();
      for (const text of sample) {
        this.host.stripTagsReference(text);
      }
      const oldMs = Date.now() - oldStart;
      if (oldMs < bestOld) { bestOld = oldMs; }
    }
    hilog.info(DOMAIN, TAG,
      'scale: stripTags over %{public}d lines -- rewrite %{public}d ms, the version it replaced %{public}d ms',
      sample.length, bestNew, bestOld);
    if (bestNew > bestOld) {
      hilog.error(DOMAIN, TAG,
        'scale: CHECK FAILED -- the rewrite is slower than what it replaced (%{public}d vs %{public}d ms), so the reasoning behind it was wrong even though the result is identical',
        bestNew, bestOld);
    }
  }

  /// Show that the incremental history restores what it claims, on the edits a user makes.
  private assertUndoCorrectness(): void {
    const core = this.host.core();
    const problems: string[] = [];
    hilog.info(DOMAIN, TAG, 'undo: checking edit, remove, insert and a bulk removal');

    // --- one line, edited then undone -------------------------------------
    const original = core.lines()[3].text;
    core.setLineText(3, '{\\i1}replacement{\\i0}');
    if (core.lines()[3].text !== '{\\i1}replacement{\\i0}') {
      problems.push('the edit did not take effect, so undo cannot be judged');
    }
    core.undo();
    const restored = core.lines()[3].text;
    if (restored !== original) {
      problems.push(`undo restored "${restored}" instead of "${original}"`);
    }

    // --- redo puts the edit back ------------------------------------------
    core.redo();
    if (core.lines()[3].text !== '{\\i1}replacement{\\i0}') {
      problems.push('redo did not reapply the edit');
    }
    core.undo();

    // --- a line removed, then undone --------------------------------------
    const beforeCount = core.lines().length;
    const removedText = core.lines()[5].text;
    core.removeLine(5);
    if (core.lines().length !== beforeCount - 1) {
      problems.push('the removal did not take effect');
    }
    core.undo();
    const afterCount = core.lines().length;
    if (afterCount !== beforeCount) {
      problems.push(`undo of a removal left ${afterCount} lines, expected ${beforeCount}`);
    }
    else if (core.lines()[5].text !== removedText) {
      problems.push('undo of a removal restored the wrong text at that index');
    }

    // --- a line inserted, then undone -------------------------------------
    const countBeforeInsert = core.lines().length;
    core.insertLine(2);
    if (core.lines().length !== countBeforeInsert + 1) {
      problems.push('the insertion did not take effect');
    }
    core.undo();
    if (core.lines().length !== countBeforeInsert) {
      problems.push('undo of an insertion left the line behind');
    }

    // --- many lines removed at once, then undone --------------------------
    // The case that needs the descending order: an ascending record would reinsert into a document that
    // had already shifted, and the lines would come back in the wrong places.  Checked by comparing the
    // whole document's text, not just the count.
    const textBefore = core.lines().map((l: NativeLine): string => l.text).join('|');
    const countBeforeBulk = core.lines().length;
    // **Stable ids, not indices.**  `removeLines` looks each entry up by id, so passing indices made every
    // lookup miss and the kernel -- correctly -- removed nothing.  The check below caught it by reporting
    // "removed 0 lines, not 8", which a count-free assertion would have accepted as a pass.
    const bulkIds: number[] = [];
    for (let i = 1; i <= 8; i++) {
      bulkIds.push(core.lines()[i].id);
    }
    core.removeLines(bulkIds);
    const countAfterBulk = core.lines().length;
    hilog.info(DOMAIN, TAG, 'undo: bulk removal %{public}d -> %{public}d lines (stack %{public}d)',
               countBeforeBulk, countAfterBulk, core.undoDepth);
    if (countAfterBulk !== countBeforeBulk - 8) {
      problems.push(`the bulk removal removed ${countBeforeBulk - countAfterBulk} lines, not 8`);
    }
    // The count is compared to the count that was actually read, not derived by splitting the joined
    // text: an earlier version did `textBefore.split('|').length - 8`, which counts pipes rather than
    // lines and silently produced a number that had nothing to do with the document.
    const didUndo = core.undo();
    if (!didUndo) {
      problems.push('the bulk removal could not be undone at all');
    }
    const linesAfter = core.lines();
    const textAfter = linesAfter.map((l: NativeLine): string => l.text).join('|');
    if (textAfter !== textBefore) {
      // Reported with the counts and the first difference, because "did not restore exactly" on its own
      // does not say whether lines are missing, reordered, or altered.
      const before = textBefore.split('|');
      let firstDiff = -1;
      const shorter = Math.min(before.length, textAfter.split('|').length);
      for (let i = 0; i < shorter; i++) {
        if (before[i] !== textAfter.split('|')[i]) { firstDiff = i; break; }
      }
      hilog.error(DOMAIN, TAG,
        'undo: bulk restore %{public}d lines vs %{public}d expected, first difference at %{public}d',
        linesAfter.length, countBeforeBulk, firstDiff);
      problems.push(`undo of a bulk removal did not restore the document exactly (${linesAfter.length} lines, expected ${countBeforeBulk}, first difference at index ${firstDiff})`);
    }

    if (problems.length > 0) {
      for (const problem of problems) {
        hilog.error(DOMAIN, TAG, 'undo CHECK FAILED: %{public}s', problem);
      }
    }
    else {
      hilog.info(DOMAIN, TAG,
                 'undo CHECK PASSED: edit, remove, insert and an eight-line bulk removal all reverse exactly');
    }
  }
}
