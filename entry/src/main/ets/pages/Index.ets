import { hilog } from '@kit.PerformanceAnalysisKit';
import { availableFonts } from '../components/DeckTasks';
import { checkProject, comparisonFont } from '../core/ProjectChecks';
import { util } from '@kit.ArkTS';
import { common } from '@kit.AbilityKit';
import { KeyCode } from '@kit.InputKit';
import { AegisubCore } from '../core/AegisubCore';
import { NativeLine, NativeStyle } from '../core/NativeTypes';
import { DocumentStore } from '../core/DocumentStore';
import { EditSession, LineDraft } from '../core/EditSession';
import { MediaFiles } from '../core/MediaFiles';
import { milliseconds, previewLine, stamp } from '../core/SubtitleText';
import { SubtitleGrid, SubtitleRows } from '../components/SubtitleGrid';
import { StyleEditor } from '../components/StyleEditor';
import { AboutMuke } from '../components/AboutMuke';
import { MediaDeck } from '../components/MediaDeck';
import { EditTools } from '../components/EditTools';
import { batchDeleteLines, mergeConsecutiveLines } from '../core/BatchEdit';

const ACCENT: string = '#44D5BD';
const MUTED: string = '#9CAFC7';
const INK: string = '#101927';
const PANEL: string = '#1C2939';
const TEXT: string = '#E8F0FA';

@Entry
@Component
struct Index {
  private core: AegisubCore = AegisubCore.instance();
  private store?: DocumentStore;
  private session?: EditSession;
  private media?: MediaFiles;
  private rows: SubtitleRows = new SubtitleRows();
  private scroller: Scroller = new Scroller();
  private script: string = '';
  private sequence: number = 0;
  private clock: number = 0;
  private recoveryTimer: number = -1;
  private previewTimer: number = -1;
  private recoveryBlocked: boolean = false;
  private recoveryDue: boolean = false;
  private styleIndex: number = 0;
  private focusZone: string = 'grid';
  @State title: string = '未命名.ass';
  @State message: string = '打开 ASS、SSA 或 SRT 开始校对，或在空稿直接输入。导入原稿受保护。';
  @State failed: boolean = false;
  @State busy: string = '';
  @State fileModified: boolean = false;
  @State pendingLine: boolean = false;
  @State protectedCopy: boolean = false;
  @State canUndo: boolean = false;
  @State canRedo: boolean = false;
  @State current: number = -1;
  @State count: number = 0;
  @State draft: LineDraft = new LineDraft();
  @State styles: SelectOption[] = [];
  @State families: string[] = [];
  @State definitions: NativeStyle[] = [];
  @State debugChecks: boolean = false;
  @State aboutVisible: boolean = false;
  @State editingStyle: boolean = false;
  @State preview: string = '';
  @State video: string = '';
  @State command: string = '';
  @State compact: boolean = false;
  @State deckHeight: number = 252;
  @State showDeck: boolean = true;
  @State finding: boolean = false;
  @State needle: string = '';
  @State replacement: string = '';
  @State multi: boolean = false;
  @State picked: number[] = [];
  @State tool: string = '';
  private anchor: number = -1;
  private caret: number = -1;

  aboutToAppear(): void {
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    this.debugChecks = context.applicationInfo.debug;
    this.readFonts();
    this.store = new DocumentStore(context);
    this.session = new EditSession(this.store, this.core);
    this.media = new MediaFiles(context);
    this.reload(0, false);
    this.recoveryTimer = setInterval(() => this.checkpoint(), 30000);
    this.offerRecovery();
  }

  onBackPress(): boolean {
    if (this.tool) { this.tool = ''; return true; }
    if (this.multi && !this.busy) { this.finishSelection(); return true; }
    if (this.aboutVisible) { this.aboutVisible = false; return true; }
    if (this.busy) { return true; }
    if (this.editingStyle) { this.editingStyle = false; return true; }
    if (this.finding) { this.finding = false; return true; }
    if (!this.pendingLine && !this.fileModified) { return false; }
    this.leave();
    return true;
  }

  private async leave(): Promise<void> {
    this.busy = '检查未保存的编辑';
    try {
      if (await this.confirm('字幕尚未保存', '退出会放弃当前文稿及恢复记录。取消可返回继续编辑。', '放弃并退出')) {
        this.clearRecovery();
        const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext;
        await ctx.terminateSelf();
      }
    } catch { this.recoveryDue = true; this.notice('无法退出，请先手动保存', true); }
    finally { this.busy = ''; }
  }

  onPageHide(): void {
    this.signal('stop');
    this.checkpoint();
  }

  aboutToDisappear(): void {
    clearInterval(this.recoveryTimer);
    clearTimeout(this.previewTimer);
    this.checkpoint();
    this.media?.clear();
  }

  private notice(text: string, failed: boolean = false): void {
    this.message = text;
    this.failed = failed;
  }

  private error(e: Error): void {
    this.notice(e.message || '操作失败，请检查字幕格式和文件权限', true);
  }

  private async confirm(title: string, description: string, action: string): Promise<boolean> {
    try {
      const result = await this.getUIContext().getPromptAction().showDialog({
        title: title, message: description,
        buttons: [{ text: '取消', color: '#758396' }, { text: action, color: '#009782' }]
      });
      return result.index === 1;
    } catch { return false; }
  }

  private async offerRecovery(): Promise<void> {
    this.recoveryBlocked = true;
    try {
      const data = this.store!.readRecovery();
      if (data) {
        this.busy = '发现未保存的工作';
        if (await this.confirm('恢复上次编辑？', '恢复为独立副本，不会覆盖磁盘上的字幕。', '恢复编辑')) {
          const restored = this.session!.restore(data);
          this.reload(restored.row);
          this.draft = restored.draft;
          this.draftChanged();
          this.notice('已恢复编辑副本，请另存为 ASS');
        } else if (await this.confirm('放弃恢复？', '将删除上次的恢复记录。取消则保留记录，本次不自动备份。', '放弃恢复')) {
          this.store!.clearRecovery();
        } else {
          this.notice('已保留旧恢复记录，本次未启用自动备份', true); return;
        }
      }
      this.recoveryBlocked = false;
    } catch { this.notice('无法恢复，已保留原记录；请手动保存新稿', true); }
    finally { this.busy = ''; }
  }

  private checkpoint(): void {
    if (this.recoveryBlocked || !this.recoveryDue) { return; }
    try {
      if (this.fileModified || this.pendingLine) {
        this.session!.checkpoint(this.current, this.draft);
      } else { this.store!.clearRecovery(); }
      this.recoveryDue = false;
    } catch { this.notice('恢复副本写入失败，请立即手动保存', true); }
  }

  private clearRecovery(): void {
    if (this.recoveryBlocked) { return; }
    this.recoveryDue = false;
    try { this.store!.clearRecovery(); }
    catch { this.notice('无法清理旧恢复副本', true); }
  }

  private signal(action: string): void {
    this.command = `${action}:${++this.sequence}`;
  }

  private reload(index: number, locate: boolean = true): void {
    this.finishSelection();
    this.rows.replace(this.core.lines());
    this.count = this.rows.items.length;
    this.title = this.session!.name;
    this.protectedCopy = this.session!.source.length > 0 && !this.session!.target;
    this.canUndo = this.core.canUndo;
    this.canRedo = this.core.canRedo;
    this.fileModified = this.session!.dirty();
    this.definitions = this.core.styles();
    this.styles = this.definitions.map((s: NativeStyle): SelectOption => { return { value: s.name }; });
    this.script = this.core.serialize('preview.ass');
    this.recoveryDue = true;
    this.select(index, locate);
  }

  private select(index: number, locate: boolean = true): void {
    this.caret = -1;
    clearTimeout(this.previewTimer);
    this.current = Math.min(Math.max(0, index), this.count - 1);
    this.draft = new LineDraft(this.rows.items[this.current]);
    this.preview = this.script;
    this.pendingLine = false;
    if (this.current < 0) { return; }
    if (locate) {
      this.clock = this.rows.items[this.current].start;
      this.signal(`seek:${this.clock}`);
    }
    if (!locate) { return; }
    setTimeout(() => {
      if (this.current >= 0) { this.scroller.scrollToIndex(this.current, false, ScrollAlign.AUTO); }
    }, 20);
  }

  private draftChanged(): void {
    const original = this.rows.items[this.current];
    if (!original) { return; }
    this.pendingLine = this.draft.start !== stamp(original.start) || this.draft.end !== stamp(original.end) ||
      this.draft.text !== original.text || this.draft.actor !== original.actor || this.draft.style !== original.style ||
      this.draft.comment !== original.comment;
    if (!this.pendingLine) { this.preview = this.script; }
    this.recoveryDue = true;
    clearTimeout(this.previewTimer);
    this.previewTimer = setTimeout(() => {
      if (!this.pendingLine || this.current < 0) { return; }
      try {
        const line = this.draft.toLine(this.rows.items[this.current]);
        this.preview = previewLine(this.script, this.current, line);
      } catch { /* A time field can be incomplete while typing. */ }
    }, 160);
  }

  private commit(advance: boolean): boolean {
    if (this.current < 0 || (!advance && !this.pendingLine)) { return true; }
    try {
      const value = this.draft.toLine(this.rows.items[this.current]);
      const index = this.core.commitLine(this.current, value, advance);
      this.reload(index, advance);
      this.notice(advance ? '已提交整句 · Ctrl+Z 可撤销' : '编辑已应用，Ctrl+S 保存到文件');
      return true;
    } catch (e) { this.error(e as Error); return false; }
  }

  private finishSelection(): void {
    this.multi = false;
    this.picked = [];
    this.anchor = -1;
  }

  private beginSelection(index: number): void {
    if (index < 0 || !this.commit(false)) { return; }
    this.finding = false;
    this.multi = true;
    this.picked = [index];
    this.anchor = index;
    this.focusZone = 'grid';
    this.notice('点按增减选区 · 长按另一行连续选择 · Esc 退出');
  }

  private toggleRow(index: number, range: boolean = false): void {
    if (index < 0 || index >= this.count) { return; }
    if (!this.multi) {
      this.beginSelection(range && this.current >= 0 ? this.current : index);
      if (!range || !this.multi) { return; }
    }
    if (range && this.anchor >= 0) {
      const merged = new Set<number>(this.picked);
      for (let i = Math.min(index, this.anchor); i <= Math.max(index, this.anchor); ++i) { merged.add(i); }
      this.picked = Array.from(merged).sort((a: number, b: number) => a - b);
    } else {
      this.picked = this.picked.includes(index) ? this.picked.filter((i: number) => i !== index) :
        this.picked.concat([index]).sort((a: number, b: number) => a - b);
      this.anchor = index;
    }
  }

  private openTool(name: string): void {
    const splitAt = this.caret < 0 ? -1 :
      this.draft.text.slice(0, this.caret).replace(/\r\n|\n|\r/g, '\\N').length;
    if (!this.count || !this.commit(false)) { return; }
    if (name === '拆分字幕') { this.caret = splitAt; }
    if (this.multi && !this.picked.length) { this.notice('请先选择字幕行', true); return; }
    this.signal('stop');
    this.tool = name;
  }

  private applyRows(next: NativeLine[], index: number, label: string): void {
    if (!this.core.commitBatch(next, label)) { throw new Error('字幕没有变化'); }
    this.tool = '';
    this.reload(index);
    this.notice(`${label} · Ctrl+Z 可整体撤销`);
  }

  private async batchAction(remove: boolean): Promise<void> {
    if (!this.picked.length || this.busy) { return; }
    const selection = this.picked.slice();
    const label = remove ? `删除 ${selection.length} 行` : `合并 ${selection.length} 行`;
    this.busy = label;
    try {
      const next = remove ? batchDeleteLines(this.rows.items, selection) : mergeConsecutiveLines(this.rows.items, selection);
      const detail = remove ? '选中行将从当前文稿移除，不会改动原件。' : '以换行连接对白，使用第一行的样式、层、角色和边距。时间覆盖所选区间，合并后请核对特效。';
      if (await this.confirm(label + '？', detail, label)) { this.applyRows(next, selection[0], label); }
    } catch (e) { this.error(e as Error); } finally { this.busy = ''; }
  }

  private pickRow(index: number): void {
    if (this.multi) { this.toggleRow(index); return; }
    if (index < 0 || index >= this.count) { return; }
    if (this.commit(false)) { this.select(index); }
  }

  private undo(redo: boolean = false): void {
    if (this.pendingLine) {
      if (redo) { return; }
      this.select(this.current, false);
      this.recoveryDue = true;
      this.notice('已撤销本句未提交的输入'); return;
    }
    try {
      if (redo ? this.core.redo() : this.core.undo()) {
        this.reload(this.current);
        this.notice(redo ? '已重做' : '已撤销');
      }
    } catch (e) { this.error(e as Error); }
  }

  private async open(fresh: boolean = false): Promise<void> {
    if (this.busy) { return; }
    this.busy = fresh ? '创建空稿' : '选择 ASS / SSA / SRT';
    try {
      if ((this.pendingLine || this.fileModified) &&
        !await this.confirm('当前字幕还没保存', '继续会放弃本稿的编辑和恢复记录。取消可返回保存。', '放弃并继续')) { return; }
      if (fresh) { this.session!.reset(); } else {
        const input = await this.store!.pickImport();
        if (!input) { return; }
        try { this.session!.importFile(input); } finally { this.store!.removeImport(input.path); }
      }
      this.video = '';
      this.media!.clear();
      this.clearRecovery();
      this.finding = false;
      this.reload(0);
      this.notice(fresh ? '空稿已就绪 · 在波形区标记起止时间' : `已导入 ${this.count} 行 · 首次保存将另存副本。请核对特效、字体和附件`);
      if (!fresh) {
        const previous = this.media!.previous(this.session!.source);
        if (previous) {
          this.busy = '重新关联本机视频';
          try { await this.media!.load(previous); this.video = this.media!.path; }
          catch { this.notice('已导入字幕，原视频无法自动关联，请重新选择视频', true); }
        }
      }
    } catch (e) { this.error(e as Error); }
    finally { this.busy = ''; }
  }

  private async save(asNew: boolean = false, srt: boolean = false): Promise<void> {
    if (this.busy || !this.commit(false)) { return; }
    this.busy = srt ? '导出 SRT' : '保存 ASS';
    try {
      if (srt) {
        if (await this.confirm('导出纯文本 SRT？', '仅包含对白和时间。样式、注释、绘图和特效会移除。导出不代替保存 ASS。', '导出')) {
          if (await this.session!.export()) { this.notice('已导出 SRT · ASS 保存状态不变'); }
        }
        return;
      }
      if (this.protectedCopy && !await this.confirm('保留导入原件',
        '请为编辑副本选择新文件名。原稿不变；输出不包含本机媒体路径，非标准字段或部分特效可能无法保留。', '另存 ASS')) { return; }
      if (!await this.session!.save(asNew)) { return; }
      this.title = this.session!.name;
      this.fileModified = false;
      this.protectedCopy = false;
      this.notice('已写入并核对 ASS 文件');
      this.clearRecovery();
      await this.associate();
    } catch (e) { this.error(e as Error); }
    finally { this.busy = ''; }
  }

  private async associate(): Promise<void> {
    try {
      await this.media!.associate(this.session!.target || this.session!.source);
    } catch { this.notice('本机视频关联保存失败，不影响字幕文件', true); }
  }

  private async example(): Promise<void> {
    if (this.busy) { return; }
    this.busy = '正在载入随包示例';
    try {
      if ((this.pendingLine || this.fileModified) && !await this.confirm('当前字幕还没保存', '继续会放弃当前更改。', '打开示例')) { return; }
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const bytes = await ctx.resourceManager.getRawFileContent('edit-sample.ass');
      const text = util.TextDecoder.create('utf-8').decodeToString(bytes);
      const path = await this.media!.example();
      this.core.openText(text);
      this.session = new EditSession(this.store!, this.core);
      this.session.name = '校对示例.ass';
      this.clearRecovery();
      this.video = path;
      this.showDeck = true;
      this.reload(0);
      this.notice('随包示例 · 可编辑后另存为 ASS，或导出 SRT');
    } catch { this.notice('加载示例失败', true); }
    finally { this.busy = ''; }
  }

  private async movie(): Promise<void> {
    if (this.busy) { return; }
    this.busy = '选择并只读打开视频…';
    try {
      if (!await this.media!.pick()) { return; }
      this.video = this.media!.path;
      this.showDeck = true;
      this.notice('视频已打开 · 波形区左键定起点、右键定终点');
      await this.associate();
    } catch { this.notice('无法载入视频，请检查文件授权及文件是否可读', true); }
    finally { this.busy = ''; }
  }

  private insert(): void {
    if (!this.commit(false)) { return; }
    try {
      const next = this.current + 1;
      this.reload(this.core.insertLine(next));
      this.focusText();
    } catch (e) { this.error(e as Error); }
  }

  private remove(): void {
    if (this.current < 0 || !this.commit(false)) { return; }
    try {
      this.core.removeLine(this.current);
      this.reload(this.current);
      this.notice('已删除一行，Ctrl+Z 可撤销');
    } catch (e) { this.error(e as Error); }
  }

  private nextMatch(): void {
    if (!this.needle || !this.commit(false)) { return; }
    for (let n = 1; n <= this.count; ++n) {
      const index = (this.current + n) % this.count;
      if (this.rows.items[index].text.includes(this.needle)) {
        this.select(index);
        this.notice(`定位到第 ${index + 1} 行`); return;
      }
    }
    this.notice('未找到匹配的字幕');
  }

  private replaceAll(): void {
    if (!this.needle || !this.commit(false)) { return; }
    try {
      const count = this.core.replaceAll(this.needle, this.replacement).replacements;
      if (count > 0) { this.reload(this.current); }
      this.notice(`已替换 ${count} 处，含注释及标签`);
    } catch (e) { this.error(e as Error); }
  }

  private mark(start: number, end: number): void {
    if (this.multi || this.tool) { return; }
    if (this.current < 0) { return; }
    this.draft.start = stamp(start);
    this.draft.end = stamp(end);
    this.draftChanged();
  }

  private focusText(): void {
    this.getUIContext().getFocusController().requestFocus('dialogue');
  }

  private async readFonts(): Promise<void> {
    try { this.families = await availableFonts(); }
    catch { this.notice('无法枚举设备字体，仍可输入字体名', true); }
  }

  private fontDescription(): string {
    const style = this.definitions.find((s: NativeStyle) => s.name === this.draft.style);
    if (!style || !this.families.length) { return ''; }
    const font = style.font;
    const installed = this.families.some((name: string) => name.toLowerCase() === font.toLowerCase());
    return installed ? `字体：${font}` : `缺少 ${font} · 预览用 ${this.families[0]}`;
  }

  private async verifyProject(): Promise<void> {
    if (this.busy || !this.commit(false)) { return; }
    this.busy = '正在按字幕时段检查预览和往返一致性…';
    try {
      const report = await checkProject(this.script, comparisonFont(this.families, this.definitions));
      hilog.info(0xA361, 'Aegisub', 'PROJECT CHECK %{public}s', report);
      const n = /intervals=(\d+)/.exec(report);
      const detail = report.includes('edge=0 ') ? '' : ' · 发现触边，请核对';
      this.notice(`已检查 ${n ? n[1] : ''} 个时段 · 未发现空帧 · 编辑、撤销及重开正常${detail}`);
    } catch (e) {
      const message = (e as Error).message;
      hilog.error(0xA361, 'Aegisub', 'PROJECT ISSUE %{public}s', message);
      this.notice('检查未通过：' + message, true);
    } finally { this.busy = ''; }
  }

  private editStyle(): void {
    if (!this.commit(false)) { return; }
    if (this.styles.length === 0) {
      try { this.core.addStyle('Default'); this.reload(this.current); } catch (e) { this.error(e as Error); return; }
    }
    this.styleIndex = Math.max(0, this.styles.findIndex((s: SelectOption) => s.value === this.draft.style));
    this.editingStyle = true;
  }

  private keys(event: KeyEvent): boolean {
    if (event.type !== KeyType.Down || this.busy.length || this.editingStyle) { return false; }
    const key = event.keyCode;
    if (this.tool) { return false; }
    if (this.multi) {
      if (key === KeyCode.KEYCODE_ESCAPE) { this.finishSelection(); return true; }
      if (key === KeyCode.KEYCODE_A && event.getModifierKeyState && event.getModifierKeyState(['Ctrl'])) {
        this.picked = this.rows.items.map((_: NativeLine, i: number) => i); return true;
      }
      return false;
    }
    if (event.getModifierKeyState && event.getModifierKeyState(['Ctrl'])) {
      switch (key) {
        case KeyCode.KEYCODE_O: this.open(); return true;
        case KeyCode.KEYCODE_N: this.open(true); return true;
        case KeyCode.KEYCODE_S: this.save(event.getModifierKeyState(['Shift'])); return true;
        case KeyCode.KEYCODE_F: this.finding = true; return true;
        case KeyCode.KEYCODE_Z: this.undo(event.getModifierKeyState(['Shift'])); return true;
        case KeyCode.KEYCODE_Y: this.undo(true); return true;
        case KeyCode.KEYCODE_SPACE: this.signal('play'); return true;
      }
    }
    if (this.focusZone !== 'grid') { return false; }
    switch (key) {
      case KeyCode.KEYCODE_DPAD_UP: this.pickRow(this.current - 1); return true;
      case KeyCode.KEYCODE_DPAD_DOWN: this.pickRow(this.current + 1); return true;
      case KeyCode.KEYCODE_FORWARD_DEL: this.remove(); return true;
      case KeyCode.KEYCODE_ENTER: this.focusText(); return true;
      case KeyCode.KEYCODE_SPACE: this.signal('line'); return true;
    }
    return false;
  }

  private available(label: string): boolean {
    if (label === '撤销') { return this.canUndo || this.pendingLine; }
    if (label === '重做') { return this.canRedo && !this.pendingLine; }
    return true;
  }

  @Builder
  action(label: string, handler: () => void, primary: boolean = false) {
    Button(label === '视频' ? (this.video ? '换视频' : '打开视频') :
      label === '预览' ? (this.showDeck ? '收起预览' : '展开预览') :
      label === '对白' && this.draft.comment ? '注释' : label, { type: ButtonType.Normal })
      .height(30).borderRadius(6).padding({ left: 10, right: 10 })
      .backgroundColor(primary ? ACCENT : '#27374B').fontColor(primary ? INK : TEXT)
      .fontSize(13).fontWeight(FontWeight.Medium)
      .enabled(this.available(label)).opacity(this.available(label) ? 1 : 0.44)
      .onClick(handler)
  }

  @Builder
  toolStrip() {
    Row({ space: 9 }) {
      if (this.multi) {
        Text('批量编辑').fontSize(16).fontColor(TEXT).fontWeight(FontWeight.Bold)
        Text('点按选行，长按另一行连选').fontSize(13).fontColor(MUTED).layoutWeight(1)
        this.action('完成', () => this.finishSelection())
      } else {
        Image($r('app.media.app_icon')).width(30).height(30).borderRadius(7)
          .accessibilityText('关于幕刻').onClick(() => { this.aboutVisible = true; })
        if (!this.compact) {
          Text('幕刻').fontSize(17).fontColor(TEXT).fontWeight(FontWeight.Bold).margin({ right: 5 })
        }
        Scroll() {
          Row({ space: 6 }) {
            this.action('打开字幕', () => { this.open(); }, true)
            this.action('新建', () => { this.open(true); })
            this.action('示例', () => { this.example(); })
            this.action('保存', () => { this.save(); })
            this.action('另存为', () => { this.save(true); })
            this.action('导出 SRT', () => { this.save(false, true); })
            Divider().vertical(true).height(20).color('#435264').margin({ left: 3, right: 3 })
            this.action('撤销', () => this.undo())
            this.action('重做', () => this.undo(true))
            this.action('多选', () => this.beginSelection(this.current))
            this.action('时间平移', () => this.openTool('平移时间'))
            this.action('质检', () => this.openTool('字幕质检'))
            this.action('查找替换', () => { this.finding = !this.finding; })
            this.action('样式 / 字体', () => this.editStyle())
            this.action('视频', () => { this.movie(); })
            this.action('预览', () => { this.showDeck = !this.showDeck; })
            if (this.debugChecks) { this.action('调试检查', () => { this.verifyProject(); }) }
          }
        }
        .scrollable(ScrollDirection.Horizontal).scrollBar(BarState.Off).layoutWeight(1).align(Alignment.Start)
        this.action('关于', () => { this.aboutVisible = true; })
      }
    }
    .width('100%').height(50).padding({ left: 12, right: 12 }).backgroundColor(PANEL)
  }

  @Builder
  fileBar() {
    Row({ space: 12 }) {
      Text((this.fileModified || this.pendingLine ? '●  ' : '') + this.title).fontColor(this.fileModified || this.pendingLine ? '#FFD589' : TEXT)
        .fontSize(14).fontWeight(FontWeight.Medium).maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
        .constraintSize({ maxWidth: '46%' })
      if (this.protectedCopy) {
        Text('副本编辑 · 原件受保护').fontSize(12).fontColor(ACCENT)
      }
      Blank()
      if (!this.compact && this.current >= 0) {
        Text(this.fontDescription()).fontSize(12).fontColor('#EAC58E').maxLines(1)
          .constraintSize({ maxWidth: '32%' }).textOverflow({ overflow: TextOverflow.Ellipsis })
          .onClick(() => this.editStyle())
      }
      Text(`${this.count} 行   /   ${this.styles.length} 样式`).fontSize(12).fontColor(MUTED)
    }
    .padding({ left: 16, right: 16 }).height(32).width('100%').backgroundColor('#142131')
  }

  @Builder
  field(label: string, value: () => string, width: number, onEdit: (v: string) => void) {
    Text(label).fontColor(MUTED).fontSize(12)
    TextInput({ text: value() })
      .height(30).width(width).borderRadius(5).fontSize(13).fontColor(TEXT).backgroundColor(INK)
      .padding({ left: 8, right: 8 }).onFocus(() => { this.focusZone = 'field'; })
      .onChange(onEdit)
  }

  @Builder
  editControls() {
    Scroll() {
      Row({ space: 7 }) {
        Text(`第 ${this.current + 1} 行`).fontColor(ACCENT).fontSize(13).fontWeight(FontWeight.Medium)
        this.field('开始', () => this.draft.start, 105, (v: string) => { this.draft.start = v; this.draftChanged(); })
        this.field('结束', () => this.draft.end, 105, (v: string) => { this.draft.end = v; this.draftChanged(); })
        Text('样式').fontSize(12).fontColor(MUTED)
        Select(this.styles).value(this.draft.style).font({ size: 13 }).fontColor(TEXT).width(118).height(30)
          .backgroundColor(INK).borderRadius(5).onSelect((i: number) => {
            this.draft.style = this.styles[i].value as string; this.draftChanged();
          })
        this.field('角色', () => this.draft.actor, 106, (v: string) => { this.draft.actor = v; this.draftChanged(); })
        this.action('对白', () => {
          this.draft.comment = !this.draft.comment; this.draftChanged();
        })
        this.action('拆分', () => this.openTool('拆分字幕'))
        this.action('插入行', () => this.insert())
        this.action('删除行', () => this.remove())
      }
    }
    .scrollable(ScrollDirection.Horizontal).scrollBar(BarState.Off).align(Alignment.Start).width('100%')
  }

  @Builder
  editor() {
    Column({ space: 7 }) {
      if (this.current >= 0) {
        this.editControls()
        Row({ space: 8 }) {
          TextArea({ text: this.draft.text, placeholder: '输入字幕或 ASS 标签，Enter 确认并进入下一句' })
            .id('dialogue').layoutWeight(1).height(61).fontSize(16).fontColor(TEXT).placeholderColor('#8194AB')
            .backgroundColor(INK).borderRadius(6).padding(9).caretColor(ACCENT).enterKeyType(EnterKeyType.Next)
            .onFocus(() => { this.focusZone = 'text'; })
            .onTextSelectionChange((start: number, end: number) => { this.caret = end; })
            .onChange((text: string) => { this.draft.text = text; this.draftChanged(); })
            .onSubmit((key: EnterKeyType, event: SubmitEvent) => {
              event.keepEditableState();
              this.commit(true);
            })
          Column({ space: 5 }) {
            this.action('确认并下一句', () => { if (this.commit(true)) { this.focusText(); } }, true)
            Text('Enter').fontSize(12).fontColor(MUTED)
          }
        }
      } else {
        this.action('添加第一行', () => this.insert(), true)
      }
    }
    .padding({ left: 12, right: 12, top: 8, bottom: 9 }).backgroundColor(PANEL).width('100%')
  }

  @Builder
  searchBar() {
    Row({ space: 7 }) {
      TextInput({ text: this.needle, placeholder: '查找（区分大小写）' }).height(32).layoutWeight(1)
        .fontColor(TEXT).backgroundColor(INK).fontSize(13).onFocus(() => { this.focusZone = 'field'; })
        .onChange((value: string) => { this.needle = value; }).onSubmit(() => this.nextMatch())
      TextInput({ text: this.replacement, placeholder: '替换为' }).height(32).layoutWeight(1)
        .fontColor(TEXT).backgroundColor(INK).fontSize(13).onFocus(() => { this.focusZone = 'field'; })
        .onChange((value: string) => { this.replacement = value; })
      this.action('下一处', () => this.nextMatch())
      this.action('全部替换', () => this.replaceAll())
      this.action('关闭', () => { this.finding = false; })
    }
    .width('100%').padding(8).backgroundColor(PANEL)
  }

  @Builder
  selectionBar() {
    Scroll() {
      Row({ space: 8 }) {
        Text(`已选 ${this.picked.length} / ${this.count}`).fontColor(ACCENT).fontSize(14)
        this.action('全选', () => { this.picked = this.rows.items.map((_: NativeLine, i: number) => i); })
        this.action('清空选择', () => { this.picked = []; this.anchor = -1; })
        this.action('平移时间', () => this.openTool('平移时间'), true)
        this.action('更换样式', () => this.openTool('更换样式'))
        this.action('合并', () => { this.batchAction(false); })
        this.action('批量删除', () => { this.batchAction(true); })
        this.action('退出多选', () => this.finishSelection())
      }.padding(10)
    }.width('100%').scrollable(ScrollDirection.Horizontal).align(Alignment.Start).backgroundColor(PANEL)
  }

  build() {
    Stack() {
      Column() {
        this.toolStrip()
        this.fileBar()
        if (this.showDeck) {
          MediaDeck({
            source: this.video, script: this.preview, command: this.command,
            startMs: Math.max(0, milliseconds(this.draft.start)), endMs: Math.max(0, milliseconds(this.draft.end)),
            onCommit: () => { if (!this.multi && !this.tool) { this.commit(true); } },
            onMark: (start: number, end: number) => this.mark(start, end),
            onPosition: (ms: number) => { this.clock = ms; },
            onMessage: (s: string) => this.notice(s)
          })
          .width('100%').height(this.deckHeight)
        }
        if (this.multi) { this.selectionBar() } else { this.editor() }
        if (this.finding) { this.searchBar() }
        SubtitleGrid({ rows: this.rows, scroller: this.scroller, active: this.current, compact: this.compact,
          multi: this.multi, picked: this.picked, onRange: (index: number) => this.toggleRow(index, true),
          onHold: (index: number) => this.multi ? this.toggleRow(index, true) : this.beginSelection(index),
          onPick: (index: number) => this.pickRow(index), onEnter: () => this.focusText(),
          onFocusGrid: () => { this.focusZone = 'grid'; }
        }).width('100%').layoutWeight(1)
        Row({ space: 8 }) {
          Text(this.busy || this.message).fontSize(12).fontColor(this.failed && !this.busy ? '#FFAC91' : MUTED)
            .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis }).layoutWeight(1)
          if (!this.compact) {
            Text('Ctrl+O 打开   Ctrl+S 保存   Ctrl+F 查找').fontSize(11).fontColor('#849AB4')
          }
        }
        .height(27).padding({ left: 14, right: 14 }).backgroundColor('#172334').width('100%')
      }
      .width('100%').height('100%').enabled(!this.aboutVisible && !this.editingStyle && !this.busy && !this.tool)
      .onKeyEvent((event: KeyEvent) => this.keys(event))
      if (this.tool) {
        Column().width('100%').height('100%').backgroundColor('#AD050D15').onClick(() => { this.tool = ''; })
        EditTools({ mode: this.tool, data: this.rows.items, current: this.current, selection: this.picked.slice(),
          styles: this.styles, clock: this.clock, caret: this.caret,
          close: () => { this.tool = ''; },
          locate: (index: number) => { this.tool = ''; this.select(index); },
          apply: (next: NativeLine[], index: number, label: string) => this.applyRows(next, index, label)
        })
      }
      if (this.aboutVisible) {
        Column().width('100%').height('100%').backgroundColor('#A5050D15').onClick(() => { this.aboutVisible = false; })
        AboutMuke({ onClose: () => { this.aboutVisible = false; },
          onClearWave: async () => {
            await MediaFiles.clearWaveCache(this.getUIContext().getHostContext() as common.UIAbilityContext);
          },
          onForget: async () => { await this.media!.forgetLinks(); } })
      }
      if (this.editingStyle) {
        Column().width('100%').height('100%').backgroundColor('#99050D15')
        StyleEditor({ families: this.families, styleIndex: this.styleIndex, onClose: () => { this.editingStyle = false; },
          onApplied: (name: string) => {
            this.editingStyle = false;
            this.reload(this.current);
            this.notice(`已更新样式 ${name}`);
          }
        })
      }
    }
    .width('100%').height('100%').backgroundColor(INK)
    .onAreaChange((_, a) => {
      this.compact = Number(a.width) < 800;
      this.deckHeight = Math.min(355, Math.max(176, Math.floor(Number(a.height) * 0.36)));
    })
  }
}
