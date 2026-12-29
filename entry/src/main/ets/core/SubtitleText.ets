import { NativeLine } from './NativeTypes';

export const LAST_ASS_MS: number = 35999990;

export function stamp(ms: number): string {
  const cs = Math.max(0, Math.round(ms / 10));
  return `${Math.floor(cs / 360000)}:${two(Math.floor(cs / 6000) % 60)}:${two(Math.floor(cs / 100) % 60)}.${two(cs % 100)}`;
}

function two(value: number): string {
  return value.toString().padStart(2, '0');
}

// Accept the ASS display format and a convenient seconds-only form. Never clamp an invalid edit.
export function milliseconds(value: string): number {
  const found = /^(?:(?:(\d+):)?([0-5]?\d):)?(\d+)(?:[.,](\d{1,3}))?$/.exec(value.trim());
  if (!found || (found[2] !== undefined && Number(found[3]) >= 60)) {
    return -1;
  }
  const whole = (Number(found[1] || '0') * 60 + Number(found[2] || '0')) * 60 + Number(found[3]);
  const ms = 10 * Math.round((whole * 1000 + Number((found[4] || '').padEnd(3, '0'))) / 10);
  return ms <= LAST_ASS_MS ? ms : -1;
}

export function blankLine(): NativeLine {
  return { id: -1, start: 0, end: 2000, text: '', comment: false, layer: 0, actor: '', style: 'Default',
    effect: '', marginL: 0, marginR: 0, marginV: 0 };
}

export function duplicateLine(line: NativeLine): NativeLine {
  return { id: line.id, start: line.start, end: line.end, text: line.text, comment: line.comment, layer: line.layer,
    actor: line.actor, style: line.style, effect: line.effect, marginL: line.marginL, marginR: line.marginR,
    marginV: line.marginV };
}

export function plainDialogue(text: string): string {
  let result = '';
  let drawing = false;
  let i = 0;
  while (i < text.length) {
    const ch = text.charAt(i);
    if (ch === '{') {
      const close = text.indexOf('}', i + 1);
      if (close < 0) {
        // An unmatched brace is ordinary text, as it was before escaped braces were supported.
        if (!drawing) { result += '{'; }
        i++;
        continue;
      }
      const switches = text.substring(i + 1, close).match(/\\p\d+/g);
      if (switches !== null) {
        drawing = Number(switches[switches.length - 1].substring(2)) !== 0;
      }
      i = close + 1;
      continue;
    }
    if (ch === '\\') {
      const next = i + 1 < text.length ? text.charAt(i + 1) : '';
      if (next === '{') {
        if (!drawing) { result += '{'; }
        i += 2;
        continue;
      }
      if (next === '}') {
        if (!drawing) { result += '}'; }
        i += 2;
        continue;
      }
      if (next === 'N' || next === 'n') {
        if (!drawing) { result += '\n'; }
        i += 2;
        continue;
      }
      if (next === 'h') {
        if (!drawing) { result += ' '; }
        i += 2;
        continue;
      }
      if (next === '\u200B' && i + 2 < text.length) {
        const after = text.charAt(i + 2);
        if (after === 'N' || after === 'n' || after === 'h') {
          if (!drawing) { result += '\\' + after; }
          i += 3;
          continue;
        }
      }
      if (!drawing) { result += '\\'; }
      i++;
      continue;
    }
    if (!drawing) { result += ch; }
    i++;
  }
  return result.replace(/\r/g, '').replace(/\n{2,}/g, '\n').trim();
}

function srtTime(ms: number): string {
  return stamp(ms).padStart(11, '0').replace('.', ',') + '0';
}

export function exportSrt(lines: NativeLine[]): string {
  const blocks: string[] = [];
  const sorted = lines.filter((line: NativeLine) => !line.comment).sort((a: NativeLine, b: NativeLine) => a.start - b.start);
  for (const line of sorted) {
    const text = plainDialogue(line.text);
    if (!text) { continue; }
    if (line.end <= line.start) { throw new Error('有对白结束时间不晚于开始时间，请先修正'); }
    blocks.push(`${blocks.length + 1}\r\n${srtTime(line.start)} --> ${srtTime(line.end)}\r\n${text.replace(/\n/g, '\r\n')}\r\n`);
  }
  if (blocks.length === 0) { throw new Error('没有可导出的有效对白'); }
  return blocks.join('\r\n');
}

// Patch only the preview string. Editing text should neither clone the document nor pollute Undo.
export function previewLine(script: string, index: number, line: NativeLine): string {
  const events = script.indexOf('[Events]');
  if (events < 0 || index < 0) { return script; }
  const matcher = /^(?:Dialogue|Comment):[^\r\n]*/gm;
  matcher.lastIndex = events;
  for (let i = 0; i <= index; ++i) {
    const match = matcher.exec(script);
    if (match === null) { return script; }
    if (i === index) {
      const replacement = `${line.comment ? 'Comment' : 'Dialogue'}: ${line.layer},${stamp(line.start)},${stamp(line.end)},`
        + `${line.style},${line.actor},${line.marginL},${line.marginR},${line.marginV},${line.effect},${line.text}`;
      return script.substring(0, match.index) + replacement + script.substring(matcher.lastIndex);
    }
  }
  return script;
}
