// node --test scripts/test-timing14.mjs (Node 24). Exercise the production methods without an ArkUI window.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const read = name => readFileSync(new URL(`../entry/src/main/ets/${name}.ets`, import.meta.url), 'utf8');
const lane = read('components/TimingLane');
const focus = read('core/ShortcutKeys').split('export function requestKeyFocus')[1].split('function keyName')[0];
const code = [read('core/MediaAnalysis'), read('core/SubtitleText').match(/export const LAST_ASS_MS[^;]*;/)[0],
  'function requestKeyFocus' + focus,
  read('core/TimingDrag').replace(/^import .*$/gm, ''),
  'const MouseAction = { Press: 1, Move: 2, Release: 3 }, MouseButton = { Left: 1, Right: 2, Middle: 3 };',
  'const SourceType = { TouchScreen: 1 }, TouchType = { Down: 0, Move: 1, Up: 2, Cancel: 3 };',
  'const KeyType = { Down: 1 }, KeyCode = { KEYCODE_ESCAPE: 27 };',
  'class CanvasRenderingContext2D { clearRect() {} fillRect() {} fillText() {} } class RenderingContextSettings {}',
  lane.slice(lane.indexOf('const INK_IN'), lane.indexOf('  build()')).replace('@Component', '')
    .replace('export struct', 'export class').replace(/@(Prop|State|Watch\('[a-z]+'\)) /g, ''), '}',
].join('\n');
const { dragPart, DragPart, previewDrag, TimingLane } = await import('data:text/javascript;base64,' +
  Buffer.from(stripTypeScriptTypes(code, { mode: 'transform' })).toString('base64'));

const row = (id, start, end, selected = false) => ({ id, start, end, selected });
const input = { start: 1000, end: 2000, duration: 4000, part: DragPart.Move, delta: 0, tolerance: 50,
  laneId: 1, rows: [], multi: false, neighbors: true, cursor: -1, keys: new Int32Array(0) };
const drag = options => previewDrag({ ...input, ...options });

test('small grips retain a centre; offscreen boundaries do not appear at clipped edges', () => {
  const hit = (x, multi = false) => dragPart(x, 100, 106, 400, true, multi);
  assert.equal(hit(96), DragPart.Start);
  assert.equal(hit(103), DragPart.Move);
  assert.equal(hit(108), DragPart.End);
  assert.equal(hit(108, true), DragPart.None);
  assert.equal(hit(100, true), DragPart.Move);
  assert.equal(dragPart(1, -2, 400, 400, false, false), DragPart.Move);
});

test('clamp in centiseconds; never cross, stretch a move or exceed ASS/media bounds', () => {
  for (const part of [DragPart.Start, DragPart.End, DragPart.Move]) {
    for (let delta = -5000; delta < 5000; delta += 13) {
      const p = drag({ part, delta, duration: 3007, cursor: 3020, keys: Int32Array.of(990, 1998, 3006) });
      assert.ok(p.start >= 0 && p.end - p.start >= 10 && p.end <= 3000);
      assert.equal(p.start % 10 + p.end % 10, 0);
      if (part === DragPart.Move) assert.equal(p.end - p.start, 1000);
      if (part === DragPart.Start) assert.equal(p.end, 2000);
      if (part === DragPart.End) assert.equal(p.start, 1000);
    }
  }
  assert.equal(drag({ duration: 0, delta: 40_000_000 }).end, 35_999_990);
  assert.equal(drag({ duration: 900 }), undefined);
  assert.equal(drag({ delta: NaN }), undefined);
});

test('nearest target wins across both edges; reject self, disabled or illegal snap', () => {
  const options = { rows: [row(1, 1090, 2090), row(2, 2100, 2300)], delta: 90, cursor: 1120,
    keys: Int32Array.of(100, 2000, 2138) };
  assert.equal(drag(options).source, '第3行入点');
  assert.equal(drag(options).conflict, false);
  assert.equal(drag({ ...options, neighbors: false }).source, '播放头');
  assert.equal(drag({ ...options, neighbors: false }).conflict, true);
  const key = drag({ ...options, neighbors: false, cursor: -1 });
  assert.equal(key.source, '关键帧');
  assert.equal(key.end, 2140);
  assert.equal(drag({ part: DragPart.End, delta: -990, cursor: 1000 }).source, '');
  assert.equal(drag({ delta: 500, keys: Int32Array.of(1494, 1600) }).start, 1490);
});

test('multi-selection clamps the group, excludes selected targets and disables resizing', () => {
  const options = { multi: true, rows: [row(0, 200, 800, true), row(2, 2150, 3800, true)] };
  assert.equal(drag({ ...options, delta: -900 }).delta, -200);
  assert.equal(drag({ ...options, delta: 800 }).delta, 200);
  assert.equal(drag({ ...options, delta: 160 }).delta, 160);
  assert.equal(drag({ ...options, delta: 160 }).conflict, false);
  assert.equal(drag({ ...options, part: DragPart.Start }), undefined);
});

function makeLane() {
  const log = [];
  const record = kind => (...args) => log.push([kind, ...args]);
  const ui = Object.assign(new TimingLane(), { w: 400, h: 96, startMs: 1000, endMs: 2000, duration: 4000,
    getUIContext: () => ({ getFocusController: () => ({requestFocus: id => { ui.focusTarget = id; }}) }),
    laneId: 1, span: 4000, laneRows: [row(2, 2500, 3000)], cursorMs: 1450,
    onSeek: record('seek'), onDragMark: record('drag'), onMouseMark: record('mark'), onLaneSelect: record('select') });
  const mouse = (action, x, y = 45, button = 1, alt = false) => ui.mouse({ action, x, y, button, getModifierKeyState: () => alt });
  const touch = (type, x, y = 45) => ui.touch({ source: 1, type, touches: [], changedTouches: [{ x, y }] });
  return { ui, log, mouse, touch };
}

test('stationary mouse left/right, ruler, middle, touch and neighbour keep distinct actions', () => {
  const { mouse, touch, log } = makeLane();
  mouse(1, 100); mouse(3, 100); mouse(1, 160, 45, 2); mouse(1, 50, 10); mouse(3, 50, 10);
  mouse(1, 200, 55, 3); touch(0, 150); touch(2, 151); touch(0, 270, 90); touch(2, 270, 90);
  assert.deepEqual(log, [['mark', 1000, true], ['mark', 1600, false], ['seek', 500], ['seek', 2000],
    ['seek', 1510], ['select', 2]]);
});

test('preview is transient, release commits once, Alt and one-shot bypass work', () => {
  const { mouse, touch, log, ui } = makeLane();
  mouse(1, 150); mouse(2, 175); mouse(2, 197);
  assert.equal(ui.focusTarget,'timingWave');
  assert.equal(ui.preview.start, 1450);
  assert.deepEqual(log, []);
  mouse(3, 197); mouse(3, 197);
  mouse(1, 100); mouse(3, 147, 45, 1, true);
  ui.bypass = true; touch(0, 200); touch(1, 248); touch(2, 248);
  assert.equal(ui.bypass, false);
  touch(0, 200); touch(2, 248);
  assert.deepEqual(log, [['drag', 1450, 2450, true], ['drag', 1470, 2000, false],
    ['drag', 1000, 2480, false], ['drag', 1000, 2500, false]]);
});

test('waveform touch and mouse focus the keyboard layer rather than the drawing canvas', () => {
  const surface = lane.slice(lane.indexOf("Text('').id('timingWave')"),lane.indexOf('      if (!this.dragging) {',lane.indexOf('  build() {')));
  assert.ok(surface.includes('.focusable(true)') && surface.includes('.onKeyPreIme('));
  assert.ok(surface.includes('.onTouch(') && surface.includes('.onMouse('));
  const { ui, touch, mouse } = makeLane();
  touch(0, 130); assert.equal(ui.focusTarget,'timingWave'); touch(3, 130);
  ui.focusTarget='';mouse(1, 120, 15, 2);assert.equal(ui.focusTarget,'timingWave');
});

test('cancel, Escape, vertical exit, stale release and zero delta never mutate', () => {
  const { mouse, touch, log, ui } = makeLane();
  touch(0, 100); touch(1, 140); touch(3, 140); touch(2, 140);
  mouse(1, 100); mouse(2, 140); assert.equal(ui.keyboard({ type: 1, keyCode: 27 }), true); mouse(3, 140);
  touch(0, 200); touch(1, 220, 120); touch(2, 220);
  ui.cursorMs = 1010;
  mouse(1, 150); mouse(2, 180); mouse(3, 150);
  mouse(1, 150); mouse(2, 180); ui.reset(); mouse(3, 180);
  assert.deepEqual(log, []);
});

test('compact strip, group move, original keyboard route and all three menu toggles', () => {
  const { ui, mouse, touch, log } = makeLane();
  ui.h = 48; ui.laneMulti = true;
  touch(0, 270, 44); touch(2, 270, 44);
  mouse(1, 100, 28); mouse(3, 140, 28);
  mouse(1, 210, 28, 2);
  assert.deepEqual(log, [['select', 2], ['drag', 1450, 2450, true], ['seek', 2100]]);
  ui.onWaveKey = e => e.keyCode === 42;
  assert.equal(ui.keyboard({ type: 1, keyCode: 42 }), true);
  assert.equal(ui.keyboard({ type: 1, keyCode: 43 }), false);
  ui.getKeys = () => Int32Array.of(1430);
  for (const item of ui.menu().slice(0, 3)) item.action();
  mouse(1, 150, 28); mouse(3, 192, 28);
  assert.deepEqual(log.at(-1), ['drag', 1420, 2420, true]);
});
