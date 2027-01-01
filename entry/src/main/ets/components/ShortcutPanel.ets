import { theme } from '../core/Theme';
import { common } from '@kit.AbilityKit';
import { Shortcut, chord, decodeShortcuts, defaultShortcuts, encodeShortcuts, shortcutError, shortcutKeys } from '../core/Shortcuts';
import { requestKeyFocus, eventChord, saveShortcuts } from '../core/ShortcutKeys';

@Component
export struct ShortcutPanel {
  @StorageProp('mukeLight') light: boolean = false;
  @Prop config: string = '';
  onSaved: (config: string) => void = () => {};
  onClose: () => void = () => {};
  @State private bindings: Shortcut[] = [];
  @State private recording: string = '';
  @State private warning: string = '';
  @State private saving: boolean = false;
  @State private ctrl: boolean = false;
  @State private alt: boolean = false;
  @State private shift: boolean = false;
  private options: SelectOption[] = shortcutKeys().map((key: string): SelectOption => { return { value: key }; });

  aboutToAppear(): void {
    this.bindings = decodeShortcuts(this.config);
  }

  private record(id: string): void {
    this.warning = '';
    this.recording = this.recording === id ? '' : id;
    this.ctrl = false;
    this.alt = false;
    this.shift = false;
    if (this.recording) { requestKeyFocus(this.getUIContext(), 'shortcutCapture'); }
  }

  private change(id: string, key: string): void {
    this.warning = shortcutError(this.bindings, id, key);
    if (this.warning) { return; }
    this.bindings = this.bindings.map((item: Shortcut) => item.id === id ?
      new Shortcut(item.id, item.title, key, item.grid) : item);
    this.recording = '';
  }

  private capture(event: KeyEvent): boolean {
    if (this.saving) { return true; }
    if (event.type !== KeyType.Down) { return !!this.recording; }
    const key = eventChord(event);
    if (key === 'Esc') {
      if (this.recording) { this.record(''); } else { this.onClose(); }
      return true;
    }
    if (!this.recording) { return false; }
    if (key) { this.change(this.recording, key); }
    return true;
  }

  private async save(): Promise<void> {
    if (this.saving || this.recording) { return; }
    this.saving = true;
    const next = encodeShortcuts(this.bindings);
    try {
      await saveShortcuts(this.getUIContext().getHostContext() as common.UIAbilityContext, next);
    } catch {
      this.saving = false;
      this.warning = '快捷键保存失败，请重试';
      return;
    }
    this.onSaved(next);
    this.onClose();
  }

  private highlighted(label: string, active: boolean): boolean {
    if (label === 'Ctrl') { return this.ctrl; }
    if (label === 'Alt') { return this.alt; }
    if (label === 'Shift') { return this.shift; }
    return active;
  }

  @Builder
  control(label: string, execute: () => void, primary: boolean = false) {
    Button(label, { type: ButtonType.Normal }).height(34).borderRadius(6).fontSize(13)
      .padding({ left: 10, right: 10 }).fontColor(this.highlighted(label, primary) ? theme(this.light).base : theme(this.light).text)
      .backgroundColor(this.highlighted(label, primary) ? theme(this.light).accent : theme(this.light).button).onClick(execute)
  }

  build() {
    Column({ space: 10 }) {
      Row() {
        Text('快捷键').fontSize(18).fontWeight(FontWeight.Bold).fontColor(theme(this.light).text)
        Blank()
        this.control('恢复默认', () => { this.record(''); this.bindings = defaultShortcuts(); })
      }.width('100%')
      Text(this.warning || (this.recording ? '请按下组合键或点选修饰键再选主键 · Esc 取消' :
        '点击键位录入 · 全局请用 Ctrl、Alt 组合或功能键 · 多选按 Esc 退出'))
        .id('shortcutCapture').focusable(true).defaultFocus(true).width('100%').fontSize(13)
        .fontColor(this.warning ? theme(this.light).error : theme(this.light).style).height(40).maxLines(2)
      if (this.recording) {
        Row({ space: 4 }) {
          this.control('Ctrl', () => { this.ctrl = !this.ctrl; }, this.ctrl)
          this.control('Alt', () => { this.alt = !this.alt; }, this.alt)
          this.control('Shift', () => { this.shift = !this.shift; }, this.shift)
          Select(this.options).value('选主键').layoutWeight(1).height(34).font({ size: 13 })
            .fontColor(theme(this.light).text).backgroundColor(theme(this.light).button)
            .onSelect((index: number) => {
              this.change(this.recording, chord(this.options[index].value as string, this.ctrl, this.alt, this.shift));
            })
        }.width('100%')
      }
      List({ space: 3 }) {
        ForEach(this.bindings, (item: Shortcut) => {
          ListItem() {
            Row({ space: 5 }) {
              Column() {
                Text(item.title).fontSize(14).fontColor(theme(this.light).text)
                Text(item.grid ? '字幕网格' : '全局').fontSize(11).fontColor(theme(this.light).subtle)
              }.alignItems(HorizontalAlign.Start).layoutWeight(1)
              if (this.recording === item.id) {
                this.control('取消录入', () => this.record(''), true)
              } else {
                this.control(item.key || '未绑定', () => this.record(item.id))
              }
              this.control('清除', () => this.change(item.id, ''))
            }.width('100%').padding(6).backgroundColor(theme(this.light).odd).borderRadius(6)
          }
        }, (item: Shortcut) => `${item.id}:${item.key}`)
      }.layoutWeight(1).width('100%').scrollBar(BarState.Auto)
      Row({ space: 8 }) {
        Blank()
        this.control('取消', () => this.onClose())
        if (this.recording) {
          this.control('取消录入', () => this.record(''), true)
        } else {
          this.control(this.saving ? '保存中…' : '保存设置', () => { this.save(); }, true)
        }
      }.width('100%')
    }
    .width('94%').height('90%').constraintSize({ maxWidth: 540, maxHeight: 680 })
    .padding(14).borderRadius(12).backgroundColor(theme(this.light).panel).enabled(!this.saving)
    .onAppear(() => { requestKeyFocus(this.getUIContext(), 'shortcutCapture'); })
    .onKeyPreIme((event: KeyEvent) => this.capture(event))
    .onKeyEvent((event: KeyEvent) => this.capture(event))
  }
}
