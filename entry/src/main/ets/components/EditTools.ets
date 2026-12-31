import { theme } from '../core/Theme';
import { NativeLine } from '../core/NativeTypes';
import { batchSetStyle, batchShiftTimes, splitLineAt, checkSubtitleQuality, QualityIssue, ShiftPart } from '../core/BatchEdit';
import { milliseconds, stamp } from '../core/SubtitleText';

const PAGE_SIZE: number = 30;

@Component
export struct EditTools {
  @StorageProp('mukeLight') light: boolean = false;
  mode: string = '';
  data: NativeLine[] = [];
  selection: number[] = [];
  styles: SelectOption[] = [];
  current: number = 0;
  clock: number = 0;
  caret: number = -1;
  close: () => void = () => {};
  locate: (row: number) => void = () => {};
  apply: (rows: NativeLine[], index: number, message: string) => void = () => {};
  @State private error: string = '';
  @State private amount: string = '0.50';
  @State private earlier: boolean = false;
  @State private scope: number = 0;
  @State private part: number = 0;
  @State private style: string = '';
  @State private splitIndex: number = 1;
  @State private at: string = '';
  private all: QualityIssue[] = [];
  private listScroll: Scroller = new Scroller();
  @State private page: number = 0;
  @State private filter: number = 0;
  @State private visible: QualityIssue[] = [];
  @State private total: number = 0;
  private kinds: string[] = ['', 'blank', 'duration', 'speed', 'order', 'overlap'];

  aboutToAppear(): void {
    if (this.mode === '字幕质检') {
      this.all = checkSubtitleQuality(this.data);
      this.showIssues(0, 0, false);
    } else if (this.mode === '拆分字幕') {
      const text = this.data[this.current].text;
      const br = text.indexOf('\\N');
      this.splitIndex = this.caret > 0 && this.caret < text.length ? this.caret :
        (br > 0 ? br : Math.floor(text.length / 2));
    } else if (this.styles.length) {
      this.style = this.styles[0].value as string;
    }
  }

  private showIssues(filter: number, page: number, resetScroll: boolean = true): void {
    const matches = filter === 0 ? this.all : this.all.filter((q: QualityIssue) => q.kind === this.kinds[filter]);
    this.filter = filter; this.page = page; this.total = matches.length;
    this.visible = matches.slice(page * PAGE_SIZE, (page + 1) * PAGE_SIZE);
    if (resetScroll) { this.listScroll.scrollEdge(Edge.Top); }
  }

  private submit(): void {
    try {
      if (this.mode === '平移时间') {
        const ms = milliseconds(this.amount);
        if (ms <= 0) { throw new Error('请输入正数秒或时间码，最小 0.01 秒'); }
        const indices = this.selection.length ? this.selection :
          this.data.map((_: NativeLine, i: number) => i).slice(this.scope === 0 ? 0 : this.current,
            this.scope === 2 ? this.current + 1 : this.data.length);
        const rows = batchShiftTimes(this.data, indices, this.earlier ? -ms : ms,
          this.part === 0 ? ShiftPart.Both : (this.part === 1 ? ShiftPart.Start : ShiftPart.End));
        this.apply(rows, this.selection.length ? indices[0] : this.current, `${indices.length} 行已${this.earlier ? '提前' : '延后'} ${ms} ms`);
      } else if (this.mode === '拆分字幕') {
        const time = this.at.trim() ? milliseconds(this.at) : undefined;
        this.apply(splitLineAt(this.data, this.current, this.splitIndex, time), this.current, '已拆分为两行');
      } else if (this.mode === '更换样式') {
        this.apply(batchSetStyle(this.data, this.selection, this.style), this.selection[0],
          `已将 ${this.selection.length} 行设为 ${this.style}`);
      }
    } catch (e) { this.error = (e as Error).message; }
  }

  @Builder
  chip(title: string, selected: boolean, click: () => void) {
    Button(title, { type: ButtonType.Normal }).height(34).borderRadius(7).fontSize(13)
      .fontColor(selected ? theme(this.light).base : theme(this.light).text).backgroundColor(selected ? theme(this.light).accent : theme(this.light).button)
      .padding({ left: 12, right: 12 }).onClick(click)
  }

  @Builder
  shiftPanel() {
    Column({ space: 12 }) {
      if (this.selection.length) {
        Text(`仅修改选中的 ${this.selection.length} 行`).fontColor(theme(this.light).accent).fontSize(14)
      } else {
        Row({ space: 6 }) {
          this.chip(`全部 ${this.data.length} 行`, this.scope === 0, () => { this.scope = 0; })
          this.chip('本行及之后', this.scope === 1, () => { this.scope = 1; })
          this.chip('仅本行', this.scope === 2, () => { this.scope = 2; })
        }
      }
      Row({ space: 8 }) {
        this.chip('提前', this.earlier, () => { this.earlier = true; })
        this.chip('延后', !this.earlier, () => { this.earlier = false; })
        TextInput({ text: this.amount, placeholder: '秒或时间码' }).height(36).layoutWeight(1)
          .fontColor(theme(this.light).text).fontSize(15).backgroundColor(theme(this.light).base).onChange((s: string) => { this.amount = s; })
        Text('秒').fontColor(theme(this.light).muted).fontSize(14)
      }.width('100%')
      Row({ space: 6 }) {
        this.chip('起止时间', this.part === 0, () => { this.part = 0; })
        this.chip('仅开始', this.part === 1, () => { this.part = 1; })
        this.chip('仅结束', this.part === 2, () => { this.part = 2; })
      }
      Text('精确到 0.01 秒。含选区内注释；若出现负值、倒置或越界，整批取消。').fontSize(13).fontColor(theme(this.light).muted)
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  splitPanel() {
    Column({ space: 10 }) {
      Text('移动滑块选择断句位置。留空时按两段文字长度分配时间。').fontColor(theme(this.light).muted).fontSize(13)
      Text(this.data[this.current].text.substring(0, this.splitIndex)).fontColor(theme(this.light).text).width('100%').fontSize(16)
      Divider().color(theme(this.light).line)
      Text(this.data[this.current].text.substring(this.splitIndex)).fontColor(theme(this.light).accent).width('100%').fontSize(16)
      Slider({ value: this.splitIndex, min: 0, max: Math.max(this.data[this.current].text.length, 1), step: 1 })
        .selectedColor(theme(this.light).accent).onChange((n: number) => { this.splitIndex = Math.round(n); })
      Row({ space: 8 }) {
        TextInput({ text: this.at, placeholder: '自动分配 · 可输入切分时间码' }).height(36).layoutWeight(1)
          .fontColor(theme(this.light).text).backgroundColor(theme(this.light).base).fontSize(13).onChange((s: string) => { this.at = s; })
        this.chip('播放位置', false, () => { this.at = stamp(this.clock); })
        this.chip('自动', !this.at, () => { this.at = ''; })
      }.width('100%')
      Text(`${stamp(this.data[this.current].start)} — ${stamp(this.data[this.current].end)} · 行内特效请在拆分后核对`).fontSize(12).fontColor(theme(this.light).muted)
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  qualityPanel() {
    Row({ space: 10 }) {
      Select([{ value: '全部提示' }, { value: '空白' }, { value: '时长' }, { value: '阅读速度' }, { value: '顺序' }, { value: '重叠' }])
        .selected(this.filter).onSelect((i: number) => this.showIssues(i, 0)).fontColor(theme(this.light).text).backgroundColor(theme(this.light).base)
      Text(`${this.total} 处`).fontColor(theme(this.light).accent).fontSize(15)
      Blank()
      if (this.page > 0) {
        this.chip('上一页', false, () => this.showIssues(this.filter, this.page - 1))
      }
      if ((this.page + 1) * PAGE_SIZE < this.total) {
        this.chip('下一页', false, () => this.showIssues(this.filter, this.page + 1))
      }
    }.width('100%')
    Text('忽略注释，同层同样式才查重叠。时长 0.5–10 秒，阅读速度参考 9 字/秒。点选提示跳到原行。').fontColor(theme(this.light).muted).fontSize(13)
    List({ space: 5, scroller: this.listScroll }) {
      if (!this.total) {
        ListItem() { Text('此范围未发现问题').fontColor(theme(this.light).accent).padding(12) }
      }
      ForEach(this.visible, (q: QualityIssue) => {
        ListItem() {
          Row({ space: 8 }) {
            Text(`第 ${q.index + 1} 行`).fontColor(theme(this.light).accent).width(86).fontSize(13)
            Column({ space: 4 }) {
              Text(q.message).fontColor(theme(this.light).text).fontSize(14)
              Text(this.data[q.index].text || '（空白）').fontColor(theme(this.light).muted).fontSize(12).maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
            }.alignItems(HorizontalAlign.Start).layoutWeight(1)
            Text('›').fontSize(20).fontColor(theme(this.light).muted)
          }.width('100%').padding(10).backgroundColor(theme(this.light).base).borderRadius(8)
        }.onClick(() => this.locate(q.index))
      }, (q: QualityIssue) => `${q.index}:${q.kind}`)
    }.width('100%').layoutWeight(1)
  }

  build() {
    Column({ space: 14 }) {
      Row() {
        Text(this.mode).fontWeight(FontWeight.Bold).fontSize(19).fontColor(theme(this.light).text)
        Blank()
        this.chip('关闭', false, this.close)
      }.width('100%')
      if (this.mode === '字幕质检') {
        this.qualityPanel()
      } else {
        Scroll() {
          Column() {
            if (this.mode === '平移时间') { this.shiftPanel() }
            else if (this.mode === '拆分字幕') { this.splitPanel() }
            else {
              Text(`将选中 ${this.selection.length} 行改为以下样式`).fontColor(theme(this.light).muted).fontSize(14).margin({ bottom: 10 })
              Select(this.styles).value(this.style).fontColor(theme(this.light).text).backgroundColor(theme(this.light).base)
                .onSelect((i: number) => { this.style = this.styles[i].value as string; })
            }
          }.width('100%')
        }.layoutWeight(1).width('100%').align(Alignment.TopStart)
        if (this.error) { Text(this.error).fontColor(theme(this.light).error).fontSize(13) }
        this.chip('应用修改', true, () => this.submit())
      }
    }.width('92%').height('86%').constraintSize({ maxWidth: 580, maxHeight: this.mode === '字幕质检' ? 600 : 400 })
      .padding(18).backgroundColor(theme(this.light).panel).borderRadius(16).alignItems(HorizontalAlign.Start)
  }
}
