// Interleaved min/max peaks, not RMS. Only decoded columns may be classified.
// A quiet run is a hint, never a cut or an automatic edit.
const QUIET_PEAK: number = 0.007943282; // -42 dBFS
const MIN_QUIET_MS: number = 300;

export class SilenceIndex {
  private source: Float32Array = new Float32Array(0);
  private span: number = 0;
  private scanned: number = 0;
  private first: number = -1;
  private runs: number[] = [];

  visible(peaks: Float32Array, filled: number, duration: number, left: number, width: number): number[] {
    const columns = peaks.length / 2;
    if (!Number.isInteger(columns) || !Number.isInteger(filled) || filled < 0 || filled > columns ||
      !Number.isFinite(duration) || duration <= 0 || !Number.isFinite(width) || width <= 0 ||
      !Number.isFinite(left)) { return []; }
    if (this.source !== peaks || this.span !== duration || filled < this.scanned) {
      this.source = peaks; this.span = duration; this.first = -1; this.scanned = 0; this.runs = [];
    }
    if (!columns) { return []; }
    const step = duration / columns;
    for (let i = this.scanned; i < filled; i++) {
      if (Math.abs(peaks[2 * i]) <= QUIET_PEAK && Math.abs(peaks[2 * i + 1]) <= QUIET_PEAK) {
        if (this.first < 0) { this.first = i; }
      } else if (this.first >= 0) {
        if ((i - this.first) * step >= MIN_QUIET_MS) { this.runs.push(this.first * step, i * step); }
        this.first = -1;
      }
    }
    this.scanned = filled;
    const right = left + width;
    let lo = 0;
    let hi = this.runs.length / 2;
    while (lo < hi) {
      const mid = (lo + hi) >> 1;
      if (this.runs[mid * 2 + 1] <= left) { lo = mid + 1; } else { hi = mid; }
    }
    const hits: number[] = [];
    for (let i = lo * 2; i < this.runs.length && this.runs[i] < right; i += 2) {
      hits.push(Math.max(left, this.runs[i]), Math.min(right, this.runs[i + 1]));
    }
    if (this.first >= 0 && (filled - this.first) * step >= MIN_QUIET_MS &&
      this.first * step < right && filled * step > left) {
      hits.push(Math.max(left, this.first * step), Math.min(right, filled * step));
    }
    return hits;
  }
}
