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
  replace(lines: NativeLine[]): void {
    this.items = lines;
    this.version++;
    this.listeners.forEach((listener: DataChangeListener) => listener.onDataReloaded());
  }
  key(index: number): string { return `${this.version}:${index}`; }
}

@Component
export struct SubtitleGrid {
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

  @Builder
  cell(value: string, width: number, color: string) {
    Text(value).width(width).fontSize(12).fontColor(color).maxLines(1)
      .textOverflow({ overflow: TextOverflow.Ellipsis })
  }

  build() {
    Column() {
      Row({ space: 8 }) {
        this.cell('#', 44, '#889BAF')
        this.cell('开始', 88, '#889BAF')
        this.cell('结束', 88, '#889BAF')
        if (!this.compact) {
          this.cell('样式', 112, '#889BAF')
          this.cell('角色', 90, '#889BAF')
        }
        Text('字幕文本').fontColor('#889BAF').fontSize(12)
      }
      .padding({ left: 16, right: 12 }).width('100%').height(28).backgroundColor('#1C2939')
      List({ scroller: this.scroller }) {
        LazyForEach(this.rows, (line: NativeLine, index: number) => {
          ListItem() {
            Row({ space: 8 }) {
              this.cell((this.multi && this.picked.includes(index) ? '✓' : '') + `${index + 1}`, 44, (this.multi ? this.picked.includes(index) : index === this.active) ? '#54E6CD' : '#8193A8')
              this.cell(stamp(line.start), 88, '#C5D5E7')
              this.cell(stamp(line.end), 88, line.end <= line.start ? '#FFAD8F' : '#C5D5E7')
              if (!this.compact) {
                this.cell(line.style, 112, '#9CBFEB')
                this.cell(line.actor, 90, '#BDA8E5')
              }
              Text((line.comment ? '〔注释〕 ' : '') + line.text)
                .fontColor(line.comment ? '#8B9BB0' : '#E6EDF6').fontSize(14).layoutWeight(1)
                .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
            }
            .height(32).width('100%').padding({ left: 13, right: 12 })
            .border({ width: { left: 3 }, color: (this.multi ? this.picked.includes(index) : index === this.active) ? '#44D5BD' : Color.Transparent })
            .backgroundColor((this.multi ? this.picked.includes(index) : this.active === index) ? '#1B454D' : (index % 2 === 0 ? '#111C2A' : '#152131'))
          }
          .gesture(GestureGroup(GestureMode.Exclusive,
            LongPressGesture({ duration: 450 }).onAction(() => { this.lastTap = -1; this.onFocusGrid(); this.onHold(index); }),
            TapGesture().onAction((event: GestureEvent) => {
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
        }, (line: NativeLine, index: number) => this.rows.key(index))
      }
      .id('grid').focusable(true).onFocus(() => this.onFocusGrid()).width('100%').layoutWeight(1).cachedCount(5)
    }
    .width('100%').height('100%').backgroundColor('#101927')
  }
}
