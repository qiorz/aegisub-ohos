import { checkedFrame } from '../components/DeckTasks';
import { AegisubCore, Index_lineEquals } from './AegisubCore';
import { NativeLine, NativeStyle } from './NativeTypes';
import { plainDialogue } from './SubtitleText';

// Prefer a visibly different CJK family, not another alias of the fallback.
export function comparisonFont(families: string[], styles: NativeStyle[]): string {
  const other = families.filter((f: string, i: number) => i > 0 &&
    !styles.some((s: NativeStyle) => s.font.toLowerCase() === f.toLowerCase()));
  return other.find((f: string) => /Kai|Fang|Serif CJK|Song|楷|宋/i.test(f)) ?? other[0] ?? '';
}

const WIDTH = 640;
const HEIGHT = 360;

// Only locally generated diagnostics may leave the probe. Parser errors can include source text.
class ProjectIssue extends Error {
  constructor(detail: string) {
    super(detail);
  }
}

function verify(core: AegisubCore, lines: NativeLine[], styles: NativeStyle[]): void {
  const actual = core.lines();
  const definitions = core.styles();
  if (actual.length !== lines.length || definitions.length !== styles.length) {
    throw new ProjectIssue(`counts=${actual.length}/${definitions.length} expected=${lines.length}/${styles.length}`);
  }
  for (let i = 0; i < lines.length; i++) {
    // A line id belongs to one native document, not to the ASS format.
    if (!Index_lineEquals(lines[i], actual[i])) {
      throw new ProjectIssue(`line=${i + 1}`);
    }
  }
  for (let i = 0; i < styles.length; i++) {
    // Both objects come from the same native style mapper, in the same field order.
    if (JSON.stringify(styles[i]) !== JSON.stringify(definitions[i])) {
      throw new ProjectIssue(`style=${i + 1}`);
    }
  }
}

class FrameStats {
  empty: number = 0;
  edge: number = 0;
  whiteGold: number = 0;
  overlap: number = 0;
  firstEmpty: number = -1;
  firstEdge: number = -1;
  firstOverlap: number = -1;

  observe(bytes: Uint8Array, ms: number): void {
    let covered = false;
    let edge = false;
    let white = 0;
    let gold = 0;
    let sharedRows = 0;
    // Empty layers may be represented by zero bytes. Ignore transparent padding.
    const stride = WIDTH * 4;
    for (let row = 0; row < bytes.length; row += stride) {
      let whiteLeft = stride;
      let whiteRight = -1;
      let goldLeft = stride;
      let goldRight = -1;
      for (let x = 0; x < stride; x += 4) {
        const i = row + x;
        const a = bytes[i + 3];
        if (a === 0) { continue; }
        covered = true;
        if (row === 0 || row === bytes.length - stride || x === 0 || x === stride - 4) { edge = true; }
        // Compare premultiplied channels against coverage, not against opaque RGB.
        if (a < 64) { continue; }
        const r = bytes[i];
        const g = bytes[i + 1];
        const b = bytes[i + 2];
        if (r >= a * 0.85 && g >= a * 0.85 && b >= a * 0.85) {
          white++;
          if (x < whiteLeft) { whiteLeft = x; }
          whiteRight = x;
        } else if (r >= a * 0.85 && g >= a * 0.6 && g <= r && b <= a * 0.35) {
          gold++;
          if (x < goldLeft) { goldLeft = x; }
          goldRight = x;
        }
      }
      // Intersecting horizontal ink spans on multiple scanlines suggest, but do not prove, collision.
      if (whiteLeft < goldRight && goldLeft < whiteRight) { sharedRows++; }
    }
    if (!covered && this.empty++ === 0) { this.firstEmpty = ms; }
    if (edge && this.edge++ === 0) { this.firstEdge = ms; }
    if (white >= 4 && gold >= 4) {
      this.whiteGold++;
      if (sharedRows >= 2 && this.overlap++ === 0) { this.firstOverlap = ms; }
    }
  }

  report(): string {
    return `empty=${this.empty} edge=${this.edge} whiteGold=${this.whiteGold} overlapSuspect=${this.overlap}` +
      ` firstEmptyMs=${this.firstEmpty} firstEdgeMs=${this.firstEdge} firstOverlapMs=${this.firstOverlap}`;
  }
}

async function frame(script: string, ms: number): Promise<Uint8Array> {
  const bytes = await checkedFrame(script, ms, WIDTH, HEIGHT);
  if (bytes.length !== 0 && bytes.length !== WIDTH * HEIGHT * 4) {
    throw new ProjectIssue(`rgbaBytes=${bytes.length}`);
  }
  return bytes;
}

function pixelDelta(before: Uint8Array, after: Uint8Array): number {
  if (before.length === 0 || after.length === 0) { return 0; }
  let changed = 0;
  let beforeInk = false;
  let afterInk = false;
  for (let i = 0; i < before.length; i += 4) {
    const a = before[i + 3];
    const b = after[i + 3];
    if (a !== 0) { beforeInk = true; }
    if (b !== 0) { afterInk = true; }
    if (a !== b || (a !== 0 && (before[i] !== after[i] || before[i + 1] !== after[i + 1] ||
      before[i + 2] !== after[i + 2]))) { changed++; }
  }
  return beforeInk && afterInk ? changed : 0;
}

/** Exercise only detached snapshots; never write a file or touch the editor history. */
export async function checkProject(script: string, font: string = ''): Promise<string> {
  const started = Date.now();
  let step = 'parse';
  try {
    const core = AegisubCore.isolated();
    core.openText(script);
    const lines = core.lines();
    const styles = core.styles();
    const baseline = core.serialize();
    step = 'original reopen';
    const reopened = AegisubCore.isolated();
    reopened.openText(baseline);
    verify(reopened, lines, styles);

    step = 'intervals';
    const names = new Map<string, number>();
    for (let i = 0; i < styles.length; i++) { names.set(styles[i].name, i); }
    const pairs = new Set<string>();
    const times: number[] = [];
    let visible = 0;
    let missingStyle = 0;
    let target = -1;
    let styleIndex = -1;
    let score = -1;
    let fontMs = -1;
    for (let i = 0; i < lines.length; i++) {
      const line = lines[i];
      const index = names.get(line.style);
      if (index === undefined) { missingStyle++; }
      const start = Math.max(0, line.start);
      if (line.comment || line.end <= start) { continue; }
      const ink = line.text.replace(/\{[^}]*\}/g, '').replace(/\\[Nnh]/g, '').trim();
      if (!ink.length) { continue; }
      visible++;
      if (target < 0) { target = i; }
      const key = `${start}:${line.end}`;
      const ms = Math.floor((start + line.end) / 2);
      if (!pairs.has(key)) {
        pairs.add(key);
        times.push(ms);
      }
      // Drawings count for coverage but do not exercise font selection. Prefer plain Chinese text.
      const text = plainDialogue(line.text);
      if (!font || !text || index === undefined || styles[index].font === font) { continue; }
      const rank = (/\\(?:fn|r)/.test(line.text) ? 0 : 2) + (/[\u3400-\u9fff]/.test(text) ? 1 : 0);
      if (rank > score) {
        target = i;
        styleIndex = index;
        fontMs = ms;
        score = rank;
      }
    }
    if (!times.length) { throw new ProjectIssue('no visible intervals'); }

    const expectedStyles = core.styles();
    const expectedLines = core.lines();
    let fontOnly = '';
    if (styleIndex >= 0) {
      step = `font style=${styleIndex + 1}`;
      expectedStyles[styleIndex].font = font;
      core.updateStyle(styleIndex, expectedStyles[styleIndex]);
      verify(core, lines, expectedStyles);
      fontOnly = core.serialize();
    }
    step = `text line=${target + 1}`;
    expectedLines[target].text += ' 验';
    core.setLineText(target, expectedLines[target].text);
    verify(core, expectedLines, expectedStyles);
    step = 'edited reopen';
    reopened.openText(core.serialize());
    verify(reopened, expectedLines, expectedStyles);
    step = 'undo text';
    if (!core.undo()) { throw new ProjectIssue('no history'); }
    verify(core, lines, expectedStyles);
    if (styleIndex >= 0) {
      step = 'undo font';
      if (!core.undo()) { throw new ProjectIssue('no history'); }
      verify(core, lines, styles);
    }
    if (core.modified || core.canUndo) { throw new ProjectIssue('history not restored'); }

    const stats = new FrameStats();
    let reference = new Uint8Array(0);
    for (let i = 0; i < times.length; i++) {
      const ms = times[i];
      step = `frame=${i + 1}/${times.length} ms=${ms}`;
      const pixels = await frame(baseline, ms);
      stats.observe(pixels, ms);
      if (ms === fontMs) { reference = pixels; }
    }
    const report = `lines=${lines.length} styles=${styles.length} missingStyle=${missingStyle} visible=${visible}` +
      ` intervals=${times.length} ${stats.report()} edit=ok undo=ok reopen=ok`;
    let delta = 'skipped';
    if (font) {
      step = `font pixels ms=${fontMs} ${report}`;
      if (styleIndex < 0) { throw new ProjectIssue('no distinct visible font target'); }
      const changed = pixelDelta(reference, await frame(fontOnly, fontMs));
      if (!changed) { throw new ProjectIssue('empty or identical font frames'); }
      delta = changed.toString();
    }
    return `${report} fontMs=${fontMs} fontPixels=${delta} elapsedMs=${Date.now() - started}`;
  } catch (error) {
    const detail = error instanceof ProjectIssue ? error.message : 'operation failed';
    throw new Error(`${step}: ${detail}`);
  }
}
