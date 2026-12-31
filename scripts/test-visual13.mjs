import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const source = readFileSync(new URL('../entry/src/main/ets/core/VisualTransform.ets', import.meta.url), 'utf8')
  .replace(/^import .*;$/gm, '');
const js = stripTypeScriptTypes(source, { mode: 'transform' });
const { visualRead, visualWrite, visualNumber, visualPan, VisualMode: Mode } =
  await import('data:text/javascript;base64,' + Buffer.from(js).toString('base64'));

const info = '[Script Info]\r\nPlayResX: 1920\r\nPlayResY: 1080\r\n[Events]\nPlayResX: 42';
const style = { name: 'Default', marginL: 30, marginR: 30, marginV: 24, angle: 3, scalex: 100, scaley: 110, alignment: 2 };
function model(text = '测试', extra = {}, script = info) {
  return visualRead(script, { text, style: 'Default', start: 0, end: 2000, effect: '', ...extra }, [style]);
}

test('script resolution, margins and effective alignment', () => {
  assert.deepEqual(model().initial, [960, 1056, 3, 100, 110, 0, 0, 1920, 1080]);
  assert.deepEqual(model('{\\an9}字', { marginR: 44 }).initial.slice(0, 2), [1876, 24]);
  assert.equal(model('a', {}, '[Script Info]\nPlayResX: 1280').height, 1024);
  assert.equal(model('a', {}, '[Script Info]').width, 384);
  assert.throws(() => model('a', {}, '[Script Info]\nPlayResY: 0'));
});

test('replace only touched tags without changing styles, inline formatting, comments or literal text', () => {
  const text = '{备注}{\\b1\\pos( 30,40)\\fr-2.5}{\\fscx88\\iclip(1,2,300,400)}甲{\\i1}乙\\N\\pos(3,4)';
  const m = model(text);
  assert.deepEqual(m.initial, [30, 40, -2.5, 88, 110, 1, 2, 300, 400]);
  assert.equal(visualWrite(m, m.initial, true), text);
  const next = m.initial.slice(); next[2] = 34; next[4] = 35; next[5] = 17;
  assert.equal(visualWrite(m, next, true), '{\\fscy35}' + text.replace('fr-2.5', 'frz34').replace('iclip(1,', 'iclip(17,'));
  assert.equal(visualWrite(m, m.initial, false), text.replace('\\iclip(1,2,300,400)', ''));
  const box = model('{\\clip(1,2,3,4)}字');
  assert.equal(visualWrite(box, box.initial, false), '字');
});

test('reject unsafe or ambiguous transformations and non-dialogue rows', () => {
  for (const tag of ['move(0,0,1,1)', 't(0,100,\\frz50)', 'rDefault', 'org(0,0)', 'clip(m 1 2 l 3 4)',
    'p1', 'frx50', 'pos(0,1)\\pos(2,3)', 'fr1\\frz4', 'clip(0,1,3,4)\\iclip(0,1,3,4)', 'pos(1,z)', 'an0']) {
    assert.throws(() => model('{\\' + tag + '}字'), tag);
  }
  assert.throws(() => model('字{\\fscy30}字'));
  assert.throws(() => model('{\\pos(1,2)'));
  for (const extra of [{ comment: true }, { end: 0 }, { effect: 'Banner' }, { style: 'Unknown' }]) {
    assert.throws(() => model('a', extra));
  }
});

test('gesture mapping uses picture bounds, not outer letterbox; scale and angle are relative', () => {
  const m = model(); Object.freeze(m.initial);
  const pan = (mode, dx, dy) => visualPan(mode, m.initial, 0, 0, dx, dy, 480, 270, m, false);
  assert.equal(visualWrite(m, pan(Mode.Position, -15, 3), false), '{\\pos(900,1068)}测试');
  assert.equal(visualWrite(m, pan(Mode.Rotate, 120, 0), false), '{\\frz93}测试');
  assert.equal(visualWrite(m, pan(Mode.Scale, 240, 0), false), '{\\fscx200\\fscy220}测试');
});

test('reverse drag creates integer bounds, corner drag keeps opposite corner', () => {
  const m = model();
  const first = visualPan(Mode.Clip, m.initial, 200, 160, -100, -120, 480, 270, m, false);
  assert.equal(visualWrite(m, first, true), '{\\clip(400,160,800,640)}测试');
  const next = visualPan(Mode.Clip, first, 100, 160, 10, -10, 480, 270, m, true);
  assert.deepEqual(next.slice(5), [440, 160, 800, 600]);
  // Grab within the corner hit slop: use the offset from that corner, not the absolute pointer.
  assert.deepEqual(visualPan(Mode.Clip, first, 105, 157, 10, -10, 480, 270, m, true), next);
});

test('invalid numeric input is never emitted', () => {
  for (const bad of ['', '-', 'Infinity', '1e9', '100001', '2,3', '0.0000001']) { assert.throws(() => visualNumber(bad)); }
  const m = model();
  for (const [field, value] of [[0, NaN], [2, Infinity], [3, 0], [4, 2001], [5, 1920], [6, 1.5]]) {
    const next = m.initial.slice(); next[field] = value;
    assert.throws(() => visualWrite(m, next, true));
  }
});

// Exercise the actual non-UI panel lifecycle. Only the platform renderer is replaced;
// no simulated result is claimed as a native libass or device test.
const ets = name => readFileSync(new URL('../entry/src/main/ets/' + name + '.ets', import.meta.url), 'utf8')
  .replace(/^import .*;$/gm, '');
const panel = ets('components/VisualPanel').split('@Builder')[0]
  .replace('@Component', '').replace('export struct', 'export class').replace(/@State |@StorageProp\(.*?\) /g, '') + '}';
const harness = [source, ets('core/SubtitleText'), panel,
  'export const frames = [];',
  'function checkedFrame(...args) { return new Promise(resolve => frames.push({ args, resolve })); }'
].join('\n');
const { VisualPanel, blankLine, frames } = await import('data:text/javascript;base64,' +
  Buffer.from(stripTypeScriptTypes(harness, { mode: 'transform' })).toString('base64'));

function open(index = 1, time = 9000) {
  const p = new VisualPanel();
  p.line = Object.freeze({ ...blankLine(), text: '字幕,原样' });
  p.styles = [style]; p.timeMs = time; p.index = index;
  p.script = info + '\r\nComment: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,备注\r\n' +
    'Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,字幕,原样\r\n' +
    'Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,尾行';
  p.aboutToAppear(); return p;
}

test('real panel state patches only the selected event, validates drafts and restores without mutating input', async () => {
  const p = open();
  assert.equal(p.blocked, '');
  p.typeValue(0, '-'); assert.ok(p.invalid);
  assert.equal(p.output, p.line.text);
  p.typeValue(0, '-13.5'); assert.equal(p.invalid, '');
  const painting = p.paint();
  const frame = frames.shift();
  assert.equal(frame.args[0], p.script.replace('字幕,原样', '{\\pos(-13.5,1056)}字幕,原样'));
  assert.deepEqual(frame.args.slice(1), [1000, 1280, 720]);
  frame.resolve(new Uint8Array()); await painting;
  assert.match(p.frameNote, /无可见字幕/);
  p.restore(); assert.equal(p.output, '字幕,原样');
  p.aboutToDisappear();
});

test('panel rejects missing events and ignores pending results after teardown', async () => {
  const bad = open(99); assert.match(bad.blocked, /未找到当前行/); bad.aboutToDisappear();
  const p = open(1, 500);
  const painting = p.paint(); const frame = frames.shift();
  assert.equal(frame.args[1], 500);
  p.aboutToDisappear(); frame.resolve(new Uint8Array()); await painting;
  assert.equal(p.frameNote, ''); assert.equal(p.captionMap, null);
});
