import { LengthMetrics } from '@kit.ArkUI';
import { NativeLine } from '../core/NativeTypes';
import { AegisubCore } from '../core/AegisubCore';
import { duplicateLine, previewLine, stamp } from '../core/SubtitleText';
import { theme } from '../core/Theme';
import { KaraokeBeat, KaraokeGlyph, karaokeParse, karaokeWrite, karaokeBounds, karaokeMove, karaokeSplit, karaokeMerge,
  karaokeMode, karaokeFit, karaokeHit, karaokeExpand } from '../core/Karaoke';
import { MediaDeck } from './MediaDeck';

class KaraokeSnapshot {
  beats: KaraokeBeat[];
  active: number;

  constructor(beats: KaraokeBeat[], active: number) {
    this.beats = beats;
    this.active = active;
  }
}

@Component
export struct KaraokePanel {
  @StorageProp('mukeLight') light: boolean = false;
  data: NativeLine[] = [];
  current: number = 0;
  source: string = '';
  close: () => void = () => {};
  apply: (rows: NativeLine[], index: number, message: string) => void = () => {};

  @State private beats: KaraokeBeat[] = [];
  @State private times: number[] = [0];
  @State private active: number = 0;
  @State private cut: number = 1;
  @State private zoom: boolean = false;
  @State private warning: string = '';
  @State private text: string = '';
  @State private script: string = '';
  @State private command: string = '';
  @State private fromMs: number = 0;
  @State private toMs: number = 0;
  @State private silent: boolean = false;
  @State private canUndo: boolean = false;
  @State private canRedo: boolean = false;
  @State private whole: boolean = false;
  @State private scopeAll: boolean = false;
  @State private compact: boolean = false;
  @State private duration: string = '';
  private original: string = '';
  private history: KaraokeSnapshot[] = [];
  private future: KaraokeSnapshot[] = [];
  private total: number = 0;
  private start: number = 0;
  private clock: number = 0;
  private timer: number = -1;
  private sequence: number = 0;
  private ctx: CanvasRenderingContext2D = new CanvasRenderingContext2D(new RenderingContextSettings(true));
  private widthVp: number = 0;
  private left: number = 0;
  private right: number = 1;
  private dragEdge: number = -1;
  private draft: KaraokeBeat[] = [];

  aboutToAppear(): void {
    const line = this.data[this.current];
    if (!line) { this.warning = '请先选中一行字幕'; return; }
    this.start = line.start;
    this.clock = line.start;
    this.total = Math.round((line.end - line.start) / 10);
    try {
      const beats = karaokeParse(line.text, this.total);
      this.original = AegisubCore.instance().serialize('preview.ass');
      this.restore(new KaraokeSnapshot(beats, 0));
    } catch (e) { this.warning = (e as Error).message; }
  }

  aboutToDisappear(): void { clearInterval(this.timer); }

  private line(): NativeLine {
    const copy = duplicateLine(this.data[this.current]);
    copy.text = this.text;
    return copy;
  }

  private commit(): void {
    if (!this.beats.length) { return; }
    const rows = this.data.slice();
    rows[this.current] = this.line();
    this.apply(rows, this.current, '卡拉 OK 逐字时间轴');
  }

  private restore(snapshot: KaraokeSnapshot): void {
    this.beats = snapshot.beats;
    this.times = karaokeBounds(this.beats);
    this.text = karaokeWrite(this.beats);
    this.script = previewLine(this.original, this.current, this.line());
    this.canUndo = this.history.length > 0;
    this.canRedo = this.future.length > 0;
    this.select(snapshot.active);
  }

  private travel(back: boolean): void {
    const target = back ? this.history.pop() : this.future.pop();
    if (!target) { return; }
    const stack = back ? this.future : this.history;
    stack.push(new KaraokeSnapshot(this.beats, this.active));
    this.restore(target);
  }

  private change(next: KaraokeBeat[], index: number): void {
    if (next === this.beats || karaokeWrite(next) === this.text) { return; }
    this.history.push(new KaraokeSnapshot(this.beats, this.active));
    if (this.history.length > 50) { this.history.shift(); }
    this.future = [];
    this.restore(new KaraokeSnapshot(next, index));
  }

  private fit(equal: boolean): void {
    try { this.change(karaokeFit(this.beats, this.total, equal), this.active); }
    catch (e) { this.warning = (e as Error).message; }
  }

  private setRange(whole: boolean): void {
    this.whole = whole;
    this.fromMs = this.start + (whole ? 0 : this.times[this.active] * 10);
    this.toMs = this.start + (whole ? this.total : this.times[this.active + 1]) * 10;
  }

  private select(index: number): void {
    if (index < 0 || index >= this.beats.length) { return; }
    this.warning = '';
    this.active = index;
    this.duration = (this.beats[index].cs * 10).toString();
    this.cut = Math.max(1, Math.floor(this.beats[index].glyphs.length / 2));
    this.setRange(false);
    this.stopAt(this.fromMs);
    this.viewport();
  }

  private stopAt(ms: number): void {
    clearInterval(this.timer);
    this.silent = false;
    this.clock = ms;
    this.command = `seek:${ms}:${++this.sequence}`;
    this.paint();
  }

  private play(whole: boolean): void {
    this.setRange(whole);
    if (this.fromMs >= this.toMs) { this.warning = '该段没有时长'; return; }
    this.warning = '';
    clearInterval(this.timer);
    if (this.source) {
      this.command = `line:${++this.sequence}`;
      return;
    }
    const epoch = Date.now();
    this.silent = true;
    this.timer = setInterval(() => {
      const at = this.fromMs + Date.now() - epoch;
      if (at >= this.toMs) { this.stopAt(this.toMs); return; }
      this.command = `seek:${at}:${++this.sequence}`;
    }, 40);
  }

  private move(edge: number, at: number): void {
    const next = karaokeMove(this.beats, edge, at, this.total);
    if (next === this.beats) { this.warning = '已到可调边界'; return; }
    this.change(next, this.active);
  }

  private mark(start: number, end: number): void {
    if (this.whole) { this.warning = '请先点选一个音节，再用波形标记边界'; return; }
    if (start !== this.fromMs) {
      this.move(this.active, (start - this.start) / 10);
    } else {
      this.move(this.active + 1, (end - this.start) / 10);
    }
  }

  private adjust(delta: number): void {
    this.move(this.active + 1, this.times[this.active + 1] + delta);
  }

  private setDuration(): void {
    const cs = Number(this.duration) / 10;
    const end = this.active + 1;
    const max = (end === this.beats.length ? this.total : this.times[end + 1] - 1) - this.times[this.active];
    if (max < 1) { this.warning = '没有可用时长，请先合并音节或按比例铺满'; return; }
    if (!/^\d+$/.test(this.duration) || !Number.isInteger(cs) || cs < 1 || cs > max) {
      this.warning = `请输入 10 至 ${max * 10} ms 之间的时长，精确到 10 ms`;
      return;
    }
    this.warning = '';
    if (cs !== this.beats[this.active].cs) { this.move(end, this.times[this.active] + cs); }
  }

  private viewport(): void {
    const span = Math.max(this.total, this.times[this.beats.length]);
    this.left = 0;
    this.right = span;
    if (this.zoom) {
      this.left = this.times[Math.max(0, this.active - 1)];
      this.right = Math.max(this.left + 1, this.times[Math.min(this.beats.length, this.active + 2)]);
    }
    this.paint();
  }

  private x(cs: number): number {
    return 10 + (cs - this.left) * (this.widthVp - 20) / (this.right - this.left);
  }

  private at(x: number): number {
    return this.left + (x - 10) * (this.right - this.left) / Math.max(1, this.widthVp - 20);
  }

  private beginDrag(e: GestureEvent): void {
    if (!e.fingerList.length) { return; }
    const x = e.fingerList[0].localX - e.offsetX;
    let distance = 16;
    this.dragEdge = -1;
    for (let i = 1; i < this.times.length; i++) {
      const gap = Math.abs(this.x(this.times[i]) - x);
      if (gap < distance) { this.dragEdge = i; distance = gap; }
    }
    if (this.dragEdge > 0) { this.stopAt(this.clock); this.drag(e); }
  }

  private drag(e: GestureEvent): void {
    if (this.dragEdge < 1) { return; }
    const at = this.times[this.dragEdge] + e.offsetX * (this.right - this.left) / Math.max(1, this.widthVp - 20);
    this.draft = karaokeMove(this.beats, this.dragEdge, at, this.total);
    this.paint();
  }

  private finishDrag(apply: boolean): void {
    const edge = this.dragEdge;
    this.dragEdge = -1;
    if (apply && edge > 0 && this.draft.length) { this.change(this.draft, edge - 1); }
    this.draft = [];
    this.paint();
  }

  private paint(): void {
    if (this.widthVp <= 20 || !this.beats.length) { return; }
    const beats = this.draft.length ? this.draft : this.beats;
    const times = this.draft.length ? karaokeBounds(beats) : this.times;
    const c = this.ctx;
    const colors = theme(this.light);
    const play = (this.clock - this.start) / 10;
    c.clearRect(0, 0, this.widthVp, 95);
    c.font = '11vp sans-serif';
    c.textAlign = 'left';
    c.fillStyle = colors.muted;
    c.fillText(stamp(this.start + this.left * 10), 6, 14);
    c.textAlign = 'right';
    c.fillText(stamp(this.start + this.right * 10), this.widthVp - 6, 14);
    c.textAlign = 'center';
    c.fillStyle = colors.accent;
    const at = this.dragEdge > 0 ? times[this.dragEdge] : play;
    c.fillText(stamp(this.start + at * 10), this.widthVp / 2, 14);
    for (let i = 0; i < beats.length; i++) {
      const a = this.x(times[i]);
      const b = this.x(times[i + 1]);
      if (b <= 9 || a >= this.widthVp - 9) { continue; }
      const selected = (this.dragEdge > 0 ? this.dragEdge - 1 : this.active) === i;
      c.fillStyle = selected ? colors.selection : (i % 2 ? colors.odd : colors.button);
      c.fillRect(a, 24, b - a, 58);
      if (b - a > 18) {
        c.fillStyle = selected ? colors.accent : colors.text;
        c.font = '16vp sans-serif';
        c.fillText(beats[i].label.trim() || (beats[i].raw ? '␣' : '休'), (a + b) / 2, 48, b - a - 7);
        if (b - a >= 36) {
          c.font = '11vp sans-serif';
          c.fillStyle = colors.muted;
          c.fillText(`${beats[i].cs * 10}ms`, (a + b) / 2, 68, b - a - 6);
        }
      }
      c.fillStyle = selected ? colors.accent : colors.grip;
      c.fillRect(b - 1, 21, 2, 65);
      c.fillRect(b - 4, 76, 8, 10);
      if (play >= times[i] && play < times[i + 1]) {
        c.fillStyle = colors.accent;
        c.fillRect(a, 24, b - a, 4);
      }
    }
    if (play >= this.left && play <= this.right && this.dragEdge < 0) {
      c.fillStyle = colors.warning;
      c.fillRect(this.x(play) - 1, 18, 2, 74);
    }
  }

  private splitLabel(): string {
    const chars = this.beats[this.active].glyphs.map((g: KaraokeGlyph) => g.label);
    return chars.slice(0, this.cut).join('') + '  │  ' + chars.slice(this.cut).join('');
  }

  @Builder
  private button(label: string, action: () => void, enabled: boolean = true, accent: boolean = false) {
    Button(label, { type: ButtonType.Normal })
      .fontSize(13).height(32).borderRadius(6).padding({ left: 10, right: 10 })
      .fontColor(accent ? theme(this.light).base : theme(this.light).text)
      .backgroundColor(accent ? theme(this.light).accent : theme(this.light).button)
      .enabled(enabled).opacity(enabled ? 1 : 0.42).onClick(action)
  }

  @Builder
  private timeline() {
    Canvas(this.ctx)
      .width('100%').height(95).backgroundColor(theme(this.light).base).borderRadius(8)
      .onReady(() => { this.widthVp = this.ctx.width; this.paint(); })
      .onAreaChange((_, area) => { this.widthVp = Number(area.width); this.paint(); })
      .onClick((e: ClickEvent) => this.select(karaokeHit(this.times, this.at(e.x))))
      .gesture(PanGesture({ direction: PanDirection.Horizontal, distance: 2 })
        .onActionStart((e: GestureEvent) => this.beginDrag(e))
        .onActionUpdate((e: GestureEvent) => this.drag(e))
        .onActionEnd((e: GestureEvent) => { this.drag(e); this.finishDrag(true); })
        .onActionCancel(() => this.finishDrag(false)))
    Row({ space: 6 }) {
      this.button('上一段', () => this.select(this.active - 1), this.active > 0)
      Column({ space: 2 }) {
        Text(`${this.active + 1} / ${this.beats.length}　${this.beats[this.active].label || '空拍'}`)
          .fontSize(15).fontColor(theme(this.light).text).maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
        Text(`${this.times[this.active] * 10} → ${this.times[this.active + 1] * 10} ms`)
          .fontSize(12).fontColor(theme(this.light).muted)
      }.layoutWeight(1)
      this.button('下一段', () => this.select(this.active + 1), this.active + 1 < this.beats.length)
      this.button(this.zoom ? '全景' : '放大', () => { this.zoom = !this.zoom; this.viewport(); })
    }.width('100%')
  }

  @Builder
  private controls() {
    Flex({ wrap: FlexWrap.Wrap, alignItems: ItemAlign.Center, space: { main: LengthMetrics.vp(6), cross: LengthMetrics.vp(6) } }) {
      TextInput({ text: this.duration, placeholder: '时长' }).height(32).width(90).fontSize(14)
        .fontColor(theme(this.light).text).backgroundColor(theme(this.light).base).type(InputType.Number)
        .onChange((s: string) => { this.duration = s; }).onSubmit(() => this.setDuration())
      this.button('设时长 (ms)', () => this.setDuration())
      this.button('−100', () => this.adjust(-10))
      this.button('−10', () => this.adjust(-1))
      this.button('+10', () => this.adjust(1))
      this.button('+100', () => this.adjust(10))
      this.button('合并右段', () => this.change(karaokeMerge(this.beats, this.active), this.active),
        this.active + 1 < this.beats.length)
      this.button('均分本行', () => this.fit(true))
      this.button('按比例铺满', () => this.fit(false))
      this.button('逐字拆开', () => this.change(karaokeExpand(this.beats), 0))
    }.width('100%')
    if (this.beats[this.active].glyphs.length > 1) {
      Row({ space: 6 }) {
        Text(this.splitLabel()).fontColor(theme(this.light).text).fontSize(15).layoutWeight(1).maxLines(2)
        this.button('←', () => { this.cut--; }, this.cut > 1)
        this.button('→', () => { this.cut++; }, this.cut < this.beats[this.active].glyphs.length - 1)
        this.button('在此拆分', () => this.change(karaokeSplit(this.beats, this.active, this.cut), this.active),
          this.beats[this.active].cs >= 2)
      }.width('100%')
    }
    Flex({ wrap: FlexWrap.Wrap, alignItems: ItemAlign.Center, space: { main: LengthMetrics.vp(6), cross: LengthMetrics.vp(6) } }) {
      this.button(this.scopeAll ? '效果：全行' : '效果：选段', () => { this.scopeAll = !this.scopeAll; })
      this.button('k 跳色', () => this.mode('k'), true, this.beats[this.active].tag === 'k')
      this.button('kf 扫色', () => this.mode('kf'), true, this.beats[this.active].tag === 'kf' || this.beats[this.active].tag === 'K')
      this.button('ko 描边', () => this.mode('ko'), true, this.beats[this.active].tag === 'ko')
    }.width('100%')
  }

  private mode(tag: string): void {
    this.change(karaokeMode(this.beats, this.scopeAll ? -1 : this.active, tag), this.active);
  }

  @Builder
  private player() {
    Row({ space: 6 }) {
      this.button('播放选段', () => this.play(false), this.beats[this.active].cs > 0)
      this.button('播放整行', () => this.play(true))
      this.button('暂停', () => this.stopAt(this.clock))
      Text(!this.source ? (this.silent ? '无声播放中' : '无声预览') : (this.whole ? '整行' : '选段'))
        .fontSize(12).fontColor(theme(this.light).muted).layoutWeight(1).maxLines(1)
    }.width('100%')
    MediaDeck({ source: this.source, script: this.script, startMs: this.fromMs, endMs: this.toMs,
      command: this.command, videoFraction: 0.4, vertical: this.compact,
      onPosition: (ms: number) => { this.clock = ms; this.paint(); },
      onMark: (a: number, b: number) => this.mark(a, b),
      onMessage: (message: string) => { this.warning = message; }
    }).width('100%').height(this.compact ? 340 : 190).clip(true).borderRadius(8)
  }

  build() {
    Column({ space: 10 }) {
      Row({ space: 6 }) {
        Text('卡拉 OK · 逐字时间轴').fontSize(17).fontWeight(FontWeight.Medium)
          .fontColor(theme(this.light).text).layoutWeight(1)
        this.button('撤销', () => this.travel(true), this.canUndo)
        this.button('重做', () => this.travel(false), this.canRedo)
      }.width('100%')
      if (this.beats.length > 0) {
        Scroll() {
          Column({ space: 9 }) {
            Text('点选音节，拖动竖线调整时间。合并沿用左段效果，分割保留原时长。')
              .fontSize(12).fontColor(theme(this.light).muted).width('100%')
            this.timeline()
            this.controls()
            this.player()
            Text('ASS 写回预览').fontSize(12).fontColor(theme(this.light).muted).width('100%')
            Text(this.text).fontSize(14).fontColor(theme(this.light).text).width('100%').copyOption(CopyOptions.InApp)
              .padding(9).backgroundColor(theme(this.light).base).borderRadius(6)
          }.width('100%').padding({ right: 5 })
        }.width('100%').layoutWeight(1).align(Alignment.TopStart)
      } else {
        Blank()
      }
      if (this.warning) {
        Text(this.warning).fontSize(13).fontColor(theme(this.light).warning).width('100%')
      }
      Row({ space: 8 }) {
        if (this.beats.length > 0) {
          Text(`已分配 ${this.times[this.beats.length] * 10} / ${this.total * 10} ms`)
            .fontSize(13).layoutWeight(1).fontColor(this.times[this.beats.length] === this.total ?
              theme(this.light).muted : theme(this.light).warning)
        } else {
          Blank()
        }
        this.button('取消', () => this.close())
        this.button('写回本行', () => this.commit(), this.beats.length > 0, true)
      }.width('100%')
    }.width('95%').height('94%').constraintSize({ maxWidth: 900, maxHeight: 780 })
    .backgroundColor(theme(this.light).panel).borderRadius(14).padding(14)
    .onAreaChange((_, area) => { this.compact = Number(area.width) < 460; })
  }
}
