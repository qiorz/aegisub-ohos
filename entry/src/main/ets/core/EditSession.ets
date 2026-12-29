import { AegisubCore } from './AegisubCore';
import { DocumentStore, ImportedScript } from './DocumentStore';
import { NativeLine } from './NativeTypes';
import { blankLine, duplicateLine, exportSrt, milliseconds, stamp } from './SubtitleText';

export class LineDraft {
  text: string = '';
  start: string = '';
  end: string = '';
  actor: string = '';
  style: string = '';
  comment: boolean = false;

  constructor(line: NativeLine = blankLine()) {
    this.text = line.text;
    this.start = stamp(line.start);
    this.end = stamp(line.end);
    this.actor = line.actor;
    this.style = line.style;
    this.comment = line.comment;
  }

  toLine(original: NativeLine): NativeLine {
    const line = duplicateLine(original);
    line.start = milliseconds(this.start);
    line.end = milliseconds(this.end);
    if (line.start < 0 || line.end < 0) { throw new Error('时间格式应为 0:00:00.00，或直接输入秒数'); }
    if (line.end <= line.start && (line.start !== original.start || line.end !== original.end)) {
      throw new Error('结束时间必须晚于开始时间');
    }
    if (/[,\r\n]/.test(this.actor) || /[,\r\n]/.test(this.style)) { throw new Error('角色和样式不能含英文逗号或换行'); }
    line.text = this.text.replace(/\r\n|\n|\r/g, '\\N');
    line.actor = this.actor;
    line.style = this.style;
    line.comment = this.comment;
    return line;
  }
}

interface RecoveryRecord {
  version: number;
  name: string;
  source: string;
  script: string;
  row: number;
  draft: LineDraft;
}

export interface RecoveryState {
  row: number;
  draft: LineDraft;
}

export class EditSession {
  name: string = '未命名.ass';
  source: string = '';
  target: string = '';
  restored: boolean = false;
  private store: DocumentStore;
  core: AegisubCore;

  constructor(store: DocumentStore, core: AegisubCore) {
    this.store = store;
    this.core = core;
  }

  dirty(): boolean {
    return this.restored || this.core.isDirty();
  }

  reset(): void {
    this.core.newScript();
    this.name = '未命名.ass';
    this.source = '';
    this.target = '';
    this.restored = false;
  }

  importFile(input: ImportedScript): void {
    // The picker URI is an immutable source identity, never a save destination.
    // For SRT, DocumentStore already converted the file into a cached ASS script,
    // so the core only ever parses ASS here and the original SRT stays untouched.
    this.core.openFile(input.path);
    this.name = input.name;
    this.source = input.uri;
    this.target = '';
    this.restored = false;
  }

  async save(asNew: boolean): Promise<boolean> {
    const data = this.core.serialize('work.ass');
    if (!data.includes('[Script Info]')) { throw new Error('序列化失败，没有写入文件'); }
    const revision = this.core.revision();
    let target = this.target;
    if (!target || asNew) {
      const suffix = this.source && !target ? '-编辑版.ass' : (asNew ? '-副本.ass' : '.ass');
      const name = this.name.replace(/\.(ass|ssa|srt)$/i, '') + suffix;
      target = await this.store.saveAs(data, name, this.source);
      if (!target) { return false; }
    } else {
      if (target === this.source) { throw new Error('不能覆盖导入的原稿，请另存为'); }
      await this.store.writeExisting(target, data);
    }
    if (revision !== this.core.revision()) { throw new Error('写入期间稿件已变化，请重新保存'); }
    this.target = target;
    let slash = target.lastIndexOf('/');
    if (slash < 0) { slash = target.lastIndexOf('\\'); }
    const basename = target.substring(slash + 1);
    try { this.name = decodeURIComponent(basename); } catch { this.name = basename; }
    this.core.markPersisted();
    this.restored = false;
    return true;
  }

  async export(): Promise<boolean> {
    const base = this.name.replace(/\.(ass|ssa|srt)$/i, '');
    // Importing sample.srt must not make the default export picker point back at sample.srt.
    const name = /\.srt$/i.test(this.name) ? base + '-导出.srt' : base + '.srt';
    return (await this.store.saveAs(exportSrt(this.core.lines()), name, this.source)).length > 0;
  }

  checkpoint(row: number, draft: LineDraft): void {
    const ass = this.core.serialize('recovery.ass');
    if (!ass.includes('[Script Info]')) { throw new Error('无法创建恢复副本'); }
    const state: RecoveryRecord = { version: 1, name: this.name, source: this.source, script: ass, row: row, draft: draft };
    this.store.saveRecovery(JSON.stringify(state));
  }

  restore(data: string): RecoveryState {
    const state = JSON.parse(data) as RecoveryRecord;
    if (state.version !== 1 || typeof state.script !== 'string' || typeof state.source !== 'string' ||
      typeof state.name !== 'string' || !Number.isInteger(state.row) || !state.draft ||
      typeof state.draft.text !== 'string' || typeof state.draft.actor !== 'string' || typeof state.draft.comment !== 'boolean' ||
      typeof state.draft.style !== 'string' || typeof state.draft.start !== 'string' || typeof state.draft.end !== 'string') {
      throw new Error('恢复记录不完整，已保留原记录');
    }
    const draft = new LineDraft();
    draft.text = state.draft.text;
    draft.actor = state.draft.actor;
    draft.comment = state.draft.comment;
    draft.style = state.draft.style;
    draft.start = state.draft.start;
    draft.end = state.draft.end;
    this.core.openText(state.script, 'recovery.ass');
    this.name = state.name;
    this.source = state.source;
    this.target = '';
    this.restored = true;
    return { row: state.row, draft: draft };
  }
}
