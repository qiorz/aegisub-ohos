// node scripts/test-srt-store.mjs — DocumentStore/EditSession SRT flow against a mocked fileIo/picker.
// The mock mirrors the HarmonyOS CoreFileKit calls used by these classes; it does not replace device testing.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { randomUUID } from 'node:crypto';
import { stripTypeScriptTypes } from 'node:module';
import { readFileSync } from 'node:fs';

const pickerState = { select: [], save: [], lastSelectOptions: null, lastSaveOptions: null };
globalThis.__srtMock = { fs, path, pickerState, randomUUID };

const preamble = `
const mock = globalThis.__srtMock;
const fs = mock.fs;
const path = mock.path;
const pickerState = mock.pickerState;
const OM = { READ_ONLY: 1, WRITE_ONLY: 2, READ_WRITE: 4, CREATE: 8, TRUNC: 16 };
let nextFd = 1;
const handles = new Map();
function viewOf(buffer) {
  if (buffer instanceof ArrayBuffer) return new Uint8Array(buffer);
  return new Uint8Array(buffer.buffer, buffer.byteOffset, buffer.byteLength);
}
function openPath(p, mode) {
  let flags = 'r';
  if (mode & OM.READ_WRITE) flags = 'r+';
  else if (mode & OM.WRITE_ONLY) flags = (mode & (OM.TRUNC | OM.CREATE)) ? 'w' : 'r+';
  const fd = fs.openSync(String(p), flags);
  handles.set(fd, { path: String(p), pos: 0 });
  return { fd: fd };
}
function doRead(fd, buffer, options) {
  const h = handles.get(fd);
  if (!h) throw new Error('bad fd ' + fd);
  const view = viewOf(buffer);
  const length = options && options.length !== undefined ? Math.min(options.length, view.length) : view.length;
  const offset = options && options.offset !== undefined ? options.offset : h.pos;
  const count = fs.readSync(fd, view, 0, length, offset);
  h.pos = offset + count;
  return count;
}
function doWrite(fd, buffer) {
  const h = handles.get(fd);
  if (!h) throw new Error('bad fd ' + fd);
  const view = viewOf(buffer);
  const count = fs.writeSync(fd, view, 0, view.length, h.pos);
  h.pos += count;
  return count;
}
const fileIo = {
  OpenMode: OM,
  openSync(p, mode) { return openPath(p, mode); },
  open(p, mode) { return Promise.resolve(openPath(p, mode)); },
  readSync(fd, buffer, options) { return doRead(fd, buffer, options); },
  read(fd, buffer, options) { return Promise.resolve(doRead(fd, buffer, options)); },
  writeSync(fd, buffer) { return doWrite(fd, buffer); },
  write(fd, buffer) { return Promise.resolve(doWrite(fd, buffer)); },
  lseek(fd, pos) { const h = handles.get(fd); if (h) h.pos = pos; return pos; },
  statSync(arg) { return typeof arg === 'number' ? fs.fstatSync(arg) : fs.statSync(String(arg)); },
  stat(arg) { return Promise.resolve(fileIo.statSync(arg)); },
  closeSync(file) { handles.delete(file.fd); fs.closeSync(file.fd); },
  close(file) { return Promise.resolve(fileIo.closeSync(file)); },
  fsyncSync() {},
  fsync() { return Promise.resolve(); },
  truncate(fd, len) { return Promise.resolve(fs.ftruncateSync(fd, len)); },
  copyFile(srcFd, dest) { const h = handles.get(srcFd); fs.copyFileSync(h.path, String(dest)); return Promise.resolve(); },
  unlinkSync(p) { fs.unlinkSync(String(p)); },
  accessSync(p) { return fs.existsSync(String(p)); },
  renameSync(a, b) { fs.renameSync(String(a), String(b)); },
  mkdirSync(p) { fs.mkdirSync(String(p), { recursive: true }); }
};
const util = {
  generateRandomUUID: () => mock.randomUUID(),
  TextEncoder: class { encodeInto(text) { return new TextEncoder().encode(text); } },
  TextDecoder: { create: (enc, opts) => { const d = new TextDecoder(enc, opts); return { decodeToString: (b) => d.decode(b) }; } }
};
class FileUri {
  constructor(uri) {
    const raw = String(uri);
    this.path = raw.startsWith('file://') ? raw.slice(7) : raw;
    this.name = path.basename(this.path);
  }
}
const fileUri = { FileUri: FileUri };
const picker = {
  DocumentSelectOptions: class { constructor() { this.maxSelectNumber = 1; this.fileSuffixFilters = []; } },
  DocumentSaveOptions: class { constructor() { this.newFileNames = []; this.fileSuffixChoices = []; } },
  DocumentViewPicker: class {
    async select(options) { pickerState.lastSelectOptions = options; return pickerState.select.slice(); }
    async save(options) { pickerState.lastSaveOptions = options; return pickerState.save.slice(); }
  }
};
const common = {};
`;

const coreDir = new URL('../entry/src/main/ets/core/', import.meta.url);
const source = ['SrtImport.ets', 'SubtitleText.ets', 'EditSession.ets', 'DocumentStore.ets']
  .map(file => readFileSync(new URL(file, coreDir), 'utf8').replace(/^import .*;$/gm, '')).join('\n');
const mod = await import('data:text/javascript;base64,' +
  Buffer.from(preamble + stripTypeScriptTypes(source)).toString('base64'));
const { DocumentStore, EditSession } = mod;

const utf8 = (s) => new TextEncoder().encode(s);
const gbk = (b64) => new Uint8Array(Buffer.from(b64, 'base64'));
const GBK_SRT = 'MQ0KMDA6MDA6MDEsMDAwIC0tPiAwMDowMDowMiw1MDANCsTjusOjrMrAveejodXiyse88szl1tDOxNfWxLuhow0K';

function workspace(t) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'muke-srt-')).replace(/\\/g, '/');
  t.after(() => fs.rmSync(root, { recursive: true, force: true }));
  const cache = root + '/cache';
  const files = root + '/files';
  fs.mkdirSync(cache, { recursive: true });
  fs.mkdirSync(files, { recursive: true });
  pickerState.select = []; pickerState.save = []; pickerState.lastSelectOptions = null; pickerState.lastSaveOptions = null;
  const context = { cacheDir: cache, filesDir: files };
  return { root, cache, files, context, store: new DocumentStore(context, files) };
}

test('prepareLocalFile：SRT 转 ASS 缓存、保留原稿、清理、GBK 与异常', (t) => {
  const w = workspace(t);
  const srt = path.join(w.root, 'source.srt');
  const body = '1\r\n00:00:01,235 --> 00:00:02,500\r\n你好，{世界} \\N\r\n<i>斜体</i> &amp; 第二行\r\n';
  fs.writeFileSync(srt, body);
  const original = fs.readFileSync(srt);
  const input = w.store.prepareLocalFile(srt, 'sample.srt', srt);
  assert.equal(input.name, 'sample.srt');
  assert.equal(input.uri, srt);
  assert.ok(input.path.startsWith(w.cache + '/import-'));
  assert.ok(input.path.endsWith('.ass'));
  assert.ok(fs.existsSync(input.path));
  const ass = fs.readFileSync(input.path, 'utf8');
  assert.ok(ass.includes('Dialogue: 0,0:00:01.24,0:00:02.50,Default,,0,0,0,,你好，\\{世界\\} \\\u200BN\\N{\\i1}斜体{\\i0} & 第二行'));
  assert.deepEqual(fs.readFileSync(srt), original);
  assert.deepEqual(fs.readdirSync(w.root).filter(n => n.endsWith('.srt')), ['source.srt']);
  assert.deepEqual(fs.readdirSync(w.cache), [path.basename(input.path)]);
  w.store.removeImport(input.path);
  assert.ok(!fs.existsSync(input.path));
  assert.deepEqual(fs.readFileSync(srt), original);

  const gbkPath = path.join(w.root, 'gbk.srt');
  fs.writeFileSync(gbkPath, gbk(GBK_SRT));
  const gbkBytes = fs.readFileSync(gbkPath);
  const gbkInput = w.store.prepareLocalFile(gbkPath);
  assert.equal(gbkInput.name, 'gbk.srt');
  assert.equal(gbkInput.uri, gbkPath);
  assert.ok(fs.readFileSync(gbkInput.path, 'utf8').includes('你好，世界！这是简体中文字幕。'));
  assert.deepEqual(fs.readFileSync(gbkPath), gbkBytes);
  w.store.removeImport(gbkInput.path);

  const assPath = path.join(w.root, 'plain.ass');
  const assSource = '[Script Info]\r\nScriptType: v4.00+\r\n[Events]\r\n';
  fs.writeFileSync(assPath, assSource);
  const assInput = w.store.prepareLocalFile(assPath);
  assert.ok(assInput.path.endsWith('.ass') && assInput.path !== assPath);
  assert.equal(fs.readFileSync(assInput.path, 'utf8'), assSource);
  assert.equal(fs.readFileSync(assPath, 'utf8'), assSource);
  w.store.removeImport(assInput.path);
  assert.ok(fs.existsSync(assPath));

  const badPath = path.join(w.root, 'bad.srt');
  fs.writeFileSync(badPath, '1\r\n00:00:01,000 --> 00:00:00,500\r\nbad\r\n');
  const before = fs.readdirSync(w.cache);
  assert.throws(() => w.store.prepareLocalFile(badPath, 'bad.srt'), /SRT 导入失败：第 1 条字幕结束时间早于开始时间/);
  assert.deepEqual(fs.readdirSync(w.cache), before);
  assert.throws(() => w.store.prepareLocalFile(path.join(w.root, 'missing.srt')), /SRT 导入失败：无法读取字幕文件/);
  assert.deepEqual(fs.readdirSync(w.cache), before);
  const txt = path.join(w.root, 'note.txt'); fs.writeFileSync(txt, 'x');
  assert.throws(() => w.store.prepareLocalFile(txt), /请选择 ASS、SSA 或 SRT 字幕/);
  const big = path.join(w.root, 'empty.srt'); fs.writeFileSync(big, '');
  assert.throws(() => w.store.prepareLocalFile(big), /SRT 导入失败：SRT 文件为空/);
  assert.deepEqual(fs.readdirSync(w.cache), before);
});

test('pickImport：接受 .srt 并返回转换后的缓存 ASS，失败不留缓存，取消返回 null', async (t) => {
  const w = workspace(t);
  const srt = path.join(w.root, 'picked.srt');
  fs.writeFileSync(srt, '1\r\n00:00:01,000 --> 00:00:02,000\r\n选中字幕\r\n');
  const original = fs.readFileSync(srt);
  pickerState.select = [srt];
  const input = await w.store.pickImport();
  assert.ok(pickerState.lastSelectOptions.fileSuffixFilters[0].includes('.srt'));
  assert.equal(input.name, 'picked.srt');
  assert.equal(input.uri, srt);
  assert.ok(input.path.endsWith('.ass') && input.path.startsWith(w.cache + '/import-'));
  assert.ok(fs.readFileSync(input.path, 'utf8').includes('选中字幕'));
  assert.deepEqual(fs.readFileSync(srt), original);
  assert.deepEqual(fs.readdirSync(w.cache), [path.basename(input.path)]);
  w.store.removeImport(input.path);
  assert.deepEqual(fs.readdirSync(w.cache), []);

  pickerState.select = [];
  assert.equal(await w.store.pickImport(), null);

  const bad = path.join(w.root, 'bad.srt');
  fs.writeFileSync(bad, '1\r\n00:00:01 --> 00:00:02\r\n');
  pickerState.select = [bad];
  await assert.rejects(() => w.store.pickImport(), /SRT 导入失败：第 2 行时间轴格式不正确/);
  assert.deepEqual(fs.readdirSync(w.cache), []);

  const txt = path.join(w.root, 'x.txt'); fs.writeFileSync(txt, 'x');
  pickerState.select = [txt];
  await assert.rejects(() => w.store.pickImport(), /请选择 ASS、SSA 或 SRT 字幕/);
  assert.deepEqual(fs.readdirSync(w.cache), []);

  const ass = path.join(w.root, 'copy.ass');
  const assText = '[Script Info]\n[Events]\n'; fs.writeFileSync(ass, assText);
  pickerState.select = [ass];
  const assInput = await w.store.pickImport();
  assert.ok(assInput.path.endsWith('.ass') && assInput.path !== ass);
  assert.equal(fs.readFileSync(assInput.path, 'utf8'), assText);
  w.store.removeImport(assInput.path);
  assert.ok(fs.existsSync(ass));
});

test('saveAs：拒绝覆盖原稿路径，合法新目标写入并保持原稿不变', async (t) => {
  const w = workspace(t);
  const srt = path.join(w.root, 'source.srt');
  fs.writeFileSync(srt, '1\r\n00:00:01,000 --> 00:00:02,000\r\n原稿\r\n');
  const original = fs.readFileSync(srt);
  pickerState.save = [srt];
  await assert.rejects(() => w.store.saveAs('[Script Info]\n', 'source-导出.srt', srt), /不能覆盖原件/);
  assert.deepEqual(fs.readFileSync(srt), original);
  await assert.rejects(() => w.store.saveAs('x', 'wrong.txt', srt), /请选择 ASS 或 SRT 格式/);
  const out = path.join(w.root, 'out.srt');
  fs.writeFileSync(out, '');
  pickerState.save = [out];
  const written = await w.store.saveAs('1\r\n00:00:00,000 --> 00:00:01,000\r\n新稿\r\n', 'out.srt', srt);
  assert.equal(written, out);
  assert.equal(fs.readFileSync(out, 'utf8'), '1\r\n00:00:00,000 --> 00:00:01,000\r\n新稿\r\n');
  assert.deepEqual(fs.readFileSync(srt), original);
});

function parseAssTime(value) {
  const m = /^(\d+):(\d+):(\d+)\.(\d+)$/.exec(value.trim());
  return ((Number(m[1]) * 60 + Number(m[2])) * 60 + Number(m[3])) * 1000 + Number(m[4].padEnd(3, '0'));
}
function fakeCore() {
  return {
    path: '', text: '', revisionValue: 0, persisted: false,
    openFile(p) { this.path = p; this.text = fs.readFileSync(p, 'utf8'); this.revisionValue++; this.persisted = false; },
    newScript() { this.path = ''; this.text = ''; this.revisionValue++; this.persisted = false; },
    serialize() { return this.text; },
    revision() { return this.revisionValue; },
    isDirty() { return !this.persisted; },
    markPersisted() { this.persisted = true; },
    lines() {
      const out = [];
      for (const line of this.text.split(/\r?\n/)) {
        if (!line.startsWith('Dialogue: ')) continue;
        const f = line.split(',');
        out.push({ id: out.length + 1, start: parseAssTime(f[1]), end: parseAssTime(f[2]), text: f.slice(9).join(','),
          comment: false, layer: Number(f[0]) || 0, style: f[3] || 'Default', actor: f[4] || '', effect: f[8] || '',
          marginL: Number(f[5]) || 0, marginR: Number(f[6]) || 0, marginV: Number(f[7]) || 0 });
      }
      return out;
    }
  };
}

test('端到端：prepareLocalFile → import → 编辑 → 另存 ASS/导出 SRT；失败不丢当前工程', async (t) => {
  const w = workspace(t);
  const srt = path.join(w.root, 'source.srt');
  const body = '1\r\n00:00:01,000 --> 00:00:02,000\r\n你好 &amp; {世界}\r\n';
  fs.writeFileSync(srt, body);
  const original = fs.readFileSync(srt);
  const core = fakeCore();
  const session = new EditSession(w.store, core);
  const input = w.store.prepareLocalFile(srt, 'source.srt', srt);
  try {
    session.importFile(input);
    assert.equal(session.name, 'source.srt');
    assert.equal(session.source, srt);
    assert.equal(session.target, '');
    assert.equal(core.lines().length, 1);
    assert.equal(core.lines()[0].text, '你好 & \\{世界\\}');
    core.text = core.text.replace('你好', '你好呀');
    core.persisted = false;
    const assOut = path.join(w.root, 'source-编辑版.ass');
    fs.writeFileSync(assOut, '');
    pickerState.save = [assOut];
    assert.equal(await session.save(false), true);
    assert.equal(pickerState.lastSaveOptions.newFileNames[0], 'source-编辑版.ass');
    assert.equal(pickerState.lastSaveOptions.fileSuffixChoices[0], '.ass');
    assert.ok(fs.readFileSync(assOut, 'utf8').includes('你好呀 & \\{世界\\}'));
    assert.equal(session.name, 'source-编辑版.ass');
    assert.equal(session.target, assOut);
    assert.deepEqual(fs.readFileSync(srt), original);
    const srtOut = path.join(w.root, 'source-编辑版.srt');
    fs.writeFileSync(srtOut, '');
    pickerState.save = [srtOut];
    assert.equal(await session.export(), true);
    assert.equal(pickerState.lastSaveOptions.newFileNames[0], 'source-编辑版.srt');
    assert.equal(fs.readFileSync(srtOut, 'utf8'), '1\r\n00:00:01,000 --> 00:00:02,000\r\n你好呀 & {世界}\r\n');
    assert.deepEqual(fs.readFileSync(srt), original);

    // A failed import must leave the current document, names and cache untouched.
    const bad = path.join(w.root, 'bad.srt');
    fs.writeFileSync(bad, '1\r\n00:00:01,000 --> 00:00:00,500\r\n坏\r\n');
    const snapshot = [session.name, session.source, session.target, core.text, core.path, fs.readdirSync(w.cache)];
    assert.throws(() => w.store.prepareLocalFile(bad, 'bad.srt'), /SRT 导入失败/);
    assert.deepEqual([session.name, session.source, session.target, core.text, core.path, fs.readdirSync(w.cache)], snapshot);
    pickerState.select = [bad];
    await assert.rejects(() => w.store.pickImport(), /SRT 导入失败/);
    assert.deepEqual([session.name, session.source, session.target, core.text, core.path, fs.readdirSync(w.cache)], snapshot);
    assert.deepEqual(fs.readFileSync(srt), original);
  } finally {
    w.store.removeImport(input.path);
  }
  assert.ok(!fs.existsSync(input.path));
});
