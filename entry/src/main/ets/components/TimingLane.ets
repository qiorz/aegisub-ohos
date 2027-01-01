import { requestKeyFocus } from '../core/ShortcutKeys';
import { KeyCode } from '@kit.InputKit';
import { DragPart, DragPreview, TimingRow, dragPart, overlaps, previewDrag, rowShift } from '../core/TimingDrag';

const INK_IN = '#4EE7CD';
const INK_OUT = '#FFA77C';
const WARNING = '#FF7587';
const NO_KEYS: Int32Array = new Int32Array(0);

// The media canvas stays untouched. Only the preview changes until a single release.
@Component
export struct TimingLane {
  @Prop @Watch('paint') laneRows: TimingRow[] = [];
  @Prop @Watch('reset') laneId: number = -1;
  @Prop @Watch('reset') laneMulti: boolean = false;
  @Prop @Watch('reset') startMs: number = 0;
  @Prop @Watch('reset') endMs: number = 0;
  @Prop @Watch('reset') left: number = 0;
  @Prop @Watch('reset') span: number = 12000;
  @Prop @Watch('reset') duration: number = 0;
  @Prop cursorMs: number = 0;
  getKeys: () => Int32Array = () => NO_KEYS;
  onDragMark: (start: number, end: number, move: boolean) => void = () => {};
  onLaneSelect: (id: number) => void = () => {};
  onSeek: (ms: number) => void = () => {};
  onMouseMark: (ms: number, start: boolean) => void = () => {};
  onFocusWave: () => void = () => {};
  onWaveKey: (e: KeyEvent) => boolean = () => false;

  @State private neighborSnap: boolean = true;
  @State private cursorSnap: boolean = true;
  @State private keySnap: boolean = true;
  @State private bypass: boolean = false;
  @State private dragging: boolean = false;
  private ctx: CanvasRenderingContext2D = new CanvasRenderingContext2D(new RenderingContextSettings(true));
  private w: number = 0;
  private h: number = 0;
  private down: boolean = false;
  private finger: boolean = false;
  private origin: number = 0;
  private originY: number = 0;
  private part: DragPart = DragPart.None;
  private neighbor: number = -1;
  private preview: DragPreview | undefined = undefined;

  private menu(): MenuElement[] {
    const options: MenuElement[] = [
      { value: (this.neighborSnap ? '✓ ' : '') + '相邻字幕边界', action: () => { this.neighborSnap = !this.neighborSnap; } },
      { value: (this.cursorSnap ? '✓ ' : '') + '播放头', action: () => { this.cursorSnap = !this.cursorSnap; } },
      { value: (this.keySnap ? '✓ ' : '') + '关键帧', action: () => { this.keySnap = !this.keySnap; } },
      { value: (this.bypass ? '✓ ' : '') + '下次拖动不吸附', action: () => { this.bypass = !this.bypass; } },
      { value: '按住 Alt 暂停吸附 · Esc 取消', enabled: false, action: () => {} },
      { value: '触控拖出上下边缘取消 · 点底栏多选', enabled: false, action: () => {} }
    ];
    return options;
  }

  private reset(): void {
    this.down = false;
    this.dragging = false;
    this.preview = undefined;
    this.paint();
  }

  private px(ms: number): number {
    return (ms - this.left) * this.w / this.span;
  }

  private time(x: number): number {
    return this.left + this.span * Math.min(1, Math.max(0, x / this.w));
  }

  private strip(): number {
    return this.h >= 90 ? 22 : this.h >= 58 ? 14 : this.h >= 44 ? 10 : 0;
  }

  private begin(x: number, y: number, finger: boolean): void {
    if (this.w <= 0 || this.span <= 0) { return; }
    this.down = true;
    this.finger = finger;
    this.origin = x;
    this.originY = y;
    this.neighbor = -1;
    this.part = y <= 20 ? DragPart.None : dragPart(x, this.px(this.startMs), this.px(this.endMs),
      this.w, finger, this.laneMulti);
    if (this.strip() && y >= this.h - this.strip()) {
      // Last painted segment wins if two neighbours overlap.
      const ms = this.time(x);
      for (const row of this.laneRows) {
        if (row.id !== this.laneId && ms >= row.start && ms < row.end) {
          this.neighbor = row.id;
          this.part = DragPart.None;
        }
      }
    }
  }

  private advance(x: number, y: number, alt: boolean): void {
    if (!this.down) { return; }
    if (y < -10 || y > this.h + 10) { this.reset(); return; }
    const dx = x - this.origin;
    const slop = this.finger ? 5 : 2;
    if (!this.dragging && Math.abs(dx) < slop) {
      if (Math.abs(y - this.originY) > 12) { this.reset(); }
      return;
    }
    if (this.part === DragPart.None) { return; }
    this.dragging = true;
    const snap = !alt && !this.bypass;
    const scale = this.span / this.w;
    this.preview = previewDrag({
      start: this.startMs, end: this.endMs, part: this.part, duration: this.duration,
      delta: dx * scale, tolerance: Math.min(180, (this.finger ? 10 : 6) * scale),
      rows: this.laneRows, laneId: this.laneId, multi: this.laneMulti,
      neighbors: snap && this.neighborSnap, cursor: snap && this.cursorSnap ? this.cursorMs : -1,
      keys: snap && this.keySnap ? this.getKeys() : NO_KEYS
    });
    this.paint();
  }

  private finish(x: number, y: number, alt: boolean): void {
    this.advance(x, y, alt);
    if (!this.down) { return; }
    const dragged = this.dragging;
    const result = this.preview;
    this.reset();
    if (dragged) {
      this.bypass = false;
      if (result && result.delta !== 0) { this.onDragMark(result.start, result.end, this.part === DragPart.Move); }
    } else if (this.neighbor >= 0) {
      if (Math.abs(x - this.origin) < 6) { this.onLaneSelect(this.neighbor); }
    } else if (this.finger || this.originY <= 20 || this.laneMulti) {
      this.onSeek(this.time(this.finger ? x : this.origin));
    } else {
      this.onMouseMark(this.time(this.origin), true);
    }
  }

  private mouse(e: MouseEvent): void {
    if (this.w <= 0 || (this.down && this.finger)) { return; }
    if (e.action === MouseAction.Press) {
      if (this.down) { this.reset(); return; }
      requestKeyFocus(this.getUIContext(), 'timingWave');
      if (e.button === MouseButton.Left) { this.begin(e.x, e.y, false); }
      else if (e.y <= 20 || e.button === MouseButton.Middle || this.laneMulti) { this.onSeek(this.time(e.x)); }
      else if (e.button === MouseButton.Right) { this.onMouseMark(this.time(e.x), false); }
    } else if (this.down) {
      const alt = e.getModifierKeyState ? e.getModifierKeyState(['Alt']) : false;
      if (e.action === MouseAction.Move) { this.advance(e.x, e.y, alt); }
      if (e.action === MouseAction.Release && e.button === MouseButton.Left) { this.finish(e.x, e.y, alt); }
    }
  }

  private touch(e: TouchEvent): void {
    if (e.source !== SourceType.TouchScreen) { return; }
    if (e.type === TouchType.Cancel || e.touches.length > 1 || !e.changedTouches.length) {
      this.reset();
      return;
    }
    const point = e.changedTouches[0];
    if (e.type === TouchType.Down) {
      requestKeyFocus(this.getUIContext(), 'timingWave');
      this.begin(point.x, point.y, true);
    }
    else if (this.finger && e.type === TouchType.Move) { this.advance(point.x, point.y, false); }
    else if (this.finger && e.type === TouchType.Up) { this.finish(point.x, point.y, false); }
  }

  private keyboard(e: KeyEvent): boolean {
    if (this.down && e.type === KeyType.Down && e.keyCode === KeyCode.KEYCODE_ESCAPE) {
      this.reset();
      return true;
    }
    return this.onWaveKey(e);
  }

  private grip(x: number, start: boolean): void {
    if (x < 0 || x > this.w) { return; }
    const c = this.ctx;
    c.fillStyle = start ? INK_IN : INK_OUT;
    c.fillRect(start ? x : x - 2, 20, 2, this.h - 20);
    if (this.laneMulti) { return; }
    const mid = (this.h + 20 - this.strip()) / 2;
    const height = Math.min(26, this.h - 20 - this.strip());
    const left = Math.max(0, Math.min(this.w - 10, x - 5));
    c.fillRect(left, mid - height / 2, 10, height);
    c.fillStyle = '#142235';
    c.fillRect(left + 3, mid - 4, 1, 8);
    c.fillRect(left + 6, mid - 4, 1, 8);
  }

  private paint(): void {
    const c = this.ctx;
    const w = this.w;
    const h = this.h;
    c.clearRect(0, 0, w, h);
    if (w < 2 || h < 24 || this.span <= 0) { return; }
    const p = this.preview;
    const start = p ? p.start : this.startMs;
    const end = p ? p.end : this.endMs;
    const strip = this.strip();
    c.font = '11vp sans-serif';
    if (p) {
      c.fillStyle = 'rgba(10,16,26,0.45)';
      c.fillRect(0, 20, w, h - 20);
      c.fillStyle = 'rgba(68,213,189,0.23)';
      c.fillRect(this.px(start), 20, this.px(end) - this.px(start), h - 20);
    }
    for (const row of this.laneRows) {
      if (row.id === this.laneId || row.end <= row.start) { continue; }
      const shift = rowShift(row, this.laneMulti, p ? p.delta : 0);
      const a = this.px(row.start + shift);
      const b = this.px(row.end + shift);
      if (b <= 0 || a >= w) { continue; }
      const conflict = overlaps(start, end, row, shift);
      if (conflict) {
        c.fillStyle = 'rgba(255,78,104,0.35)';
        const from = Math.max(a, this.px(start));
        c.fillRect(from, 20, Math.min(b, this.px(end)) - from, h - 20);
      }
      c.fillStyle = conflict ? WARNING : row.selected ? INK_IN : '#83A9DA';
      c.fillRect(a, 20, 1, h - 20);
      c.fillRect(b - 1, 20, 1, h - 20);
      const left = Math.max(0, a);
      const width = Math.min(w, b) - left;
      c.fillRect(left, h - (strip || 3), Math.max(1, width - 1), strip || 3);
      if (strip >= 14 && width > 20) {
        c.fillStyle = '#09192B';
        c.fillText((row.selected ? '✓' : '') + (row.id + 1), left + 3, h - strip / 2 + 4, width - 6);
      }
    }
    this.grip(this.px(start), true);
    this.grip(this.px(end), false);
    if (this.dragging) {
      c.fillStyle = '#122032';
      c.fillRect(0, 0, w, 20);
      c.fillStyle = !p || p.conflict ? WARNING : INK_IN;
      const part = this.part === DragPart.Start ? '入点' : this.part === DragPart.End ? '出点' : '平移';
      const text = p ? `${part} ${p.delta > 0 ? '+' : ''}${p.delta} ms` +
        (p.source ? ' · 吸附' + p.source : '') + (p.conflict ? ' · 重叠' : '') : '区间超出可编辑范围';
      c.fillText(text, 5, 14, Math.max(1, w - 10));
    }
  }

  build() {
    Stack({ alignContent: Alignment.TopEnd }) {
      Canvas(this.ctx)
        .width('100%').height('100%').hitTestBehavior(HitTestMode.None)
        .onReady(() => {
          this.w = this.ctx.width;
          this.h = this.ctx.height;
          this.paint();
        })
        .onAreaChange((_, area) => {
          this.w = Number(area.width);
          this.h = Number(area.height);
          this.reset();
        })
      // Canvas draws the lane but cannot reliably take keyboard focus. Keep pointer
      // coordinates and keyboard navigation on the same full-size interaction layer.
      Text('').id('timingWave').width('100%').height('100%')
        .accessibilityText('字幕波形').focusable(true).focusOnTouch(true)
        .onTouch((e: TouchEvent) => this.touch(e))
        .onMouse((e: MouseEvent) => this.mouse(e))
        .onHover((over: boolean) => { if (!over && this.down && !this.finger) { this.reset(); } })
        .onFocus(() => this.onFocusWave())
        .onBlur(() => this.reset())
        .onKeyPreIme((e: KeyEvent) => this.keyboard(e))
        .onKeyEvent((e: KeyEvent) => this.keyboard(e))
      if (!this.dragging) {
        Text(this.bypass ? '暂停吸附 ▾' : this.neighborSnap || this.cursorSnap || this.keySnap ? '吸附 ▾' : '自由 ▾')
          .fontSize(11).height(20).padding({ left: 7, right: 7 }).fontColor(INK_IN).backgroundColor('#253344')
          .bindMenu(this.menu()).accessibilityText('配置字幕边界、播放头和关键帧吸附')
      }
    }.width('100%').height('100%').clip(true)
  }
}
