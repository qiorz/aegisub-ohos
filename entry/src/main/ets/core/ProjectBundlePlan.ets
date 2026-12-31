import { NativeLine, NativeStyle } from './NativeTypes';
import { ImportedFace } from '../components/DeckTasks';

export interface FontRequirement {
  family: string;
  slots: number[];
  source: string;
}

function keyOf(name: string): string {
  return name.trim().replace(/^@/, '').toLowerCase();
}

// Include all styles (even currently unused ones) so an editable project stays portable.
export function collectFonts(styles: NativeStyle[], rows: NativeLine[], copies: ImportedFace[], names: string[]): FontRequirement[] {
  const wanted = new Map<string, string>();
  const add = (name: string): void => {
    const key = keyOf(name);
    if (key && !wanted.has(key)) { wanted.set(key, name.trim().replace(/^@/, '')); }
  };
  styles.forEach((s: NativeStyle) => add(s.font));
  for (const row of rows) {
    if (!row.text.includes('\\fn')) { continue; }
    const blocks = row.text.match(/\{[^{}]*\}/g);
    if (!blocks) { continue; }
    for (const block of blocks) {
      const pattern = /\\fn([^\\})]*)/g;
      let match = pattern.exec(block);
      while (match !== null) { add(match[1]); match = pattern.exec(block); }
    }
  }
  const available = new Set<string>(names.map((name: string) => keyOf(name)));
  const result: FontRequirement[] = [];
  wanted.forEach((family: string, key: string) => {
    const slots = copies.filter((face: ImportedFace) => keyOf(face.name) === key && Number.isInteger(face.slot) &&
      face.slot >= 0 && face.slot < 16).map((face: ImportedFace) => face.slot);
    const source = slots.length ? '导入副本' : (available.has(key) ? '系统字体，不复制' : '未匹配本机字体');
    result.push({ family: family, slots: slots, source: source });
  });
  return result;
}

export function projectName(name: string): string {
  const base = name.replace(/\.(ass|ssa|srt)$/i, '').replace(/[\x00-\x1f\\/:*?"<>|]/g, '_').trim();
  return (base || '字幕') + '-幕刻工程.zip';
}

// Strip application-specific absolute media references from the portable copy, never the source.
export function portableAss(script: string, movie: string): string {
  if (!script.includes('[Script Info]')) { throw new Error('工程缺少有效的 ASS 文稿'); }
  let metadata = false;
  const lines: string[] = [];
  let linked = false;
  for (const line of script.split(/\r?\n/)) {
    if (/^\s*\[.+\]\s*$/.test(line)) {
      metadata = /^\s*\[(Script Info|Aegisub Project Garbage)\]\s*$/i.test(line);
      if (movie && !linked && /^\s*\[Aegisub Project Garbage\]\s*$/i.test(line)) {
        lines.push(line, 'Video File: ' + movie, 'Audio File: ' + movie);
        linked = true; continue;
      }
    }
    if (metadata && /^\s*(Video File|Audio File|Keyframes File|Timecodes File|Last Style Storage|Automation Scripts)\s*:/i.test(line)) { continue; }
    lines.push(line);
  }
  if (movie && !linked) { lines.push('', '[Aegisub Project Garbage]', 'Video File: ' + movie, 'Audio File: ' + movie); }
  return lines.join('\n');
}

export function fontSuffix(bytes: Uint8Array): string {
  if (bytes[0] === 0 && bytes[1] === 1 && bytes[2] === 0 && bytes[3] === 0) { return '.ttf'; }
  if (bytes[0] === 79 && bytes[1] === 84 && bytes[2] === 84 && bytes[3] === 79) { return '.otf'; }
  throw new Error('字体副本格式无效，请重新导入');
}
