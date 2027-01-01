// node --test scripts/test-waveform.mjs (Node 22.13+). No media service or app build.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
const read = path => readFileSync(new URL('../' + path, import.meta.url), 'utf8');
const tasks = read('entry/src/main/ets/components/DeckTasks.ets');
const deck = read('entry/src/main/ets/components/MediaDeck.ets');
const provider = read('native/api/provider_avcodec_ohos.cpp');
const header = read('native/api/provider_avcodec.h');
const napi = read('native/api/agi_napi_module.cpp');
const types = read('entry/src/main/ets/core/NativeTypes.ets');
const between = (s, a, b) => s.slice(s.indexOf(a), s.indexOf(b, s.indexOf(a)));
const taskLimits = between(tasks, 'export const MAX_WAVE_MS', '@Concurrent');
const waveJobBlock = between(provider, '/// One incremental waveform job', '} // namespace');
const decodeOneShot = between(provider, 'bool DecodeAVCodecPeaks', 'std::unique_ptr<agi::AudioProvider> CreateAVCodecAudioProvider');

// ---- MediaDeck harness: deferred worker, recording canvas and recording cache ----
const deckTop = between(deck, 'const MINT', '@Component');
const deckDisconnect = between(deck, 'private disconnect()', 'private async release');
const deckEnvelope = between(deck, 'private async envelope', 'private async pump');
const deckPaint = between(deck, 'private paint()', 'private mark(');
const deckCode = [
  deckTop,
  'export const calls = { starts: [], steps: [], cancels: [], logs: [], cacheReads: [], cacheWrites: [], cacheKeys: [], identities: [] };',
  'export const pending = [];',
  'export const control = { cacheRead: null, nextJob: 1, onAdvance: null };',
  'const taskpool = { Task: class { constructor(fn, ...args) { this.fn = fn; this.args = args; } } };',
  'const analysis = { execute: task => new Promise((resolve, reject) => {',
  '  if (task.fn === startWave) calls.starts.push({ path: task.args[0], duration: task.args[1], columns: task.args[2] });',
  '  if (task.fn === advanceWave) calls.steps.push({ job: task.args[0], budget: task.args[1] });',
  '  pending.push({ task, resolve, reject });',
  '}) };',
  'function startWave(...args) {}',
  'function advanceWave(...args) {}',
  'function cancelWave(job) { calls.cancels.push(job); }',
  'async function disposeWave(job) { calls.logs.push(job); }',
  'export class WaveCache {',
  '  static epoch = 0;',
  '  constructor(dir) { this.dir = dir; }',
  '  async read(key, duration, columns) { calls.cacheReads.push({ dir: this.dir, key, duration, columns }); return control.cacheRead; }',
  '  async write(key, duration, columns, peaks, epoch) { calls.cacheWrites.push({ dir: this.dir, key, duration, columns, epoch, peaks }); return true; }',
  '}',
  'function waveCacheKey(source, duration, columns, size, mtime) { calls.cacheKeys.push({ source, duration, columns, size, mtime }); return \'0123456789abcdef\'; }',
  'async function waveSourceIdentity(source) { calls.identities.push(source); return { size: 321, mtime: 654 }; }',
  'export class Deck {',
  deckDisconnect,
  'async release() {}',
  deckEnvelope,
  deckPaint,
  '}',
  taskLimits,
].join('\n');
const D = await import('data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(deckCode)).toString('base64'));
const { Deck, calls, pending, control, waveColumns, MAX_WAVE_MS, WAVE_STEP_BUDGET_MS, WaveCache } = D;

const flush = async () => {
  for (let i = 0; i < 8; i++) await Promise.resolve();
  await new Promise(resolve => setImmediate(resolve));
};
const reset = () => {
  for (const key of Object.keys(calls)) calls[key].length = 0;
  pending.length = 0;
  control.cacheRead = null;
  control.nextJob = 1;
  WaveCache.epoch = 0;
};
const makeDeck = (overrides = {}) => Object.assign(new Deck(), {
  active: true, source: 'clip', duration: 1000, generation: 1,
  peaks: new Float32Array(0), peakFilled: 0, waveBusy: false, pendingWave: -1, waveJob: 0,
  wavePaintAt: 0,
  cacheDir: '', status: '', waveW: 0, waveH: 0, left: 0, span: 12000,
  startMs: 0, endMs: 0, cursorMs: 0, paint() {},
}, overrides);
const nextTask = () => {
  assert.ok(pending.length > 0, 'expected a queued TaskPool task');
  return pending.shift();
};

// ---- DeckTasks probe harness ----
const probeCode = between(tasks, 'export async function waveformProbe', '@Concurrent');
const probeModule = [
  taskLimits,
  'export const probeState = { starts: [], advances: [], cancels: [], queue: [], startJob: 7 };',
  'const taskpool = { Task: class { constructor(fn, ...args) { this.fn = fn; this.args = args; } } };',
  'function startWave(...args) {}',
  'function advanceWave(...args) {}',
  'function cancelWave(job) { probeState.cancels.push(job); }',
  'async function disposeWave(job) {}',
  'const probeWaves = { async execute(task) {',
  '  if (task.fn === startWave) { probeState.starts.push(task.args); return probeState.startJob; }',
  '  probeState.advances.push(task.args);',
  '  const next = probeState.queue.shift();',
  '  if (!next) throw new Error("unexpected advance");',
  '  if (next instanceof Error) throw next;',
  '  return next;',
  '} };',
  probeCode,
].join('\n');
const P = await import('data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(probeModule)).toString('base64'));
const resetProbe = (job = 7) => {
  P.probeState.starts.length = 0;
  P.probeState.advances.length = 0;
  P.probeState.cancels.length = 0;
  P.probeState.queue.length = 0;
  P.probeState.startJob = job;
};

test('3h+1min cap, column bounds, native/napi guards and safe one-shot delegation', () => {
  assert.equal(MAX_WAVE_MS, 3 * 60 * 60 * 1000 + 60 * 1000);
  for (const t of [NaN, Infinity, -1, 0, 1.5, MAX_WAVE_MS + 1]) assert.equal(waveColumns(t), 0);
  for (const t of [1, 900000, 1800000, 7200000, 10800000, MAX_WAVE_MS]) {
    const n = waveColumns(t);
    assert.ok(n >= 1000 && n * 8 <= 2172000 * 8 && t / n <= 5, t + ' -> ' + n);
  }
  assert.equal(waveColumns(10800000), 2172000);
  assert.equal(waveColumns(MAX_WAVE_MS), 2172000);
  assert.match(header, /kWaveMaxDurationMs = 3 [*] 60 [*] 60 [*] 1000 [+] 60 [*] 1000/);
  assert.ok(header.includes('kWaveMaxColumns = kWaveMaxDurationMs / 5'));
  assert.ok(header.includes('WaveJobStart') && header.includes('WaveJobStep') &&
    header.includes('WaveJobCopy') && header.includes('WaveJobCancel') && header.includes('WaveJobRelease'));
  assert.ok(provider.includes('!ValidWaveRequest(duration_ms, columns)'));
  assert.ok(napi.includes('!ValidWaveRequest(duration, columns)'));
  assert.ok(provider.includes('attr.size <= capacity - attr.offset'));
  assert.ok(provider.includes('job.peaks.append(job.pcm'));
  assert.ok(provider.includes('std::atomic<bool> cancel{false}'));
  assert.ok(provider.includes('bool WaveJobStep(int32_t job_id, int budget_ms'));
  assert.ok(provider.includes('budget_ms < 50 || budget_ms > 2000'));
  assert.ok(provider.includes('job->cancel.store(true)'));
  assert.ok(provider.includes('job.cancel.load()'));
  // No whole-track PCM in the wave job: values[] holds only 2 floats per column.
  assert.ok(provider.includes('job.values.assign(static_cast<size_t>(columns) * 2, 0.0f)'));
  assert.ok(!waveJobBlock.includes('kMaxDecodedBytes') && !waveJobBlock.includes('state.bytes'));
  assert.ok(!waveJobBlock.includes('decode_track'));
  // The job is bounded per step and stop-protected; no 150 s whole-film timer remains
  // in the incremental path (the old single-pass helper uses the job too).
  assert.ok(!waveJobBlock.includes('seconds(150)'));
  assert.ok(waveJobBlock.includes('no progress for 10 s'));
  assert.ok(waveJobBlock.includes('OH_AudioCodec_Stop(codec.get())'));
  // decodePeaks stays compatible but now goes through the incremental job.
  assert.ok(decodeOneShot.includes('WaveJobStart') && decodeOneShot.includes('WaveJobStep') &&
    decodeOneShot.includes('WaveJobCopy') && decodeOneShot.includes('WaveJobRelease'));
  assert.ok(!decodeOneShot.includes('decode_file(nullptr'));
  // NAPI exports all three job entry points and exposes no wrapped native handle.
  assert.ok(napi.includes('js_wave_start') && napi.includes('js_wave_step') && napi.includes('js_wave_cancel'));
  assert.ok(napi.includes('"waveStart"') && napi.includes('"waveStep"') && napi.includes('"waveCancel"'));
  assert.ok(napi.includes('budget < 50 || budget > 2000'));
  assert.ok(napi.includes('WaveJobRelease(job)'));
  assert.ok(types.includes('waveStart(fd: number') && types.includes('waveStep(job: number') &&
    types.includes('waveCancel(job: number'));
  // The UI surfaces the over-cap case instead of silently showing an empty waveform.
  assert.ok(deck.includes('超过 3 小时 · 仅时间轴'));
  assert.ok(deck.includes('WaveCache.epoch') && deck.includes('cache.write(key, duration, total, peaks, writeEpoch)'));
});

test('streaming window model: first/last sample, arbitrary packets and overflow-safe decomposition', () => {
  assert.ok(provider.includes('const int64_t q = numerator / denominator'));
  assert.ok(provider.includes('const int64_t first = col * q + (col * r) / denominator'));
  assert.ok(provider.includes('const int64_t last = next_column * q + (next_column * r + denominator - 1) / denominator'));
  assert.ok(!provider.includes('const int64_t first = column * numerator / denominator'));
  const cases = [[1, 8000], [900000, 48000], [1800000, 48000], [7200000, 48000],
    [10800000, 48000], [10860000, 768000]];
  for (const [ms, rate] of cases) {
    const n = waveColumns(ms);
    const num = BigInt(ms * rate), den = BigInt(n * 1000);
    const q = num / den, r = num % den;
    // The naive product column * numerator overflows int64 for 768 kHz at 3 h.
    assert.ok(BigInt(Math.min(n, 10800000 / 5)) * r < (1n << 63n), ms + 'ms decomposed fits int64');
    assert.ok(BigInt(n) * (q + 1n) + BigInt(n) * r < (1n << 63n));
    for (const c of [0n, 1n, BigInt(n >> 1), BigInt(n - 1)]) {
      const first = BigInt(c) * q + (BigInt(c) * r) / den;
      const last = (BigInt(c) + 1n) * q + ((BigInt(c) + 1n) * r + den - 1n) / den;
      assert.equal(first, BigInt(c) * num / den);
      assert.equal(last, (BigInt(c + 1n) * num + den - 1n) / den);
      assert.ok(first < (1n << 63n) && last < (1n << 63n));
    }
    if (ms * rate > 400000000) continue; // skip the 3h/768k frame loop only
    const length = Math.ceil(ms * rate / 1000);
    const qn = Math.floor(ms * rate / (n * 1000));
    const rn = ms * rate - qn * n * 1000;
    let frame = 0, column = 0, covered = 0, packet = 0;
    while (frame < length) {
      const end = Math.min(length, frame + [1, 1024, 4096, 17, 8191][packet++ % 5]);
      while (column < n) {
        const c = column;
        const first = c * qn + Math.floor(c * rn / (n * 1000));
        if (first >= end) break;
        const last = (c + 1) * qn + Math.floor(((c + 1) * rn + n * 1000 - 1) / (n * 1000));
        const from = Math.max(first, frame), to = Math.min(last, end);
        if (from > covered || to <= from) assert.fail(`gap at ${ms}ms / ${column}`);
        covered = to;
        if (last > end) break;
        column++;
      }
      frame = end;
    }
    assert.equal(column, n);
    assert.equal(covered, length);
  }
});

test('缩略波形用字节长度，子视图不包含前后多余样本，尾块正确分配', async () => {
  const view = between(tasks, 'export function waveOverview(', '/** Result of a programmatic');
  const shim = `const nativeAegisub = { waveOverview(input, output) {
    const peaks = new Float32Array(input), bars = new Float32Array(output);
    for (let i = 0; i < peaks.length; i += 2) {
      const j = Math.floor(i / 128) * 2;
      bars[j] = Math.min(bars[j], peaks[i]); bars[j+1] = Math.max(bars[j+1], peaks[i+1]);
    }
  } };`;
  const { waveOverview } = await import('data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(shim + view)).toString('base64'));
  assert.throws(() => waveOverview(new Float32Array(3)));
  for (const n of [1, 63, 64, 65, 1800000, 2172000]) {
    const whole = new Float32Array(2*n + 4).fill(0);
    whole[0] = -2; whole[whole.length - 1] = 2;
    const peaks = whole.subarray(2, whole.length - 2); peaks[0] = -1; peaks[peaks.length - 1] = 1;
    const bars = waveOverview(peaks);
    assert.equal(bars.length, 2 * Math.ceil(n / 64));
    assert.equal(bars[0], -1); assert.equal(bars.at(-1), 1);
  }
  const overview = between(napi, 'napi_value js_wave_overview(', '/// waveCancel(job)');
  assert.ok(overview.includes('napi_get_arraybuffer_info') && overview.includes('bytes / sizeof(float)'));
  assert.ok(!overview.includes('napi_get_typedarray_info'));
});

test('real paint reads both extrema at 30:00 and 3:00:00 on narrow and wide canvases', () => {
  for (const duration of [1800000, 10800000]) {
    const peaks = new Float32Array(2 * waveColumns(duration));
    peaks[0] = -1; peaks[peaks.length - 1] = 1;
    for (const waveW of [176, 350, 2000]) for (const left of [0, duration - 12000]) {
      const bars = [];
      const ctx = { fillText() {}, fillRect(x, y, w, h) { if (this.fillStyle === '#699ABE') bars.push([x, y, w, h]); } };
      Object.assign(new Deck(), { active: true, ctx, peaks, duration, waveW, waveH: 100, left, span: 12000,
        startMs: 5000, endMs: 7000, cursorMs: left }).paint();
      const [, y, , h] = left ? bars.at(-1) : bars[0];
      assert.ok(h > 35 && (left ? y < 25 : y === 60), JSON.stringify({ duration, left, waveW, h, y }));
    }
  }
});

test('MediaDeck decodes incrementally, paints partial progress and rejects malformed steps', async () => {
  reset();
  const d = makeDeck({ duration: 1000 });
  const done = d.envelope(1);
  const start = nextTask();
  assert.deepEqual(start.task.args, ['clip', 1000, 1000]);
  start.resolve(41);
  await flush();
  const step1 = nextTask();
  assert.deepEqual(step1.task.args, [41, WAVE_STEP_BUDGET_MS]);
  const first = new Float32Array(1000).fill(0.5); // 500 columns
  step1.resolve({ done: false, cancelled: false, columns: 500, peaks: first });
  await flush();
  assert.equal(d.status, '生成波形 50%');
  assert.equal(d.peaks.length, 2000);
  assert.equal(d.peakFilled, 500);
  assert.equal(d.peaks[0], 0.5);
  assert.equal(d.peaks[1998], 0);
  const step2 = nextTask();
  const second = new Float32Array(1000).fill(-0.25); // remaining 500 columns
  step2.resolve({ done: true, cancelled: false, columns: 1000, peaks: second });
  await done;
  assert.equal(d.status, '音频波形');
  assert.equal(d.peaks[0], 0.5);
  assert.equal(d.peaks[1000], -0.25);
  assert.equal(d.waveBusy, false);
  assert.equal(d.waveJob, 0);

  // A malformed step (odd peak count) fails closed to timeline-only and cancels the job.
  reset();
  const bad = makeDeck({ duration: 1000 });
  const badRun = bad.envelope(1);
  nextTask().resolve(51);
  await flush();
  const badStep = nextTask();
  badStep.resolve({ done: false, cancelled: false, columns: 1, peaks: new Float32Array(3) });
  await badRun;
  assert.equal(bad.status, '无波形 · 仅时间轴');
  assert.equal(bad.audioProgress,-1);
  assert.ok(calls.cancels.includes(51));
  assert.equal(bad.peaks.length, 0);

  // A stream that ends early still yields a usable waveform with a zero tail.
  reset();
  const short = makeDeck({ duration: 1000 });
  const shortRun = short.envelope(1);
  nextTask().resolve(61);
  await flush();
  const shortStep = nextTask();
  shortStep.resolve({ done: true, cancelled: false, columns: 200, peaks: new Float32Array(400).fill(0.25) });
  await shortRun;
  assert.equal(short.status, '音频波形');
  assert.equal(short.peaks.length, 2000);
  assert.equal(short.peaks[0], 0.25);
  assert.equal(short.peaks[1999], 0);
});

test('over the 3h cap only the timeline is offered; no worker is started', async () => {
  reset();
  const d = makeDeck({ duration: MAX_WAVE_MS + 1, source: 'long.mkv' });
  await d.envelope(1);
  assert.equal(d.status, '超过 3 小时 · 仅时间轴');
  assert.equal(d.peaks.length, 0);
  assert.equal(pending.length, 0);
  assert.equal(calls.starts.length, 0);
});

test('rapid switch coalesces pending requests, cancels the active job and discards stale results', async () => {
  reset();
  const d = makeDeck({ source: 'first', duration: 1000, generation: 1 });
  const run1 = d.envelope(1);
  const firstStart = nextTask();
  assert.equal(firstStart.task.args[0], 'first');

  // Switch while the start task is in flight: only the newest request is queued.
  d.source = 'second'; d.generation = 2; d.peaks = new Float32Array(0);
  const run2 = d.envelope(2);
  await run2; // pendingWave=2; old envelope still owns waveBusy
  assert.equal(pending.length, 0);
  firstStart.resolve(101);
  await flush();
  assert.deepEqual(calls.cancels, [101], 'stale start result cancelled');
  assert.deepEqual(calls.logs, [101], 'idle decoder released even without another step');
  assert.equal(pending.length, 1);
  const secondStart = nextTask();
  assert.equal(secondStart.task.args[0], 'second');
  secondStart.resolve(102);
  await flush();
  assert.equal(pending.length, 1);
  const secondStep = nextTask();

  // Switch again while job 102 is mid-step: its next chunk must be discarded.
  d.source = 'third'; d.generation = 3; d.peaks = new Float32Array(0);
  await d.envelope(3);
  // The advance for 102 was already queued; resolve it with data that must not paint.
  secondStep.resolve({ done: true, cancelled: false, columns: 1000, peaks: new Float32Array(2000).fill(0.9) });
  await flush();
  assert.ok(calls.cancels.includes(102), 'active job cancelled when its stale chunk arrives');
  // The new envelope allocated a zeroed destination, but the stale 0.9 chunk was
  // never copied into it and the old result did not become the final waveform.
  assert.equal(d.peaks.some(v => v !== 0), false);
  assert.equal(d.status, '生成波形…');
  // The finally block starts the latest request only.
  assert.equal(pending.length, 1, 'only one start for the latest request');
  const thirdStart = nextTask();
  assert.equal(thirdStart.task.args[0], 'third');
  assert.equal(calls.starts.length, 3);
});

test('cache hit skips decoding; decoded result writes with the pre-decode epoch', async () => {
  reset();
  const cached = new Float32Array(2000).fill(0.125);
  control.cacheRead = cached;
  WaveCache.epoch = 5;
  const hit = makeDeck({ duration: 1000, cacheDir: '/cache' });
  const hitRun = hit.envelope(1);
  await flush();
  assert.equal(calls.cacheReads.length, 1);
  assert.equal(calls.cacheReads[0].dir, '/cache');
  assert.deepEqual(calls.cacheKeys[0], { source: 'clip', duration: 1000, columns: 1000, size: 321, mtime: 654 });
  assert.equal(calls.starts.length, 0);
  assert.equal(hit.peaks, cached);
  assert.equal(hit.status, '音频波形');
  assert.equal(hit.audioProgress,-1);
  await hitRun;

  // Cache miss: decode, then write with the epoch captured before decoding even if
  // clearWaveCache bumped the global epoch while the step was running.
  reset();
  control.cacheRead = null;
  WaveCache.epoch = 7;
  const miss = makeDeck({ duration: 1000, cacheDir: '/cache' });
  const missRun = miss.envelope(1);
  await flush();
  assert.equal(pending.length, 1);
  nextTask().resolve(71);
  await flush();
  const step = nextTask();
  WaveCache.epoch = 8; // simulated manual clear during the decode
  step.resolve({ done: true, cancelled: false, columns: 1000, peaks: new Float32Array(2000).fill(0.5) });
  await missRun;
  await flush();
  assert.equal(calls.cacheWrites.length, 1);
  assert.equal(calls.cacheWrites[0].epoch, 7, 'write carries the epoch from before the decode');
  assert.equal(calls.cacheWrites[0].peaks.length, 2000);
  assert.equal(calls.cacheWrites[0].key, '0123456789abcdef');
});

test('long decode: progress is real, asynchronous and independent of off-screen redraws', async t => {
  reset();let now=10000, paints=0; t.mock.method(Date,"now",()=>now);
  const d=makeDeck({duration:60000,span:1000,paint(){paints++;}});const run=d.envelope(1);
  assert.equal(d.audioProgress,0);nextTask().resolve(3);await flush();
  for(const expected of [20,40,60,80,99]){
    now+=500;nextTask().resolve({done:false,peaks:new Float32Array(6000)});await flush();
    assert.equal(d.audioProgress,expected);assert.equal(paints,2);
  }
  nextTask().resolve({done:true});await run;assert.equal(d.audioProgress,-1);assert.equal(paints,3);
});

test('disconnect cancels the active job and clears peaks', () => {
  reset();
  const d = makeDeck({ waveJob: 77, peaks: new Float32Array(8).fill(1) });
  d.disconnect();
  assert.equal(d.waveJob, 0);
  assert.equal(d.peaks.length, 0);
  assert.deepEqual(calls.cancels, [77]);
  assert.equal(d.waveBusy, false);
  assert.equal(d.generation, 2);
});

test('programmatic waveformProbe runs the incremental job, stops on cancel and rejects bad steps', async () => {
  resetProbe(7);
  P.probeState.queue.push(
    { done: false, cancelled: false, columns: 2, peaks: new Float32Array([0.1, 0.2, 0.3, 0.4]) },
    { done: true, cancelled: false, columns: 3, peaks: new Float32Array([0.5, 0.6]) },
  );
  const ok = await P.waveformProbe('file.mkv', 1000, 3, 500, 0);
  assert.equal(ok.columns, 3);
  assert.equal(ok.steps, 2);
  assert.equal(ok.cancelled, false);
  assert.deepEqual(Array.from(ok.peaks), Array.from(new Float32Array([0.1, 0.2, 0.3, 0.4, 0.5, 0.6])));
  assert.deepEqual(P.probeState.starts, [['file.mkv', 1000, 3]]);
  assert.deepEqual(P.probeState.advances.map(a => a[0]), [7, 7]);

  // cancelAfterSteps requests cancellation before the next step and reports it.
  resetProbe(8);
  P.probeState.queue.push(
    { done: false, cancelled: false, columns: 1, peaks: new Float32Array([0.1, 0.2]) },
    { done: true, cancelled: true, columns: 1, peaks: new Float32Array(0) },
  );
  const cancelled = await P.waveformProbe('file.mkv', 1000, 3, 50, 1);
  assert.equal(cancelled.cancelled, true);
  assert.deepEqual(P.probeState.cancels, [8]);
  assert.equal(cancelled.steps, 2);

  // Early EOS keeps a full-length zero tail; a malformed step rejects and cancels.
  resetProbe(9);
  P.probeState.queue.push({ done: true, cancelled: false, columns: 1, peaks: new Float32Array([0.7, -0.7]) });
  const early = await P.waveformProbe('file.mkv', 1000, 3);
  assert.equal(early.peaks.length, 6);
  assert.equal(early.peaks[5], 0);

  resetProbe(10);
  P.probeState.queue.push({ done: false, cancelled: false, columns: 1, peaks: new Float32Array(3) });
  await assert.rejects(P.waveformProbe('file.mkv', 1000, 3), /波形数据长度异常/);
  assert.deepEqual(P.probeState.cancels, [10]);

  resetProbe(11);
  P.probeState.queue.push(new Error('decoder failed'));
  await assert.rejects(P.waveformProbe('file.mkv', 1000, 3), /decoder failed/);
  assert.deepEqual(P.probeState.cancels, [11]);

  // Beyond 3h+1min is refused before any task starts.
  resetProbe(12);
  await assert.rejects(P.waveformProbe('file.mkv', MAX_WAVE_MS + 1), /时长或列数超出波形上限/);
  assert.equal(P.probeState.starts.length, 0);
});
