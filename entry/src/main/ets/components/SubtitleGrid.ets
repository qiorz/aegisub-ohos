import { requestKeyFocus } from '../core/ShortcutKeys';
import { theme } from '../core/Theme';
import { NativeLine } from '../core/NativeTypes';
import { stamp } from '../core/SubtitleText';

export class SubtitleRows implements IDataSource {
  items: NativeLine[] = [];
  private version: number = 0;
  private listeners: DataChangeListener[] = [];
  totalCount(): number { return this.items.length; }
  getData(index: number): NativeLine { return this.items[index]; }
  registerDataChangeListener(listener: DataChangeListener): void {
    if (!this.listeners.includes(listener)) { this.listeners.push(listener); }
  }
  unregisterDataChangeListener(listener: DataChangeListener): void {
    const index = this.listeners.indexOf(listener);
    if (index >= 0) { this.listeners.splice(index, 1); }
  }
  private rowVersions: Map<number, number> = new Map<number, number>();
  update(index: number, line: NativeLine): void {
    this.items[index] = line;
    this.rowVersions.set(index, (this.rowVersions.get(index) || 0) + 1);
    this.listeners.forEach((listener: DataChangeListener) => listener.onDataChange(index));
  }
  append(line: NativeLine): void {
    const index = this.items.length;
    this.items.push(line);
    this.listeners.forEach((listener: DataChangeListener) => listener.onDataAdd(index));
  }
  replace(lines: NativeLine[]): void {
    this.rowVersions.clear();
    this.items = lines;
    this.version++;
    this.listeners.forEach((listener: DataChangeListener) => listener.onDataReloaded());
  }
  key(index: number): string { return `${this.version}:${index}:${this.rowVersions.get(index) || 0}`; }
}

@Component
export struct SubtitleGrid {
  @StorageProp('mukeLight') light: boolean = false;
  rows: SubtitleRows = new SubtitleRows();
  scroller: Scroller = new Scroller();
  @Prop active: number = -1;
  @Prop compact: boolean = false;
  @Prop multi: boolean = false;
  @Prop picked: number[] = [];
  onRange: (index: number) => void = () => {};
  onHold: (index: number) => void = () => {};
  private lastTap: number = -1;
  private tappedRow: number = -1;
  onPick: (index: number) => void = () => {};
  onEnter: () => void = () => {};
  onFocusGrid: () => void = () => {};
  onBlurGrid: () => void = () => {};
  onGridKey: (event: KeyEvent) => boolean = () => false;
  onContext: (action: string, index: number) => void = () => {};

  // Opening or dismissing a menu must not select a row or overwrite an invalid draft.
  @Builder
  menuAction(label: string, action: string, index: number, line: NativeLine) {
    MenuItem({ content: label })
      .contentFont({ size: 14 })
      .onClick(() => {
        if (this.rows.items[index] !== line) { return; }
        this.lastTap = -1;
        this.onContext(action, index);
      })
  }

  @Builder
  rowMenu(index: number, line: NativeLine) {
    Menu() {
      if (this.multi && this.picked.includes(index)) {
        if (this.picked.length > 1) {
          this.menuAction(`合并选中的 ${this.picked.length} 行`, 'merge', index, line)
        }
        this.menuAction('平移选中行时间', 'shift', index, line)
        this.menuAction(`删除选中的 ${this.picked.length} 行`, 'delete', index, line)
        this.menuAction('退出多选', 'escape', index, line)
      } else {
        this.menuAction(`编辑第 ${index + 1} 行`, 'edit', index, line)
        this.menuAction('播放本行', 'line', index, line)
        this.menuAction('插入行', 'insert', index, line)
        this.menuAction('拆分字幕', 'split', index, line)
        this.menuAction('切换注释', 'comment', index, line)
        this.menuAction('平移时间', 'shift', index, line)
        this.menuAction('从本行开始多选', 'multi', index, line)
        this.menuAction('删除本行', 'delete', index, line)
      }
    }
  }

  @Builder
  cell(value: string, width: number, color: string) {
    Text(value).width(width).fontSize(12).fontColor(color).maxLines(1)
      .textOverflow({ overflow: TextOverflow.Ellipsis })
  }

  build() {
    Column() {
      Row({ space: 8 }) {
        this.cell('#', 44, theme(this.light).subtle)
        this.cell('开始', 88, theme(this.light).subtle)
        this.cell('结束', 88, theme(this.light).subtle)
        if (!this.compact) {
          this.cell('样式', 112, theme(this.light).subtle)
          this.cell('角色', 90, theme(this.light).subtle)
        }
        Text('字幕文本').fontColor(theme(this.light).subtle).fontSize(12)
      }
      .padding({ left: 16, right: 12 }).width('100%').height(28).backgroundColor(theme(this.light).panel)
      List({ scroller: this.scroller }) {
        LazyForEach(this.rows, (line: NativeLine, index: number) => {
          ListItem() {
            Row({ space: 8 }) {
              this.cell((this.multi && this.picked.includes(index) ? '✓' : '') + `${index + 1}`, 44, (this.multi ? this.picked.includes(index) : index === this.active) ? theme(this.light).accent : theme(this.light).subtle)
              this.cell(stamp(line.start), 88, theme(this.light).time)
              this.cell(stamp(line.end), 88, line.end <= line.start ? theme(this.light).error : theme(this.light).time)
              if (!this.compact) {
                this.cell(line.style, 112, theme(this.light).style)
                this.cell(line.actor, 90, theme(this.light).actor)
              }
              Text((line.comment ? '〔注释〕 ' : '') + line.text)
                .fontColor(line.comment ? theme(this.light).subtle : theme(this.light).text).fontSize(14).layoutWeight(1)
                .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
            }
            .height(32).width('100%').padding({ left: 13, right: 12 })
            .border({ width: { left: 3 }, color: (this.multi ? this.picked.includes(index) : index === this.active) ? theme(this.light).accent : Color.Transparent })
            .backgroundColor((this.multi ? this.picked.includes(index) : this.active === index) ? theme(this.light).selection : (index % 2 === 0 ? theme(this.light).even : theme(this.light).odd))
          }
          .gesture(GestureGroup(GestureMode.Exclusive,
            LongPressGesture({ duration: 450 }).onAction(() => {
              requestKeyFocus(this.getUIContext(), 'grid');
              this.lastTap = -1; this.onFocusGrid(); this.onHold(index);
            }),
            TapGesture().onAction((event: GestureEvent) => {
              requestKeyFocus(this.getUIContext(), 'grid');
              this.onFocusGrid();
              if (event.getModifierKeyState && event.getModifierKeyState(['Shift'])) { this.onRange(index); }
              else {
                const now = Date.now();
                const enter = !this.multi && this.tappedRow === index && now - this.lastTap < 320;
                this.lastTap = enter || this.multi ? -1 : now;
                this.tappedRow = index;
                if (enter && this.active === index) { this.onEnter(); } else { this.onPick(index); }
              }
            })
          ))
          .bindContextMenu(() => { this.rowMenu(index, line); }, ResponseType.RightClick)
        }, (line: NativeLine, index: number) => this.rows.key(index))
      }
      .id('grid').focusable(true).defaultFocus(true).focusOnTouch(true)
      .onFocus(() => this.onFocusGrid()).onBlur(() => this.onBlurGrid())
      .onKeyPreIme((event: KeyEvent) => this.onGridKey(event))
      .width('100%').layoutWeight(1).cachedCount(5)
    }
    .width('100%').height('100%').backgroundColor(theme(this.light).base)
  }
}
