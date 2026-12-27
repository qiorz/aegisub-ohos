import { image } from '@kit.ImageKit';
import { checkedFrame } from './DeckTasks';
import { NativeStyle } from '../core/NativeTypes';
import { AegisubCore } from '../core/AegisubCore';

@Component
export struct StyleEditor {
  styleIndex: number = 0;
  onClose: () => void = () => {};
  onApplied: (name: string) => void = () => {};
  private core: AegisubCore = AegisubCore.instance();
  @State name: string = '';
  @State font: string = '';
  @State sizeValue: string = '';
  @State color: string = '';
  @State strokeValue: string = '';
  @State alignValue: string = '';
  @State marginValue: string = '';
  @State error: string = '';

  private live: boolean = false;
  private paintVersion: number = 0;
  private timer: number = -1;
  families: string[] = [];
  @State choices: SelectOption[] = [];
  @State heavy: boolean = false;
  @State slanted: boolean = false;
  @State sample: image.PixelMap | null = null;

  aboutToDisappear(): void {
    this.live = false;
    clearTimeout(this.timer);
    this.paintVersion++;
    this.sample = null;
  }

  private repaint(): void {
    clearTimeout(this.timer);
    const token = ++this.paintVersion;
    this.timer = setTimeout(() => this.paintSample(token), 110);
  }

  private async paintSample(token: number): Promise<void> {
    const family = this.font.trim();
    if (!family || /[,\r\n]/.test(family) || !/^[0-9a-fA-F]{8}$/.test(this.color)) { return; }
    const size = Math.max(20, Math.min(92, Number(this.sizeValue) || 48));
    const edge = Math.max(0, Math.min(8, Number(this.strokeValue) || 0));
    const script = '[Script Info]\nScriptType: v4.00+\nPlayResX: 920\nPlayResY: 128\n[V4+ Styles]\n' +
      `Style: Test,${family},${size},&H${this.color},&HFF,&H00000000,&H80000000,` +
      `${this.heavy ? -1 : 0},${this.slanted ? -1 : 0},0,0,100,100,0,0,1,${edge},0,5,0,0,0,1\n` +
      '[Events]\nDialogue: 0,0:00:00.00,0:00:01.00,Test,,0,0,0,,字幕预览  Abc 123\n';
    try {
      const bytes = await checkedFrame(script, 500, 920, 128);
      if (!this.live || token !== this.paintVersion) { return; }
      this.sample = bytes.length ? image.createPixelMapSync(bytes.buffer, {
        size: { width: 920, height: 128 }, srcPixelFormat: image.PixelMapFormat.RGBA_8888,
        alphaType: image.AlphaType.PREMUL
      }) : null;
    } catch { if (this.live && token === this.paintVersion) { this.sample = null; } }
  }

  private displayFace(): string {
    if (this.families.length === 0) { return '未检测到设备字体'; }
    const name = this.font.trim().toLowerCase();
    const match = this.families.find((face: string) => face.toLowerCase() === name);
    return match ? `本机匹配：${match}` : `缺少指定字体，预览用 ${this.families[0]}，保留原字体名`;
  }

  aboutToAppear(): void {
    this.live = true;
    this.choices = this.families.map((name: string): SelectOption => { return { value: name }; });
    const style = this.core.getStyle(this.styleIndex);
    if (!style) { return; }
    this.name = style.name;
    this.font = style.font;
    this.sizeValue = style.fontsize.toString();
    this.color = ((style.primary ^ 0xFF000000) >>> 0).toString(16).padStart(8, '0').toUpperCase();
    this.strokeValue = style.outlineWidth.toString();
    this.alignValue = style.alignment.toString();
    this.marginValue = style.marginV.toString();
    this.heavy = style.bold;
    this.slanted = style.italic;
    this.repaint();
  }

  private apply(copy: boolean): void {
    try {
      const style: NativeStyle | null = this.core.getStyle(this.styleIndex);
      if (!style || !this.font.trim() || !this.name.trim() || /[,\r\n]/.test(this.name + this.font)) {
        this.error = '名称和字体不能为空或含英文逗号'; return;
      }
      if (!/^[0-9a-fA-F]{8}$/.test(this.color) || !/^[1-9]$/.test(this.alignValue) ||
        !/^[0-9]{1,4}$/.test(this.marginValue) || !(Number(this.sizeValue) >= 1 && Number(this.sizeValue) <= 999) ||
        !this.strokeValue.trim() || !(Number(this.strokeValue) >= 0 && Number(this.strokeValue) <= 100)) {
        this.error = '请检查颜色、字号、描边、对齐和边距'; return;
      }
      const name = this.name.trim();
      if (this.core.styles().some((s: NativeStyle, i: number) => (copy || i !== this.styleIndex) && s.name === name)) {
        this.error = '该样式已存在，请使用不同的名称'; return;
      }
      style.name = name;
      style.font = this.font.trim();
      style.fontsize = Number(this.sizeValue);
      style.bold = this.heavy;
      style.italic = this.slanted;
      style.primary = parseInt(this.color, 16) ^ 0xFF000000;
      style.outlineWidth = Number(this.strokeValue);
      style.alignment = Number(this.alignValue);
      style.marginV = Number(this.marginValue);
      const target = copy ? this.core.addStyle(name, this.styleIndex) : this.styleIndex;
      this.core.updateStyle(target, style);
      this.onApplied(name);
    } catch { this.error = '无法更新样式，请检查名称或数值'; }
  }

  @Builder
  field(label: string, value: () => string, change: (value: string) => void) {
    Row() {
      Text(label).width(152).fontColor('#AFBFD2').fontSize(13)
      TextInput({ text: value() }).height(32).layoutWeight(1).backgroundColor('#101927').fontColor('#F0F5FB')
        .borderRadius(5).fontSize(14).onChange((v: string) => { change(v); this.repaint(); })
    }
    .width('100%')
  }

  build() {
    Scroll() {
    Column({ space: 7 }) {
      Text('样式管理').fontWeight(FontWeight.Medium).fontColor(Color.White).fontSize(18)
      this.field('样式名', () => this.name, (v: string) => { this.name = v; })
      this.field('字体', () => this.font, (v: string) => { this.font = v; })
      Row({ space: 8 }) {
        Text('设备字体').width(144).fontColor('#AFBFD2').fontSize(13)
        Select(this.choices).value('选择本机字体').layoutWeight(1).height(34).font({ size: 14 })
          .fontColor('#E8F0FA').backgroundColor('#283B52').onSelect((index: number) => {
            if (index >= 0 && index < this.families.length) { this.font = this.families[index]; this.repaint(); }
          })
      }
      Text(this.displayFace()).fontSize(12).fontColor('#EAC58E').maxLines(2)
      Stack() {
        if (this.sample !== null) {
          Image(this.sample).objectFit(ImageFit.Contain).width('100%').height(58)
        } else {
          Text('字体预览').fontSize(12).fontColor('#8194AB')
        }
      }
      .width('100%').height(58).backgroundColor('#101927').borderRadius(6)
      Row({ space: 8 }) {
        Text('字形').width(144).fontColor('#AFBFD2').fontSize(13)
        Button('粗体').height(29).fontSize(13).fontColor(this.heavy ? '#101927' : Color.White)
          .backgroundColor(this.heavy ? '#44D5BD' : '#364860').onClick(() => { this.heavy = !this.heavy; this.repaint(); })
        Button('斜体').height(29).fontSize(13).fontColor(this.slanted ? '#101927' : Color.White)
          .backgroundColor(this.slanted ? '#44D5BD' : '#364860').onClick(() => { this.slanted = !this.slanted; this.repaint(); })
        Blank()
      }
      this.field('字号  1–999', () => this.sizeValue, (v: string) => { this.sizeValue = v; })
      this.field('主色  AABBGGRR', () => this.color, (v: string) => { this.color = v; })
      this.field('描边  0–100', () => this.strokeValue, (v: string) => { this.strokeValue = v; })
      this.field('对齐  1–9（小键盘）', () => this.alignValue, (v: string) => { this.alignValue = v; })
      this.field('垂直边距', () => this.marginValue, (v: string) => { this.marginValue = v; })
      Text(this.error || '修改影响所有使用此样式的字幕。改名后可另建样式。').fontSize(12).fontColor(this.error ? '#FFAC91' : '#9CAFCA')
      Row({ space: 10 }) {
        Button('取消').backgroundColor('#364860').onClick(() => this.onClose())
        Button('另建样式').backgroundColor('#364860').onClick(() => this.apply(true))
        Button('应用修改').backgroundColor('#44D5BD').fontColor('#071823').onClick(() => this.apply(false))
      }
    }
    .padding(18).width('100%')
    }
    .width(480).constraintSize({ maxHeight: '94%', maxWidth: '94%' }).backgroundColor('#1C2939').borderRadius(12)
  }
}
