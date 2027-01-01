// Node 24: run the real transport, AVPlayer listeners and paint logic with a fake device.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const read = name => readFileSync(new URL('../entry/src/main/ets/' + name + '.ets', import.meta.url), 'utf8');
const deck = read('components/MediaDeck');
const part = (a, b) => {
  const start = deck.indexOf(a), end = deck.indexOf(b, start + a.length);
  assert.ok(start >= 0 && end > start, `missing ${a} … ${b}`);
  return deck.slice(start, end);
};
const source = [
  read('core/PlaybackRange'), read('core/FrameIndex'), read('core/MediaAnalysis'), read('core/Silence'),
  part('interface LastAudio', '@Component'),
  'export const media = { SeekMode: { SEEK_CLOSEST: 2 }, PlaybackSpeed: { SPEED_FORWARD_0_50_X: 5,',
  '  SPEED_FORWARD_0_75_X: 0, SPEED_FORWARD_1_00_X: 1 }, MediaType: { MEDIA_TYPE_AUD: 0, MEDIA_TYPE_VID: 1 },',
  '  MediaDescriptionKey: {MD_KEY_TRACK_INDEX: "index", MD_KEY_TRACK_TYPE: "type"} };',
  'const fileIo = { OpenMode: {}, async open() { return {fd: 1}; }, statSync() { return {size: 100}; } };',
  'class CanvasRenderingContext2D {} class RenderingContextSettings {} class XComponentController {}',
  'const KeyType = { Down: 0 }, KeyCode = { KEYCODE_I: "I", KEYCODE_O: "O", KEYCODE_ENTER: "ENTER", KEYCODE_DPAD_RIGHT: "RIGHT" };',
  'const image = {PixelMapFormat: {}, AlphaType: {}, createPixelMapSync() { return {}; }};',
  'const taskpool = { Task: class {} }; function indexKeys() {}',
  'export const keyWorkers = { execute: async () => ({job: 0, times: new Int32Array(0)}) };',
  'const analysis = keyWorkers;',
  'export class Deck {',
  part("@Prop @Watch('reload')", 'private pictureWidth()').replace(/@(Prop|State|Watch)(?:\('[^']*'\))?\s*/g, ''),
  part('private paintSpectrum(', '@Prop vertical'), part('private frameLabel()', 'private frameMenu()'),
  part('private keyboard(', '@Builder'),
  'invalidateFrame() {} scheduleFrame() {} clearSpectrumMap() {}',
  '}',
].join('\n');
const M = await import('data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(source)).toString('base64'));
const flush = () => new Promise(resolve => setImmediate(resolve));
async function create() {
  const events = {};
  const player = {
    state: 'prepared', currentTime: 0, selected: 3, seeks: [], speeds: [],
    on(name, fn) { events[name] = fn; },
    seek(at, mode) { assert.equal(mode, 2); this.seeks.push(at); },
    landed(at = this.seeks.at(-1)) { this.currentTime = at; events.seekDone(at); },
    async play() { this.state = 'playing'; }, async pause() { this.state = 'paused'; },
    setSpeed(mode) { this.speeds.push(mode); },
    async getTrackDescription() { return [{index: 3, type: 0}, {index: 9, type: 0}]; },
    async selectTrack(track) { this.selected = track; }, async getSelectedTracks() { return [this.selected]; }
  };
  M.media.createAVPlayer = async () => player;
  const d = Object.assign(new M.Deck(), {
    source: 'A.mp4', active: true, ready: true, startMs: 500, endMs: 1700, duration: 2000, laneId: 0,
    marks: [], notices: [], decoded: [], onMark(...args) { this.marks.push(args); },
    onMessage(s) { this.notices.push(s); }, envelope() { this.decoded.push(this.audioId); }
  });
  await d.open(d.generation);
  return {d, player, events};
}

test('rapid bilingual row changes coalesce exact seeks; space and direct navigation take priority', async t => {
  t.mock.timers.enable({apis:['setTimeout']});
  const {d,player}=await create();
  d.control('row:500');d.control('row:500');d.control('row:920');
  t.mock.timers.tick(84);assert.deepEqual(player.seeks,[]);
  t.mock.timers.tick(1);assert.deepEqual(player.seeks,[920]);player.landed();
  d.control('row:920');t.mock.timers.tick(100);assert.deepEqual(player.seeks,[920]);
  d.control('row:660');d.control('line');assert.deepEqual(player.seeks,[920,500]);
  player.landed();await flush();t.mock.timers.tick(100);
  assert.equal(player.state,'playing');assert.deepEqual(player.seeks,[920,500]);
  d.control('row:700');await flush();d.control('seek:42');t.mock.timers.tick(100);
  assert.deepEqual(player.seeks,[920,500,42]);
});

test('a stale completion or media change cannot revive a pending row seek', async t => {
  t.mock.timers.enable({apis:['setTimeout']});
  const {d,player}=await create();
  d.control('seek:100');d.control('row:700');player.landed();assert.deepEqual(player.seeks,[100]);
  d.control('row:1200');t.mock.timers.tick(85);assert.deepEqual(player.seeks,[100,1200]);
  player.landed();d.control('row:1300');d.disconnect();t.mock.timers.tick(200);
  assert.equal(d.rowTimer,-1);assert.deepEqual(player.seeks,[100,1200]);
});

test('playback ticks move the playhead without repainting the whole waveform; row watchers share a paint',async t=>{
  t.mock.timers.enable({apis:['setTimeout']});
  const {d}=await create();let paints=0;d.paint=()=>{paints++;};
  for(let i=1;i<60;i++)d.locate(i*20);assert.equal(paints,0);
  d.rowChanged();d.rangeChanged();d.rangeChanged();t.mock.timers.tick(1);assert.equal(paints,1);
});

test('edge windows clamp to the file; independent before-only / after-only, invalid input, karaoke exact', () => {
  const range = M.playbackRange;
  assert.deepEqual(range('previewIn', 50, 900, 1000, 0, 0), {from: 0, to: 450});
  assert.deepEqual(range('previewOut', 50, 900, 1000, 0, 0), {from: 500, to: 1000});
  assert.deepEqual(range('previewIn', 300, 900, 1000, 250, 0), {from: 50, to: 300});
  assert.deepEqual(range('previewOut', 300, 900, 1000, 0, 250), {from: 900, to: 1000});
  assert.deepEqual(range('line', 300, 900, 1000, 0, 0), {from: 300, to: 900});
  assert.deepEqual(range('loop', 300, 900, 1000, 10, 500), {from: 290, to: 1000});
  assert.equal(range('line', 500, 500, 1000, 0, 0), null);
  assert.equal(range('previewOut', 0, 1500, 1000, 250, 0), null);
  assert.equal(range('loop', NaN, 900, 1000, 10, 500), null);
});

test('AB uses the player clock, repeats on EOF, and halts on same-time row change during a seek', async () => {
  const {d, player, events} = await create();
  d.before = 100; d.after = 200; d.control('loop:1'); player.landed(); await flush();
  assert.deepEqual(player.seeks, [400]); assert.equal(d.until, 1900);
  player.currentTime = 1899; d.sample(player); assert.equal(d.cursorMs, 1899);
  player.currentTime = 1905; d.sample(player); await flush();
  assert.deepEqual(player.seeks, [400, 400]); player.landed(); await flush();
  player.state = 'completed'; events.stateChange('completed'); assert.equal(player.seeks.length, 3);
  d.laneId++; d.rowChanged(); player.landed(); await flush();
  assert.equal(d.loopFrom, -1); assert.equal(d.running, false); assert.notEqual(player.state, 'playing');
});

test('a loop requested before preparation cannot repeatedly seek beyond the real file', async () => {
  const {d, player} = await create(); d.ready = false; d.duration = 0;
  d.control('loop'); d.duration = 300; d.ready = true; await d.pump();
  assert.equal(d.running, false); assert.equal(d.loopFrom, -1); assert.deepEqual(player.seeks, []);
  assert.match(d.notices.at(-1), /超出/);
});

test('one-shot boundaries pause at the end, toggle and seek both cancel an active loop', async () => {
  const {d, player} = await create();
  d.control('previewIn'); assert.equal(player.seeks.at(-1), 100); player.landed(); await flush();
  player.currentTime = 910; d.sample(player); await flush();
  assert.equal(player.state, 'paused'); assert.equal(player.seeks.at(-1), 900); player.landed();
  d.control('previewOut'); assert.equal(player.seeks.at(-1), 1300); player.landed(); await flush();
  d.control('loop'); await flush(); d.control('loop'); player.landed(); await flush();
  assert.equal(d.running, false); assert.equal(d.until, -1);
  d.control('loop'); d.control('seek:260'); player.landed(); assert.equal(player.seeks.at(-1), 260);
  assert.equal(d.loopFrom, -1);
});

test('continuous marks round only for ASS, keep playing across rows, and block multi-selection edits', async () => {
  const {d, player} = await create();
  d.continuous = true; d.startMs = 0; d.control('markOut'); assert.equal(d.marks.length, 0);
  d.startMs = 500; d.control('play'); await flush();
  player.currentTime = 512; d.sample(player); d.control('markIn');
  player.currentTime = 1598; d.sample(player); d.control('markOut'); d.rowChanged();
  d.left = 0; d.span = 2000; d.startMs = 9500; d.rangeChanged();
  assert.equal(d.left, 0, "next cue must not pan away from the running playhead");
  assert.deepEqual(d.marks, [[510, 1700], [500, 1600, true]]);
  assert.equal(player.state, 'playing'); assert.deepEqual(player.seeks, []);
  d.laneMulti = true; d.control('markIn'); d.control('markOut'); assert.equal(d.marks.length, 2);
});

test('PTS stepping handles VFR, queued seeks, near-PTS rounding and position mismatch fallback', async () => {
  const {d, player} = await create();
  M.keyWorkers.execute = async () => ({job: 0, times: Int32Array.of(0, 105),
    frames: Int32Array.of(0, 42, 83, 105, 351), fps: 23.976, width: 1920, height: 1080, codec: "video/avc"});
  await d.scanKeys(d.generation, 1);
  assert.match(d.videoInfo, /1920×1080.*23.976.*avc/); assert.match(d.frameLabel(), /帧 1 /);
  d.control('frameNext:1'); d.control('frameNext:2'); player.landed();
  assert.deepEqual(player.seeks, [42, 83]); player.landed(82);
  d.control('frameNext:3'); assert.equal(player.seeks.at(-1), 105); player.landed();
  d.control('markIn'); assert.deepEqual(d.marks[0], [110, 1700]); assert.equal(d.cursorMs, 105);
  assert.equal(player.seeks.at(-1), 105);
  d.control('framePrev:4'); assert.equal(player.seeks.at(-1), 83); player.landed(0);
  assert.equal(d.frameFallback, true); assert.match(d.frameLabel(), /40 ms/);
  d.control('frameNext'); assert.equal(player.seeks.at(-1), 40); assert.match(d.notices.at(-1), /40 ms/);
});

test('unindexed source never pretends 40 ms is a frame; stale speedDone cannot affect a new player', async () => {
  const {d, events, player} = await create();
  d.control('frameNext'); assert.deepEqual(player.seeks, [40]); player.landed();
  assert.match(d.frameLabel(), /40 ms/);
  d.control('speed'); assert.equal(d.speed, 1); events.speedDone(0); assert.equal(d.speed, 0.75);
  d.control('speed'); events.speedDone(5); assert.equal(d.speed, 0.5);
  d.control('speed'); events.speedDone(1); assert.equal(d.speed, 1);
  assert.deepEqual(player.speeds, [0, 5, 1]);
  d.generation++; events.speedDone(0); assert.equal(d.speed, 1);
});

test('stale track notifications and a pending restore must not change the decoded track', async () => {
  const {d, events, player} = await create();
  await d.readTracks(player, 0); await d.switchAudio(9);
  assert.deepEqual(d.decoded, [3, 9]);
  events.trackChange(3, true); await flush(); assert.deepEqual(d.decoded, [3, 9]);
  let resolve; const selected = player.getSelectedTracks;
  player.getSelectedTracks = () => new Promise(done => { resolve = done; });
  events.trackChange(3, true); player.getSelectedTracks = selected;
  await d.switchAudio(3); resolve([9]); await flush(); assert.equal(d.audioId, 3);
  await d.switchAudio(9);
  const other = await create(); other.d.ready = false;
  other.d.control('line'); await other.d.readTracks(other.player, 0);
  assert.equal(other.player.selected, 9); assert.deepEqual(other.d.decoded, [9]);
  assert.deepEqual(other.player.seeks, [500]);
});

test('silence hints paint only the decoded prefix and never commit an edit', async () => {
  const {d} = await create(); const hints = [];
  d.ctx = {fillRect(x, y, width) { if (this.fillStyle === "#F6D582") hints.push([x, width]); }, fillText() {}};
  d.waveW = 400; d.waveH = 100; d.span = d.duration; d.peaks = new Float32Array(4000); d.peakFilled = 500;
  d.control('silence'); assert.deepEqual(hints, [[0, 100]]); assert.deepEqual(d.marks, []);
  d.control('silence'); assert.equal(hints.length, 1); assert.equal(d.quiet, undefined);
});

test('out-of-range or solitary PTS downgrade without losing decoder metadata', async () => {
  for (const frames of [Int32Array.of(0), Int32Array.of(-2, 38), Int32Array.of(0, 2000)]) {
    const {d} = await create();
    M.keyWorkers.execute = async () => ({job: 0, times: Int32Array.of(0), frames, codec: 'video/hevc'});
    await d.scanKeys(d.generation, 1); assert.equal(d.frameCount, 0); assert.match(d.videoInfo, /hevc/);
    assert.equal(d.keyCount, 1); assert.match(d.frameLabel(), /40 ms/);
  }
});

test('F keys and Alt combinations bubble; old I/O, arrows and Enter stay local', async () => {
  const {d, player} = await create();
  const key = (keyCode, alt = false) => d.keyboard({type: 0, keyCode, getModifierKeyState: ([m]) => alt && m === "Alt"});
  for (const code of ['F4', 'F5', 'F6', 'F8', 'F9', 'F10']) assert.equal(key(code), false);
  assert.equal(key('[', true), false); assert.equal(key('O', true), false); assert.equal(d.marks.length, 0);
  assert.equal(key('RIGHT'), true); assert.deepEqual(player.seeks, [40]); player.landed();
  assert.equal(key('I'), true); assert.deepEqual(d.marks, [[40, 1700]]);
  let commits = 0; d.onCommit = () => commits++; assert.equal(key('ENTER'), true); assert.equal(commits, 1);
  d.laneMulti = true; key('ENTER'); assert.equal(commits, 1);
});

test('162 vp deck keeps frequency scale and silence within the 40 vp band above the neighbor strip', async () => {
  const {d} = await create(); const drawn = [], labels = [], quiet = [];
  d.ctx = {drawImage(...args) { drawn.push(args.slice(1)); }, fillText(...args) { labels.push(args); },
    fillRect(x, y, w, h) { if (this.fillStyle === "#F6D582") quiet.push([y, h]); }};
  d.waveW = 246; d.waveH = 162 - 8 - 9 - 24 - 32 - 15; d.span = d.duration;
  d.peaks = new Float32Array(4000); d.peakFilled = 500; d.spectrumMode = true;
  d.spectrum = new Uint8Array(1600); d.spectrumFilled = d.spectrum.length;
  d.control('silence'); assert.deepEqual(drawn, [[0, 20, 246, 40]]);
  assert.ok(labels.some(([label, x, y]) => label === '0 Hz' && y < 60));
  assert.deepEqual(quiet, [[43, 2]]);
});
