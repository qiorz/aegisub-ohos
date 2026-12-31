import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const read = name => readFileSync(new URL(`../entry/src/main/ets/${name}.ets`, import.meta.url), 'utf8');
const modules = ['core/SrtImport', 'core/SubtitleText', 'core/CompareDocument', 'core/CompareWindow'];
const code = modules.map(read).join('\n').replace(/^import .*;|^@Concurrent/gm, '');
const util = { TextDecoder: { create: (enc, opts) => {
  const d = new TextDecoder(enc, opts);
  return { decodeToString: bytes => d.decode(bytes) };
} } };
const state = {};
const fileIo = {
  OpenMode: { READ_ONLY: 1 },
  openSync(uri, mode) {
    assert.equal(mode, this.OpenMode.READ_ONLY);
    state.offset = 0;
    return { fd: 42 };
  },
  statSync: () => ({ size: state.size ?? state.bytes.length }),
  readSync(fd, block, options) {
    const bytes = state.bytes.subarray(state.offset, state.offset + Math.min(7, options.length));
    new Uint8Array(block).set(bytes);
    state.offset += bytes.length;
    return bytes.length;
  },
  closeSync() { state.closed++; }
};
const taskpool = {
  Task: class { constructor(fn, ...args) { this.run = () => fn(...args); } },
  execute: task => task.run()
};
const picker = {
  DocumentSelectOptions: class {},
  DocumentViewPicker: class { select(options) { state.options = options; return state.uris; } }
};
const fileUri = { FileUri: class { constructor(uri) { this.name = uri; } } };
const window = { findWindow: () => state.parent };
class LocalStorage { setOrCreate(key, doc) { this[key] = doc; } }
globalThis.__compare = { util, fileIo, picker, fileUri, taskpool, window, LocalStorage };
const shim = 'const { util, fileIo, picker, fileUri, taskpool, window, LocalStorage } = globalThis.__compare;\n';
const source = Buffer.from(shim + stripTypeScriptTypes(code));
const { parseCompare, compareMatch, pickCompare, openCompare } = await import('data:text/javascript;base64,' + source.toString('base64'));

const ass = Buffer.from([
  '[Script Info]', 'Title: 不应成为事件', '[Events]',
  'Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text',
  'Dialogue: 0,0:00:01.12,0:00:03.00,Default,甲,0,0,0,,{\\b1}Hello,字幕\\N下一行',
  'Comment: 0,0:00:04.00,0:00:05.00,Aside,乙,0,0,0,,hello again',
  '[Fonts]', 'Dialogue: ignore'
].join('\r\n'));
const doc = parseCompare('test.ASS', ass);

test('ASS preserves commas, comments and metadata; search wraps in both directions', () => {
  assert.equal(doc.cues.length, 2);
  assert.equal(doc.cues[0].text, 'Hello,字幕\n下一行');
  assert.match(doc.cues[1].label, /注释.*乙/);
  assert.equal(compareMatch(doc.cues, 'hello', -1, -1), 1);
  assert.equal(compareMatch(doc.cues, 'HELLO', 1, 1), 0);
  assert.equal(compareMatch(doc.cues, '甲', 1, -1), 0);
  assert.equal(compareMatch(doc.cues, '04.00', -1, 1), 1);
  assert.equal(compareMatch(doc.cues, 'absent', 1, -1), -1);
  assert.equal(compareMatch(doc.cues, '', -1, 1), -1);
});

test('SSA Marked and nonstandard field order in UTF-16LE', () => {
  const data = Buffer.from('\uFEFF[events]\nFormat: Marked,End,Start,Text\nDialogue: Marked=0,0:00:03.00,0:00:01.10,对照', 'utf16le');
  const row = parseCompare('b.ssa', data).cues[0];
  assert.equal(row.time, '0:00:01.10 – 0:00:03.00');
  assert.equal(row.text, '对照');
});

test('SRT retains milliseconds, literals and multiple lines; invalid files reject', () => {
  const data = Buffer.from('1\n00:00:00,123 --> 00:00:03.456\n{literal}\nsecond');
  const row = parseCompare('x.srt', data).cues[0];
  assert.equal(row.time, '0:00:00.123 – 0:00:03.456');
  assert.equal(row.text, '{literal}\nsecond');
  assert.throws(() => parseCompare('x.ass', data));
  assert.throws(() => parseCompare('x.txt', ass));
  assert.throws(() => parseCompare('x.srt', ass));
});

test('picker cancellation, short reads, size cap and truncated reads close all handles', async () => {
  state.closed = 0;
  state.uris = [];
  assert.equal(await pickCompare({}), null);
  assert.equal(state.options.maxSelectNumber, 1);
  state.uris = ['test.ASS'];
  state.bytes = ass;
  assert.deepEqual(await pickCompare({}), doc);
  state.size = ass.length + 1;
  await assert.rejects(pickCompare({}), /完整读取/);
  state.size = 32 * 1024 * 1024 + 1;
  await assert.rejects(pickCompare({}), /32 MB/);
  assert.equal(state.closed, 3);
});

test('non-modal child loads isolated document; failure at each step returns fallback and cleans up', async () => {
  const steps = ['create', 'resize', 'move', 'load', 'show'];
  for (const fail of [...steps, null]) {
    const events = [];
    function step(name) { events.push(name); if (name === fail) throw new Error(name); }
    const child = {
      resize() { step('resize'); }, moveWindowToGlobal() { step('move'); },
      loadContent(page, storage) { assert.equal(page, 'pages/Compare'); assert.equal(storage.compareDocument, doc); step('load'); },
      showWindow() { step('show'); }, destroyWindow() { step('destroy'); }
    };
    state.parent = {
      getGlobalRect: () => ({ left: 0, top: 0, width: 1000, height: 600 }),
      createSubWindowWithOptions(name, options) {
        assert.equal(options.isModal, false); step('create'); return child;
      }
    };
    assert.equal(await openCompare('main', doc), fail ? null : child);
    const expected = fail ? steps.slice(0, steps.indexOf(fail) + 1) : steps;
    if (fail && fail !== 'create') expected.push('destroy');
    assert.deepEqual(events, expected);
  }
});

test('compare has no native editor, document cache or save dependencies', () => {
  for (const name of ['core/CompareWindow', 'core/CompareDocument', 'pages/Compare', 'components/ComparePanel']) {
    assert.doesNotMatch(read(name), /AegisubCore|DocumentStore|EditSession|fileIo\.(write|unlink|truncate)|nativeAegisub/);
  }
});
