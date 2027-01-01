import { firstKey } from './MediaAnalysis';
import { LAST_ASS_MS } from './SubtitleText';

export interface TimingRow {
  id: number;
  start: number;
  end: number;
  selected: boolean;
}

export enum DragPart { None, Start, End, Move }

export interface DragInput {
  start: number;
  end: number;
  duration: number;
  part: DragPart;
  delta: number;
  tolerance: number;
  laneId: number;
  rows: TimingRow[];
  multi: boolean;
  neighbors: boolean;
  cursor: number; // -1 disables playhead snapping
  keys: Int32Array;
}

export interface DragPreview {
  start: number;
  end: number;
  delta: number;
  source: string;
  conflict: boolean;
}

// Keep a centre target even when both grips overlap at low zoom.
export function dragPart(x: number, a: number, b: number, width: number, touch: boolean, multi: boolean): DragPart {
  if (b <= a || b < 0 || a > width) { return DragPart.None; }
  if (!multi) {
    const radius = touch ? 18 : 9;
    const inset = Math.min(radius, (b - a) / 3);
    if (a >= 0 && x >= a - radius && x <= a + inset) { return DragPart.Start; }
    if (b <= width && x >= b - inset && x <= b + radius) { return DragPart.End; }
  }
  return x >= a && x <= b ? DragPart.Move : DragPart.None;
}

export function rowShift(row: TimingRow, multi: boolean, delta: number): number {
  return multi && row.selected ? delta : 0;
}

export function overlaps(start: number, end: number, row: TimingRow, shift: number): boolean {
  return row.end > row.start && row.start + shift < end && row.end + shift > start;
}

// Search in delta space: either edge may snap during a move, never stretch the line.
export function previewDrag(input: DragInput): DragPreview | undefined {
  const a = input.start;
  const b = input.end;
  const part = input.part;
  const limit = input.duration > 0 ? Math.min(input.duration, LAST_ASS_MS) : LAST_ASS_MS;
  if (!Number.isFinite(input.delta) || !Number.isInteger(a) || !Number.isInteger(b) ||
    a < 0 || b - a < 10 || b > LAST_ASS_MS || part === DragPart.None ||
    (input.multi && part !== DragPart.Move)) { return undefined; }
  let low = part === DragPart.End ? a + 10 - b : -a;
  let high = part === DragPart.Start ? b - 10 - a : limit - b;
  if (part === DragPart.Start && b > limit) { return undefined; }
  if (input.multi) {
    for (const row of input.rows) {
      if (row.selected) {
        low = Math.max(low, -row.start);
        high = Math.min(high, limit - row.end);
      }
    }
  }
  low = Math.ceil(low / 10) * 10;
  high = Math.floor(high / 10) * 10;
  if (low > high) { return undefined; }
  const raw = Math.max(low, Math.min(high, input.delta));
  let delta = Math.round(raw / 10) * 10;
  let source = '';
  let best = Number.POSITIVE_INFINITY;
  const consider = (edge: number, target: number, name: string): void => {
    const distance = Math.abs(target - edge - raw);
    const adjustment = Math.round((target - edge) / 10) * 10;
    if (target >= 0 && target <= limit && adjustment >= low && adjustment <= high &&
      distance <= input.tolerance && distance < best) {
      best = distance;
      delta = adjustment;
      source = name;
    }
  };
  const edges: number[] = [];
  if (part !== DragPart.End) { edges.push(a); }
  if (part !== DragPart.Start) { edges.push(b); }
  for (const edge of edges) {
    // Returning to the press point is a no-op even near an active snap target.
    if (raw === 0) { break; }
    if (input.neighbors) {
      for (const row of input.rows) {
        if (row.id === input.laneId || (input.multi && row.selected)) { continue; }
        consider(edge, row.start, `第${row.id + 1}行入点`);
        consider(edge, row.end, `第${row.id + 1}行出点`);
      }
    }
    consider(edge, input.cursor, '播放头');
    const i = firstKey(input.keys, edge + raw);
    if (i > 0) { consider(edge, input.keys[i - 1], '关键帧'); }
    if (i < input.keys.length) { consider(edge, input.keys[i], '关键帧'); }
  }
  const start = part === DragPart.End ? a : a + delta;
  const end = part === DragPart.Start ? b : b + delta;
  const conflict = input.rows.some((row: TimingRow) => row.id !== input.laneId &&
    overlaps(start, end, row, rowShift(row, input.multi, delta)));
  return { start: start, end: end, delta: delta, source: source, conflict: conflict };
}
