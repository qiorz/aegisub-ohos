import { ProjectBundlePanel } from '../components/ProjectBundlePanel';
import { sweepBundles } from '../core/ProjectBundle';
import { BilingualPanel } from '../components/BilingualPanel';
import { VisualPanel } from '../components/VisualPanel';
import { KaraokePanel } from '../components/KaraokePanel';
import { gripCursor } from '../core/WorkspaceCursor';
import { theme } from '../core/Theme';
import { PrivacyState } from '../core/PrivacyGate';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { availableFonts } from '../components/DeckTasks';
import { checkProject, comparisonFont } from '../core/ProjectChecks';
import { util } from '@kit.ArkTS';
import { common } from '@kit.AbilityKit';
import { requestKeyFocus, loadShortcuts, shortcutAction } from '../core/ShortcutKeys';
import { ShortcutPanel } from '../components/ShortcutPanel';
import { CompareHost } from '../components/ComparePanel';
import { ExternalOpen } from '../core/ExternalOpen';
import { Workspace, WorkspaceStore, preset, stacked, GRIP, deckSize } from '../core/Workspace';
import { AegisubCore } from '../core/AegisubCore';
import { NativeLine, NativeStyle } from '../core/NativeTypes';
import { DocumentStore } from '../core/DocumentStore';
import { EditSession, LineDraft } from '../core/EditSession';
import { MediaFiles } from '../core/MediaFiles';
import { LAST_ASS_MS, milliseconds, previewLine, stamp } from '../core/SubtitleText';
import { TimingRow } from '../core/TimingDrag';
import { timelineWindow, moveSelection } from '../core/TimingSelection';
import { SubtitleGrid, SubtitleRows } from '../components/SubtitleGrid';
import { StyleEditor } from '../components/StyleEditor';
import { AboutMuke } from '../components/AboutMuke';
import { MediaDeck } from '../components/MediaDeck';
import { EditTools } from '../components/EditTools';
import { batchDeleteLines, mergeConsecutiveLines } from '../core/BatchEdit';

@Entry({ useSharedStorage: true })
@Component
struct Index {
  @StorageProp('mukeLight') light: boolean = false;
  @LocalStorageProp('privacyState') private privacyState: PrivacyState = PrivacyState.Checking;
  @LocalStorageProp('workbenchReady') @Watch('startWorkbench') private ready: boolean = false;
  private core(): AegisubCore { return AegisubCore.instance(); }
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
  private scrollTimer: number = -1;
  private recoveryBlocked: boolean = false;
  private recoveryDue: boolean = false;
  private styleIndex: number = 0;
  private focusZone: string = '';
  private compareFocused: boolean = false;
  @State title: string = '未命名.ass';
  @State message: string = '打开 ASS、SSA 或 SRT 开始校对，或在空稿直接输入。导入原稿受保护。';
  @State failed: boolean = false;
  @State @Watch('resumeWorkbench') busy: string = '';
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
  @State @Watch('resumeWorkbench') aboutVisible: boolean = false;
  @State @Watch('resumeWorkbench') editingStyle: boolean = false;
  @State preview: string = '';
  @State video: string = '';
  @State command: string = '';
  @State compact: boolean = false;
  private workspaceStore?: WorkspaceStore;
  private pendingOpen: string = '';
  private mounted: boolean = false;
  private dragTop: number = 0;
  @State winWidth: number = 960;
  @State winHeight: number = 720;
  @State layout: Workspace = new Workspace();
  @State vertical: boolean = false;
  @State dragging: boolean = false;
  @State overGrip: boolean = false;
  @State @Watch('resumeWorkbench') workspaceVisible: boolean = false;
  @State @Watch('resumeWorkbench') shortcutsVisible: boolean = false;
  @State shortcutConfig: string = '';
  @State compareRequest: number = 0;
  @State fontRevision: number = 0;

  @State showDeck: boolean = true;
  @State continuous: boolean = false;
  @State laneRows: TimingRow[] = [];
  @State finding: boolean = false;
  @State needle: string = '';
  @State replacement: string = '';
  @State multi: boolean = false;
  @State picked: number[] = [];
  @State @Watch('resumeWorkbench') tool: string = '';
  private anchor: number = -1;
  private caret: number = -1;

  private editorHeight(): number {
    return this.layout.mode === '翻译' && this.winHeight >= 610 ? 98 : 61;
  }

  private mediaSize(fraction: number): number {
    const controls = this.multi ? 50 : this.current >= 0 ? this.editorHeight() + 54 : 47;
    return deckSize(this.winWidth, this.winHeight, 109 + controls + (this.finding ? 48 : 0), fraction);
  }

  private resizeWindow(w: number, h: number): void {
    if (w < 1 || h < 1) { return; }
    this.winWidth = w; this.winHeight = h;
    this.compact = w < 800;
    const vertical = stacked(w, h);
    if (this.vertical === vertical) { return; }
    this.vertical = vertical;
    this.dragging = false;
    this.layout = preset('标准', this.vertical);
    try { if (this.workspaceStore) { this.layout = this.workspaceStore.read(this.vertical); } }
    catch { this.notice('无法读取布局，已使用标准布局', true); }
  }

  private persist(): void {
    try {
      if (!this.workspaceStore) { throw new Error(); }
      this.workspaceStore.save(this.vertical, this.layout, this.light);
    } catch { this.notice('工作区设置仅在本次使用时生效', true); }
  }

  private resizeMedia(delta: number, done: boolean): void {
    if (!this.dragging) { return; }
    const height = this.mediaSize((this.dragTop + delta) / this.winHeight);
    if (height) { this.layout = new Workspace(this.layout.mode, height / this.winHeight, this.layout.video); }
    if (done) { this.dragging = false; this.persist(); }
  }

  private setMode(name: string): void {
    this.layout = preset(name, this.vertical);
    this.showDeck = true;
    this.persist();
    this.workspaceVisible = false;
  }

  private editorEnabled(): boolean {
    return this.ready && !this.busy && !this.editingStyle && !this.tool &&
      !this.aboutVisible && !this.workspaceVisible && !this.shortcutsVisible;
  }

  // @Watch runs before ArkUI re-enables the editor. Wait for the updated tree,
  // then restore the list only if the user has not already focused another control.
  private focusPending: boolean = false;
  private cancelGridFocus(): void {
    if (!this.focusPending) { return; }
    this.getUIContext().getUIObserver().off('willDraw', this.restoreGridFocus);
    this.focusPending = false;
  }

  private restoreGridFocus: () => void = () => {
    this.cancelGridFocus();
    if (this.mounted && this.editorEnabled() && !this.pendingOpen && !this.compareFocused && !this.focusZone) {
      requestKeyFocus(this.getUIContext(), 'grid');
    }
  };

  private resumeWorkbench(): void {
    if (!this.mounted || !this.editorEnabled()) { return; }
    if (this.pendingOpen) {
      const uri = this.pendingOpen;
      this.pendingOpen = '';
      this.open(false, uri).finally(() => ExternalOpen.finish(uri));
    } else if (!this.focusPending) {
      this.focusPending = true;
      this.getUIContext().getUIObserver().on('willDraw', this.restoreGridFocus);
    }
  }

  aboutToAppear(): void {
    this.startWorkbench();
  }

  private startWorkbench(): void {
    if (!this.ready || this.session) { return; }
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    this.mounted = true;
    sweepBundles(context.cacheDir);
    this.shortcutConfig = loadShortcuts(context);
    try {
      this.workspaceStore = new WorkspaceStore(context);
      AppStorage.setOrCreate('mukeLight', this.workspaceStore.light());
      this.layout = this.workspaceStore.read(this.vertical);
    } catch { this.notice('无法读取偏好设置', true); }
    this.debugChecks = context.applicationInfo.debug;
    this.readFonts();
    this.store = new DocumentStore(context);
    this.session = new EditSession(this.store, this.core());
    this.media = new MediaFiles(context);
    this.reload(0, false);
    this.recoveryTimer = setInterval(() => this.checkpoint(), 30000);
    if (this.debugChecks) { hilog.info(0xA361, 'Muke', 'workbench initialized'); }
    this.offerRecovery().then(() => {
      if (!this.mounted) { return; }
      ExternalOpen.subscribe((uri: string) => { this.pendingOpen = uri; this.resumeWorkbench(); });
    });
  }

  onBackPress(): boolean {
    if (this.shortcutsVisible) { this.shortcutsVisible = false; return true; }
    if (this.workspaceVisible) { this.workspaceVisible = false; return true; }
    if (this.tool === '画面排版' || this.tool === '卡拉 OK' ||
      this.tool === '对照编辑' || this.tool === '双语合并' || this.tool === '工程打包') { return true; }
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
    if (!this.ready) { return; }
    this.signal('stop');
    this.checkpoint();
  }

  aboutToDisappear(): void {
    if (!this.ready) { return; }
    this.mounted = false;
    this.cancelGridFocus();
    ExternalOpen.unsubscribe();
    clearInterval(this.recoveryTimer);
    clearTimeout(this.scrollTimer);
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
    this.rows.replace(this.core().lines());
    this.count = this.rows.items.length;
    this.title = this.session!.name;
    this.protectedCopy = this.session!.source.length > 0 && !this.session!.target;
    this.canUndo = this.core().canUndo;
    this.canRedo = this.core().canRedo;
    this.fileModified = this.session!.dirty();
    this.definitions = this.core().styles();
    this.styles = this.definitions.map((s: NativeStyle): SelectOption => { return { value: s.name }; });
    this.script = this.core().serialize('preview.ass');
    this.recoveryDue = true;
    this.select(index, locate);
  }

  private select(index: number, locate: boolean = true, keepPlaying: boolean = false): void {
    this.caret = -1;
    clearTimeout(this.previewTimer);
    clearTimeout(this.scrollTimer);
    this.current = Math.min(Math.max(0, index), this.count - 1);
    this.draft = new LineDraft(this.rows.items[this.current]);
    this.updateLane();
    this.preview = this.script;
    this.pendingLine = false;
    if (this.current < 0) { return; }
    if (locate && !keepPlaying) {
      this.clock = this.rows.items[this.current].start;
      this.signal(`row:${this.clock}`);
    }
    if (!locate) { return; }
    this.scrollTimer = setTimeout(() => {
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
      const previous = this.core().revision();
      const index = this.core().commitLine(this.current, value, advance);
      this.finishSelection();
      if (this.core().revision() !== previous) {
        // Only the edited row and, at EOF, one appended row can change here.
        const edited = this.core().lineAt(this.current);
        const appended = index === this.count ? this.core().lineAt(index) : null;
        if (!edited || (index === this.count && !appended)) { this.reload(index, advance); return true; }
        this.rows.update(this.current, edited);
        if (appended) { this.rows.append(appended); this.count++; }
        this.canUndo = this.core().canUndo;
        this.canRedo = this.core().canRedo;
        this.fileModified = this.session!.dirty();
        this.script = this.core().serialize('preview.ass');
      }
      this.recoveryDue = true;
      this.select(index, advance, advance && this.continuous && !!this.video);
      this.notice(advance ? '已提交整句 · 可撤销' : '编辑已应用，请保存到文件');
      return true;
    } catch (e) { this.error(e as Error); return false; }
  }

  private finishSelection(): void {
    if (!this.multi && this.picked.length === 0 && this.anchor < 0) { return; }
    this.multi = false;
    this.picked = [];
    this.anchor = -1;
    if (this.current >= 0) { this.updateLane(); }
  }

  private beginSelection(index: number): void {
    if (index < 0 || !this.commit(false)) { return; }
    this.finding = false;
    this.continuous = false;
    this.multi = true;
    this.picked = [index];
    if (index !== this.current) { this.select(index); } else { this.updateLane(); }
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
    if (this.picked.length && !this.picked.includes(this.current)) { this.select(this.picked[0]); }
    else { this.updateLane(); }
  }

  private openTool(name: string): void {
    const splitAt = this.caret < 0 ? -1 :
      this.draft.text.slice(0, this.caret).replace(/\r\n|\n|\r/g, '\\N').length;
    if ((!this.count && name !== '专业制作') || !this.commit(false)) { return; }
    if (name === '拆分字幕') { this.caret = splitAt; }
    if (this.multi && !this.picked.length) { this.notice('请先选择字幕行', true); return; }
    this.signal('stop');
    this.tool = name;
  }

  private applyRows(next: NativeLine[], index: number, label: string): void {
    if (!this.core().commitBatch(next, label)) { throw new Error('字幕没有变化'); }
    this.tool = '';
    this.reload(index);
    this.notice(`${label} · 可整体撤销`);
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
      if (redo ? this.core().redo() : this.core().undo()) {
        this.reload(this.current);
        this.notice(redo ? '已重做' : '已撤销');
      }
    } catch (e) { this.error(e as Error); }
  }

  private async open(fresh: boolean = false, uri: string = ''): Promise<void> {
    if (uri && (uri === this.session!.source || uri === this.session!.target)) {
      this.notice('该字幕已打开，保留当前编辑'); return;
    }
    if (this.busy) { return; }
    this.busy = fresh ? '创建空稿' : '选择 ASS / SSA / SRT';
    try {
      if ((this.pendingLine || this.fileModified) &&
        !await this.confirm('当前字幕还没保存', '继续会放弃本稿的编辑和恢复记录。取消可返回保存。', '放弃并继续')) { return; }
      if (fresh) { this.session!.reset(); } else {
        const input = uri ? await this.store!.importExternal(uri) : await this.store!.pickImport();
        if (!input) { return; }
        try { this.session!.importFile(input); } finally { this.store!.removeImport(input.path); }
      }
      this.continuous = false;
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
    this.signal('stop');
    // Snapshot before opening the picker: permission prompts may hide the page.
    this.checkpoint();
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
      try {
        if (!await this.session!.save(asNew)) { return; }
      } catch (e) {
        this.recoveryDue = true;
        this.checkpoint();
        const reason = (e as Error).message || '请检查可用空间和文件授权';
        this.notice(reason + ' · 编辑仍在，请另存为', true);
        if (!this.mounted || asNew || !await this.confirm('保存失败，改为另存？',
          reason + '。当前编辑仍在，请选择有写入权限和足够空间的新位置。', '另存为')) { return; }
        if (!await this.session!.save(true)) { return; }
      }
      this.title = this.session!.name;
      this.fileModified = this.session!.dirty();
      if (this.fileModified || this.pendingLine) {
        this.recoveryDue = true;
        this.checkpoint();
        this.notice('保存期间稿件有变化，请再次保存', true);
        return;
      }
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
      this.core().openText(text);
      this.session = new EditSession(this.store!, this.core());
      this.session.name = '校对示例.ass';
      this.clearRecovery();
      this.continuous = false;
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
      this.reload(this.core().insertLine(next));
      this.focusText();
    } catch (e) { this.error(e as Error); }
  }

  private remove(): void {
    if (this.current < 0 || !this.commit(false)) { return; }
    try {
      this.core().removeLine(this.current);
      this.reload(this.current);
      this.notice('已删除一行，可撤销');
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
      const count = this.core().replaceAll(this.needle, this.replacement).replacements;
      if (count > 0) { this.reload(this.current); }
      this.notice(`已替换 ${count} 处，含注释及标签`);
    } catch (e) { this.error(e as Error); }
  }

  private updateLane(): void {
    this.laneRows = timelineWindow(this.rows.items, this.current, this.picked);
  }

  private toggleContinuous(): void {
    if (this.multi || this.tool || this.busy) { return; }
    this.continuous = !this.continuous;
    if (this.continuous) {
      this.showDeck = true;
      this.notice('连续打轴 · 标入后按标出自动提交下一句，播放不断。可再次点按关闭');
    } else { this.notice('已关闭连续打轴'); }
  }

  private mark(start: number, end: number, isOut: boolean = false): void {
    if (this.multi || this.tool || this.busy || this.current < 0) { return; }
    if (this.continuous && isOut) {
      const input = milliseconds(this.draft.start);
      if (input < 0 || input >= end || start !== input) {
        this.notice('出点必须晚于当前入点，请重新标记', true); return;
      }
    }
    this.draft.start = stamp(start);
    this.draft.end = stamp(end);
    this.draftChanged();
    if (this.continuous && isOut) { this.commit(true); }
  }

  private dragTime(start: number, end: number, move: boolean, duration: number = 0): void {
    if (this.busy || this.tool || this.current < 0) { return; }
    if (!Number.isInteger(start) || !Number.isInteger(end) || start < 0 || end <= start ||
      end > LAST_ASS_MS || (duration > 0 && end > duration)) {
      this.notice('拖动超出有效时间范围', true); return;
    }
    if (this.multi) {
      if (!move || !this.picked.length) { return; }
      try {
        const next = moveSelection(this.rows.items, this.current, this.picked, start, end, duration);
        this.applyRows(next, this.current, `平移 ${this.picked.length} 行`);
      } catch (e) { this.error(e as Error); }
      return;
    }
    // Preserve a pre-existing text draft as a separate edit from the pointer gesture.
    if (!this.commit(false)) { return; }
    this.mark(start, end);
    if (this.commit(false)) { this.notice('时间已应用 · 可撤销'); }
  }

  private focusText(): void {
    requestKeyFocus(this.getUIContext(), 'dialogue');
  }

  private async readFonts(): Promise<void> {
    try { this.families = await availableFonts(this.getUIContext().getHostContext()?.filesDir ?? ''); }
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
      try { this.core().addStyle('Default'); this.reload(this.current); } catch (e) { this.error(e as Error); return; }
    }
    this.styleIndex = Math.max(0, this.styles.findIndex((s: SelectOption) => s.value === this.draft.style));
    this.editingStyle = true;
  }

  // Keep the listener on the common focus ancestor. Dialogs and busy states disable
  // the editor column, leaving its parent focused after the dialog closes.
  private keys(event: KeyEvent, beforeIme: boolean = false): boolean {
    if (event.type !== KeyType.Down || !this.editorEnabled() || this.compareFocused) { return false; }
    const input = this.focusZone === 'text' || this.focusZone === 'field';
    const action = shortcutAction(event, this.shortcutConfig, this.focusZone === 'grid', this.multi);
    if (!action || (input && this.multi && action !== 'escape')) { return false; }
    // Native editing must get the first chance to undo/redo text. Unbound typing,
    // caret movement and the editor submit key are not grid shortcuts.
    if (beforeIme && input && (action === 'undo' || action === 'redo')) { return false; }
    if (!this.dispatch(action)) { return false; }
    event.stopPropagation();
    return true;
  }

  private rowMenu(action: string, index: number): void {
    if (this.busy || index < 0 || index >= this.count || !this.commit(false)) { return; }
    if (!this.multi || !this.picked.includes(index)) {
      this.finishSelection();
      if (this.current !== index) { this.select(index); }
    }
    this.focusZone = 'grid';
    this.dispatch(action);
  }

  private dispatch(action: string): boolean {
    switch (action) {
      case 'new': this.open(true); break;
      case 'open': this.open(); break;
      case 'save': this.save(); break;
      case 'saveAs': this.save(true); break;
      case 'find': this.finding = true; break;
      case 'undo': this.undo(); break;
      case 'redo': this.undo(true); break;
      case 'continuous': this.toggleContinuous(); break;
      case 'markIn': case 'markOut': case 'loop': case 'framePrev': case 'frameNext':
      case 'previewIn': case 'previewOut':
        if (!this.showDeck || !this.mediaSize(this.layout.media)) { this.notice('请先展开预览并留出波形空间'); }
        else { this.signal(action); }
        break;
      case 'play': this.signal('play'); break;
      case 'line': this.signal('line'); break;
      case 'up': this.pickRow(this.current - 1); break;
      case 'down': this.pickRow(this.current + 1); break;
      case 'delete': if (this.multi) { this.batchAction(true); } else { this.remove(); } break;
      case 'edit': this.focusText(); break;
      case 'insert': this.insert(); break;
      case 'split': this.openTool('拆分字幕'); break;
      case 'shift': this.openTool('平移时间'); break;
      case 'check': this.openTool('字幕质检'); break;
      case 'style': this.editStyle(); break;
      case 'commit': this.commit(true); break;
      case 'comment': this.draft.comment = !this.draft.comment; this.draftChanged(); break;
      case 'multi': this.beginSelection(this.current); break;
      case 'escape': this.finishSelection(); break;
      case 'merge': this.batchAction(false); break;
      case 'shortcuts': this.shortcutsVisible = true; break;
      case 'selectAll':
        if (!this.multi) { this.beginSelection(this.current); }
        if (this.multi) { this.picked = this.rows.items.map((_: NativeLine, i: number) => i); this.updateLane(); }
        break;
      default: return false;
    }
    return true;
  }

  private available(label: string): boolean {
    if (label === '撤销') { return this.canUndo || this.pendingLine; }
    if (label === '重做') { return this.canRedo && !this.pendingLine; }
    return true;
  }

  @Builder
  mediaGrip() {
    Stack() {
      Column().width(70).height(4).borderRadius(2)
        .backgroundColor(this.dragging || this.overGrip ? theme(this.light).accent : theme(this.light).grip)
    }
    .id('splitGrid').accessibilityText('拖动调整预览和字幕列表')
    .height(GRIP).width('100%').backgroundColor(this.dragging ? theme(this.light).selection : theme(this.light).bar)
    .onHover((over: boolean) => {
      this.overGrip = over; gripCursor(this.getUIContext(), over, true);
    })
    .onDisAppear(() => { if (this.overGrip) { this.overGrip = false; gripCursor(this.getUIContext(), false, true); } })
    .gesture(PanGesture({ direction: PanDirection.Vertical, distance: 1 })
      .onActionStart(() => { this.dragTop = this.mediaSize(this.layout.media); this.dragging = true; })
      .onActionUpdate((e: GestureEvent) => this.resizeMedia(e.offsetY, false))
      .onActionEnd((e: GestureEvent) => this.resizeMedia(e.offsetY, true))
      .onActionCancel(() => this.resizeMedia(0, true)))
  }

  @Builder
  modeButton(name: string, detail: string) {
    Row({ space: 14 }) {
      Text(name + '模式').fontSize(15).fontWeight(FontWeight.Medium).fontColor(theme(this.light).text)
      Text(detail).fontSize(13).fontColor(theme(this.light).muted).layoutWeight(1)
      Text(this.layout.mode === name ? '✓' : '›').fontSize(17).fontColor(theme(this.light).accent)
    }.padding(13).borderRadius(9).width('100%').backgroundColor(this.layout.mode === name ? theme(this.light).selection : theme(this.light).base)
    .onClick(() => this.setMode(name))
  }

  @Builder
  workspacePanel() {
    Scroll() {
      Column({ space: 10 }) {
        Row({ space: 8 }) {
          Text('工作区').fontSize(20).fontWeight(FontWeight.Bold).fontColor(theme(this.light).text)
          Text(this.vertical ? '上下布局' : '左右布局').fontSize(12).fontColor(theme(this.light).muted)
          Blank()
          this.action('关闭', () => { this.workspaceVisible = false; })
        }.width('100%')
        Text('拖动视频与波形之间的分隔条调整占比，拖动预览下沿调整列表高度。两种布局分别记忆。')
          .fontColor(theme(this.light).muted).fontSize(13).lineHeight(20).width('100%')
        this.modeButton('翻译', '加高输入框，保留更多上下文')
        this.modeButton('打轴', '扩大波形，精确标记起止')
        this.modeButton('校对', '放大画面，检查字幕效果')
        Row({ space: 8 }) {
          this.action('恢复标准', () => this.setMode('标准'))
          Blank()
          this.action('预览', () => { this.showDeck = !this.showDeck; this.workspaceVisible = false; })
        }.width('100%')
        Divider().color(theme(this.light).line)
        Row({ space: 8 }) {
          Text('界面主题').fontSize(14).fontColor(theme(this.light).text)
          Blank()
          this.action('深色', () => { AppStorage.setOrCreate('mukeLight', false); this.persist(); }, !this.light)
          this.action('浅色', () => { AppStorage.setOrCreate('mukeLight', true); this.persist(); }, this.light)
        }.width('100%')
        Row({ space: 8 }) {
          this.action('快捷键', () => { this.shortcutsVisible = true; this.workspaceVisible = false; })
          this.action('打开对照字幕', () => { this.workspaceVisible = false; this.compareRequest++; })
          Blank()
          this.action('关于', () => { this.aboutVisible = true; this.workspaceVisible = false; })
        }.width('100%')
      }.padding(19)
    }.width('94%').constraintSize({ maxWidth: 456, maxHeight: '92%' }).backgroundColor(theme(this.light).panel).borderRadius(16)
  }

  @Builder
  action(label: string, handler: () => void, primary: boolean = false) {
    Button(label === '视频' ? (this.video ? '换视频' : '打开视频') :
      label === '预览' ? (this.showDeck ? '收起预览' : '展开预览') :
      label === '连续打轴' && this.continuous ? '连续打轴 ✓' :
      label === '对白' && this.draft.comment ? '注释' : label, { type: ButtonType.Normal })
      .height(30).borderRadius(6).padding({ left: 10, right: 10 })
      .backgroundColor(primary || (label === '连续打轴' && this.continuous) ? theme(this.light).accent : theme(this.light).button)
      .fontColor(primary || (label === '连续打轴' && this.continuous) ? theme(this.light).base : theme(this.light).text)
      .fontSize(13).fontWeight(FontWeight.Medium)
      .enabled(this.available(label)).opacity(this.available(label) ? 1 : 0.44)
      .onClick(handler)
  }

  @Builder
  proItem(label: string, detail: string) {
    Row({ space: 10 }) {
      Column({ space: 4 }) {
        Text(label).fontColor(theme(this.light).text).fontSize(15).fontWeight(FontWeight.Medium)
        Text(detail).fontColor(theme(this.light).muted).fontSize(12).lineHeight(17)
      }.alignItems(HorizontalAlign.Start).layoutWeight(1)
      Text('›').fontColor(theme(this.light).accent).fontSize(21)
    }.width('100%').padding({ left: 14, right: 14, top: 10, bottom: 10 }).borderRadius(9)
    .backgroundColor(theme(this.light).base).onClick(() => {
      if (label === '样式库') { this.editStyle(); this.tool = ''; }
      else if (label === '工程打包') { this.tool = label; }
      else { this.openTool(label); }
    })
  }

  @Builder
  production() {
    Scroll() {
      Column({ space: 8 }) {
        Row() {
          Text('专业制作').fontColor(theme(this.light).text).fontSize(20).fontWeight(FontWeight.Bold)
          Blank()
          this.action('关闭', () => { this.tool = ''; })
        }.width('100%').margin({ bottom: 6 })
        if (this.current >= 0) {
          this.proItem('画面排版', `第 ${this.current + 1} 行 · 拖动定位、旋转、缩放与矩形裁剪`)
          this.proItem('卡拉 OK', '逐字调整时间边界，试听并生成 ASS 标签')
          this.proItem('双语合并', '打开另一份字幕，按时间或行序对齐')
          this.proItem('对照编辑', '并排编辑原文与译文，预览双语或单语')
        } else {
          Text('添加字幕行后可使用画面排版、逐字打轴与翻译。').fontColor(theme(this.light).muted).fontSize(13)
        }
        this.proItem('样式库', '预览、收藏和套用样式，管理本机字体副本')
        this.proItem('工程打包', '导出 ASS、字体清单及选定素材到 ZIP')
        Text('音轨、频谱和关键帧工具位于视频预览的波形区。').fontSize(12).fontColor(theme(this.light).muted).margin({ top: 4 })
      }.padding(18)
    }.width('94%').constraintSize({ maxWidth: 450, maxHeight: '94%' }).backgroundColor(theme(this.light).panel).borderRadius(16)
  }

  @Builder
  toolStrip() {
    Row({ space: 9 }) {
      if (this.multi) {
        Text('批量编辑').fontSize(16).fontColor(theme(this.light).text).fontWeight(FontWeight.Bold)
        Text('点按选行 · 拖动波形中段整体平移').fontSize(13).fontColor(theme(this.light).muted).layoutWeight(1)
        this.action('完成', () => this.finishSelection())
      } else {
        Image($r('app.media.app_icon')).width(30).height(30).borderRadius(7)
          .accessibilityText('关于幕刻').onClick(() => { this.aboutVisible = true; })
        if (!this.compact) {
          Text('幕刻').fontSize(17).fontColor(theme(this.light).text).fontWeight(FontWeight.Bold).margin({ right: 5 })
        }
        Scroll() {
          Row({ space: 6 }) {
            this.action('打开字幕', () => { this.open(); }, true)
            this.action('新建', () => { this.open(true); })
            this.action('示例', () => { this.example(); })
            this.action('连续打轴', () => this.toggleContinuous())
            this.action('对照', () => { this.compareRequest++; })
            this.action('保存', () => { this.save(); })
            this.action('另存为', () => { this.save(true); })
            this.action('导出 SRT', () => { this.save(false, true); })
            Divider().vertical(true).height(20).color(theme(this.light).line).margin({ left: 3, right: 3 })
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
        this.action('专业制作', () => this.openTool('专业制作'), true)
        this.action('工作区', () => { this.workspaceVisible = true; })
        if (!this.compact) { this.action('关于', () => { this.aboutVisible = true; }) }
      }
    }
    .width('100%').height(50).padding({ left: 12, right: 12 }).backgroundColor(theme(this.light).panel)
  }

  @Builder
  fileBar() {
    Row({ space: 12 }) {
      Text((this.fileModified || this.pendingLine ? '●  ' : '') + this.title).fontColor(this.fileModified || this.pendingLine ? theme(this.light).warning : theme(this.light).text)
        .fontSize(14).fontWeight(FontWeight.Medium).maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
        .constraintSize({ maxWidth: '46%' })
      if (this.protectedCopy && this.winWidth > 475) {
        Text('副本编辑 · 原件受保护').fontSize(12).fontColor(theme(this.light).accent)
      }
      Blank()
      if (!this.compact && this.current >= 0) {
        Text(this.fontDescription()).fontSize(12).fontColor(theme(this.light).warning).maxLines(1)
          .constraintSize({ maxWidth: '32%' }).textOverflow({ overflow: TextOverflow.Ellipsis })
          .onClick(() => this.editStyle())
      }
      Text(`${this.count} 行   /   ${this.styles.length} 样式`).fontSize(12).fontColor(theme(this.light).muted)
    }
    .padding({ left: 16, right: 16 }).height(32).width('100%').backgroundColor(theme(this.light).bar)
  }

  @Builder
  field(label: string, value: () => string, width: number, onEdit: (v: string) => void) {
    Text(label).fontColor(theme(this.light).muted).fontSize(12)
    TextInput({ text: value() })
      .height(30).width(width).borderRadius(5).fontSize(13).fontColor(theme(this.light).text).backgroundColor(theme(this.light).base)
      .padding({ left: 8, right: 8 }).onFocus(() => { this.focusZone = 'field'; })
      .onChange(onEdit)
  }

  @Builder
  editControls() {
    Scroll() {
      Row({ space: 7 }) {
        Text(`第 ${this.current + 1} 行`).fontColor(theme(this.light).accent).fontSize(13).fontWeight(FontWeight.Medium)
        this.field('开始', () => this.draft.start, 105, (v: string) => { this.draft.start = v; this.draftChanged(); })
        this.field('结束', () => this.draft.end, 105, (v: string) => { this.draft.end = v; this.draftChanged(); })
        Text('样式').fontSize(12).fontColor(theme(this.light).muted)
        Select(this.styles).value(this.draft.style).font({ size: 13 }).fontColor(theme(this.light).text).width(118).height(30)
          .backgroundColor(theme(this.light).base).borderRadius(5).onSelect((i: number) => {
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
            .id('dialogue').layoutWeight(1).height(this.editorHeight()).fontSize(16).fontColor(theme(this.light).text).placeholderColor(theme(this.light).subtle)
            .backgroundColor(theme(this.light).base).borderRadius(6).padding(9).caretColor(theme(this.light).accent).enterKeyType(EnterKeyType.Next)
            .onFocus(() => { this.focusZone = 'text'; })
            .onTextSelectionChange((start: number, end: number) => { this.caret = end; })
            .onChange((text: string) => { this.draft.text = text; this.draftChanged(); })
            .onSubmit((key: EnterKeyType, event: SubmitEvent) => {
              event.keepEditableState();
              this.commit(true);
            })
          Column({ space: 5 }) {
            this.action('确认并下一句', () => { if (this.commit(true)) { this.focusText(); } }, true)
            Text('Enter').fontSize(12).fontColor(theme(this.light).muted)
          }
        }
      } else {
        this.action('添加第一行', () => this.insert(), true)
      }
    }
    .padding({ left: 12, right: 12, top: 8, bottom: 9 }).backgroundColor(theme(this.light).panel).width('100%')
  }

  @Builder
  searchBar() {
    Scroll() {
      Row({ space: 7 }) {
        TextInput({ text: this.needle, placeholder: '查找（区分大小写）' }).height(32).layoutWeight(1)
          .fontColor(theme(this.light).text).backgroundColor(theme(this.light).base).fontSize(13).onFocus(() => { this.focusZone = 'field'; })
          .onChange((value: string) => { this.needle = value; }).onSubmit(() => this.nextMatch())
        TextInput({ text: this.replacement, placeholder: '替换为' }).height(32).layoutWeight(1)
          .fontColor(theme(this.light).text).backgroundColor(theme(this.light).base).fontSize(13).onFocus(() => { this.focusZone = 'field'; })
          .onChange((value: string) => { this.replacement = value; })
        this.action('下一处', () => this.nextMatch())
        this.action('全部替换', () => this.replaceAll())
        this.action('关闭', () => { this.finding = false; })
      }
      .width(Math.max(520, this.winWidth)).padding(8).backgroundColor(theme(this.light).panel)
    }.width('100%').height(48).scrollable(ScrollDirection.Horizontal).align(Alignment.Start)
  }

  @Builder
  selectionBar() {
    Scroll() {
      Row({ space: 8 }) {
        Text(`已选 ${this.picked.length} / ${this.count}`).fontColor(theme(this.light).accent).fontSize(14)
        this.action('全选', () => { this.picked = this.rows.items.map((_: NativeLine, i: number) => i); this.updateLane(); })
        this.action('清空选择', () => { this.picked = []; this.anchor = -1; this.updateLane(); })
        this.action('平移时间', () => this.openTool('平移时间'), true)
        this.action('更换样式', () => this.openTool('更换样式'))
        this.action('合并', () => { this.batchAction(false); })
        this.action('批量删除', () => { this.batchAction(true); })
        this.action('退出多选', () => this.finishSelection())
      }.padding(10)
    }.width('100%').scrollable(ScrollDirection.Horizontal).align(Alignment.Start).backgroundColor(theme(this.light).panel)
  }

  private privacyHint(): string {
    switch (this.privacyState) {
      case PrivacyState.NeedsRenewal:
        return '隐私声明已更新，请在华为应用市场提供的窗口中重新确认。';
      case PrivacyState.NeedsConsent:
        return '请在系统弹窗中阅读并确认幕刻的隐私声明。没有弹窗？可在下方手动打开。';
      case PrivacyState.NotRecognized:
        return '应用市场暂未识别幕刻的隐私声明。可尝试手动打开；若仍未出现，请关闭幕刻后从桌面重新打开。';
      case PrivacyState.Unavailable:
        return '暂时无法连接应用市场的隐私服务，请检查网络和应用市场是否可用后重试。';
      case PrivacyState.RequestFailed:
        return '未能打开系统弹窗。请确认应用市场可用，再关闭幕刻并从桌面重新打开。';
      case PrivacyState.Requesting:
        return '正在打开华为应用市场的隐私声明…';
      default:
        return '正在向应用市场确认隐私声明状态…';
    }
  }

  @Builder
  privacyStart() {
    Scroll() {
      Column({ space: 16 }) {
        Text('幕刻').fontSize(25).fontWeight(FontWeight.Bold).fontColor(theme(this.light).text)
        Text(this.privacyHint()).fontColor(theme(this.light).muted).fontSize(15).lineHeight(23)
          .textAlign(TextAlign.Center)
        if (this.privacyState === PrivacyState.Checking || this.privacyState === PrivacyState.Requesting) {
          LoadingProgress().width(32).height(32).color(theme(this.light).accent)
        } else {
          Button('打开隐私声明').height(42).width(190).backgroundColor(theme(this.light).accent)
            .fontColor(theme(this.light).base).onClick(() => {
              this.getUIContext().getHostContext()?.eventHub.emit('muke.requestConsent');
            })
          Button('重新查询').height(38).width(190).backgroundColor(theme(this.light).button)
            .fontColor(theme(this.light).text).onClick(() => {
              this.getUIContext().getHostContext()?.eventHub.emit('muke.retryPrivacy');
            })
        }
      }.width('100%').constraintSize({ maxWidth: 440 }).padding(24)
    }.width('100%').height('100%').align(Alignment.Center)
  }

  build() {
    Stack() {
      if (this.ready) {
        this.workbench()
      } else {
        this.privacyStart()
      }
    }.width('100%').height('100%').backgroundColor(theme(this.light).base)
    .onKeyPreIme((event: KeyEvent) => this.keys(event, true))
    .onKeyEvent((event: KeyEvent) => this.keys(event))
  }

  @Builder
  workbench() {
    Stack() {
      Column() {
        this.toolStrip()
        this.fileBar()
        if (this.showDeck && this.tool !== '卡拉 OK') {
          MediaDeck({
            vertical: this.vertical, videoFraction: this.layout.video, fontRevision: this.fontRevision,
            onSplit: (value: number, done: boolean) => {
              this.layout = new Workspace(this.layout.mode, this.layout.media, value);
              if (done) { this.persist(); }
            },
            source: this.video, script: this.preview, command: this.command,
            startMs: Math.max(0, milliseconds(this.draft.start)), endMs: Math.max(0, milliseconds(this.draft.end)),
            onFocusWave: () => { this.focusZone = 'wave'; },
            onCommit: () => { if (!this.multi && !this.tool) { this.commit(true); } },
            continuous: this.continuous, laneId: this.current, laneRows: this.laneRows, laneMulti: this.multi,
            editable: this.current >= 0 && (!this.multi || this.picked.length > 0),
            onDragMark: (start: number, end: number, move: boolean, duration?: number) => {
              this.dragTime(start, end, move, duration || 0);
            },
            onLaneSelect: (id: number) => {
              if (!this.multi) { this.beginSelection(this.current); }
              if (this.multi && id !== this.current) { this.toggleRow(id); }
            },
            onMark: (start: number, end: number, isOut?: boolean) => this.mark(start, end, !!isOut),
            onPosition: (ms: number) => { this.clock = ms; },
            onMessage: (s: string) => this.notice(s)
          })
          .width('100%').height(this.mediaSize(this.layout.media)).clip(true)
          if (this.mediaSize(this.layout.media) > 0) { this.mediaGrip() }
        }
        if (this.multi) { this.selectionBar() } else { this.editor() }
        if (this.finding) { this.searchBar() }
        SubtitleGrid({ rows: this.rows, scroller: this.scroller, active: this.current, compact: this.compact,
          multi: this.multi, picked: this.picked, onRange: (index: number) => this.toggleRow(index, true),
          onHold: (index: number) => this.multi ? this.toggleRow(index, true) : this.beginSelection(index),
          onPick: (index: number) => this.pickRow(index), onEnter: () => this.focusText(),
          onContext: (action: string, index: number) => this.rowMenu(action, index),
          onFocusGrid: () => { this.focusZone = 'grid'; },
          onBlurGrid: () => { if (this.focusZone === 'grid') { this.focusZone = ''; } },
          onGridKey: (event: KeyEvent): boolean => this.keys(event, true)
        }).width('100%').layoutWeight(1)
        Row({ space: 8 }) {
          Text(this.busy || this.message).fontSize(12).fontColor(this.failed && !this.busy ? theme(this.light).error : theme(this.light).muted)
            .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis }).layoutWeight(1)
          if (!this.compact) {
            Text(this.layout.mode + '布局   /   拖动分隔条调整大小').fontSize(11).fontColor(theme(this.light).subtle)
          }
        }
        .height(27).padding({ left: 14, right: 14 }).backgroundColor(theme(this.light).bar).width('100%')
      }
      .width('100%').height('100%').enabled(this.editorEnabled())
      .onBlur(() => { this.focusZone = ''; })
      CompareHost({ request: this.compareRequest,
        onPanelFocus: (focused: boolean) => { this.compareFocused = focused; }
      })
      if (this.workspaceVisible) {
        Column().width('100%').height('100%').backgroundColor('#99050D15').onClick(() => { this.workspaceVisible = false; })
        this.workspacePanel()
      }
      if (this.shortcutsVisible) {
        Column().width('100%').height('100%').backgroundColor('#99050D15')
        ShortcutPanel({ config: this.shortcutConfig, onClose: () => { this.shortcutsVisible = false; },
          onSaved: (config: string) => { this.shortcutConfig = config; } })
      }
      if (this.tool === '专业制作') {
        Column().width('100%').height('100%').backgroundColor('#AD050D15').onClick(() => { this.tool = ''; })
        this.production()
      } else if (this.tool === '画面排版') {
        Column().width('100%').height('100%').backgroundColor('#AD050D15')
        VisualPanel({ script: this.script, index: this.current, line: this.rows.items[this.current], styles: this.definitions,
          source: this.video, timeMs: this.clock, onClose: () => { this.tool = ''; },
          onApply: (text: string) => {
            try {
              this.core().setLineText(this.current, text);
              this.tool = '';
              this.reload(this.current, false);
              this.notice('已更新画面排版 · 可撤销');
            } catch (err) { this.error(err as Error); }
          }
        })
      } else if (this.tool === '卡拉 OK') {
        Column().width('100%').height('100%').backgroundColor('#AD050D15')
        KaraokePanel({ data: this.rows.items, current: this.current, source: this.video,
          close: () => { this.tool = ''; },
          apply: (next: NativeLine[], index: number, label: string) => this.applyRows(next, index, label) })
      } else if (this.tool === '双语合并' || this.tool === '对照编辑') {
        Column().width('100%').height('100%').backgroundColor('#AD050D15')
        BilingualPanel({ mode: this.tool, data: this.rows.items, current: this.current,
          close: () => { this.tool = ''; },
          apply: (next: NativeLine[], index: number, label: string) => this.applyRows(next, index, label) })
      } else if (this.tool === '工程打包') {
        Column().width('100%').height('100%').backgroundColor('#AD050D15')
        ProjectBundlePanel({ script: this.script, docName: this.title, video: this.video, rows: this.rows.items,
          styles: this.definitions, close: (saved: boolean) => {
            this.tool = '';
            if (saved) { this.notice('已导出 ZIP，未改变当前字幕的保存状态'); }
          }
        })
      } else if (this.tool) {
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
          onFontsChanged: (names: string[]) => { this.families = names; this.fontRevision++; },
          onApplied: (name: string) => {
            this.editingStyle = false;
            this.reload(this.current);
            this.notice(`已更新样式 ${name}`);
          }
        })
      }
    }
    .width('100%').height('100%').backgroundColor(theme(this.light).base)
    .onAppear(() => this.resumeWorkbench())
    .onAreaChange((_, a) => {
      this.resizeWindow(Number(a.width), Number(a.height));
    })
  }
}
