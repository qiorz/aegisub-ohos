import { decodeSrtBytes, parseSrt, SrtCue } from './SrtImport';
import { plainDialogue } from './SubtitleText';

export interface CompareCue {
  time: string;
  label: string;
  text: string;
}

export interface CompareDocument {
  name: string;
  cues: CompareCue[];
}

function clock(ms: number): string {
  const minutes = String(Math.floor(ms / 60000) % 60).padStart(2, '0');
  const seconds = String(Math.floor(ms / 1000) % 60).padStart(2, '0');
  return `${Math.floor(ms / 3600000)}:${minutes}:${seconds}.${String(ms % 1000).padStart(3, '0')}`;
}

function assEvents(source: string): CompareCue[] {
  let fields = ['layer', 'start', 'end', 'style', 'name', 'marginl', 'marginr', 'marginv', 'effect', 'text'];
  const cues: CompareCue[] = [];
  let events = false;
  for (const line of source.split(/\r\n?|\n/)) {
    if (line.trim().startsWith('[')) {
      events = line.trim().toLowerCase() === '[events]';
      continue;
    }
    if (!events) { continue; }
    const colon = line.indexOf(':');
    if (colon < 0) { continue; }
    const kind = line.substring(0, colon).trim().toLowerCase();
    if (kind === 'format') {
      fields = line.substring(colon + 1).toLowerCase().split(',').map((field: string) => field.trim());
      continue;
    }
    if (kind !== 'dialogue' && kind !== 'comment') { continue; }
    // SSA uses Marked instead of Layer. Only split before Text: commas in dialogue are literal.
    if (fields[fields.length - 1] !== 'text' || !fields.includes('start') || !fields.includes('end')) {
      throw new Error('无法识别对照字幕的事件格式');
    }
    const values: string[] = [];
    let pos = colon + 1;
    for (let i = 0; i < fields.length - 1; i++) {
      const comma = line.indexOf(',', pos);
      if (comma < 0) { throw new Error('对照字幕的事件字段不完整'); }
      values.push(line.substring(pos, comma).trim());
      pos = comma + 1;
    }
    const start = values[fields.indexOf('start')];
    const end = values[fields.indexOf('end')];
    const style = values[fields.indexOf('style')] || '';
    const actor = values[fields.indexOf('name')] || values[fields.indexOf('actor')] || '';
    const label = (kind === 'comment' ? '注释 · ' : '') + style + (actor ? ' · ' + actor : '');
    const raw = line.substring(pos);
    cues.push({ time: `${start} – ${end}`, label: label, text: plainDialogue(raw) || raw });
  }
  if (!cues.length) { throw new Error('没有找到可对照的 ASS/SSA 字幕事件'); }
  return cues;
}

export function parseCompare(name: string, bytes: Uint8Array): CompareDocument {
  if (!/\.(ass|ssa|srt)$/i.test(name)) { throw new Error('请选择 ASS、SSA 或 SRT 字幕'); }
  const source = decodeSrtBytes(bytes).text;
  if (!/\.srt$/i.test(name)) { return { name: name, cues: assEvents(source) }; }
  const cues = parseSrt(source).map((cue: SrtCue): CompareCue => {
    return { time: `${clock(cue.start)} – ${clock(cue.end)}`, label: '', text: cue.text };
  });
  return { name: name, cues: cues };
}

export function compareMatch(cues: CompareCue[], query: string, current: number, step: number): number {
  const needle = query.trim().toLowerCase();
  if (!needle) { return -1; }
  const from = current < 0 && step < 0 ? 0 : current;
  for (let n = 1; n <= cues.length; n++) {
    const index = (from + n * step + cues.length) % cues.length;
    const cue = cues[index];
    if (cue.text.toLowerCase().includes(needle) || cue.label.toLowerCase().includes(needle) ||
      cue.time.includes(needle)) { return index; }
  }
  return -1;
}
