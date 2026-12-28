// node --test scripts/test-waveform.mjs (Node 22.13+). No media service or app build.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
const read = path => readFileSync(new URL('../' + path, import.meta.url), 'utf8');
const tasks = read('entry/src/main/ets/components/DeckTasks.ets');
const deck = read('entry/src/main/ets/components/MediaDeck.ets');
const native = read('native/api/provider_avcodec_ohos.cpp');
const header = read('native/api/provider_avcodec.h');
const napi = read('native/api/agi_napi_module.cpp');
const between = (s, a, b) => s.slice(s.indexOf(a), s.indexOf(b, s.indexOf(a)));
// Exercise the actual ArkTS methods with a deferred worker and a recording canvas.
const code = [between(tasks, 'const MAX_WAVE_MS', '@Concurrent'),
  between(deck, 'const MINT', '@Component'),
  'export const calls = []; const decodePeaks = null;',
  'const taskpool = { Task: class { constructor(_, path) { this.path = path; } } };',
  'const waves = { execute: task => new Promise(resolve => calls.push({ path: task.path, resolve })) };',
  'export class Deck {', between(deck, 'private async envelope', 'private async pump'),
  between(deck, 'private paint()', 'private mark('), '}'].join('\n');
const { Deck, calls, waveColumns } = await import('data:text/javascript;base64,' +
  Buffer.from(stripTypeScriptTypes(code)).toString('base64'));

test('30:00 with padding, hard caps, native guards, timeouts', () => {
  for (const t of [NaN, Infinity, -1, 0, 1.5, 1860001]) assert.equal(waveColumns(t), 0);
  for (const t of [1, 900000, 900001, 1800000, 1800042, 1860000]) {
    const n = waveColumns(t);
    assert.ok(n >= 1000 && n * 8 <= 2976000 && t / n <= 5);
  }
  assert.match(header, /kWaveMaxDurationMs = 31 [*] 60 [*] 1000/);
  assert.ok(header.includes('kWaveMaxColumns = kWaveMaxDurationMs / 5'));
  assert.ok(native.includes('!ValidWaveRequest(duration_ms, columns)'));
  assert.ok(napi.includes('!ValidWaveRequest(duration, columns)'));
  assert.ok(native.includes('seconds(150)') && native.includes('seconds(10)'));
  assert.ok(native.includes('attr.size <= capacity - attr.offset'));
});

test('streaming window model: first/last sample, arbitrary packet cuts and 64-bit products', () => {
  assert.ok(native.includes('first = column * numerator / denominator'));
  assert.ok(native.includes('last = ((column + 1) * numerator + denominator - 1) / denominator'));
  for (const [ms, rate] of [[1, 8000], [1800000, 48000], [1800042, 44100], [1860000, 768000]]) {
    const n = waveColumns(ms), num = BigInt(ms * rate), den = BigInt(n * 1000);
    assert.ok(BigInt(n) * num + den - 1n < (1n << 63n));
    const length = Math.ceil(ms * rate / 1000);
    let frame = 0, column = 0, covered = 0, packet = 0;
    while (frame < length) {
      const end = Math.min(length, frame + [1, 1024, 4096, 17, 8191][packet++ % 5]);
      while (column < n) {
        const first = Number(BigInt(column) * num / den);
        if (first >= end) break;
        const last = Number((BigInt(column + 1) * num + den - 1n) / den);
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

test('real paint reads both extrema at 30:00 on narrow and wide canvases', () => {
  const duration = 1800000, peaks = new Float32Array(2 * waveColumns(duration));
  peaks[0] = -1; peaks[peaks.length - 1] = 1;
  for (const waveW of [176, 350, 2000]) for (const left of [0, duration - 12000]) {
    const bars = [];
    const ctx = { fillText() {}, fillRect(x, y, w, h) { if (this.fillStyle === '#699ABE') bars.push([x,y,w,h]); } };
    Object.assign(new Deck(), { active: true, ctx, peaks, duration, waveW, waveH: 100, left, span: 12000,
      startMs: 5000, endMs: 7000, cursorMs: left }).paint();
    const [, y, , h] = left ? bars.at(-1) : bars[0];
    assert.ok(h > 35 && (left ? y < 25 : y === 60), JSON.stringify({ left, waveW, h, y }));
  }
});

test('rapid switch coalesces pending requests, rejects stale and malformed envelopes', async () => {
  const d = Object.assign(new Deck(), { active: true, source: 'first', duration: 1800000, generation: 1, paint() {} });
  const old = d.envelope(1);
  for (let id = 2; id <= 100; id++) {
    d.source = String(id); d.generation = id; await d.envelope(id);
  }
  assert.equal(calls.length, 1);
  calls[0].resolve(new Float32Array(2 * waveColumns(d.duration))); await old;
  assert.equal(d.peaks, undefined);
  assert.deepEqual(calls.map(c => c.path), ['first', '100']);
  calls[1].resolve(new Float32Array(1)); await Promise.resolve();
  assert.equal(d.status, '无波形 · 仅时间轴');
  assert.equal(d.waveBusy, false);
});
