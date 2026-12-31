// node --test scripts/test-fonts.mjs (Node 22.13+). Run shipped task and editor logic,
// mocking only the system picker, task dispatch, UI context and native boundary.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
import { test } from 'node:test';
const read = p => readFileSync(new URL('../' + p, import.meta.url), 'utf8');
const tasks = read('entry/src/main/ets/components/DeckTasks.ets');
const editor = read('entry/src/main/ets/components/StyleEditor.ets');
const code = [
  'export const calls = [];',
  'export const nativeAegisub = { subtitleFontNames: () => \'System\', subtitleFontStore: () => \'+\' };',
  'const taskpool = { Task: class { constructor(fn, ...args) { this.run = () => fn(...args); } } };',
  'const frames = { execute: async t => t.run() };',
  'const fileUri = { FileUri: class { constructor(uri) { this.name = uri.split("/").pop(); } } };',
  'const fileIo = { OpenMode: { READ_ONLY: 4 }, openSync: (u,m) => { calls.push([u,m]); return {fd:17}; }, closeSync: f => calls.push(f.fd) };',
  'export const picker = { result: [], DocumentSelectOptions: class {}, DocumentViewPicker: class { async select() { return picker.result; } } };',
  tasks.slice(tasks.indexOf('function listFamilies(')).replaceAll('@Concurrent', ''),
  'export class Editor {',
  '  fontBusy = false; live = true; copies = []; copyIndex = 0; font = "Old"; paints = 0;',
  '  repaint() { this.paints++; }',
  '  getUIContext() { return { getHostContext: () => ({ filesDir: "/app/files" }) }; }',
  '  onFontsChanged(names) { this.notified = names; }',
  editor.slice(editor.indexOf('  private async manageFonts'), editor.indexOf('  aboutToAppear()')),
  '}'
].join('\n');
const { Editor, picker, nativeAegisub: api, calls, availableFonts, fontLibrary } = await import(
  'data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(code)).toString('base64'));
const dir = '/app/files';
test('initialization restores private catalogue before listing and preserves system fallback', async () => {
  let ready = false;
  api.subtitleFontStore = (...args) => { assert.deepEqual(args, [dir, 'list', -1]); ready = true; return '+\n1\t墨刻'; };
  api.subtitleFontNames = () => ready ? 'System\n墨刻\nSystem' : 'System';
  assert.deepEqual(await availableFonts(dir), ['System', '墨刻']);
});
test('cancel, unsupported suffix and non-picker URI never open a file', async () => {
  const editor = new Editor();
  await editor.manageFonts('add');
  assert.equal(editor.fontBusy, false);
  assert.equal(editor.font, 'Old');
  for (const uri of ['file://docs/a.ttf.exe', '/storage/a.ttf', 'https://example.com/a.otf']) {
    await assert.rejects(fontLibrary(dir, 'add', uri), /TTF/);
  }
  assert.deepEqual(calls, []);
});
test('OTF import selects the actual family, updates the parent, then removes only the slot', async () => {
  const editor = new Editor();
  const uri = 'file://docs/renamed.OTF';
  picker.result = [uri];
  let added = false;
  api.subtitleFontStore = (base, action, value) => {
    assert.equal(base, dir);
    if (action === 'add') { assert.equal(value, 17); added = true; return '+墨刻\n3\t墨刻'; }
    assert.deepEqual([action, value], ['remove', 3]); added = false; return '+';
  };
  api.subtitleFontNames = () => added ? 'System\n墨刻' : 'System';
  await editor.manageFonts('add');
  assert.deepEqual(calls.splice(0), [[uri, 4], 17]);
  assert.equal(editor.font, '墨刻');
  assert.deepEqual(editor.notified, ['System', '墨刻']);
  assert.match(editor.displayFace(), /匹配/);
  await editor.manageFonts('remove');
  assert.deepEqual(editor.notified, ['System']);
  assert.deepEqual(editor.copies, []);
  assert.equal(editor.font, '墨刻');
  assert.match(editor.displayFace(), /缺少/);
  assert.equal(editor.paints, 2);
  assert.deepEqual(calls, []);
});
test('invalid, duplicate, quota and native exceptions release the fd and preserve the draft', async () => {
  const uri = 'file://docs/a.ttf';
  picker.result = [uri];
  for (const error of ['无效字体', '已有同名字体', '超过 96 MiB', '异常']) {
    api.subtitleFontStore = () => { if (error === '异常') throw Error(error); return '-' + error; };
    const editor = new Editor();
    await editor.manageFonts('add');
    assert.equal(editor.error, error);
    assert.deepEqual(calls.splice(0), [[uri, 4], 17]);
    assert.equal(editor.font, 'Old');
    assert.equal(editor.fontBusy, false);
    assert.equal(editor.notified, undefined);
  }
});
test('corrupted private copy is removable without offering it as a face', async () => {
  api.subtitleFontStore = () => '+\n5\t';
  const editor = new Editor();
  await editor.manageFonts();
  assert.equal(editor.copySlot(), 5);
  assert.match(editor.copyChoices[0].value, /无效/);
  assert.deepEqual(editor.choices, [{ value: 'System' }]);
});
test('native wiring retains bounded private reads, validation, atomic publish and cache reset', () => {
  const store = read('native/api/agi_font_store.h');
  const render = read('native/api/agi_subtitle_render.cpp');
  for (const token of ['O_NOFOLLOW', 'O_EXCL', 'S_ISREG', 'FT_New_Memory_Face', 'FT_Get_Sfnt_Name', 'FT_Load_Glyph',
    '32 * 1024 * 1024', '96 * 1024 * 1024', 'slots = 16', 'fsync(out.fd)', 'O_DIRECTORY', 'AT_SYMLINK_NOFOLLOW',
    'renameat(folder.fd, tmp, folder.fd, target.c_str())', 'unlinkat(folder.fd, leaf(slot).c_str(), 0)']) {
    assert.ok(store.includes(token), token);
  }
  assert.ok(render.includes('state.fonts.push_back({copy.name, copy.path})'));
  assert.match(render, /store\.save\(bytes, name\).*\r?\n\s*invalidate_fonts\(s\)/);
  assert.match(render, /store\.remove\(value\).*\r?\n\s*invalidate_fonts\(s\)/);
  assert.ok(render.includes('ass_add_font(s.library, path.c_str()'));
});
