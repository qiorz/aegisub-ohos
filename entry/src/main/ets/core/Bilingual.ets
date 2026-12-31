import { NativeLine } from './NativeTypes';
import { blankLine, duplicateLine, LAST_ASS_MS, plainDialogue } from './SubtitleText';

export interface BilingualMatch {
  byTime: boolean;
  offset: number; // ms added to translation time, or dialogue slots added to translation position
  tolerance: number;
}

export interface BilingualOutput {
  order: number; // 0 original first, 1 translation first, 2 translation only
  dropMissing: boolean;
  appendExtra: boolean;
}

export interface BilingualPair {
  source: number;
  target: number;
  original: string;
  translated: string;
}

export interface BilingualResult {
  rows: NativeLine[];
  index: number;
  dropped: number;
  added: number;
}

export function bilingualOptions(byTime: boolean, offset: string, tolerance: string): BilingualMatch {
  if (!/^[+-]?\d+$/.test(offset.trim()) || Math.abs(Number(offset)) > LAST_ASS_MS) {
    throw new Error('偏移应为带正负号或无符号的整数');
  }
  if (byTime && (!/^\d+$/.test(tolerance.trim()) || Number(tolerance) > LAST_ASS_MS)) {
    throw new Error('起点容差应为非负整数毫秒');
  }
  return { byTime: byTime, offset: Number(offset), tolerance: byTime ? Number(tolerance) : 0 };
}

function dialogueIndices(rows: NativeLine[]): number[] {
  const result: number[] = [];
  for (let i = 0; i < rows.length; ++i) {
    // Never append text into an ASS vector drawing, or turn a comment into dialogue.
    if (!rows[i].comment && !/\{[^}]*\\p[1-9]\d*/i.test(rows[i].text)) { result.push(i); }
  }
  return result;
}

function chronological(rows: NativeLine[], indices: number[]): number[] {
  return indices.slice().sort((a: number, b: number): number => rows[a].start - rows[b].start || a - b);
}

// Monotone one-to-one matching in start-time order. Skip a near miss when the next
// adjacent candidate is closer. Equal starts retain file order; never reorder the main draft.
function matchStarts(main: NativeLine[], other: NativeLine[], left: number[], right: number[],
  options: BilingualMatch): Map<number, number> {
  const source = chronological(main, left);
  const target = chronological(other, right);
  const result = new Map<number, number>();
  let i = 0;
  let j = 0;
  while (i < source.length && j < target.length) {
    const a = main[source[i]].start;
    const b = other[target[j]].start + options.offset;
    const distance = Math.abs(a - b);
    if (a < b && (distance > options.tolerance ||
      (i + 1 < source.length && Math.abs(main[source[i + 1]].start - b) < distance))) {
      i++;
    } else if (b < a && (distance > options.tolerance ||
      (j + 1 < target.length && Math.abs(other[target[j + 1]].start + options.offset - a) < distance))) {
      j++;
    } else {
      result.set(source[i++], target[j++]);
    }
  }
  return result;
}

function assField(text: string): string {
  if (text.includes('\u0000')) { throw new Error('字幕含有空字符，请移除后重试'); }
  return text.replace(/\r\n?|\n/g, '\\N');
}

// The translation editor holds plain text. A literal SRT brace or backslash must not
// become an override or line break on the second trip through ASS.
function translationField(text: string): string {
  return assField(text.replace(/\\([Nnh])/g, '\\\u200B$1').replace(/([{}])/g, '\\$1'));
}

export function bilingualText(original: string, translated: string, output: BilingualOutput): string | null {
  if (!translated.trim()) { return output.dropMissing ? null : assField(original); }
  const second = translationField(translated);
  if (output.order === 2 || !original.trim()) { return second; }
  const first = assField(original);
  return output.order === 1 ? second + '\\N' + first : first + '\\N' + second;
}

export class BilingualDraft {
  private main: NativeLine[];
  private other: NativeLine[] = [];
  private shift: number = 0;
  pairs: BilingualPair[] = [];
  extras: number[] = [];
  missing: number = 0;
  matched: number = 0;

  constructor(main: NativeLine[]) {
    this.main = main;
    this.align([], { byTime: false, offset: 0, tolerance: 0 });
  }

  align(other: NativeLine[], options: BilingualMatch): void {
    const left = dialogueIndices(this.main);
    const right = dialogueIndices(other);
    if (other.length && !right.length) { throw new Error('译稿中没有可匹配的对白'); }
    const matches = options.byTime ? matchStarts(this.main, other, left, right, options) : new Map<number, number>();
    const used = new Set<number>();
    const next: BilingualPair[] = [];
    let missing = 0;
    for (let i = 0; i < left.length; ++i) {
      const row = left[i];
      const target = (options.byTime ? matches.get(row) : right[i - options.offset]) ?? -1;
      const translated = target < 0 ? '' : plainDialogue(other[target].text);
      if (target >= 0) { used.add(target); }
      if (!translated) { missing++; }
      next.push({ source: row, target: target, original: this.pairs[i]?.original ?? this.main[row].text, translated: translated });
    }
    this.other = other;
    this.shift = options.byTime ? options.offset : 0;
    this.pairs = next;
    this.missing = missing;
    this.matched = used.size;
    this.extras = right.filter((index: number) => !used.has(index));
  }

  edit(index: number, original: string, translated: string): void {
    const pair = this.pairs[index];
    this.missing += Number(!translated.trim()) - Number(!pair.translated.trim());
    pair.original = original;
    pair.translated = translated;
  }

  nextMissing(current: number): number {
    for (let n = 1; n <= this.pairs.length; ++n) {
      const index = (current + n) % this.pairs.length;
      if (!this.pairs[index].translated.trim()) { return index; }
    }
    return -1;
  }

  extra(index: number): NativeLine {
    const source = this.other[this.extras[index]];
    const line = blankLine();
    line.start = source.start + this.shift;
    line.end = source.end + this.shift;
    line.text = translationField(plainDialogue(source.text));
    return line;
  }

  render(current: number, output: BilingualOutput): BilingualResult {
    const rows: NativeLine[] = [];
    let cursor = 0;
    let index = 0;
    let dropped = 0;
    for (let i = 0; i < this.main.length; ++i) {
      const row = duplicateLine(this.main[i]);
      if (cursor < this.pairs.length && this.pairs[cursor].source === i) {
        if (cursor === current) { index = rows.length; }
        const pair = this.pairs[cursor++];
        const text = bilingualText(pair.original, pair.translated, output);
        if (text === null) { dropped++; continue; }
        row.text = text;
      }
      rows.push(row);
    }
    let added = 0;
    if (output.appendExtra) {
      for (let i = 0; i < this.extras.length; i++) {
        const line = this.extra(i);
        if (!line.text.trim()) { continue; }
        if (line.start < 0 || line.end > LAST_ASS_MS || line.start >= line.end) {
          throw new Error(`译稿第 ${this.extras[i] + 1} 行偏移后时间无效，请调整偏移或忽略多余译文`);
        }
        rows.push(line);
        added++;
      }
    }
    if (!rows.length || (dropped === this.pairs.length && !added)) { throw new Error('没有可输出的对白，请先填写译文或保留未译原文'); }
    return { rows: rows, index: Math.min(index, rows.length - 1), dropped: dropped, added: added };
  }
}
