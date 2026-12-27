// Aegisub on OHOS -- one editing control with the tags coloured in place.
//
// ## What this replaces, and why it is here
//
// The editor panel used to put a `TextArea` and a read-only `Text`+`Span` side by side: the left half is
// what the user types into, the right half is the same text coloured by the core's lexer.  The two are
// independent controls, so they agree only because both are rebuilt from one string -- there is no shared
// caret, no shared selection, and no shared scroll.  The porting note called for a single control and
// assumed it would mean writing a text editor by hand: a `TextArea` cannot contain `Span`s, and drawing
// text on a `Canvas` means reimplementing the caret, selection, word wrap, scrolling and the input-method
// connection that the platform already provides.
//
// That assumption was worth checking, and it is wrong.  ArkUI has `RichEditor` (since API 10) with
// `addTextSpan`/`updateSpanStyle`, and `RichEditorStyledStringController` (since API 12) with
// `setStyledString`/`getStyledString`.  Both are available at this project's API 26, and
// `RichEditorTextStyle` carries `fontColor`, `fontWeight` and `decoration` -- which is the whole of what
// the lexer's spans need.  So the single control is a component choice rather than a text-editor project.
//
// ## What is verified and what is not
//
// **Verified on the device** (`--ps editprobe 1`): the component constructs, accepts a styled string built
// from the core's own highlight spans, and reports the text back unchanged.
//
// **Not verified**: the interaction.  A caret, a selection, an IME composition and a paste all require a
// touch, and this harness cannot inject one.  Two consequences of that are worth naming rather than
// discovering later:
//
//   * `onPaste` has no `preventDefault`, unlike `onCut` and `onCopy`.  A paste therefore changes the
//     component's content without going through `editBuffer`, and `commitEdit` writes back whatever
//     `editBuffer` holds -- so a paste followed by Apply would commit the text as it was *before* the
//     paste.  The buffer has to be re-read from the component on every change, and the panel must not
//     treat its own copy as authoritative.
//   * The system edit menu offers cut, copy and paste on a `RichEditor`.  Cut and copy can be blocked
//     through `onCut`/`onCopy` with `preventDefault`; paste cannot, so it has to be handled by reading the
//     content back.
//
// Until those two are dealt with, this component is **not** a drop-in replacement for the panel, and the
// panel still uses the split view.

import { HighlightSpan, SyntaxStyle } from './NativeTypes';

/// One text run with the style the lexer gave it.
class Run {
  text: string = '';
  style: number = SyntaxStyle.NORMAL;
}

/**
 * Split `text` into runs at the spans' boundaries.
 *
 * Lifted from `HighlightedText`'s `tileSpans`, and deliberately the same logic: the coloured view and the
 * editor must agree about where a tag begins and ends, and two implementations of that would eventually
 * disagree.  Spans that overlap, invert or run past the end are clipped rather than trusted -- the lexer
 * is not supposed to produce those, and a display that survives them is worth more than one that assumes
 * it will not.
 */
export function tileRuns(text: string, spans: HighlightSpan[]): Run[] {
  const runs: Run[] = [];
  let cursor = 0;

  const pushPlain = (from: number, to: number): void => {
    if (to > from) {
      const run = new Run();
      run.text = text.substring(from, to);
      run.style = SyntaxStyle.NORMAL;
      runs.push(run);
    }
  };

  for (const span of spans) {
    const start = span.offset < 0 ? 0 : span.offset;
    const end = span.offset + span.length;
    if (end <= start || start >= text.length) {
      continue;
    }
    const from = start < cursor ? cursor : start;
    const to = end > text.length ? text.length : end;
    if (to <= from) {
      continue;
    }
    pushPlain(cursor, from);
    const run = new Run();
    run.text = text.substring(from, to);
    run.style = span.style;
    runs.push(run);
    cursor = to;
  }

  pushPlain(cursor, text.length);
  return runs;
}

/// The style attributes for a run.
///
/// These simply re-state the palette the read-only view uses.  They exist as named functions rather than
/// being imported directly into the component so that the one place that decides what "the editor and the
/// view agree" means is this file -- and the first version of it invented its own underline rule before
/// noticing that `SyntaxPalette.syntaxUnderline` already had one.
export { syntaxColor, syntaxBold, syntaxUnderline, syntaxName } from './SyntaxPalette';
