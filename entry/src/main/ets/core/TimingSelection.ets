import { NativeLine } from './NativeTypes';
import { TimingRow } from './TimingDrag';
import { batchShiftTimes, MAX_ASS_TIME_MS } from './BatchEdit';

// Keep ArkUI properties bounded even for a whole-film selection. IDs are row indexes.
export function timelineWindow(rows: NativeLine[], current: number, selected: number[]): TimingRow[] {
  const items: TimingRow[] = [];
  if (current < 0 || current >= rows.length) { return items; }
  const first = Math.max(0, current - 32);
  const last = Math.min(rows.length, current + 33);
  // Selections are always sorted by the grid, including range selections.
  let at = 0;
  while (at < selected.length && selected[at] < first) { at++; }
  for (let id = first; id < last; id++) {
    const row = rows[id];
    const picked = selected[at] === id;
    if (picked) { at++; }
    items.push({ id: id, start: row.start, end: row.end, selected: picked });
  }
  return items;
}

// The lane only sees nearby rows. Check every selected row against the media,
// including off-screen rows, before publishing a single undo record.
export function moveSelection(rows: NativeLine[], current: number, selected: number[], start: number, end: number,
  duration: number): NativeLine[] {
  const origin = rows[current];
  if (!origin || !selected.includes(current) || end - start !== origin.end - origin.start) {
    throw new Error('多选时请拖动已选字幕的中段');
  }
  const delta = start - origin.start;
  if (!Number.isInteger(delta) || delta % 10 !== 0 || !Number.isFinite(duration)) {
    throw new Error('区间无效，未平移');
  }
  const max = duration > 0 ? Math.min(duration, MAX_ASS_TIME_MS) : MAX_ASS_TIME_MS;
  for (const index of selected) {
    const row = rows[index];
    if (!row || row.start + delta < 0 || row.end + delta > max || row.end <= row.start) {
      throw new Error(`第 ${index + 1} 行超出范围或时长无效，整组未移动`);
    }
  }
  return batchShiftTimes(rows, selected, delta);
}
