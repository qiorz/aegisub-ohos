import { image } from '@kit.ImageKit';
import { media } from '@kit.MediaKit';
import { fileIo } from '@kit.CoreFileKit';
import { checkedFrame } from './DeckTasks';
import { NativeLine, NativeStyle } from '../core/NativeTypes';
import { blankLine, duplicateLine, previewLine, stamp } from '../core/SubtitleText';
import { theme } from '../core/Theme';
import { VisualMode, VisualModel, visualNumber, visualPan, visualRead, visualWrite } from '../core/VisualTransform';

const LABELS: string[] = ['横坐标', '纵坐标', '角度 °', '横向 %', '纵向 %', '左', '上', '右', '下'];
const HINTS: string[] = ['拖动画面平移锚点，点击直接定位', '左右拖动调整 Z 轴旋转，向右为正',
  '向右或向上拖动等比放大；数值可分别调整', '拖出矩形，拖动四角调整边界'];

function retire(map: image.PixelMap | null): void {
  if (map) { setTimeout(() => { map.release().catch(() => {}); }, 96); }
}

@Component
export struct VisualPanel {
  @StorageProp('mukeLight') light: boolean = false;
  script: string = '';
  index: number = -1;
  line: NativeLine = blankLine();
  styles: NativeStyle[] = [];
  source: string = '';
  timeMs: number = 0;
  onApply: (text: string) => void = () => {};
  onClose: () => void = () => {};

  private model: VisualModel = new VisualModel();
  private live: boolean = false;
  private drawing: boolean = false;
  private dirty: boolean = false;
  private timer: number = -1;
  private at: number = 0;
  private before: string = '';
  private after: string = '';
  private base: number[] = [];
  private baseClip: boolean = false;
  private startX: number = 0;
  private startY: number = 0;
  @State private w: number = 0;
  @State private h: number = 0;
  @State private ratio: number = 1;
  @State private still: image.PixelMap | null = null;
  @State private captionMap: image.PixelMap | null = null;
  @State private mode: VisualMode = VisualMode.Position;
  @State private values: number[] = [];
  @State private fields: string[] = [];
  @State private clipEnabled: boolean = false;
  @State private output: string = '';
  @State private blocked: string = '';
  @State private invalid: string = '';
  @State private frameNote: string = '';
  @State private backgroundNote: string = '纯色背景';

  aboutToAppear(): void {
    this.live = true;
    try {
      this.model = visualRead(this.script, this.line, this.styles);
      this.ratio = this.model.width / this.model.height;
      this.at = this.timeMs >= this.line.start && this.timeMs < this.line.end ? Math.floor(this.timeMs) :
        Math.floor((this.line.start + this.line.end) / 2);
      // Locate the event once, not on every pointer update. Never touch the live document.
      const row = duplicateLine(this.line);
      row.text = '\u0000visual\u0000';
      const marked = previewLine(this.script, this.index, row);
      const point = marked.indexOf(row.text);
      if (point < 0 || point !== marked.lastIndexOf(row.text)) { throw new Error('未找到当前行，请关闭工具后重试'); }
      this.before = marked.substring(0, point);
      this.after = marked.substring(point + row.text.length);
      this.restore();
      if (this.source) { this.loadStill(); }
    } catch (e) { this.blocked = (e as Error).message; }
  }

  aboutToDisappear(): void {
    this.live = false;
    clearTimeout(this.timer);
    retire(this.captionMap); retire(this.still);
    this.captionMap = null; this.still = null;
  }

  private async loadStill(): Promise<void> {
    this.backgroundNote = '读取静帧…';
    let file: fileIo.File | undefined = undefined;
    let generator: media.AVImageGenerator | undefined = undefined;
    let map: image.PixelMap | null = null;
    try {
      file = fileIo.openSync(this.source, fileIo.OpenMode.READ_ONLY);
      generator = await media.createAVImageGenerator();
      if (!this.live) { return; }
      generator.fdSrc = { fd: file.fd };
      map = await generator.fetchScaledFrameByTime(this.at * 1000, media.AVImageQueryOptions.AV_IMAGE_QUERY_CLOSEST,
        { width: 1280 });
      const info = await map.getImageInfo();
      if (!this.live || !info.size.height || !info.size.width) { return; }
      this.ratio = info.size.width / info.size.height;
      this.still = map; map = null;
      this.backgroundNote = '视频静帧';
      this.schedule();
    } catch {
      if (this.live) { this.backgroundNote = '静帧不可用 · 纯色背景'; }
    } finally {
      retire(map);
      if (generator) { try { await generator.release(); } catch {} }
      if (file) { try { fileIo.closeSync(file); } catch {} }
    }
  }

  private schedule(): void {
    if (!this.live || this.w < 2 || this.h < 2 || this.blocked) { return; }
    this.dirty = true;
    if (!this.drawing && this.timer < 0) { this.timer = setTimeout(() => this.paint(), 16); }
  }

  private async paint(): Promise<void> {
    this.timer = -1; this.dirty = false; this.drawing = true;
    try {
      const w = Math.max(2, Math.round(Math.min(1280, 720 * this.ratio)));
      const h = Math.max(2, Math.round(w / this.ratio));
      const bytes = await checkedFrame(this.before + this.output + this.after, this.at, w, h);
      if (!this.live) { return; }
      const buffer = bytes.byteOffset === 0 && bytes.byteLength === bytes.buffer.byteLength ? bytes.buffer : bytes.slice().buffer;
      const map = bytes.length ? image.createPixelMapSync(buffer, { size: { width: w, height: h },
        srcPixelFormat: image.PixelMapFormat.RGBA_8888, alphaType: image.AlphaType.PREMUL }) : null;
      retire(this.captionMap); this.captionMap = map;
      this.frameNote = map ? '' : '当前画面无可见字幕，请检查位置和裁剪';
    } catch {
      if (this.live) {
        retire(this.captionMap); this.captionMap = null; this.frameNote = '预览失败，请检查字幕和字体';
      }
    } finally {
      this.drawing = false;
      if (this.dirty) { this.schedule(); }
    }
  }

  private update(next: number[], clip: boolean, typed: boolean = false): void {
    try {
      this.output = visualWrite(this.model, next, clip);
      this.clipEnabled = clip;
      this.values = next;
      if (!typed) { this.fields = next.map((v: number) => v.toString()); }
      this.invalid = '';
      this.schedule();
    } catch (e) { this.invalid = (e as Error).message; }
  }

  private restore(): void { this.update(this.model.initial.slice(), this.model.clip); }

  private typeValue(i: number, text: string): void {
    this.fields[i] = text;
    try {
      const next = this.fields.map((s: string) => visualNumber(s));
      this.update(next, this.clipEnabled || i >= 5, true);
    } catch (e) { this.invalid = (e as Error).message; }
  }

  private step(i: number, delta: number): void {
    const next = this.values.slice();
    next[i] = Math.round((next[i] + delta) * 1000) / 1000;
    this.update(next, this.clipEnabled || i >= 5);
  }

  private pictureWidth(): number { return Math.min(this.w, this.h * this.ratio); }
  private pictureHeight(): number { return this.pictureWidth() / this.ratio; }
  private px(i: number): number { return this.values[i] * this.pictureWidth() / this.model.width; }
  private py(i: number): number { return this.values[i] * this.pictureHeight() / this.model.height; }

  private pan(event: GestureEvent): void {
    if (!this.base.length) { return; }
    this.update(visualPan(this.mode, this.base, this.startX, this.startY, event.offsetX, event.offsetY,
      this.pictureWidth(), this.pictureHeight(), this.model, this.baseClip), this.baseClip || this.mode === VisualMode.Clip);
  }

  @Builder
  private handle(ix: number, iy: number) {
    Circle().width(10).height(10).fill('#44D5BD').stroke('#102534').strokeWidth(1)
      .position({ x: this.px(ix) - 5, y: this.py(iy) - 5 }).hitTestBehavior(HitTestMode.None)
  }

  @Builder
  private picture() {
    Stack({ alignContent: Alignment.TopStart }) {
      if (this.still) {
        Image(this.still).width('100%').height('100%').objectFit(ImageFit.Fill).hitTestBehavior(HitTestMode.None)
      }
      if (this.captionMap) {
        Image(this.captionMap).width('100%').height('100%').objectFit(ImageFit.Fill).hitTestBehavior(HitTestMode.None)
      }
      if (this.clipEnabled && this.mode === VisualMode.Clip) {
        Column().width(this.px(7) - this.px(5)).height(this.py(8) - this.py(6))
          .border({ width: 1, color: '#44D5BD' }).position({ x: this.px(5), y: this.py(6) })
          .hitTestBehavior(HitTestMode.None)
        this.handle(5, 6)
        this.handle(5, 8)
        this.handle(7, 6)
        this.handle(7, 8)
      } else if (this.mode !== VisualMode.Clip) {
        Circle().width(18).height(18).fill('#00000000').stroke('#44D5BD').strokeWidth(2)
          .position({ x: this.px(0) - 9, y: this.py(1) - 9 }).hitTestBehavior(HitTestMode.None)
        this.handle(0, 1)
      }
    }
    .width(this.pictureWidth()).height(this.pictureHeight()).backgroundColor('#283649').clip(true)
    .gesture(GestureGroup(GestureMode.Exclusive,
      PanGesture({ direction: PanDirection.All, distance: 2 })
        .onActionStart((event: GestureEvent) => {
          const point = event.fingerList.find((p: FingerInfo) => !!p);
          if (!point) { this.base = []; return; }
          this.base = this.values.slice(); this.baseClip = this.clipEnabled;
          this.startX = point.localX - event.offsetX;
          this.startY = point.localY - event.offsetY;
          this.pan(event);
        })
        .onActionUpdate((event: GestureEvent) => this.pan(event))
        .onActionEnd((event: GestureEvent) => { this.pan(event); this.base = []; })
        .onActionCancel(() => {
          if (this.base.length) { this.update(this.base, this.baseClip); this.base = []; }
        }),
      TapGesture().onAction((event: GestureEvent) => {
        if (this.mode !== VisualMode.Position || this.pictureWidth() < 1) { return; }
        const next = this.values.slice();
        const point = event.fingerList.find((p: FingerInfo) => !!p);
        if (!point) { return; }
        next[0] = Math.round(point.localX * this.model.width / this.pictureWidth());
        next[1] = Math.round(point.localY * this.model.height / this.pictureHeight());
        this.update(next, this.clipEnabled);
      })
    ))
  }

  @Builder
  private tab(title: string, id: VisualMode) {
    Button(title).fontSize(14).height(32).layoutWeight(1)
      .fontColor(id === this.mode ? theme(this.light).accent : theme(this.light).text)
      .backgroundColor(id === this.mode ? theme(this.light).selection : theme(this.light).button)
      .onClick(() => {
        if (this.invalid) { this.update(this.values.slice(), this.clipEnabled); }
        this.mode = id;
      })
  }

  @Builder
  private adjust(i: number, delta: number) {
    Button(delta < 0 ? '−' : '+').width(27).height(28).padding(0).fontSize(17)
      .backgroundColor(theme(this.light).button).fontColor(theme(this.light).text)
      .onClick(() => this.step(i, delta))
  }

  @Builder
  private field(i: number) {
    Row({ space: 3 }) {
      Text(LABELS[i]).fontSize(12).fontColor(theme(this.light).muted)
      this.adjust(i, -1)
      TextInput({ text: this.fields[i] }).layoutWeight(1).height(32).fontSize(14).maxLength(15)
        .padding({ left: 4, right: 4 }).textAlign(TextAlign.Center).borderRadius(6)
        .backgroundColor(theme(this.light).base).fontColor(theme(this.light).text)
        .onChange((s: string) => this.typeValue(i, s))
      this.adjust(i, 1)
    }.layoutWeight(1)
  }

  @Builder
  private controls() {
    Column({ space: 6 }) {
      Row({ space: 4 }) {
        this.tab('定位', VisualMode.Position)
        this.tab('旋转', VisualMode.Rotate)
        this.tab('缩放', VisualMode.Scale)
        this.tab('裁剪', VisualMode.Clip)
      }.width('100%')
      Row({ space: 6 }) {
        Text(this.invalid || HINTS[this.mode]).fontSize(12).layoutWeight(1)
          .fontColor(this.invalid ? theme(this.light).error : theme(this.light).muted)
        if (this.mode === VisualMode.Clip) {
          Button(this.clipEnabled ? (this.model.inverse ? '移除反裁剪' : '移除裁剪') : '启用裁剪')
            .height(28).fontSize(12).fontColor(theme(this.light).accent).backgroundColor(theme(this.light).button)
            .onClick(() => this.update(this.values.slice(), !this.clipEnabled))
        }
      }.width('100%')
      Row({ space: 8 }) {
        if (this.mode === VisualMode.Position) {
          this.field(0)
          this.field(1)
        } else if (this.mode === VisualMode.Rotate) {
          this.field(2)
        } else if (this.mode === VisualMode.Scale) {
          this.field(3)
          this.field(4)
        } else {
          this.field(5)
          this.field(6)
        }
      }.width('100%')
      if (this.mode === VisualMode.Clip) {
        Row({ space: 8 }) {
          this.field(7)
          this.field(8)
        }.width('100%')
      }
      Text(this.output).fontSize(12).fontColor(theme(this.light).muted).maxLines(1)
        .width('100%').textOverflow({ overflow: TextOverflow.Ellipsis })
    }.width('100%').constraintSize({ maxWidth: 720 }).padding(8)
  }

  build() {
    Column() {
      Row({ space: 6 }) {
        Button('取消').height(32).fontSize(14).backgroundColor(theme(this.light).button)
          .fontColor(theme(this.light).text).onClick(() => this.onClose())
        Text('可视化变换').layoutWeight(1).fontSize(16).fontWeight(FontWeight.Medium)
          .fontColor(theme(this.light).text).maxLines(1)
        if (!this.blocked) {
          Button('还原').height(32).fontSize(14).backgroundColor(theme(this.light).button)
            .fontColor(theme(this.light).text).onClick(() => this.restore())
          Button('应用').height(32).fontSize(14).backgroundColor(theme(this.light).accent)
            .fontColor(theme(this.light).base).enabled(!this.invalid && this.output !== this.line.text)
            .onClick(() => this.onApply(this.output))
        }
      }.width('100%').height(48).padding({ left: 8, right: 8 })
      if (this.blocked) {
        Text(this.blocked).fontColor(theme(this.light).warning).padding(20).layoutWeight(1)
      } else {
        Stack() {
          if (this.w > 0 && this.h > 0) { this.picture() }
          if (this.frameNote) {
            Text(this.frameNote).fontColor('#FFD589').fontSize(12).padding(5).backgroundColor('#CC101927')
              .align(Alignment.TopStart).hitTestBehavior(HitTestMode.None)
          }
        }.width('100%').layoutWeight(1).backgroundColor('#070B10')
        .onAreaChange((_, area) => {
          this.w = Number(area.width); this.h = Number(area.height); this.schedule();
        })
        Text(this.backgroundNote + '  ·  ' + stamp(this.at) + '  ·  ' + this.model.width + ' × ' + this.model.height)
          .fontSize(12).fontColor(theme(this.light).muted).margin({ top: 4 })
        this.controls()
      }
    }.width('100%').height('100%').backgroundColor(theme(this.light).panel)
  }
}
