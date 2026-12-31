import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const read = path => readFileSync(new URL(`../entry/src/main/ets/${path}.ets`, import.meta.url), 'utf8');
// Exercise the production controller through its first @Builder, not a second JS implementation.
const panel = read('components/BilingualPanel').split('  @Builder')[0]
  .replace('@Component', '').replace('export struct', 'export class').replace(/@State |@StorageProp\(.*?\) /g, '') + '}';
const code = [read('core/SubtitleText'), read('core/Bilingual'), panel].join('\n').replace(/^import .*;/gm, '');
const calls = [];
let file;
let onPick;
let answer = 1;
class DocumentStore {
  async pickImport() { onPick?.(); return file; }
  removeImport(path) { calls.push(['clean', path]); }
}
class AegisubCore {
  static isolated() { return new AegisubCore(); }
  openFile(path) { calls.push(['open', path]); if (file.fail) throw new Error('parse'); }
  lines() { return file.lines; }
}
globalThis.__bi13 = { DocumentStore, AegisubCore };
const shim = 'const { DocumentStore, AegisubCore } = globalThis.__bi13;\n';
const { BilingualDraft, BilingualPanel, bilingualOptions, bilingualText, blankLine, plainDialogue, exportSrt } =
  await import('data:text/javascript;base64,' + Buffer.from(shim + stripTypeScriptTypes(code)).toString('base64'));
delete globalThis.__bi13;

const line = (id, start, text, props = {}) => Object.freeze({ ...blankLine(), id, start, end: start + 990, text, ...props });
const out = (order = 0, dropMissing = false, appendExtra = false) => ({ order, dropMissing, appendExtra });
const time = (offset = 0, tolerance = 300) => bilingualOptions(true, String(offset), String(tolerance));
const row = offset => bilingualOptions(false, String(offset), '');
const ids = draft => draft.pairs.map(p => p.target);
const main = Object.freeze([line(41, 3000, '三'), line(5, 900, '旁注', { comment: true }),
  line(7, 1000, '{\\i1}一', { actor: 'A', marginL: 9, style: 'S', layer: 2, effect: 'fx' }),
  line(13, 2000, '二'), line(8, 100, '{\\p1}m 10 10 l 20 20')]);
const other = Object.freeze([line(0, 900, '{\\b1}one'), line(1, 1500, 'note', { comment: true }),
  line(2, 1900, 'two'), line(3, 2900, 'three'), line(4, 3900, 'four')]);

test('signed offsets, inclusive tolerance, reject fractional and invalid parameters', () => {
  for (const bad of ['', ' ', '1.5', '1e2', '36000000', '--1']) assert.throws(() => row(bad), /偏移/);
  for (const bad of ['', '-1', '300.1', '36000000']) assert.throws(() => bilingualOptions(true, '+2', bad), /容差/);
  const d = new BilingualDraft(main);
  d.align(other, time(-1, 100));
  assert.equal(d.matched, 0);
  d.align(other, time(0, 100));
  assert.deepEqual(ids(d), [3, 0, 2]);
  d.align(other, time(100, 0));
  assert.deepEqual(ids(d), [3, 0, 2]);
  assert.deepEqual(d.extras, [4]);
});

test('ordered time matching skips a near miss, keeps equal-start order and never reuses a translation', () => {
  const d = new BilingualDraft([line(1, 900, 'x'), line(2, 1000, 'y'), line(3, 1000, 'z')]);
  d.align([line(12, 1000, 'a'), line(13, 1000, 'b')], time());
  assert.deepEqual(ids(d), [-1, 0, 1]);
  d.align([line(1, 850, 'skip'), line(2, 900, 'a')], time());
  assert.deepEqual(ids(d), [1, -1, -1]);
});

test('row offsets count only dialogue; append uses negative new ids and correct time base', () => {
  const d = new BilingualDraft(main);
  d.align(other, row(1));
  assert.deepEqual(ids(d), [-1, 0, 2]);
  assert.deepEqual(d.extras, [3, 4]);
  const result = d.render(1, out(2, true, true));
  assert.deepEqual(result.rows.map(r => r.id), [5, 7, 13, 8, -1, -1]);
  assert.equal(result.index, 1);
  assert.equal(result.added, 2);
  assert.equal(result.dropped, 1);
  assert.equal(result.rows[4].start, 2900);
  d.align(other, row(-1));
  assert.deepEqual(ids(d), [2, 3, 4]);
  d.align(other, time(100));
  assert.equal(d.render(0, out(0, false, true)).rows.at(-1).start, 4000);
});

test('text, styles, comments, drawing and source identity survive output; no mutation on either side', () => {
  const d = new BilingualDraft(main);
  d.align(other, time());
  const result = d.render(1, out());
  assert.deepEqual(result.rows[2], { ...main[2], text: '{\\i1}一\\None' });
  assert.deepEqual(result.rows[1], main[1]);
  assert.deepEqual(result.rows[4], main[4]);
  result.rows.forEach((r, i) => assert.notEqual(r, main[i]));
  assert.equal(d.render(1, out(1)).rows[2].text, 'one\\N{\\i1}一');
  assert.equal(d.render(1, out(2)).rows[2].text, 'one');
  assert.match(exportSrt(result.rows), /一\r\none/);
});

test('translate directly, edit either side, wrap missing, rematch without losing original edits', () => {
  const d = new BilingualDraft(main);
  assert.equal(d.missing, 3);
  d.edit(0, '改三', 'three');
  d.edit(2, '二', '2');
  assert.equal(d.nextMissing(2), 1);
  d.edit(1, '一', 'one');
  assert.equal(d.nextMissing(2), -1);
  d.edit(1, '一', '  ');
  assert.equal(d.missing, 1);
  assert.equal(d.render(1, out(2)).rows[2].text, '一');
  d.align(other, row(0));
  assert.equal(d.render(0, out()).rows[0].text, '改三\\None');
  assert.throws(() => d.align([main[1]], row(0)), /没有可匹配/);
  assert.deepEqual(ids(d), [0, 2, 3]);
});

test('literal translated braces, backslashes and actual line breaks round trip safely', () => {
  const literal = '{\\b1}A\\N\\n\\h\r\nB';
  const text = bilingualText('x', literal, out(2));
  assert.equal(plainDialogue(text), literal.replace('\r\n', '\n'));
  assert.equal(bilingualText('A\rB', 'C\nD', out()), 'A\\NB\\NC\\ND');
  assert.throws(() => bilingualText('', 'bad\0', out()), /空字符/);
});

test('rejects empty output or invalid appended timing without damaging the draft', () => {
  const d = new BilingualDraft(main);
  assert.throws(() => d.render(1, out(2, true)), /没有可输出/);
  d.align(other, time(-2000, 0));
  assert.throws(() => d.render(1, out(1, false, true)), /时间无效/);
  assert.deepEqual(d.render(1, out()).rows, main);
});

function createPanel() {
  const p = new BilingualPanel();
  p.data = main;
  p.current = 2;
  p.getUIContext = () => ({ getHostContext: () => ({}), getPromptAction: () => ({ showDialog: async () => ({ index: answer }) }) });
  p.aboutToAppear();
  return p;
}

test('isolated import cleans temporary files on success, parse failure, empty and disposed; cancellation leaves edits', async () => {
  const p = createPanel();
  file = { name: 'B.srt', path: 'cache.ass', lines: other };
  await p.matchTranslation(true);
  assert.deepEqual(calls.splice(0), [['open', 'cache.ass'], ['clean', 'cache.ass']]);
  assert.equal(p.translated, 'one');
  p.edit('改', 'done');
  answer = 0;
  await p.matchTranslation(true);
  assert.equal(calls.length, 0);
  answer = 1;
  file = null;
  await p.matchTranslation(true);
  assert.equal(calls.length, 0);
  for (const fail of [true, false]) {
    file = { name: 'broken.ssa', path: 'temp.ssa', fail, lines: [] };
    await p.matchTranslation(true);
    assert.ok(p.error);
    assert.deepEqual(calls.splice(0), [['open', 'temp.ssa'], ['clean', 'temp.ssa']]);
  }
  file = { name: 'x.ass', path: 'x.ass', lines: other };
  const opened = new Promise(resolve => { onPick = resolve; });
  const request = p.matchTranslation(true);
  await opened;
  onPick = undefined;
  p.aboutToDisappear();
  await request;
  assert.deepEqual(calls.splice(0), [['open', 'x.ass'], ['clean', 'x.ass']]);
  assert.equal(p.name, 'B.srt');
  assert.equal(p.translated, 'done');
});

test('unchanged TextArea events on mount and navigation do not prompt for discard', async () => {
  const p = createPanel(); let closed = 0;
  p.close = () => closed++; answer = 0;
  p.edit(p.original, p.translated); p.select(2); p.edit(p.original, p.translated);
  assert.equal(p.edited, false); assert.equal(p.translatedEdited, false);
  await p.dismiss(); assert.equal(closed, 1);
});

test('controller changes stay private until one confirmed apply; cancellation and failed commit retain edits', async () => {
  const p = createPanel();
  let closed = 0;
  p.close = () => closed++;
  p.edit('修订', 'translated');
  p.select(2);
  p.jump = '2';
  p.go();
  assert.equal(p.preview(), '修订\ntranslated');
  p.apply = (...args) => calls.push(args);
  answer = 0;
  await p.dismiss();
  assert.equal(closed, 0);
  await p.submit();
  assert.equal(calls.length, 0);
  answer = 1;
  p.pending = true;
  await p.submit();
  assert.equal(calls.length, 0);
  p.pending = false;
  await p.submit();
  assert.equal(calls.length, 1);
  const [rows, index, label] = calls.pop();
  assert.equal(index, 2);
  assert.equal(rows[index].text, '修订\\Ntranslated');
  assert.match(label, /双语/);
  p.apply = () => { throw new Error('commit failed'); };
  await p.submit();
  assert.match(p.error, /commit failed/);
  assert.equal(p.translated, 'translated');
  assert.equal(p.busy, false);
});

test('revert matching parameters without clobbering edits; refresh same-size unmatched preview', async () => {
  const p = createPanel();
  file = { name: 'a.ass', path: 'a.ass', lines: other };
  await p.matchTranslation(true);
  assert.match(p.extraCaption, /four/);
  file = { name: 'b.ass', path: 'b.ass', lines: [...other.slice(0, -1), line(99, 4000, 'replacement')] };
  await p.matchTranslation(true);
  assert.match(p.extraCaption, /replacement/);
  p.edit('改', 'private');
  p.byTime = false;
  p.offsetInput = '1';
  p.pending = true;
  p.restoreOptions();
  assert.equal(p.byTime, true);
  assert.equal(p.offsetInput, '0');
  assert.equal(p.pending, false);
  assert.equal(p.translated, 'private');
  calls.length = 0;
});

test('large drafts match in chronological order without reordering native ids', () => {
  const rows = Array.from({ length: 20000 }, (_, i) => line(i, i * 100, `line${i}`));
  const d = new BilingualDraft(rows);
  d.align(rows.slice().reverse(), time(0, 0));
  assert.equal(d.matched, rows.length);
  assert.deepEqual(d.render(0, out(2)).rows, rows);
});
