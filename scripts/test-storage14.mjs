// Node 24: execute the ArkTS store/session against a fault-injecting document provider.
// This verifies byte and state transitions, not actual device grants or provider durability.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const root = new URL('../entry/src/main/ets/core/', import.meta.url);
const source = ['SubtitleText', 'EditSession', 'DocumentStore'].map(name =>
  readFileSync(new URL(name + '.ets', root), 'utf8').replace(/^import .*;$/gm, '')).join('\n');
const shim = 'const { fileIo, fileUri, picker, util } = globalThis.__storage14;\n';
const files = new Map();
const handles = new Set();
let fault, target, writes;
function fail(code) { throw Object.assign(new Error(), { code }); }
function open(path, mode) {
  fault('open', path);
  if (mode & 16) files.set(path, Buffer.alloc(0));
  if (!files.has(path)) fail(13900002);
  const fd = { path, pos: 0 };
  handles.add(fd);
  return { fd };
}
function write(fd, data) {
  assert.ok(handles.has(fd));
  writes.push(fd.pos);
  if (fault('write', fd) === false) return 0;
  const bytes = files.get(fd.path);
  const count = Math.min(47047, data.byteLength);
  const end = fd.pos + count;
  const out = end > bytes.length ? Buffer.alloc(end) : bytes;
  if (out !== bytes) bytes.copy(out);
  Buffer.from(data, 0, count).copy(out, fd.pos);
  fd.pos = end;
  files.set(fd.path, out);
  return count;
}
function close(file) { assert.ok(handles.delete(file.fd)); }
const fileIo = {
  OpenMode: { READ_ONLY: 1, READ_WRITE: 4, WRITE_ONLY: 2, CREATE: 8, TRUNC: 16 },
  open, openSync: open, close, closeSync: close, write, writeSync: write,
  stat: fd => ({ size: files.get(fd.path).length }),
  statSync: path => ({ size: files.get(path).length }),
  lseek(fd, pos) { fd.pos = pos; return pos; },
  read(fd, buffer, { length }) {
    assert.ok(handles.has(fd));
    fault('read', fd);
    const count = files.get(fd.path).copy(Buffer.from(buffer), 0, fd.pos, fd.pos + Math.min(33007, length));
    fd.pos += count;
    return count;
  },
  fsync(fd) { fault('fsync', fd); },
  fsyncSync(fd) { fault('fsync', fd); },
  truncate(fd, size) {
    fault('truncate', fd);
    files.set(fd.path, files.get(fd.path).subarray(0, size));
  },
  renameSync(from, to) { fault('rename'); files.set(to, files.get(from)); files.delete(from); },
  readTextSync: path => files.get(path).toString(),
  accessSync: path => files.has(path),
  unlinkSync: path => files.delete(path)
};
globalThis.__storage14 = {
  fileIo,
  fileUri: { FileUri: class { constructor(path) { this.path = path; this.name = path.split('/').pop(); } } },
  picker: { DocumentSaveOptions: class {}, DocumentViewPicker: class { async save() { return [target]; } } },
  util: { TextEncoder: class { encodeInto(text) { return new TextEncoder().encode(text); } } }
};
const { DocumentStore, EditSession, LineDraft, blankLine, stamp } = await import('data:text/javascript;base64,' +
  Buffer.from(shim + stripTypeScriptTypes(source)).toString('base64'));
delete globalThis.__storage14;

const header = '[Script Info]\nTitle: 长片\n[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n';
const large = header + Array.from({ length: 10000 }, (_, i) =>
  (i % 100 === 0 ? 'Comment' : 'Dialogue') + ': 0,' + stamp(i * 720) + ',' + stamp((i + 1) * 720) +
  ',Default,,0,0,0,,{\\an8\\bord2}对白🎬' + i + '\n').join('');
const small = header + 'Dialogue: 0,0:00:00.00,0:00:01.00,Default,,0,0,0,,测试\n';
function setup(text = small) {
  assert.equal(handles.size, 0);
  files.clear();
  fault = () => {}; writes = [];
  target = '/out.ass';
  files.set(target, Buffer.alloc(0));
  files.set('/in.ass', Buffer.from(text));
  const store = new DocumentStore({ filesDir: '/private' });
  const core = { text, rev: 1, saved: 0, opened: 0,
    openFile() {}, openText(value) { this.opened++; this.text = value; },
    serialize() { return this.text; }, revision() { return this.rev; },
    markPersisted() { this.saved = this.rev; }, isDirty() { return this.saved !== this.rev; },
    lineCount() { return (this.text.match(/^(Dialogue|Comment):/gm) ?? []).length; }
  };
  const session = new EditSession(store, core);
  session.importFile({ name: 'in.ass', path: '/copy', uri: '/in.ass' });
  return { session, core, store };
}

test('two-hour 10k ASS: short writes/reads, grow and shrink, protect source and detect same-size external edits', async () => {
  const { session, core } = setup();
  assert.ok(await session.save(false));
  core.text = large; core.rev++;
  assert.ok(await session.save(false));
  assert.equal(files.get(target).toString(), large);
  assert.equal(files.get('/in.ass').toString(), small);
  core.text = small; core.rev++;
  assert.ok(await session.save(false));
  assert.equal(files.get(target).toString(), small);
  files.get(target)[0] ^= 1;
  const external = Buffer.from(files.get(target));
  core.text = large; core.rev++; writes = [];
  await assert.rejects(session.save(false), /副本已改变/);
  assert.deepEqual(writes, []); assert.deepEqual(files.get(target), external);
  assert.ok(session.dirty());
});

test('persistent ENOSPC during growth trims only new tail, retaining old prefix and recovery', async () => {
  const { session, core, store } = setup();
  await session.save(false);
  core.text = large; core.rev++;
  session.checkpoint(9999, new LineDraft());
  writes = [];
  fault = op => { if (op === 'write' && writes.length >= 3) fail(13900025); };
  await assert.rejects(session.save(false), /空间不足/);
  assert.ok(writes.every(pos => pos >= Buffer.byteLength(small)));
  assert.equal(files.get(target).toString(), small);
  assert.equal(JSON.parse(store.readRecovery()).script, large);
  assert.ok(session.dirty());
});

for (const mode of ['write', 'zero', 'truncate', 'fsync', 'corrupt']) {
  test('rollback restores exact prior bytes after ' + mode, async () => {
    const { session, core } = setup(large);
    await session.save(false);
    core.text = large.slice(0, -5000).replace('长片', '新稿'); core.rev++;
    writes = [];
    let fired = false;
    fault = (op, fd) => {
      if (fired) return;
      if (op === 'write' && writes.length === 2 && mode === 'zero') { fired = true; return false; }
      if (mode === 'corrupt' && op === 'fsync') { fired = true; files.get(fd.path)[0] ^= 1; return; }
      if (op === mode && (op !== 'write' || writes.length === 2)) { fired = true; fail(13900042); }
    };
    await assert.rejects(session.save(false), /写入或校验失败/);
    assert.ok(fired && session.dirty());
    assert.equal(files.get(target).toString(), large);
    assert.equal(handles.size, 0);
  });
}

test('lost grants, failed rollback, retry as a copy without losing edits', async () => {
  const { session, core, store } = setup(large);
  await session.save(false);
  core.text = large.replace('长片', '新稿'); core.rev++;
  session.checkpoint(5, new LineDraft());
  fault = op => { if (op === 'open') fail(13900012); };
  await assert.rejects(session.save(false), /授权失效/);
  assert.equal(files.get(target).toString(), large);
  writes = [];
  fault = op => { if (op === 'write' && writes.length > 1) fail(13900012); };
  await assert.rejects(session.save(false), /未能确认文件已还原/);
  assert.ok(session.dirty());
  assert.equal(JSON.parse(store.readRecovery()).script, core.text);
  fault = () => {}; target = '/other.ass'; files.set(target, Buffer.alloc(0));
  assert.ok(await session.save(true));
  assert.equal(files.get(target).toString(), core.text);
  assert.equal(files.get('/in.ass').toString(), large);
  assert.equal(session.target, target);
});

test('overlap rejected and stale save cannot clear dirty state', async () => {
  const { session, core } = setup();
  const first = session.save(false);
  core.rev++;
  await assert.rejects(session.save(true), /正在保存/);
  await assert.rejects(first, /已变化/);
  assert.equal(session.target, ''); assert.ok(session.dirty());
  await assert.rejects(session.save(true), /已有内容/);
});

test('undo during a verified overwrite stays dirty and retries against the actual on-disk revision', async () => {
  const { session, core } = setup();
  await session.save(false);
  core.rev++; core.text = large;
  const writing = session.save(false);
  core.rev--; core.text = small;
  await assert.rejects(writing, /已变化/);
  assert.ok(session.dirty());
  assert.equal(files.get(target).toString(), large);
  assert.ok(await session.save(false));
  assert.equal(files.get(target).toString(), small);
  assert.ok(!session.dirty());
});

test('recovery: interrupted writes leave last verified snapshot, restore as independent copy with incomplete draft', async () => {
  const { session, store, core } = setup(large);
  await session.save(false);
  const draft = new LineDraft(); draft.start = '0:00:'; draft.text = '未提交🎬';
  session.checkpoint(9999, draft);
  const old = store.readRecovery();
  draft.text = '改动';
  for (const stage of ['write', 'fsync', 'rename']) {
    fault = op => { if (op === stage) fail(13900025); };
    assert.throws(() => session.checkpoint(1, draft), /恢复记录/);
    assert.equal(store.readRecovery(), old);
    assert.ok(!files.has('/private/subtitle-recovery.json.tmp'));
  }
  fault = () => {};
  const revived = new EditSession(store, core);
  const result = revived.restore(old);
  assert.equal(result.row, 9999); assert.equal(result.draft.text, '未提交🎬');
  assert.equal(result.draft.start, draft.start);
  assert.throws(() => result.draft.toLine(blankLine()), /时间格式/);
  assert.equal(revived.target, ''); assert.ok(revived.dirty());
  target = '/restored.ass'; files.set(target, Buffer.alloc(0));
  assert.ok(await revived.save(false)); assert.equal(files.get(target).toString(), large);
  store.clearRecovery(); assert.equal(store.readRecovery(), '');
});

test('reject corrupt records before touching current script; accept legacy v1 and empty scripts', () => {
  const { session, store, core } = setup();
  session.checkpoint(0, new LineDraft());
  const good = JSON.parse(store.readRecovery());
  const legacy = { ...good, version: 1 }; delete legacy.checksum;
  for (const bad of ['{', 'null', '[]', JSON.stringify({ ...good, script: small.replace('测试', '改动') }),
    JSON.stringify({ ...good, draft: { ...good.draft, text: '错' } }),
    ...[{ row: 1 }, { row: -1 }, { row: 0.5 }, { name: '../test' }, { source: 2 },
      { script: small.replace('0:00:01.00', '0:70:01.00') }, { script: '[Script Info]' },
      { draft: { ...good.draft, comment: 1 } }].map(p => JSON.stringify({ ...legacy, ...p }))]) {
    assert.throws(() => session.restore(bad), /恢复记录/);
  }
  assert.equal(core.opened, 0);
  assert.equal(session.restore(JSON.stringify(legacy)).row, 0);
  core.text = header; session.checkpoint(-1, new LineDraft());
  assert.equal(session.restore(store.readRecovery()).row, -1);
  assert.throws(() => session.checkpoint(0, new LineDraft()));
});

test('reject invalid, reversed and centisecond-collapsed times', () => {
  for (const start of ['1:60:00.00', '10:00:00.00', '-1', '1.999', '2', '3', '9'.repeat(400)]) {
    const draft = new LineDraft(); draft.start = start;
    assert.throws(() => draft.toLine(blankLine()));
  }
  assert.equal(handles.size, 0);
});
