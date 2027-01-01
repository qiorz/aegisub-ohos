import { fileIo, fileUri } from '@kit.CoreFileKit';
import { taskpool } from '@kit.ArkTS';
import nativeAegisub from 'libaegisub_ohos.so';
import { AegisubNative, NativeKeyStep, NativeWaveStep } from '../core/NativeTypes';

// Keep in sync with provider_avcodec.h.  Three hours plus one minute of container
// padding; the peak envelope stays bounded at 2,172,000 columns (about 17.4 MB).
// Preserve the old worst-case 5 ms resolution.
export const MAX_WAVE_MS: number = 3 * 60 * 60 * 1000 + 60 * 1000;
// One TaskPool step must stay far below the 180 s synchronous task limit so a switch
// never waits for a whole film and cancellation is observed promptly.
export const WAVE_STEP_BUDGET_MS: number = 100;
export function waveColumns(duration: number): number {
  if (!Number.isInteger(duration) || duration < 1 || duration > MAX_WAVE_MS) { return 0; }
  return Math.min(MAX_WAVE_MS / 5, Math.max(1000, Math.ceil(duration / 4)));
}

// Never pass native handles between runtimes. Only return a compact envelope.
// Legacy one-shot helper for small clips; MediaDeck uses the incremental job below.
@Concurrent
export function decodePeaks(path: string, duration: number, columns: number): Float32Array {
  const api = nativeAegisub as AegisubNative;
  const file = fileIo.openSync(path, fileIo.OpenMode.READ_ONLY);
  try { return api.decodePeaks(file.fd, duration, columns); }
  finally { fileIo.closeSync(file); }
}

// --- Incremental waveform job ------------------------------------------------
// A long clip decodes across many short TaskPool calls.  The job id is a plain
// integer key into native process state; the descriptor is opened and closed inside
// this worker call and duplicated by the native job, so no handle crosses runtimes.

@Concurrent
export function startWave(path: string, duration: number, columns: number, audioTrack: number = -1, spectrum: boolean = false): number {
  const api = nativeAegisub as AegisubNative;
  const file = fileIo.openSync(path, fileIo.OpenMode.READ_ONLY);
  try { return api.waveStart(file.fd, duration, columns, audioTrack, spectrum); }
  finally { fileIo.closeSync(file); }
}

// Only the final result contains the complete PTS index. Never merge partial
// frame lists in the UI: B-frames can cross task boundaries in decode order.
@Concurrent
export function indexKeys(path: string, track: number, job: number): NativeKeyStep {
  const api = nativeAegisub as AegisubNative;
  if (job > 0) { return api.keyStep(job, -1, track); }
  const file = fileIo.openSync(path, fileIo.OpenMode.READ_ONLY);
  try { return api.keyStep(0, file.fd, track); }
  finally { fileIo.closeSync(file); }
}

@Concurrent
export function releaseKeys(job: number): void {
  (nativeAegisub as AegisubNative).keyRelease(job);
}

@Concurrent
export function advanceWave(job: number, budgetMs: number): NativeWaveStep {
  const api = nativeAegisub as AegisubNative;
  return api.waveStep(job, budgetMs);
}

/**
 * Request cancellation from the UI thread.  The native flag is atomic and a running
 * step polled every 2 ms observes it; this call never waits for the worker.
 */
export function cancelWave(job: number): void {
  if (job <= 0) { return; }
  const api = nativeAegisub as AegisubNative;
  try { api.waveCancel(job); } catch { /* A finished job is already released. */ }
}

// The UI only flips the cancellation flag. Dispose on the worker after its last step.
@Concurrent
function releaseWave(job: number): void {
  const api = nativeAegisub as AegisubNative;
  api.waveRelease(job);
}

export async function disposeWave(job: number): Promise<void> {
  if (job <= 0) { return; }
  try { await taskpool.execute(new taskpool.Task(releaseWave, job)); }
  catch { /* The next decoder start also discards an idle job. */ }
}

export function waveOverview(peaks: Float32Array): Float32Array {
  if (!peaks.length || peaks.length % 2) { throw new Error('波形缺少峰值对'); }
  const input = peaks.byteOffset === 0 && peaks.byteLength === peaks.buffer.byteLength ? peaks : peaks.slice();
  const bars = new Float32Array(Math.ceil(peaks.length / 128) * 2);
  (nativeAegisub as AegisubNative).waveOverview(input.buffer as ArrayBuffer, bars.buffer as ArrayBuffer);
  return bars;
}

/** Result of a programmatic waveform run (WorkbenchProbe / diagnostics). */
export interface WaveformProbeResult {
  columns: number;
  peaks: Float32Array;
  steps: number;
  elapsedMs: number;
  cancelled: boolean;
}

const probeWaves = new taskpool.SequenceRunner();

/**
 * Real-device programmatic interface: run the same incremental decoder MediaDeck uses
 * to completion and return the full peaks array.
 *
 * @param path media path or picker URI readable through fileIo
 * @param durationMs player duration in milliseconds
 * @param columns 0 = waveColumns(durationMs); otherwise an explicit column count
 * @param budgetMs per-step budget, clamped to 50..2000 (default 500)
 * @param cancelAfterSteps 0 = run to completion; N > 0 = request cancellation after N
 *        complete steps, so the result has cancelled=true and partial peaks
 */
export async function waveformProbe(path: string, durationMs: number, columns: number = 0,
                                    budgetMs: number = WAVE_STEP_BUDGET_MS,
                                    cancelAfterSteps: number = 0): Promise<WaveformProbeResult> {
  const total = columns > 0 ? columns : waveColumns(durationMs);
  if (!total || total > MAX_WAVE_MS / 5) { throw new Error('时长或列数超出波形上限'); }
  const budget = Math.max(50, Math.min(2000, Math.round(budgetMs)));
  const started = Date.now();
  const job = await probeWaves.execute(new taskpool.Task(startWave, path, durationMs, total)) as number;
  if (!job || job <= 0) { throw new Error('无法启动波形解码'); }
  const peaks = new Float32Array(total * 2);
  let filled = 0;
  let steps = 0;
  let cancelled = false;
  try {
    while (filled < total) {
      if (cancelAfterSteps > 0 && steps >= cancelAfterSteps) {
        cancelWave(job);
        cancelled = true;
      }
      const step = await probeWaves.execute(new taskpool.Task(advanceWave, job, budget)) as NativeWaveStep;
      steps++;
      if (step && step.peaks && step.peaks.length) {
        const count = step.peaks.length / 2;
        if (!Number.isInteger(count) || filled + count > total) { throw new Error('波形数据长度异常'); }
        peaks.set(step.peaks, filled * 2);
        filled += count;
      }
      if (step && step.cancelled) { cancelled = true; break; }
      if (step && step.done) { break; }
    }
  } catch (e) {
    cancelWave(job);
    await disposeWave(job);
    throw e as Error;
  }
  const result: WaveformProbeResult = {
    columns: total, peaks: peaks, steps: steps, elapsedMs: Date.now() - started, cancelled: cancelled
  };
  return result;
}

@Concurrent
export function renderFrame(script: string, ms: number, w: number, h: number): Uint8Array {
  const api = nativeAegisub as AegisubNative;
  const result = api.renderSubtitleLine(script, ms, w, h);
  const bytes = result.layer;
  if (!bytes || !result.images || !result.covered || result.width !== w || result.height !== h ||
      bytes.byteLength !== w * h * 4) {
    return new Uint8Array(0);
  }
  return bytes;
}

// Frames share the native renderer. Keep preview and project checks on one queue.
const frames = new taskpool.SequenceRunner();

export async function checkedFrame(script: string, ms: number, w: number, h: number): Promise<Uint8Array> {
  return await frames.execute(new taskpool.Task(renderFrame, script, ms, w, h)) as Uint8Array;
}

@Concurrent
function listFamilies(filesDir: string): string {
  const api = nativeAegisub as AegisubNative;
  if (filesDir) { api.subtitleFontStore(filesDir, 'list', -1); }
  return api.subtitleFontNames();
}

export async function availableFonts(filesDir: string = ''): Promise<string[]> {
  const text = await frames.execute(new taskpool.Task(listFamilies, filesDir)) as string;
  const names: string[] = [];
  for (const name of text.split('\n')) {
    if (name && !names.includes(name)) { names.push(name); }
  }
  return names;
}

export interface ImportedFace {
  slot: number;
  name: string;
}

export interface FontLibrary {
  added: string;
  copies: ImportedFace[];
  names: string[];
}

// Use the same queue as checkedFrame. The picker grant is only needed while
// the worker copies the file; no URI or descriptor is persisted.
@Concurrent
function updateFonts(filesDir: string, action: string, uri: string, slot: number): string {
  const api = nativeAegisub as AegisubNative;
  if (action !== 'add') { return api.subtitleFontStore(filesDir, action, slot); }
  if (!uri.startsWith('file://') || !/\.(ttf|otf)$/i.test(new fileUri.FileUri(uri).name)) {
    return '-请选择 TTF 或 OTF 字体文件';
  }
  const file = fileIo.openSync(uri, fileIo.OpenMode.READ_ONLY);
  try { return api.subtitleFontStore(filesDir, action, file.fd); }
  finally { fileIo.closeSync(file); }
}

export async function fontLibrary(filesDir: string, action: string = 'list', uri: string = '', slot: number = -1): Promise<FontLibrary> {
  const text = await frames.execute(new taskpool.Task(updateFonts, filesDir, action, uri, slot)) as string;
  if (!text.startsWith('+')) { throw new Error(text.slice(1) || '字体库不可用'); }
  const rows = text.split('\n');
  const copies: ImportedFace[] = [];
  for (let i = 1; i < rows.length; i++) {
    const pair = rows[i].split('\t');
    copies.push({ slot: Number(pair[0]), name: pair[1] });
  }
  const names = await availableFonts();
  return { added: rows[0].slice(1), copies: copies, names: names };
}
