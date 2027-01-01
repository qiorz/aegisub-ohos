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
    if (!Number.isSafeInteger(line.start) || !Number.isSafeInteger(line.end) || line.start < 0 || line.end < 0) {
      throw new Error('时间格式应为 0:00:00.00，或直接输入秒数');
    }
    if (line.end <= line.start) {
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
  checksum?: number;
  name: string;
  source: string;
  script: string;
  row: number;
  draft: LineDraft;
}

const BAD_RECOVERY: string = '恢复记录不完整或已损坏，已保留原记录';

function serializedAss(value: string): boolean {
  return /^\uFEFF?\[Script Info\]\r?\n/.test(value) && /^\[Events\]\r?$/m.test(value) && !value.includes('\u0000');
}

function validRow(row: number, count: number): boolean {
  return Number.isSafeInteger(row) && (count === 0 ? row === -1 : row >= 0 && row < count);
}

// This is an accidental-corruption check, not an authentication mechanism.
// Hash each field separately to avoid a second full-size JSON serialization.
function recordCheck(state: RecoveryRecord): number {
  const draft = state.draft;
  const fields: string[] = [state.name, state.source, state.row.toString(), state.script, draft.text, draft.start,
    draft.end, draft.actor, draft.style, draft.comment ? '1' : '0'];
  let value = 2166136261;
  for (const field of fields) {
    value = Math.imul(value ^ field.length, 16777619);
    for (let i = 0; i < field.length; i++) {
      value = Math.imul(value ^ field.charCodeAt(i), 16777619);
    }
  }
  return value >>> 0;
}

function validateRecord(state: RecoveryRecord, creating: boolean): void {
  if (!state || (state.version !== 1 && state.version !== 2) || typeof state.script !== 'string' ||
    typeof state.source !== 'string' || typeof state.name !== 'string' || !state.name.trim() ||
    /[\u0000\r\n]/.test(state.source) || /[\u0000\r\n/\\]/.test(state.name) ||
    !Number.isSafeInteger(state.row) || !state.draft || typeof state.draft.text !== 'string' ||
    typeof state.draft.actor !== 'string' || typeof state.draft.comment !== 'boolean' ||
    typeof state.draft.style !== 'string' || typeof state.draft.start !== 'string' || typeof state.draft.end !== 'string' ||
    state.draft.text.includes('\u0000') || /[\u0000\r\n]/.test(state.draft.actor + state.draft.style) ||
    /[\u0000\r\n]/.test(state.draft.start + state.draft.end) || !serializedAss(state.script) ||
    (!creating && state.version === 2 && state.checksum !== recordCheck(state))) {
    throw new Error(BAD_RECOVERY);
  }
  // Validate canonical serialized events, not the still-editable draft: a
  // background interrupt may happen halfway through typing a timestamp.
  const script = state.script;
  const event = /^(?:Dialogue|Comment): [+-]?\d+,\d:[0-5]\d:[0-5]\d\.\d\d,\d:[0-5]\d:[0-5]\d\.\d\d,(?:[^,\r\n]*,){6}/;
  const header = '\n[Events]';
  let start = script.indexOf(header) + header.length;
  let count = 0;
  while (start < script.length) {
    const stop = script.indexOf('\n', start);
    const line = script.slice(start, stop < 0 ? script.length : stop);
    if (line.startsWith('[Aegisub Extradata]')) { break; }
    if (line.trim() && !line.startsWith('Format:')) {
      if (!event.test(line)) { throw new Error(BAD_RECOVERY); }
      count++;
    }
    if (stop < 0) { break; }
    start = stop + 1;
  }
  if (!validRow(state.row, count)) { throw new Error(BAD_RECOVERY); }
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
  private persisted: string | undefined = undefined;
  private saving: boolean = false;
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
    this.persisted = undefined;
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
    this.persisted = undefined;
    this.name = input.name;
    this.source = input.uri;
    this.target = '';
    this.restored = false;
  }

  async save(asNew: boolean): Promise<boolean> {
    if (this.saving) { throw new Error('正在保存，请稍后重试'); }
    this.saving = true;
    try {
      return await this.saveSnapshot(asNew);
    } finally {
      this.saving = false;
    }
  }

  private async saveSnapshot(asNew: boolean): Promise<boolean> {
    const data = this.core.serialize('work.ass');
    if (!serializedAss(data)) { throw new Error('序列化失败，没有写入文件'); }
    const revision = this.core.revision();
    let target = this.target;
    if (!target || asNew) {
      const suffix = this.source && !target ? '-编辑版.ass' : (asNew ? '-副本.ass' : '.ass');
      const name = this.name.replace(/\.(ass|ssa|srt)$/i, '') + suffix;
      target = await this.store.saveAs(data, name, this.source);
      if (!target) { return false; }
    } else {
      if (target === this.source) { throw new Error('不能覆盖导入的原稿，请另存为'); }
      await this.store.writeExisting(target, data, this.persisted);
      // Undo may have returned to the old saved revision during I/O. The
      // verified bytes changed nonetheless: keep the retry baseline in sync
      // without marking the current editor contents as saved.
      if (target === this.target && revision !== this.core.revision()) {
        this.persisted = data;
        this.restored = true;
      }
    }
    if (revision !== this.core.revision()) { throw new Error('写入期间稿件已变化，请重新保存'); }
    this.persisted = data;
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
    if (!validRow(row, this.core.lineCount())) { throw new Error('无法创建恢复副本，当前行无效'); }
    const state: RecoveryRecord = { version: 2, name: this.name, source: this.source, script: ass, row: row, draft: draft };
    validateRecord(state, true);
    state.checksum = recordCheck(state);
    this.store.saveRecovery(JSON.stringify(state));
  }

  restore(data: string): RecoveryState {
    let state: RecoveryRecord;
    try {
      state = JSON.parse(data) as RecoveryRecord;
      validateRecord(state, false);
    } catch {
      throw new Error(BAD_RECOVERY);
    }
    const draft = new LineDraft();
    draft.text = state.draft.text;
    draft.actor = state.draft.actor;
    draft.comment = state.draft.comment;
    draft.style = state.draft.style;
    draft.start = state.draft.start;
    draft.end = state.draft.end;
    this.core.openText(state.script, 'recovery.ass');
    this.persisted = undefined;
    this.name = state.name;
    this.source = state.source;
    this.target = '';
    this.restored = true;
    return { row: state.row, draft: draft };
  }
}
