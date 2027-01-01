// Player positions and PTS targets are milliseconds, not ASS centiseconds.
// Find the frame containing ms: the last presentation timestamp <= ms.
// No current frame before a delayed video track starts.
export function frameAt(frames: Int32Array, ms: number): number {
  if (!Number.isFinite(ms)) { return -1; }
  let low = 0;
  let high = frames.length;
  while (low < high) {
    const mid = Math.floor((low + high) / 2);
    if (frames[mid] <= ms) { low = mid + 1; } else { high = mid; }
  }
  return low - 1;
}

// Step relative to the displayed frame, not the nearest timestamp. A seek
// into the middle of a long VFR frame must not step back to that same frame.
export function stepFrame(frames: Int32Array, ms: number, direction: number): number {
  if (!Number.isFinite(ms) || !Number.isFinite(direction) || direction === 0) { return -1; }
  const next = frameAt(frames, ms) + (direction < 0 ? -1 : 1);
  return next >= 0 && next < frames.length ? frames[next] : -1;
}
