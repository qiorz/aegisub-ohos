// ASS stores relative durations in centiseconds. All edits produce new arrays so snapshots
// can be used for local undo; only the final serialised text reaches the document.
export class KaraokeGlyph {
  raw: string;
  label: string;

  constructor(raw: string, label: string) {
    this.raw = raw;
    this.label = label;
  }
}

export class KaraokeBeat {
  glyphs: KaraokeGlyph[];
  cs: number;
  tag: string;
  absolute: boolean;
  label: string;
  raw: string;

  constructor(glyphs: KaraokeGlyph[], cs: number, tag: string, absolute: boolean = false) {
    this.glyphs = glyphs;
    this.cs = cs;
    this.tag = tag;
    this.absolute = absolute;
    this.label = glyphs.map((g: KaraokeGlyph) => g.label).join('');
    this.raw = glyphs.map((g: KaraokeGlyph) => g.raw).join('');
  }

  timed(cs: number): KaraokeBeat {
    return new KaraokeBeat(this.glyphs, cs, this.tag, this.absolute);
  }
}

function unicodeMarks(): RegExp {
  try { return new RegExp('\\p{M}', 'u'); }
  catch {
    // Keep common diacritics and variation selectors intact on older JS engines.
    return /[\u0300-\u036F\u1AB0-\u1AFF\u1DC0-\u1DFF\u20D0-\u20FF\u3099\u309A\uFE00-\uFE0F\uFE20-\uFE2F]/;
  }
}

const mark = unicodeMarks();

function regional(cp: number): boolean {
  return cp >= 0x1F1E6 && cp <= 0x1F1FF;
}

// Consume a scalar plus combining marks, selectors, skin tones, flags and joined emoji.
function glyphEnd(text: string, start: number): number {
  const first = text.codePointAt(start) || 0;
  let i = start + (first > 0xFFFF ? 2 : 1);
  let joined = false;
  while (i < text.length) {
    const cp = text.codePointAt(i) || 0;
    if (cp === 123 || cp === 92) { break; }
    if (!joined && cp !== 0x200D && !(cp >= 0x1F3FB && cp <= 0x1F3FF) &&
      !(cp >= 0xE0100 && cp <= 0xE01EF) &&
      !(cp >= 0xE0020 && cp <= 0xE007F) && !(i === start + 2 && regional(first) && regional(cp)) &&
      !mark.test(String.fromCodePoint(cp))) { break; }
    joined = cp === 0x200D;
    i += cp > 0xFFFF ? 2 : 1;
  }
  return i;
}

// Override blocks, drawing commands, and line breaks travel with their neighbouring glyph.
// Split mixed blocks only at top-level timing tags, never inside \t(...) or \clip(...).
class KaraokeReader {
  beats: KaraokeBeat[] = [];
  private glyphs: KaraokeGlyph[] = [];
  private pending: string = '';
  private drawing: boolean = false;
  private tag: string = '';
  private duration: number = 0;
  private elapsed: number = 0;
  private absolute: boolean = false;

  private finish(last: boolean): void {
    if (last && this.pending) {
      if (this.glyphs.length) {
        this.glyphs[this.glyphs.length - 1].raw += this.pending;
      } else if (!this.tag && this.beats.length) {
        throw new Error('末尾的绝对时间缺少对应音节');
      } else {
        this.glyphs.push(new KaraokeGlyph(this.pending, ''));
      }
      this.pending = '';
    }
    if (!this.glyphs.length && !this.tag) { return; }
    this.beats.push(new KaraokeBeat(this.glyphs, this.duration, this.tag, this.absolute));
    this.elapsed += this.duration;
    this.glyphs = [];
    this.absolute = false;
    this.tag = '';
    this.duration = 0;
  }

  private timing(name: string, value: number): void {
    if (!Number.isInteger(value) || value < 0 || value > 3599999) { throw new Error('逐字时间超出 ASS 范围'); }
    if (name === 'kt' && this.absolute && !this.tag && this.glyphs.length) {
      this.endAbsolute(value);
    }
    this.finish(false);
    if (name === 'kt') {
      if (this.absolute || value < this.elapsed) { throw new Error('绝对起点重复或重叠，请先在原文中修正'); }
      if (value > this.elapsed) {
        this.beats.push(new KaraokeBeat([], value - this.elapsed, 'k'));
        this.elapsed = value;
      }
      this.absolute = true;
    } else {
      this.tag = name;
      this.duration = value;
    }
  }

  private block(body: string): void {
    let depth = 0;
    let begin = 0;
    for (let i = 0; i < body.length; i++) {
      const ch = body.charAt(i);
      if (ch === '(') { depth++; }
      if (ch === ')' && depth > 0) { depth--; }
      if (depth !== 0 || ch !== '\\') { continue; }
      const next = body.indexOf('\\', i + 1);
      const token = body.substring(i + 1, next < 0 ? body.length : next);
      const draw = /^p\s*(\d+)/.exec(token);
      if (draw) { this.drawing = Number(draw[1]) !== 0; }
      if (/^r/.test(token)) { this.drawing = false; }
      const found = /^(kt|kf|ko|k|K)\s*([+-]?\d+)/.exec(token);
      if (!found) {
        if (/^(kt|kf|ko|k|K)(?![A-Za-z])/.test(token)) { throw new Error('逐字标签缺少有效时长'); }
        continue;
      }
      if (i > begin) { this.pending += '{' + body.substring(begin, i) + '}'; }
      this.timing(found[1], Number(found[2]));
      begin = i + 1 + found[0].length;
      i = begin - 1;
    }
    if (!body || begin < body.length) { this.pending += '{' + body.substring(begin) + '}'; }
  }

  private endAbsolute(end: number): void {
    if (end < this.elapsed) { throw new Error('绝对起点重叠或超过行尾，请先修正'); }
    this.tag = 'k';
    this.duration = end - this.elapsed;
  }

  read(text: string, total: number): void {
    let i = 0;
    while (i < text.length) {
      const ch = text.charAt(i);
      if (ch === '{') {
        const close = text.indexOf('}', i + 1);
        if (close < 0) { throw new Error('存在未闭合的 ASS 标签，请先修正'); }
        this.block(text.substring(i + 1, close));
        i = close + 1;
        continue;
      }
      const escape = ch === '\\' ? text.charAt(i + 1) : '';
      let end = glyphEnd(text, i);
      let label = text.substring(i, end);
      if (escape && 'Nnh{}'.indexOf(escape) >= 0) {
        end = i + 2;
        label = escape === 'h' ? ' ' : escape;
      } else if (escape === '\u200B' && i + 2 < text.length) {
        end = glyphEnd(text, i + 2);
        label = '\\' + text.substring(i + 2, end);
      }
      this.pending += text.substring(i, end);
      if (!this.drawing && escape !== 'N' && escape !== 'n') {
        this.glyphs.push(new KaraokeGlyph(this.pending, label));
        this.pending = '';
      }
      i = end;
    }
    if (this.absolute && !this.tag) { this.endAbsolute(total); }
    this.finish(true);
  }
}

export function karaokeParse(text: string, total: number): KaraokeBeat[] {
  if (!Number.isInteger(total) || total < 1) { throw new Error('请先设置有效的字幕起止时间'); }
  const parser = new KaraokeReader();
  parser.read(text, total);
  const beats = parser.beats;
  if (!beats.some((beat: KaraokeBeat) => beat.label.trim().length > 0)) {
    throw new Error('该行没有可分配时间的歌词');
  }
  if (beats.length !== 1 || beats[0].tag) { return beats; }
  return karaokeExpand([new KaraokeBeat(beats[0].glyphs, total, 'kf')]);
}

export function karaokeBounds(beats: KaraokeBeat[]): number[] {
  const times: number[] = [0];
  for (let i = 0; i < beats.length; i++) { times.push(times[i] + beats[i].cs); }
  return times;
}

export function karaokeWrite(beats: KaraokeBeat[]): string {
  let raw = '';
  let elapsed = 0;
  for (let i = 0; i < beats.length; i++) {
    const beat = beats[i];
    if (beat.tag || beat.cs || i !== 0) {
      const absolute = beat.absolute ? `\\kt${elapsed}` : '';
      raw += `{${absolute}\\${beat.tag || 'k'}${beat.cs}}`;
    }
    raw += beat.raw;
    elapsed += beat.cs;
  }
  return raw;
}

// A moved boundary changes only its two neighbours. The last edge can leave a tail.
export function karaokeMove(beats: KaraokeBeat[], edge: number, at: number, total: number): KaraokeBeat[] {
  if (edge < 1 || edge > beats.length || !Number.isFinite(at)) { return beats; }
  const times = karaokeBounds(beats);
  const min = times[edge - 1] + 1;
  const max = edge === beats.length ? total : times[edge + 1] - 1;
  if (max < min) { return beats; }
  const value = Math.min(max, Math.max(min, Math.round(at)));
  if (times[edge] === value) { return beats; }
  const result = beats.slice();
  result[edge - 1] = beats[edge - 1].timed(value - times[edge - 1]);
  if (edge < beats.length) { result[edge] = beats[edge].timed(times[edge + 1] - value); }
  return result;
}

export function karaokeSplit(beats: KaraokeBeat[], index: number, cut: number): KaraokeBeat[] {
  const beat = beats[index];
  if (!beat || cut < 1 || cut >= beat.glyphs.length || !Number.isInteger(cut) || beat.cs < 2) { return beats; }
  const left = Math.max(1, Math.min(beat.cs - 1, Math.round(beat.cs * cut / beat.glyphs.length)));
  const result = beats.slice();
  result.splice(index, 1, new KaraokeBeat(beat.glyphs.slice(0, cut), left, beat.tag, beat.absolute),
    new KaraokeBeat(beat.glyphs.slice(cut), beat.cs - left, beat.tag));
  return result;
}

export function karaokeMerge(beats: KaraokeBeat[], index: number): KaraokeBeat[] {
  const a = beats[index];
  const b = beats[index + 1];
  if (!a || !b) { return beats; }
  const result = beats.slice();
  result.splice(index, 2, new KaraokeBeat(a.glyphs.concat(b.glyphs), a.cs + b.cs, a.tag || b.tag, a.absolute));
  return result;
}

export function karaokeMode(beats: KaraokeBeat[], index: number, mode: string): KaraokeBeat[] {
  if (['k', 'kf', 'K', 'ko'].indexOf(mode) < 0) { return beats; }
  return beats.map((b: KaraokeBeat, i: number) => index < 0 || i === index ?
    new KaraokeBeat(b.glyphs, b.cs, mode, b.absolute) : b);
}

// Round cumulative edges, not individual durations. Keep zero-time prefixes in proportional mode.
export function karaokeFit(beats: KaraokeBeat[], total: number, equal: boolean): KaraokeBeat[] {
  const sum = karaokeBounds(beats)[beats.length];
  const even = equal || sum === 0;
  const count = even ? beats.length : beats.filter((b: KaraokeBeat) => b.cs > 0).length;
  if (total < count) { throw new Error('行时长不足，每段至少需 10 ms；请先合并或延长本行'); }
  let remaining = count;
  let weight = 0;
  let prev = 0;
  const result: KaraokeBeat[] = [];
  for (let i = 0; i < beats.length; i++) {
    const b = beats[i];
    if (!even && !b.cs) { result.push(b); continue; }
    weight += even ? 1 : b.cs;
    remaining--;
    const next = Math.min(total - remaining, Math.max(prev + 1, Math.round(total * weight / (even ? count : sum))));
    result.push(b.timed(next - prev));
    prev = next;
  }
  return result;
}

export function karaokeHit(bounds: number[], cs: number): number {
  for (let i = 1; i < bounds.length; i++) {
    if (cs < bounds[i]) { return i - 1; }
  }
  return bounds.length - 2;
}

// Keep the outer boundaries of tagged words while adding per-glyph divisions.
export function karaokeExpand(beats: KaraokeBeat[]): KaraokeBeat[] {
  const result: KaraokeBeat[] = [];
  for (let i = 0; i < beats.length; i++) {
    const b = beats[i];
    const count = Math.min(b.glyphs.length, b.cs);
    if (count < 2) { result.push(b); continue; }
    for (let j = 0; j < count; j++) {
      const from = Math.round(b.glyphs.length * j / count);
      const to = Math.round(b.glyphs.length * (j + 1) / count);
      result.push(new KaraokeBeat(b.glyphs.slice(from, to),
        Math.round(b.cs * (j + 1) / count) - Math.round(b.cs * j / count), b.tag, j === 0 && b.absolute));
    }
  }
  return result;
}
