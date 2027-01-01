// Times are player milliseconds; ASS centisecond rounding belongs only to mark/commit.
export interface PlaybackRange {
  from: number;
  to: number;
}

// Zero padding keeps normal line (and karaoke syllable) listening exact. For a
// boundary audition with no padding set, listen 400 ms on each side instead.
export function playbackRange(action: string, start: number, end: number, duration: number,
  before: number, after: number): PlaybackRange | null {
  if (!Number.isFinite(start) || !Number.isFinite(end) || !Number.isFinite(duration) ||
    !Number.isFinite(before) || !Number.isFinite(after) || before < 0 || after < 0 ||
    start < 0 || end <= start || duration < 0 || duration > 0 && start >= duration) { return null; }
  const edge = action === 'previewIn' || action === 'previewOut';
  const point = action === 'previewIn' ? start : end;
  if (edge && duration > 0 && point > duration) { return null; }
  const fallback = edge && !before && !after ? 400 : 0;
  const from = Math.max(0, Math.round((edge ? point : start) - before - fallback));
  const to = Math.min(duration || Number.MAX_SAFE_INTEGER, Math.round((edge ? point : end) + after + fallback));
  if (to <= from) { return null; }
  return { from: from, to: to };
}
