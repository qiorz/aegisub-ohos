/**
 * Aegisub on OHOS -- render a dialogue line with its syntax highlighting.
 *
 * The token classification comes from the core (Aegisub's own lexer), and the
 * colours from SyntaxPalette.  This component only turns a list of
 * (offset, length, style) runs into ArkUI Spans.
 *
 * Why a custom component rather than a RichEditor: ArkUI's TextArea/TextInput are
 * native text widgets that cannot contain Spans, and RichEditor does not expose
 * per-range styling that survives editing reliably.  So the editable control stays
 * plain and this component provides the coloured view beside it -- which is how
 * the raw text, tags included, becomes readable.
 *
 * The renderer is deliberately tolerant: a span list that does not tile the text
 * exactly must still render the whole string, because a highlighting bug should
 * not make the user's line disappear.
 */

import { HighlightSpan, SyntaxStyle } from '../core/NativeTypes';
import { syntaxBold, syntaxColor, syntaxUnderline } from '../core/SyntaxPalette';

/// One piece of text with one style, after tiling the input.
interface Piece {
  text: string;
  style: SyntaxStyle;
}

/**
 * Turn spans into a gap-free, order-preserving list of pieces covering `text`.
 *
 * A naive implementation walks the span list and slices; that silently drops text
 * whenever the spans do not start at 0, leave a gap, or overlap.  This one always
 * emits the text between the previous end and the next span start, so the output
 * concatenates back to the input no matter how broken the span list is.
 */
export function tileSpans(text: string, spans: HighlightSpan[]): Piece[] {
  const pieces: Piece[] = [];
  let cursor = 0;

  const pushPlain = (from: number, to: number): void => {
    if (to > from) {
      pieces.push({ text: text.substring(from, to), style: SyntaxStyle.NORMAL });
    }
  };

  for (const span of spans) {
    const start = span.offset < 0 ? 0 : span.offset;
    const end = span.offset + span.length;

    // Out-of-range or inverted spans are skipped rather than trusted.
    if (end <= start || start >= text.length) {
      continue;
    }
    // A span that starts before the cursor would overlap the previous one; clip
    // it rather than emitting text twice.
    const from = start < cursor ? cursor : start;
    const to = end > text.length ? text.length : end;
    if (to <= from) {
      continue;
    }

    pushPlain(cursor, from);
    pieces.push({ text: text.substring(from, to), style: span.style });
    cursor = to;
  }

  pushPlain(cursor, text.length);
  return pieces;
}

@Component
export struct HighlightedText {
  /// The exact text the spans index into.
  @Prop text: string = '';
  /// Classification produced by AegisubCore.highlight.
  @Prop spans: HighlightSpan[] = [];
  @Prop fontSize: number = 13;
  /// Upper bound on displayed lines; the rest is ellipsised.
  @Prop maxLines: number = 8;

  build() {
    Text() {
      // The key includes the index and the style so that a change in either
      // rebuilds the Span; ArkUI reuses spans by key.
      ForEach(tileSpans(this.text, this.spans), (piece: Piece, index: number) => {
        Span(piece.text)
          .fontColor(syntaxColor(piece.style))
          .fontWeight(syntaxBold(piece.style) ? FontWeight.Bold : FontWeight.Normal)
          .decoration(syntaxUnderline(piece.style)
            ? { type: TextDecorationType.Underline, color: syntaxColor(piece.style) }
            : { type: TextDecorationType.None })
      }, (piece: Piece, index: number) => `${index}-${piece.style}-${piece.text}`)
    }
    // A monospace face is not cosmetic here: it keeps the coloured view and the
    // plain editor above it at the same width per character, so the two stay
    // visually comparable while typing.
    .fontFamily('monospace')
    .fontSize(this.fontSize)
    .lineHeight(this.fontSize + 6)
    .maxLines(this.maxLines)
    .textOverflow({ overflow: TextOverflow.Ellipsis })
    .width('100%')
  }
}
