import { theme } from '../core/Theme';
import { common } from '@kit.AbilityKit';
import { window } from '@kit.ArkUI';
import { KeyCode } from '@kit.InputKit';
import { CompareCue, CompareDocument, compareMatch } from '../core/CompareDocument';
import { closeCompare, openCompare, pickCompare } from '../core/CompareWindow';

// Each panel owns an immutable list. Replacing a file remounts it with a fresh scroller.
class CompareRows implements IDataSource {
  cues: CompareCue[] = [];
  totalCount(): number { return this.cues.length; }
  getData(index: number): CompareCue { return this.cues[index]; }
  registerDataChangeListener(listener: DataChangeListener): void {}
  unregisterDataChangeListener(listener: DataChangeListener): void {}
}

@Component
export struct ComparePanel {
  @StorageProp('mukeLight') light: boolean = false;
  doc: CompareDocument = { name: '', cues: [] };
  close: () => void = () => {};
  swap?: () => void;
  private rows: CompareRows = new CompareRows();
  private scroller: Scroller = new Scroller();
  @State query: string = '';
  @State active: number = -1;
  @State missed: boolean = false;

  aboutToAppear(): void { this.rows.cues = this.doc.cues; }

  private find(step: number): void {
    this.active = compareMatch(this.doc.cues, this.query, this.active, step);
    this.missed = this.active < 0 && this.query.trim().length > 0;
    if (this.active >= 0) { this.scroller.scrollToIndex(this.active, false, ScrollAlign.CENTER); }
  }

  @Builder
  action(label: string, hint: string, run: () => void) {
    Button(label, { type: ButtonType.Normal }).width(34).height(32).borderRadius(6).fontSize(15)
      .fontColor(theme(this.light).text).backgroundColor(theme(this.light).button).accessibilityText(hint).onClick(() => run())
  }

  build() {
    Column({ space: 5 }) {
      Row({ space: 5 }) {
        Text('只读对照').fontSize(12).fontColor(theme(this.light).accent)
        Text(this.doc.name).fontSize(13).fontColor(theme(this.light).text).layoutWeight(1).maxLines(1)
          .textOverflow({ overflow: TextOverflow.Ellipsis })
        if (this.swap) { this.action('⇄', '左右换边', () => this.swap?.()) }
        this.action('×', '关闭对照', () => this.close())
      }
      .width('100%')
      Row({ space: 5 }) {
        TextInput({ text: this.query, placeholder: '查找对照字幕' }).layoutWeight(1).height(34).fontSize(13)
          .fontColor(theme(this.light).text).placeholderColor(theme(this.light).muted).backgroundColor(theme(this.light).base).borderRadius(6)
          .enterKeyType(EnterKeyType.Search).onSubmit(() => this.find(1))
          .onChange((value: string) => { this.query = value; this.active = -1; this.missed = false; })
        this.action('↑', '上一处', () => this.find(-1))
        this.action('↓', '下一处', () => this.find(1))
      }
      .width('100%')
      Text(this.missed ? '未找到匹配字幕' : `${this.active < 0 ? '' : '第 ' + (this.active + 1) + ' 行 · '}共 ${this.doc.cues.length} 行`)
        .width('100%').fontSize(11).fontColor(this.missed ? theme(this.light).error : theme(this.light).muted)
      List({ scroller: this.scroller }) {
        LazyForEach(this.rows, (cue: CompareCue, index: number) => {
          ListItem() {
            Column({ space: 3 }) {
              Text(`${index + 1}   ${cue.time}   ${cue.label}`)
                .width('100%').fontSize(11).fontColor(theme(this.light).style)
              Text(cue.text).width('100%').fontSize(14).fontColor(theme(this.light).text).copyOption(CopyOptions.InApp)
            }
            .width('100%').padding(8).backgroundColor(this.active === index ? theme(this.light).selection :
              (index % 2 === 0 ? theme(this.light).even : theme(this.light).odd))
          }
        }, (cue: CompareCue, index: number) => index.toString())
      }
      .width('100%').layoutWeight(1).focusable(true).scrollBar(BarState.Auto)
    }
    .width('100%').height('100%').padding(8).backgroundColor(theme(this.light).panel)
    .onKeyEvent((event: KeyEvent) => {
      if (event.type !== KeyType.Down) { return false; }
      if (event.keyCode === KeyCode.KEYCODE_ESCAPE) { this.close(); return true; }
      if (event.keyCode === KeyCode.KEYCODE_F3) {
        this.find(event.getModifierKeyState && event.getModifierKeyState(['Shift']) ? -1 : 1);
        return true;
      }
      return false;
    })
  }
}

@Component
export struct CompareHost {
  onPanelFocus: (focused: boolean) => void = () => {};
  @Prop @Watch('selectFile') request: number = 0;
  @State private embedded: number = 0;
  @State private leftSide: boolean = false;
  private child?: window.Window;
  private picking: boolean = false;
  private disposed: boolean = false;
  private doc: CompareDocument = { name: '', cues: [] };

  aboutToDisappear(): void {
    this.disposed = true;
    if (this.child) { closeCompare(this.child); }
  }

  private clearPanel(): void {
    this.onPanelFocus(false);
    this.embedded = 0;
    this.doc = { name: '', cues: [] };
  }

  private async selectFile(): Promise<void> {
    if (this.request <= 0 || this.picking || this.disposed) { return; }
    this.picking = true;
    const ui = this.getUIContext();
    try {
      const next = await pickCompare(ui.getHostContext() as common.UIAbilityContext);
      if (!next || this.disposed) { return; }
      if (this.child) { await closeCompare(this.child); this.child = undefined; }
      if (this.disposed) { return; }
      const child = await openCompare(ui.getWindowName() || '', next);
      if (this.disposed) {
        if (child) { await closeCompare(child); }
        return;
      }
      if (child) {
        this.child = child;
        this.clearPanel();
      } else {
        this.doc = next;
        this.embedded = this.request;
      }
    } catch (err) {
      if (!this.disposed) {
        const detail = err instanceof Error ? err.message : '请选择有效的 ASS、SSA 或 SRT 文件';
        ui.getPromptAction().showToast({ message: '对照打开失败：' + detail });
      }
    } finally {
      this.picking = false;
    }
  }

  build() {
    Stack() {
      if (this.embedded > 0) {
        ForEach([this.embedded], (key: number) => {
          ComparePanel({ doc: this.doc, close: () => this.clearPanel(), swap: () => { this.leftSide = !this.leftSide; } })
            .width('100%').height('100%')
        }, (key: number) => key.toString())
      }
    }
    // Keep the uncovered editor hit-testable, even when the overlay is visible.
    .width('44%').constraintSize({ minWidth: 208, maxWidth: 640 }).height('84%')
    .position({ x: this.leftSide ? '0%' : '100%', y: '8%' })
    .translate({ x: this.leftSide ? '0%' : '-100%' })
    // Focus belongs on the native host. Modifiers on CompareHost itself create a
    // hit-testable wrapper across the editor even when the panel is closed.
    .visibility(this.embedded > 0 ? Visibility.Visible : Visibility.None)
    .hitTestBehavior(this.embedded > 0 ? HitTestMode.Default : HitTestMode.None)
    .onFocus(() => this.onPanelFocus(true))
    .onBlur(() => this.onPanelFocus(false))
  }
}
