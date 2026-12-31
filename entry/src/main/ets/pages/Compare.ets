import { window } from '@kit.ArkUI';
import { ComparePanel } from '../components/ComparePanel';
import { CompareDocument } from '../core/CompareDocument';
import { closeCompare } from '../core/CompareWindow';

@Entry({ useSharedStorage: true })
@Component
struct Compare {
  private doc: CompareDocument = { name: '', cues: [] };

  aboutToAppear(): void {
    const doc = this.getUIContext().getSharedLocalStorage()?.get<CompareDocument>('compareDocument');
    if (doc) { this.doc = doc; }
  }

  private dismiss(): void {
    const name = this.getUIContext().getWindowName();
    try {
      if (name && name.startsWith('Compare-')) { closeCompare(window.findWindow(name)); }
    } catch { /* The parent window may already be closed. */ }
  }

  onBackPress(): boolean {
    this.dismiss();
    return true;
  }

  build() {
    Stack() {
      ComparePanel({ doc: this.doc, close: () => this.dismiss() })
    }.width('100%').height('100%')
  }
}
