/**
 * Aegisub on OHOS -- syntax highlighting colours.
 *
 * The *classification* comes from the core (Aegisub's own dialogue lexer, see
 * agi_doc_highlight).  The colours are a pure front-end decision and live here,
 * mirroring the dark theme the desktop application uses for its edit box so that
 * a line looks the same on both.
 *
 * Contrast note: every colour below is checked against the editor background
 * #1e1f22.  The lexer distinguishes more classes than a reader can hold in mind at
 * once, so the palette groups them: tags, parameters, punctuation, comments,
 * drawings, karaoke, errors.  A class that looks like another class is a bug in
 * this file, not in the lexer.
 */

import { SyntaxStyle } from '../core/NativeTypes';

/** Background of the editor and of the list, for contrast checks. */
export const EDITOR_BACKGROUND = '#1e1f22';

/** Text colour for a syntax class. */
export function syntaxColor(style: SyntaxStyle): string {
  switch (style) {
    // Plain dialogue text: the brightest thing on screen, since it is what the
    // viewer will actually read.
    case SyntaxStyle.NORMAL:
      return '#e8e8e8';

    // `{` and `}` around an override block: dimmer than the tag inside so the
    // eye lands on the tag name.
    case SyntaxStyle.OVERRIDE:
      return '#5f6368';

    // The tag name itself, e.g. `\i`, `\pos`.
    case SyntaxStyle.TAG:
      return '#8ab4f8';

    // Tag arguments, e.g. `1` in `\i1`.
    case SyntaxStyle.PARAMETER:
      return '#f0a35e';

    // `(`, `)`, `,` inside a tag.
    case SyntaxStyle.PUNCTUATION:
      return '#7f858c';

    // `\N` / `\n` / `\h`: visually distinct because a wrong one changes the
    // rendering of the line.
    case SyntaxStyle.LINE_BREAK:
      return '#c58af9';

    // A `;` comment line or a commented-out fragment.
    case SyntaxStyle.COMMENT:
      return '#6b6f75';

    // Drawing commands and their coordinates.  The X and Y families are kept
    // apart because that is what the lexer went to the trouble of telling us, and
    // mixing up an X with a Y is the usual drawing bug.
    case SyntaxStyle.DRAWING_CMD:
      return '#7ee0c0';
    case SyntaxStyle.DRAWING_X:
    case SyntaxStyle.DRAWING_ENDPOINT_X:
      return '#e06c75';
    case SyntaxStyle.DRAWING_Y:
    case SyntaxStyle.DRAWING_ENDPOINT_Y:
      return '#61afef';

    // Karaoke templater syntax.
    case SyntaxStyle.KARAOKE_TEMPLATE:
      return '#e5c07b';
    case SyntaxStyle.KARAOKE_VARIABLE:
      return '#56b6c2';

    // Unparseable text: red and underlined by the renderer, since colour alone
    // is easy to miss.
    case SyntaxStyle.ERROR:
      return '#ff5f56';

    // Never produced on OHOS (no spell-check data), but must not fall through to
    // NORMAL silently if it ever is.
    case SyntaxStyle.SPELLING:
      return '#ff5f56';

    default:
      return '#e8e8e8';
  }
}

/** True when the class should also be underlined. */
export function syntaxUnderline(style: SyntaxStyle): boolean {
  return style === SyntaxStyle.ERROR || style === SyntaxStyle.SPELLING;
}

/** True when the class is emphasised with a heavier weight. */
export function syntaxBold(style: SyntaxStyle): boolean {
  return style === SyntaxStyle.TAG || style === SyntaxStyle.DRAWING_CMD;
}

/** A short human-readable name, for the legend and for error messages. */
export function syntaxName(style: SyntaxStyle): string {
  switch (style) {
    case SyntaxStyle.NORMAL: return 'text';
    case SyntaxStyle.COMMENT: return 'comment';
    case SyntaxStyle.DRAWING_CMD: return 'drawing';
    case SyntaxStyle.DRAWING_X: return 'drawing x';
    case SyntaxStyle.DRAWING_Y: return 'drawing y';
    case SyntaxStyle.DRAWING_ENDPOINT_X: return 'drawing end x';
    case SyntaxStyle.DRAWING_ENDPOINT_Y: return 'drawing end y';
    case SyntaxStyle.OVERRIDE: return 'braces';
    case SyntaxStyle.PUNCTUATION: return 'punctuation';
    case SyntaxStyle.TAG: return 'tag';
    case SyntaxStyle.ERROR: return 'error';
    case SyntaxStyle.PARAMETER: return 'parameter';
    case SyntaxStyle.LINE_BREAK: return 'line break';
    case SyntaxStyle.KARAOKE_TEMPLATE: return 'karaoke template';
    case SyntaxStyle.KARAOKE_VARIABLE: return 'karaoke variable';
    case SyntaxStyle.SPELLING: return 'spelling';
    default: return 'unknown';
  }
}

/**
 * The classes worth showing in a legend.
 *
 * Deliberately short: a legend that lists fourteen entries stops being read.
 * These are the ones a subtitle editor actually acts on.
 */
export const LEGEND: SyntaxStyle[] = [
  SyntaxStyle.NORMAL,
  SyntaxStyle.TAG,
  SyntaxStyle.PARAMETER,
  SyntaxStyle.LINE_BREAK,
  SyntaxStyle.COMMENT,
  SyntaxStyle.DRAWING_CMD,
  SyntaxStyle.ERROR
];
