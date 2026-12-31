import { theme } from '../core/Theme';
import { StyleLibrary, cloneStyle, stylePresets, updateLibrary, validStyle } from '../core/StyleLibrary';
import { image } from '@kit.ImageKit';
import { picker } from '@kit.CoreFileKit';
import { common } from '@kit.AbilityKit';
import { checkedFrame, fontLibrary, ImportedFace } from './DeckTasks';
import { NativeStyle } from '../core/NativeTypes';
import { AegisubCore } from '../core/AegisubCore';

@Component
export struct StyleEditor {
  @StorageProp('mukeLight') light: boolean = false;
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
  onFontsChanged: (names: string[]) => void = () => {};
  @State fontBusy: boolean = false;
  @State confirmRemove: boolean = false;
  @State copies: ImportedFace[] = [];
  @State copyChoices: SelectOption[] = [];
  @State copyIndex: number = 0;
  @State fontNote: string = '应用内副本 · 最多 16 个，共 96 MiB';
  @State choices: SelectOption[] = [];
  @State heavy: boolean = false;
  @State slanted: boolean = false;
  @State sample: image.PixelMap | null = null;
  private library?: StyleLibrary;
  private base?: NativeStyle;
  private presets: NativeStyle[] = [];
  private favorites: NativeStyle[] = [];
  @State shelf: SelectOption[] = [];
  @State shelfIndex: number = -1;
  @State pendingLibraryAction: string = '';
  @State libraryNote: string = '收藏保存在本机，其他工程也可使用';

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

  private async manageFonts(action: string = 'list'): Promise<void> {
    if (this.fontBusy) { return; }
    this.fontBusy = true;
    this.confirmRemove = false;
    this.error = '';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      let uri = '';
      if (action === 'add') {
        const options = new picker.DocumentSelectOptions();
        options.maxSelectNumber = 1;
        options.fileSuffixFilters = ['字体|.ttf,.otf'];
        const selected = await new picker.DocumentViewPicker(context).select(options);
        if (!this.live || !selected.length || !selected[0]) { return; }
        uri = selected[0];
      }
      const state = await fontLibrary(context.filesDir, action, uri, this.copySlot());
      if (action !== 'list') { this.onFontsChanged(state.names); }
      if (!this.live) { return; }
      this.updateChoices(state.names);
      this.copies = state.copies;
      this.copyChoices = this.copies.map((face: ImportedFace): SelectOption => {
        return { value: face.name || `无效副本 ${face.slot + 1}` };
      });
      if (state.added) { this.font = state.added; }
      const match = this.copies.findIndex((face: ImportedFace) => face.name === this.font);
      this.copyIndex = Math.max(0, match);
      if (action === 'remove') { this.fontNote = '已移除应用内副本，原件和字幕样式不变'; }
      if (state.added) { this.fontNote = '已保存副本，点“应用修改”更新样式'; }
      this.repaint();
    } catch (e) {
      if (this.live) { this.error = (e as Error).message || '字体操作失败，请重试'; }
    } finally {
      if (this.live) { this.fontBusy = false; }
    }
  }

  private updateChoices(names: string[]): void {
    this.choices = names.map((name: string): SelectOption => { return { value: name }; });
  }

  private copySlot(): number {
    return this.copies.length ? this.copies[this.copyIndex].slot : -1;
  }

  private displayFace(): string {
    if (this.choices.length === 0) { return '未检测到设备字体'; }
    const name = this.font.trim().toLowerCase();
    const match = this.choices.find((face: SelectOption) => face.value.toString().toLowerCase() === name);
    return match ? `本机匹配：${match.value}` : `缺少指定字体，预览用 ${this.choices[0].value}，保留原字体名`;
  }

  aboutToAppear(): void {
    this.live = true;
    this.updateChoices(this.families);
    this.manageFonts();
    const style = this.core.getStyle(this.styleIndex);
    if (style) { this.loadStyle(style); }
    this.presets = stylePresets(this.families[0] || style?.font || 'HarmonyOS Sans');
    try {
      this.library = new StyleLibrary(this.getUIContext().getHostContext() as common.UIAbilityContext);
      this.favorites = this.library.read();
    } catch { this.library = undefined; this.libraryNote = '本机样式库不可用，仍可使用内置样式'; }
    this.refreshShelf();
  }

  private refreshShelf(): void {
    this.shelf = this.presets.concat(this.favorites).map((s: NativeStyle, i: number): SelectOption => {
      return { value: (i < this.presets.length ? '内置 · ' : '收藏 · ') + s.name };
    });
  }

  private selectPreset(i: number): void {
    if (i < 0 || i >= this.shelf.length) { return; }
    this.shelfIndex = i;
    this.pendingLibraryAction = '';
    this.loadStyle(this.presets.concat(this.favorites)[i]);
    this.libraryNote = '已载入预览。套用保留当前样式名，另建可指定新名称。';
  }

  private saveFavorite(remove: boolean): void {
    if (!this.library) { return; }
    const action = remove ? '移除收藏' : `替换收藏「${this.name.trim()}」`;
    try {
      let next = this.favorites.slice();
      if (remove) {
        const index = this.shelfIndex - this.presets.length;
        if (index < 0 || index >= next.length) { return; }
        if (this.pendingLibraryAction !== action) { this.pendingLibraryAction = action; return; }
        next.splice(index, 1);
      } else {
        const style = this.readStyle();
        if (next.some((s: NativeStyle) => s.name === style.name) && this.pendingLibraryAction !== action) {
          this.pendingLibraryAction = action; return;
        }
        next = updateLibrary(next, style, this.pendingLibraryAction === action);
      }
      this.library.write(next);
      this.favorites = next;
      this.refreshShelf();
      this.shelfIndex = remove ? -1 : this.presets.length;
      this.libraryNote = remove ? '已移除收藏，文档样式不变' : '已存入本机样式库，尚未修改文档';
      this.error = '';
    } catch (e) { this.error = (e as Error).message || '样式库写入失败'; }
    this.pendingLibraryAction = '';
  }

  private loadStyle(style: NativeStyle): void {
    this.base = cloneStyle(style);
    this.error = '';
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

  private readStyle(): NativeStyle {
    if (!this.base || !this.font.trim() || !this.name.trim() || /[,\x00\r\n]/.test(this.name + this.font)) {
      throw new Error('名称和字体不能为空或含英文逗号');
    }
    if (!/^[0-9a-fA-F]{8}$/.test(this.color) || !/^[1-9]$/.test(this.alignValue) ||
      !/^[0-9]{1,4}$/.test(this.marginValue) || !this.strokeValue.trim()) {
      throw new Error('请检查颜色、描边、对齐和边距');
    }
    const style = cloneStyle(this.base);
    style.name = this.name.trim();
    style.font = this.font.trim();
    style.fontsize = Number(this.sizeValue);
    style.bold = this.heavy;
    style.italic = this.slanted;
    style.primary = parseInt(this.color, 16) ^ 0xFF000000;
    style.outlineWidth = Number(this.strokeValue);
    style.alignment = Number(this.alignValue);
    style.marginV = Number(this.marginValue);
    if (!validStyle(style)) { throw new Error('请检查字号、描边、名称长度和边距'); }
    return style;
  }

  private apply(copy: boolean): void {
    try {
      const style = this.readStyle();
      if (!copy && this.shelfIndex >= 0) {
        const original = this.core.getStyle(this.styleIndex);
        if (!original) { throw new Error('原样式已不存在'); }
        style.name = original.name;
      }
      if (this.core.styles().some((s: NativeStyle, i: number) => (copy || i !== this.styleIndex) && s.name === style.name)) {
        throw new Error('该样式已存在，请使用不同的名称');
      }
      if (copy) { this.core.createStyle(style); }
      else { this.core.updateStyle(this.styleIndex, style); }
      this.onApplied(style.name);
    } catch (e) { this.error = (e as Error).message || '无法更新样式，请检查名称或数值'; }
  }

  @Builder
  field(label: string, value: () => string, change: (value: string) => void) {
    Row() {
      Text(label).width(152).fontColor(theme(this.light).muted).fontSize(13)
      TextInput({ text: value() }).height(32).layoutWeight(1).backgroundColor(theme(this.light).base).fontColor(theme(this.light).text)
        .borderRadius(5).fontSize(14).onChange((v: string) => { change(v); this.repaint(); })
    }
    .width('100%')
  }

  build() {
    Scroll() {
    Column({ space: 7 }) {
      Text('样式库与字体').fontWeight(FontWeight.Medium).fontColor(theme(this.light).text).fontSize(18)
      Row({ space: 6 }) {
        Select(this.shelf).value(this.shelfIndex >= 0 && this.shelfIndex < this.shelf.length ? this.shelf[this.shelfIndex].value : '选择内置样式或收藏')
          .height(34).layoutWeight(1).font({ size: 13 }).fontColor(theme(this.light).text).backgroundColor(theme(this.light).button)
          .onSelect((i: number) => this.selectPreset(i))
        Button('收藏').height(32).fontSize(13).backgroundColor(theme(this.light).button).fontColor(theme(this.light).accent)
          .enabled(this.library !== undefined).onClick(() => this.saveFavorite(false))
        if (this.shelfIndex >= this.presets.length && this.shelfIndex >= 0) {
          Button('移除收藏').height(32).fontSize(13).backgroundColor(theme(this.light).button).fontColor(theme(this.light).error)
            .onClick(() => this.saveFavorite(true))
        }
      }.width('100%').enabled(!this.fontBusy)
      if (this.pendingLibraryAction) {
        Row({ space: 6 }) {
          Text(`${this.pendingLibraryAction}？`).fontSize(13).fontColor(theme(this.light).warning).layoutWeight(1)
          Button('取消').height(30).onClick(() => { this.pendingLibraryAction = ''; })
          Button('确认').height(30).onClick(() => this.saveFavorite(this.pendingLibraryAction === '移除收藏'))
        }
      } else {
        Text(this.libraryNote).fontSize(12).fontColor(theme(this.light).muted)
      }
      this.field('样式名', () => this.name, (v: string) => { this.name = v; })
      this.field('字体', () => this.font, (v: string) => { this.font = v; })
      Row({ space: 8 }) {
        Text('设备字体').width(144).fontColor(theme(this.light).muted).fontSize(13)
        Select(this.choices).value('选择本机字体').layoutWeight(1).height(34).font({ size: 14 })
          .fontColor(theme(this.light).text).backgroundColor(theme(this.light).button).onSelect((index: number) => {
            if (index >= 0 && index < this.choices.length) { this.font = this.choices[index].value.toString(); this.repaint(); }
          })
      }
      Row({ space: 6 }) {
        Button('导入字体').fontColor(theme(this.light).text).height(34).fontSize(13).backgroundColor(theme(this.light).button)
          .onClick(() => this.manageFonts('add'))
        if (this.copies.length > 0) {
          Select(this.copyChoices).selected(this.copyIndex).value(this.copyChoices[this.copyIndex].value)
            .layoutWeight(1).height(34).font({ size: 13 }).fontColor(theme(this.light).text).backgroundColor(theme(this.light).button)
            .onSelect((i: number) => {
              if (i < 0 || i >= this.copies.length) { return; }
              this.confirmRemove = false;
              this.copyIndex = i;
              if (this.copies[i].name) { this.font = this.copies[i].name; this.repaint(); }
            })
          Button('移除').height(34).fontSize(13).fontColor(theme(this.light).error).backgroundColor(theme(this.light).button)
            .onClick(() => { this.confirmRemove = true; })
        } else {
          Text('TTF / OTF · 单个 ≤ 32 MiB').fontSize(12).fontColor(theme(this.light).muted)
        }
      }.width('100%').enabled(!this.fontBusy)
      if (this.confirmRemove && this.copies.length > 0) {
        Row({ space: 6 }) {
          Text(`移除「${this.copyChoices[this.copyIndex].value}」副本？`).fontSize(12).fontColor(theme(this.light).error).layoutWeight(1)
          Button('保留').fontColor(theme(this.light).text).height(32).fontSize(13).backgroundColor(theme(this.light).button).onClick(() => { this.confirmRemove = false; })
          Button('确认移除').height(32).fontSize(13).backgroundColor('#914635').onClick(() => this.manageFonts('remove'))
        }
      } else {
        Text(this.fontBusy ? '正在读取字体…' : this.fontNote).fontSize(12).fontColor(theme(this.light).muted)
      }
      Text(this.displayFace()).fontSize(12).fontColor(theme(this.light).warning).maxLines(2)
      Stack() {
        if (this.sample !== null) {
          Image(this.sample).objectFit(ImageFit.Contain).width('100%').height(58)
        } else {
          Text('字体预览').fontSize(12).fontColor(theme(this.light).subtle)
        }
      }
      .width('100%').height(58).backgroundColor(Color.Black).borderRadius(6)
      Row({ space: 8 }) {
        Text('字形').width(144).fontColor(theme(this.light).muted).fontSize(13)
        Button('粗体').height(29).fontSize(13).fontColor(this.heavy ? theme(this.light).base : theme(this.light).text)
          .backgroundColor(this.heavy ? theme(this.light).accent : theme(this.light).button).onClick(() => { this.heavy = !this.heavy; this.repaint(); })
        Button('斜体').height(29).fontSize(13).fontColor(this.slanted ? theme(this.light).base : theme(this.light).text)
          .backgroundColor(this.slanted ? theme(this.light).accent : theme(this.light).button).onClick(() => { this.slanted = !this.slanted; this.repaint(); })
        Blank()
      }
      this.field('字号  1–999', () => this.sizeValue, (v: string) => { this.sizeValue = v; })
      this.field('主色  AABBGGRR', () => this.color, (v: string) => { this.color = v; })
      this.field('描边  0–100', () => this.strokeValue, (v: string) => { this.strokeValue = v; })
      this.field('对齐  1–9（小键盘）', () => this.alignValue, (v: string) => { this.alignValue = v; })
      this.field('垂直边距', () => this.marginValue, (v: string) => { this.marginValue = v; })
      Text(this.error || '修改影响所有使用此样式的字幕。改名后可另建样式。').fontSize(12).fontColor(this.error ? theme(this.light).error : theme(this.light).muted)
      Row({ space: 10 }) {
        Button('取消').fontColor(theme(this.light).text).backgroundColor(theme(this.light).button).onClick(() => this.onClose())
        Button('另建样式').fontColor(theme(this.light).text).backgroundColor(theme(this.light).button).onClick(() => this.apply(true))
        Button(this.shelfIndex >= 0 ? '套用到当前' : '应用修改').backgroundColor(theme(this.light).accent).fontColor(theme(this.light).base).onClick(() => this.apply(false))
      }
    }
    .padding(18).width('100%')
    }
    .width(480).constraintSize({ maxHeight: '94%', maxWidth: '94%' }).backgroundColor(theme(this.light).panel).borderRadius(12)
  }
}
