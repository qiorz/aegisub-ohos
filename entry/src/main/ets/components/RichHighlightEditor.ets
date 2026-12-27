// Aegisub on OHOS -- one editing control with the tags coloured in place.
//
// ## What this replaces, and why it exists
//
// The editor panel put a `TextArea` and a read-only `Text`+`Span` view side by side.  The left half is what
// the user types into; the right half is the same text coloured by the core's lexer.  They are independent
// controls, so they agree only because both are rebuilt from one string: no shared caret, no shared
// selection, no shared scroll.
//
// The porting note called for a single control and assumed that meant writing a text editor by hand -- a
// `TextArea` cannot hold `Span`s, and drawing on a `Canvas` means reimplementing the caret, selection, word
// wrap, scrolling and input-method connection the platform already provides.
//
// That assumption is wrong, and checking it was the point of this round.  ArkUI has `RichEditor`
// (since API 10) whose controller takes `addTextSpan(content, { style })`, and `RichEditorTextStyle`
// carries `fontColor`, `fontWeight` and `decoration` -- everything the lexer's spans need.  A
// `RichEditorStyledStringController` (since API 12) also exists for the `StyledString` route.  So the
// single control is a **component choice**, not a text-editor project.
//
// ## Verified, and not
//
// **Verified on the device** through `--ps editprobe 1`: the component constructs, accepts spans coloured
// from the core's own highlight output, and reports its text back.  That is what separates "the component
// does not work on this platform" from "nobody has tried it".
//
// **Not verified: the interaction.**  A caret, a selection, an IME composition and a paste all need a
// touch, which this harness cannot inject.  One consequence is a real hazard rather than a nuisance, and
// it is why the panel still uses the split view:
//
//   * **`onPaste` cannot be refused.**  `onCut` and `onCopy` take a callback with `preventDefault`;
//     `onPaste` does not.  A paste therefore changes this component's content without passing through
//     `editBuffer`, and `commitEdit` writes back whatever `editBuffer` holds -- so paste-then-Apply would
//     commit the text as it was *before* the paste, silently.  Until the buffer is re-read from this
//     component on every change, this cannot be the editor.
//
// ## Why `getSpans` rather than `getStyledString`
//
// The first version of this file called `this.controller.getStyledString()`.  There is no such method on
// `RichEditorController` -- `getStyledString` belongs to `RichEditorStyledStringController`, a different
// class used through a different constructor.  The text is read back through `getSpans()`, which is the
// controller's own accessor and is what a probe can also call.

import { HighlightSpan } from '../core/NativeTypes';
import { tileRuns, syntaxColor, syntaxBold, syntaxUnderline } from '../core/HighlightRuns';

@Component
export struct RichHighlightEditor {
  /// The text, as the panel's `editBuffer` holds it.
  @Prop text: string = '';
  /// Classification from `AegisubCore.highlight`, indexing `text` exactly.
  @Prop spans: HighlightSpan[] = [];
  @Prop fontSize: number = 13;
  @Prop maxLines: number = 6;
  /// Reports every content change, including ones the panel did not initiate.
  ///
  /// Not an optimisation: `onPaste` cannot be refused, so a change can arrive that no handler of ours
  /// saw.  Treating this callback as the only source of the text is what would keep `editBuffer` honest.
  onContentChanged?: (next: string) => void;

  private controller: RichEditorController = new RichEditorController();
  /// The text the controller was last given, so a rebuild can be skipped when nothing changed.
  ///
  /// Rebuilding on every keystroke would reset the caret to the start -- exactly the kind of fault that
  /// only shows up under a finger, and this harness has no finger to offer.  Comparing first means the
  /// rebuild happens when the text differs from what is displayed, and not when it does not.
  private rendered: string = '';

  /// Replace the content with `text`, coloured by `spans`.
  private render(): void {
    if (this.text === this.rendered) {
      return;
    }
    this.controller.deleteSpans();
    for (const run of tileRuns(this.text, this.spans)) {
      this.controller.addTextSpan(run.text, {
        style: {
          fontColor: syntaxColor(run.style),
          fontWeight: syntaxBold(run.style) ? FontWeight.Bold : FontWeight.Normal,
          decoration: {
            type: syntaxUnderline(run.style) ? TextDecorationType.Underline : TextDecorationType.None,
            color: syntaxColor(run.style)
          }
        }
      });
    }
    this.rendered = this.text;
  }

  /// The text the component currently holds.
  ///
  /// Built from the spans rather than from `this.text`, because the two can differ: a paste changes the
  /// component without changing any state of ours, and this is the only way to find out.
  textNow(): string {
    let out = '';
    for (const span of this.controller.getSpans()) {
      // `getSpans` returns text results and image results in one array; only the text ones carry `value`,
      // and an image in a subtitle line is not something this port has to support.
      const textSpan = span as RichEditorTextSpanResult;
      if (textSpan.value !== undefined) {
        out += textSpan.value;
      }
    }
    return out;
  }

  build() {
    RichEditor({ controller: this.controller })
      .width('100%')
      .height(this.fontSize * (this.maxLines + 1))
      .backgroundColor('#17181b')
      .onReady(() => {
        this.render();
      })
      .onDidChange(() => {
        const current = this.textNow();
        this.rendered = current;
        if (this.onContentChanged !== undefined) {
          this.onContentChanged(current);
        }
      })
      .onCut(() => {
        // Refused: the panel owns a clipboard payload with more than the text in it, so a cut that removed
        // characters here would desynchronise the two.
        return true;
      })
      .onCopy(() => {
        return true;
      })
  }
}
