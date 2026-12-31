// Compressed video timestamps are in milliseconds. Search from a strict side
// so repeated navigation does not stick on a frame returned by the player.
export function firstKey(keys: Int32Array, ms: number): number {
  let low = 0;
  let high = keys.length;
  while (low < high) {
    const mid = Math.floor((low + high) / 2);
    if (keys[mid] < ms) { low = mid + 1; } else { high = mid; }
  }
  return low;
}

export function keyTime(keys: Int32Array, ms: number, direction: number): number {
  const i = firstKey(keys, ms);
  if (direction < 0) { return i > 0 ? keys[i - 1] : -1; }
  if (direction > 0) {
    const next = i < keys.length && keys[i] === ms ? i + 1 : i;
    return next < keys.length ? keys[next] : -1;
  }
  if (i > 0 && (i === keys.length || ms - keys[i - 1] <= keys[i] - ms)) { return keys[i - 1]; }
  return i < keys.length ? keys[i] : -1;
}

// A bounded typed array avoids large boxed-number arrays on all-intra media.
export class KeyIndex {
  private data: Int32Array = new Int32Array(4096);
  private ordered: boolean = true;
  count: number = 0;

  append(times: Int32Array, duration: number): boolean {
    for (let i = 0; i < times.length; i++) {
      const ms = times[i];
      if (ms < 0 || ms >= duration) { continue; }
      if (this.count > 0) {
        if (ms === this.data[this.count - 1]) { continue; }
        if (ms < this.data[this.count - 1]) { this.ordered = false; }
      }
      if (this.count === this.data.length) {
        if (this.count >= 1048576) { return false; }
        const grown = new Int32Array(this.count * 2);
        grown.set(this.data);
        this.data = grown;
      }
      this.data[this.count++] = ms;
    }
    return true;
  }

  // Sync samples are normally monotonic. Expose a view without copying or sorting
  // on every task; out-of-order containers wait for the final sort instead.
  prefix(): Int32Array {
    return this.data.subarray(0, this.ordered ? this.count : 0);
  }

  finish(): Int32Array {
    if (this.ordered) { return this.prefix(); }
    const sorted = this.data.subarray(0, this.count);
    sorted.sort();
    let out = 0;
    for (let i = 0; i < sorted.length; i++) {
      if (!out || sorted[i] !== sorted[out - 1]) { sorted[out++] = sorted[i]; }
    }
    return sorted.subarray(0, out);
  }
}

// The native STFT emits 32 250 Hz bins per 40 ms column, low to high.
// Work is capped for a full-film overview; narrow views inspect every column.
export function spectrumPixels(data: Uint8Array, filled: number, left: number, span: number, width: number): Uint8Array {
  const pixels = new Uint8Array(width * 32 * 4);
  const bins = span / (40 * width);
  const base = left / 40;
  const available = Math.floor(filled / 32);
  const stride = Math.max(1, Math.ceil(bins / 16));
  for (let x = 0; x < width; x++) {
    const end = Math.min(available, Math.ceil(base + (x + 1) * bins));
    const start = Math.floor(base + x * bins);
    for (let band = 0; band < 32; band++) {
      let level = 0;
      for (let col = start; col < end; col += stride) {
        level = Math.max(level, data[col * 32 + band]);
      }
      const i = ((31 - band) * width + x) * 4;
      pixels[i] = Math.min(255, 10 + Math.max(0, level - 135) * 2.4);
      pixels[i + 1] = Math.min(255, 16 + level);
      pixels[i + 2] = Math.min(210, 26 + level * 2, 420 - level * 1.4);
      pixels[i + 3] = 255;
    }
  }
  return pixels;
}
