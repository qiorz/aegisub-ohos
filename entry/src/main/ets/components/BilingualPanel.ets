import { common } from '@kit.AbilityKit';
import { KeyCode } from '@kit.InputKit';
import { AegisubCore } from '../core/AegisubCore';
import { BilingualDraft, BilingualMatch, bilingualOptions, BilingualOutput, BilingualPair, bilingualText } from '../core/Bilingual';
import { DocumentStore } from '../core/DocumentStore';
import { NativeLine } from '../core/NativeTypes';
import { plainDialogue, stamp } from '../core/SubtitleText';
import { theme } from '../core/Theme';

interface TranslationFile {
  name: string;
  lines: NativeLine[];
}

// Do not touch the shared core, recovery, current path, or either original file.
async function pickTranslation(context: common.UIAbilityContext): Promise<TranslationFile | null> {
  const store = new DocumentStore(context);
  const input = await store.pickImport();
  if (!input) { return null; }
  try {
    const core = AegisubCore.isolated();
    core.openFile(input.path);
    const lines = core.lines();
    if (!lines.length) { throw new Error('译稿中没有字幕行'); }
    return { name: input.name, lines: lines };
  } finally {
    store.removeImport(input.path);
  }
}

@Component
export struct BilingualPanel {
  @StorageProp('mukeLight') light: boolean = false;
  mode: string = '对照编辑';
  data: NativeLine[] = [];
  current: number = 0;
  close: () => void = () => {};
  apply: (rows: NativeLine[], index: number, label: string) => void = () => {};
  private draft: BilingualDraft = new BilingualDraft([]);
  private other: NativeLine[] = [];
  private applied: BilingualMatch = { byTime: true, offset: 0, tolerance: 300 };
  private disposed: boolean = false;
  private edited: boolean = false;
  private translatedEdited: boolean = false;
  @State private busy: boolean = false;
  @State private error: string = '';
  @State private name: string = '';
  @State private settings: boolean = false;
  @State private byTime: boolean = true;
  @State private offsetInput: string = '0';
  @State private tolerance: string = '300';
  @State private pending: boolean = false;
  @State private summary: string = '';
  @State private pairIndex: number = 0;
  @State private jump: string = '';
  @State private caption: string = '';
  @State private original: string = '';
  @State private translated: string = '';
  @State private missing: number = 0;
  @State private order: number = 0;
  @State private dropMissing: boolean = false;
  @State private appendExtra: boolean = false;
  @State private extraCount: number = 0;
  private extraIndex: number = 0;
  @State private extraCaption: string = '';

  aboutToAppear(): void {
    this.draft = new BilingualDraft(this.data);
    this.settings = this.mode === '双语合并';
    const at = this.draft.pairs.findIndex((pair: BilingualPair) => pair.source >= this.current);
    this.select(Math.max(0, at));
  }

  aboutToDisappear(): void { this.disposed = true; }

  private select(index: number): void {
    const list = this.draft.pairs;
    if (!list.length) { this.error = '当前稿没有可编辑的对白，注释与绘图不参与合并'; return; }
    this.pairIndex = (index + list.length) % list.length;
    const pair = list[this.pairIndex];
    const row = this.data[pair.source];
    this.jump = String(this.pairIndex + 1);
    const target = pair.target < 0 ? '手译' : `译稿 #${pair.target + 1} · ${stamp(this.other[pair.target].start)}`;
    this.caption = `原稿 #${pair.source + 1} · ${stamp(row.start)} – ${stamp(row.end)}    /    ${target}`;
    this.original = pair.original;
    this.translated = pair.translated;
    this.missing = this.draft.missing;
    this.error = '';
  }

  private go(): void {
    const n = Number(this.jump);
    if (!Number.isInteger(n) || n < 1 || n > this.draft.pairs.length) { this.error = '请输入有效的对白序号'; return; }
    this.select(n - 1);
  }

  private edit(original: string, translated: string): void {
    // ArkUI can emit onChange for the initial value or a programmatic row switch.
    if (original === this.original && translated === this.translated) { return; }
    if (translated !== this.translated) { this.translatedEdited = true; }
    this.edited = true;
    this.original = original;
    this.translated = translated;
    this.draft.edit(this.pairIndex, original, translated);
    this.missing = this.draft.missing;
    this.error = '';
  }

  private async confirm(title: string, message: string, action: string): Promise<boolean> {
    try {
      const result = await this.getUIContext().getPromptAction().showDialog({ title: title, message: message,
        buttons: [{ text: '取消', color: '#758396' }, { text: action, color: '#009782' }] });
      return result.index === 1 && !this.disposed;
    } catch { return false; }
  }

  private async dismiss(): Promise<void> {
    if (this.busy) { return; }
    if (!this.edited || await this.confirm('放弃对照编辑？', '尚未应用的原文和译文修改将丢失。', '放弃修改')) { this.close(); }
  }

  private restoreOptions(): void {
    this.byTime = this.applied.byTime;
    this.offsetInput = String(this.applied.offset);
    this.tolerance = this.byTime ? String(this.applied.tolerance) : '300';
    this.pending = false;
    this.error = '';
  }

  private async matchTranslation(pick: boolean): Promise<void> {
    if (this.busy) { return; }
    this.busy = true;
    this.error = '';
    try {
      const options = bilingualOptions(this.byTime, this.offsetInput, this.tolerance);
      if (this.translatedEdited && !await this.confirm('重新匹配？', '手动修改的译文会被替换，原文编辑会保留。', '替换译文')) { return; }
      let lines = this.other;
      let name = this.name;
      if (pick) {
        const file = await pickTranslation(this.getUIContext().getHostContext() as common.UIAbilityContext);
        if (!file || this.disposed) { return; }
        lines = file.lines;
        name = file.name;
      }
      this.draft.align(lines, options);
      this.applied = options;
      this.name = name;
      this.other = lines;
      this.pending = false;
      this.translatedEdited = false;
      this.extraCount = this.draft.extras.length;
      this.showExtra(0);
      this.appendExtra = false;
      this.summary = (this.byTime ? `时间 ±${options.tolerance} ms，偏移 ${options.offset} ms` : `按行，偏移 ${options.offset} 行`) +
        ` · 匹配 ${this.draft.matched} · 多余 ${this.extraCount}`;
      this.settings = this.draft.matched === 0;
      this.select(this.pairIndex);
    } catch (err) {
      if (!this.disposed) { this.error = (err as Error).message || '读取译稿失败'; }
    } finally { if (!this.disposed) { this.busy = false; } }
  }

  private output(): BilingualOutput {
    return { order: this.order, dropMissing: this.dropMissing, appendExtra: this.appendExtra };
  }

  private preview(): string {
    try {
      const text = bilingualText(this.original, this.translated, this.output());
      return text === null ? '（移除此行）' : (plainDialogue(text) || '（空白）');
    } catch { return '文本含无效字符'; }
  }

  private showExtra(index: number): void {
    if (!this.extraCount) { this.extraCaption = ''; return; }
    this.extraIndex = index % this.extraCount;
    try {
      const line = this.draft.extra(this.extraIndex);
      const time = line.start < 0 ? '负时间' : stamp(line.start);
      this.extraCaption = `译稿 #${this.draft.extras[this.extraIndex] + 1} · ${time}  ${plainDialogue(line.text)}`;
    } catch { this.extraCaption = '译文含无效字符'; }
  }

  private async submit(): Promise<void> {
    if (this.busy) { return; }
    if (this.pending) { this.settings = true; this.error = '参数已修改，请先重新匹配'; return; }
    this.busy = true;
    try {
      const result = this.draft.render(this.pairIndex, this.output());
      const label = this.order === 2 ? '应用译文' : '应用双语字幕';
      const order = this.order === 2 ? '仅译文（已译行会替换原文）' : (this.order === 0 ? '原文在上' : '译文在上');
      const detail = `${order}。未译 ${this.missing} 行：${this.dropMissing ? '移除' : '保留原文'}。` +
        `多余译文 ${this.extraCount} 行，追加 ${result.added} 行。共输出 ${result.rows.length} 行。修改可整体撤销，应用后请保存或另存为。`;
      if (await this.confirm(label + '？', detail, '应用到当前稿')) { this.apply(result.rows, result.index, label); }
    } catch (err) { this.error = (err as Error).message; }
    finally { if (!this.disposed) { this.busy = false; } }
  }

  @Builder
  chip(label: string, active: boolean, run: () => void) {
    Button(label, { type: ButtonType.Normal }).fontSize(13).height(32).borderRadius(7)
      .fontColor(active ? theme(this.light).base : theme(this.light).text)
      .backgroundColor(active ? theme(this.light).accent : theme(this.light).button)
      .padding({ left: 10, right: 10 }).onClick(() => run())
  }

  @Builder
  hint(value: string) {
    Text(value).width('100%').fontSize(12).fontColor(theme(this.light).muted)
  }

  @Builder
  matchControls() {
    Row({ space: 6 }) {
      this.chip(this.name ? '更换译稿' : '打开译稿', true, () => { this.matchTranslation(true); })
      this.chip(this.settings ? '收起参数' : '匹配设置', this.pending, () => { this.settings = !this.settings; })
      Text(this.name || '可直接手译，或选 ASS / SSA / SRT').fontSize(13).fontColor(theme(this.light).text)
        .layoutWeight(1).maxLines(2).textOverflow({ overflow: TextOverflow.Ellipsis })
    }.width('100%')
    if (this.settings) {
      Row({ space: 6 }) {
        this.chip('按时间', this.byTime, () => {
          if (!this.byTime) { this.byTime = true; this.offsetInput = '0'; this.pending = !!this.name; }
        })
        this.chip('按行', !this.byTime, () => {
          if (this.byTime) { this.byTime = false; this.offsetInput = '0'; this.pending = !!this.name; }
        })
        if (this.name) { this.chip('重新匹配', this.pending, () => { this.matchTranslation(false); }) }
        if (this.pending) { this.chip('还原参数', false, () => this.restoreOptions()) }
      }.width('100%')
      Row({ space: 5 }) {
        Text(this.byTime ? '偏移 ms' : '偏移行数').fontSize(12).fontColor(theme(this.light).text)
        TextInput({ text: this.offsetInput }).layoutWeight(1).height(34).fontSize(13).fontColor(theme(this.light).text)
          .backgroundColor(theme(this.light).base).onChange((v: string) => { this.offsetInput = v; this.pending = !!this.name; })
        if (this.byTime) {
          Text('起点容差 ms').fontSize(12).fontColor(theme(this.light).text)
          TextInput({ text: this.tolerance }).layoutWeight(1).height(34).fontSize(13).fontColor(theme(this.light).text)
            .backgroundColor(theme(this.light).base).onChange((v: string) => { this.tolerance = v; this.pending = !!this.name; })
        }
      }.width('100%')
      this.hint(this.byTime ? '按起点顺序一对一匹配。正数推迟译稿，负数提前；原稿时间不变。' : '按对白顺序配对。+1 将首句译文配到第二句原文，-1 跳过首句译文。')
    }
    if (this.name) { this.hint(this.summary + (this.pending ? ' · 参数待应用' : '')) }
  }

  @Builder
  editor() {
    Row({ space: 5 }) {
      this.chip('上一句', false, () => this.select(this.pairIndex - 1))
      this.chip('下一句', false, () => this.select(this.pairIndex + 1))
      if (this.missing) {
        this.chip(`下个未译 (${this.missing})`, false, () => this.select(this.draft.nextMissing(this.pairIndex)))
      }
    }.width('100%')
    Row({ space: 5 }) {
      Text('对白').fontSize(12).fontColor(theme(this.light).muted)
      TextInput({ text: this.jump }).width(82).height(32).fontSize(13).fontColor(theme(this.light).text)
        .backgroundColor(theme(this.light).base).type(InputType.Number).onChange((v: string) => { this.jump = v; })
        .onSubmit(() => this.go())
      Text(`/ ${this.draft.pairs.length}`).fontSize(13).fontColor(theme(this.light).muted)
      this.chip('跳转', false, () => this.go())
      if (!this.translated) { this.chip('复制原文', false, () => this.edit(this.original, plainDialogue(this.original))) }
    }.width('100%')
    this.hint(this.caption)
    Row({ space: 8 }) {
      Column({ space: 4 }) {
        this.hint('原文 · 保留 ASS 标签')
        TextArea({ text: this.original, placeholder: '输入原文' }).height(112).fontSize(15)
          .fontColor(theme(this.light).text).backgroundColor(theme(this.light).base).placeholderColor(theme(this.light).muted)
          .onChange((v: string) => this.edit(v, this.translated))
      }.layoutWeight(1)
      Column({ space: 4 }) {
        this.hint('译文 · 纯文本，回车换行')
        TextArea({ text: this.translated, placeholder: '在此翻译' }).height(112).fontSize(15)
          .fontColor(theme(this.light).text).backgroundColor(theme(this.light).base).placeholderColor(theme(this.light).muted)
          .onChange((v: string) => this.edit(this.original, v))
      }.layoutWeight(1)
    }.width('100%')
    Row({ space: 5 }) {
      this.chip('原文在上', this.order === 0, () => { this.order = 0; })
      this.chip('译文在上', this.order === 1, () => { this.order = 1; })
      this.chip('仅译文', this.order === 2, () => { this.order = 2; })
    }.width('100%')
    Text(this.preview()).textAlign(TextAlign.Center).width('100%').padding(10).fontSize(15).copyOption(CopyOptions.InApp)
      .fontColor(theme(this.light).accent).backgroundColor(theme(this.light).bar).borderRadius(8)
    Row({ space: 6 }) {
      Text(`未译 ${this.missing}`).fontSize(12).fontColor(theme(this.light).text)
      this.chip('保留原文', !this.dropMissing, () => { this.dropMissing = false; })
      this.chip('移除该行', this.dropMissing, () => { this.dropMissing = true; })
    }.width('100%')
    if (this.extraCount) {
      Row({ space: 6 }) {
        Text(`多余 ${this.extraCount}`).fontSize(12).fontColor(theme(this.light).text)
        this.chip('忽略', !this.appendExtra, () => { this.appendExtra = false; })
        this.chip('追加到末尾', this.appendExtra, () => { this.appendExtra = true; })
        if (this.extraCount > 1) { this.chip('下一条', false, () => this.showExtra(this.extraIndex + 1)) }
      }.width('100%')
      Text(this.extraCaption).width('100%').fontSize(13).fontColor(theme(this.light).text).copyOption(CopyOptions.InApp)
      this.hint('追加非空译文使用 Default 样式；按时间匹配时计入偏移，按行时使用译稿原时间。')
    }
    this.hint('以上为文字预览。沿用原稿时间和样式，导入译文去除标签；注释、绘图不参与匹配。')
  }

  build() {
    Column({ space: 8 }) {
      Row() {
        Text(this.mode).fontSize(19).fontWeight(FontWeight.Bold).fontColor(theme(this.light).text)
        Blank()
        this.chip('关闭', false, () => { this.dismiss(); })
      }.width('100%')
      if (this.draft.pairs.length) {
        Scroll() {
          Column({ space: 9 }) {
            this.matchControls()
            Divider().color(theme(this.light).line)
            this.editor()
          }.width('100%')
        }.width('100%').layoutWeight(1).align(Alignment.TopStart).scrollBar(BarState.Auto)
      }
      if (this.error) { Text(this.error).fontColor(theme(this.light).error).fontSize(13).maxLines(3) }
      if (this.draft.pairs.length) {
        Row({ space: 8 }) {
          Text(this.busy ? '处理中…' : '应用可撤销，之后请保存或另存为').layoutWeight(1).fontSize(12).fontColor(theme(this.light).muted)
          this.chip(this.order === 2 ? '应用译文' : '应用双语', true, () => { this.submit(); })
        }.width('100%')
      }
    }.width('94%').height('92%').constraintSize({ maxWidth: 820, maxHeight: 850 }).padding(14)
      .backgroundColor(theme(this.light).panel).borderRadius(16).enabled(!this.busy)
      .onKeyEvent((event: KeyEvent) => {
        if (event.type === KeyType.Down && event.keyCode === KeyCode.KEYCODE_ESCAPE) { this.dismiss(); return true; }
        return false;
      })
  }
}
