// node --test scripts/test-media-cache.mjs (Node 22.13+). No media service or app build.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
const read = path => readFileSync(new URL('../' + path, import.meta.url), 'utf8');
const src = read('entry/src/main/ets/core/MediaFiles.ets').replace(/^import .*;$/gm, '');
const nativeAegisub = { waveChecksum(buffer) {
  let hash = 0x811c9dc5;
  for (const byte of new Uint8Array(buffer)) hash = Math.imul(hash ^ byte, 16777619);
  return hash >>> 0;
} };
const code = 'export const fileIo = {}; const nativeAegisub = { ' + nativeAegisub.waveChecksum.toString() + ' };\n' + stripTypeScriptTypes(src);
const mod = await import('data:text/javascript;base64,' + Buffer.from(code).toString('base64'));
const { MediaFiles, WaveCache, waveCacheKey, waveCachePath, clearWaveCache, fileIo,
  WAVE_CACHE_MAX_BYTES, WAVE_CACHE_TTL_MS, WAVE_CACHE_VERSION } = mod;
const context = { cacheDir: '/private/cache', filesDir: '/private/files' };

// In-memory fileIo used by WaveCache tests.  mtime uses seconds, like Stat.mtime.
function makeFs() {
  const files = new Map();
  const handles = new Map();
  let nextFd = 10;
  const mode = { READ_ONLY: 0, WRITE_ONLY: 1, READ_WRITE: 2, CREATE: 64, TRUNC: 512 };
  const io = {
    OpenMode: mode,
    async open(path, flags = 0) {
      let f = files.get(path);
      if (!f) {
        if (!(flags & mode.CREATE)) throw new Error('ENOENT: ' + path);
        f = { data: new Uint8Array(0), mtime: Date.now() / 1000 };
        files.set(path, f);
      }
      if (flags & mode.TRUNC) f.data = new Uint8Array(0);
      const fd = nextFd++;
      handles.set(fd, { path, pos: 0 });
      return { fd };
    },
    async read(fd, buffer, options = {}) {
      const h = handles.get(fd);
      const f = files.get(h.path);
      const start = options.offset === undefined ? h.pos : options.offset;
      const want = options.length === undefined ? buffer.byteLength : options.length;
      const end = Math.min(f.data.length, start + want);
      const chunk = f.data.slice(start, end);
      new Uint8Array(buffer).set(chunk);
      if (options.offset === undefined) h.pos = end;
      return chunk.length;
    },
    async write(fd, buffer, options = {}) {
      const h = handles.get(fd);
      const f = files.get(h.path);
      const bytes = typeof buffer === 'string' ? new TextEncoder().encode(buffer)
        : new Uint8Array(buffer, 0, buffer.byteLength);
      const start = options.offset === undefined ? h.pos : options.offset;
      const end = start + bytes.length;
      if (end > f.data.length) {
        const grown = new Uint8Array(end);
        grown.set(f.data);
        f.data = grown;
      }
      f.data.set(bytes, start);
      if (options.offset === undefined) h.pos = end;
      f.mtime = Date.now() / 1000;
      return bytes.length;
    },
    async fsync() {},
    async stat(fd) {
      const h = handles.get(fd);
      const f = files.get(h.path);
      return { size: f.sizeOverride ?? f.data.length, mtime: f.mtime };
    },
    closeSync(target) { handles.delete(typeof target === 'number' ? target : target.fd); },
    statSync(target) {
      const path = typeof target === 'number' ? handles.get(target).path : target;
      const f = files.get(path);
      if (!f) throw new Error('ENOENT: ' + path);
      return { size: f.sizeOverride ?? f.data.length, mtime: f.mtime };
    },
    listFileSync(dir) {
      const prefix = dir + '/';
      const out = [];
      for (const path of files.keys()) {
        if (path.startsWith(prefix) && !path.slice(prefix.length).includes('/')) {
          out.push(path.slice(prefix.length));
        }
      }
      return out;
    },
    unlinkSync(path) {
      if (!files.delete(path)) throw new Error('ENOENT: ' + path);
    },
    renameSync(from, to) {
      const f = files.get(from);
      if (!f) throw new Error('ENOENT: ' + from);
      files.delete(from);
      files.set(to, f);
    },
    utimes(path, mtimeMs) {
      const f = files.get(path);
      if (!f) throw new Error('ENOENT: ' + path);
      f.mtime = mtimeMs / 1000;
    },
  };
  return { io, files };
}
function seed(files, path, bytes, mtimeSec, sizeOverride) {
  files.set(path, { data: bytes, mtime: mtimeSec, sizeOverride });
}
function useFs() {
  const fs = makeFs();
  for (const key of Object.keys(fileIo)) delete fileIo[key];
  Object.assign(fileIo, fs.io);
  return fs;
}

test('缓存回收只处理旧版播放文件、UUID 导入副本和波形临时/过期文件，跳过未知文件及有效波形缓存', () => {
  const { files } = useFs();
  const now = Date.now() / 1000;
  const removedExpected = [];
  const keep = [];
  const add = (name, mtime, remove) => {
    const path = context.cacheDir + '/' + name;
    seed(files, path, new Uint8Array(8), mtime);
    (remove ? removedExpected : keep).push(path);
  };
  add('playback_1798358912903_1.mp4', now, true);
  add('playback_77_5.mkv', now, true);
  add('import-10707dad-7e9c-4437-842a-a21dd08f62c3.ssa', now, true);
  add('subtitle-recovery.json', now, false);
  add('playback_movie.mp4', now, false);
  add('import-zh.ass', now, false);
  add('playback_77_5.mkv.bak', now, false);
  add('edit.ass', now, false);
  add('user/sub.mp4', now, false);
  // Waveform cache rules: valid current entry stays; temp, old version and expired go.
  add('wave_v' + WAVE_CACHE_VERSION + '_0123456789abcdef.bin', now, false);
  add('wave_v' + WAVE_CACHE_VERSION + '_0123456789abcdef.tmp', now, true);
  add('wave_v' + WAVE_CACHE_VERSION + '_fedcba9876543210.bin',
    (Date.now() - WAVE_CACHE_TTL_MS - 3600000) / 1000, true);
  add('wave_v0_1111111111111111.bin', now, true);
  add('wave_v' + WAVE_CACHE_VERSION + '_short.bin', now, false);
  add('wave_notes.txt', now, false);
  const removed = [];
  fileIo.unlinkSync = path => { removed.push(path); files.delete(path); };
  MediaFiles.sweep(context);
  assert.deepEqual(removed.slice().sort(), removedExpected.slice().sort());
  for (const path of keep) assert.ok(files.has(path), 'kept ' + path);
  // Sweep must not touch valid cache; manual clear must remove it.
  assert.ok(files.has(context.cacheDir + '/wave_v' + WAVE_CACHE_VERSION + '_0123456789abcdef.bin'));
});

test('缓存键稳定、区分源身份且不泄露路径；读写往返无损、损坏/过期拒绝', async () => {
  const { files } = useFs();
  const source = 'file://docs/Download/private-movie.mkv';
  const k = waveCacheKey(source, 7200000, 1800000, 555, 1234567);
  assert.match(k, /^[0-9a-f]{16}$/);
  assert.ok(!/private|movie|Download|docs/i.test(k), 'cache key must not leak the source');
  assert.equal(waveCacheKey(source, 7200000, 1800000, 555, 1234567), k);
  assert.notEqual(waveCacheKey('file://docs/Download/other.mkv', 7200000, 1800000, 555, 1234567), k);
  assert.notEqual(waveCacheKey(source, 7200001, 1800000, 555, 1234567), k);
  assert.notEqual(waveCacheKey(source, 7200000, 1800001, 555, 1234567), k);
  assert.notEqual(waveCacheKey(source, 7200000, 1800000, 556, 1234567), k);
  assert.notEqual(waveCacheKey(source, 7200000, 1800000, 555, 1234568), k);

  const cache = new WaveCache(context.cacheDir);
  const columns = 1000;
  const peaks = new Float32Array(columns * 2);
  for (let i = 0; i < peaks.length; i++) peaks[i] = Math.sin(i / 37) * 0.98;
  const ok = await cache.write(k, 7200000, columns, peaks, WaveCache.epoch);
  assert.equal(ok, true);
  const path = waveCachePath(context.cacheDir, k);
  assert.equal(path, context.cacheDir + '/wave_v' + WAVE_CACHE_VERSION + '_' + k + '.bin');
  assert.ok(files.has(path));
  assert.ok(!files.has(path + '.tmp'));
  const raw = files.get(path).data;
  const view = new DataView(raw.buffer, raw.byteOffset, raw.byteLength);
  assert.equal(raw.length, 24 + columns * 8);
  assert.equal(view.getUint32(0, true), 0x4d4b5756);
  assert.equal(view.getUint32(4, true), WAVE_CACHE_VERSION);
  assert.equal(view.getUint32(8, true), 7200000);
  assert.equal(view.getUint32(12, true), columns);
  assert.equal(view.getUint32(16, true), columns * 8);
  assert.ok(!Buffer.from(raw).includes(Buffer.from('private-movie')));

  // A fresh instance simulates the next launch.
  const reopened = new WaveCache(context.cacheDir);
  files.get(path).mtime = 1;
  const loaded = await reopened.read(k, 7200000, columns);
  assert.ok(loaded instanceof Float32Array);
  assert.equal(loaded.length, peaks.length);
  assert.deepEqual(Array.from(loaded), Array.from(peaks));
  assert.ok(files.get(path).mtime > 1000000, 'cache hit refreshes LRU mtime');

  assert.equal(await reopened.read(k, 7200001, columns), null);
  assert.equal(await reopened.read(k, 7200000, columns + 1), null);
  assert.equal(await reopened.read('0123456789abcdef', 7200000, columns), null);
  // The startup sweep must keep a valid current-version cache entry usable.
  MediaFiles.sweep(context);
  assert.ok(files.has(path));
  assert.ok(await reopened.read(k, 7200000, columns));

  // Corrupt payload length/header must be rejected rather than mis-read.
  const kept = files.get(path);
  files.set(path, { data: kept.data.slice(0, kept.data.length - 8), mtime: kept.mtime });
  assert.equal(await reopened.read(k, 7200000, columns), null);
  files.set(path, kept);
  kept.data[0] ^= 0xff;
  assert.equal(await reopened.read(k, 7200000, columns), null);
  // A flipped payload byte is caught by the checksum even with an intact header.
  files.set(path, { data: kept.data.slice(), mtime: kept.mtime });
  const flipped = files.get(path).data;
  flipped[0] ^= 0xff; // undo header magic flip
  flipped[flipped.length - 1] ^= 0xff;
  assert.equal(await reopened.read(k, 7200000, columns), null);
});

test('额度计入文件头、无法淘汰时放弃写入，并发同键不会共用暂存文件', async () => {
  const { files } = useFs(); const cache = new WaveCache(context.cacheDir);
  const old = waveCachePath(context.cacheDir, '0000000000000000');
  seed(files, old, new Uint8Array(8), 1, WAVE_CACHE_MAX_BYTES - 80);
  const key = '1234123412341234', peaks = new Float32Array(20);
  const remove = fileIo.unlinkSync;
  fileIo.unlinkSync = p => { if (p === old) throw Error('busy'); remove(p); };
  assert.equal(await cache.write(key, 1000, 10, peaks), false);
  assert.equal(files.size, 1); fileIo.unlinkSync = remove;
  const tasks = [cache.write(key, 1000, 10, peaks), cache.write(key, 1000, 10, peaks)];
  assert.equal([...files.keys()].filter(n => n.includes('.tmp-')).length, 2);
  assert.deepEqual(await Promise.all(tasks), [true, true]);
  assert.equal(files.size, 1); assert.ok(await cache.read(key, 1000, 10));
});

test('缓存 64 MiB 有界并按最久未用淘汰', async () => {
  const { files } = useFs();
  const now = Date.now() / 1000;
  const old = [];
  for (let i = 0; i < 4; i++) {
    const key = String(i).padStart(16, 'a');
    const path = context.cacheDir + '/wave_v' + WAVE_CACHE_VERSION + '_' + key + '.bin';
    // Real bytes are tiny; stat reports a 20 MiB logical size so the 64 MiB cap can be
    // exercised without allocating 80 MiB in the test process.
    seed(files, path, new Uint8Array(8), now - 100 + i, 20 * 1024 * 1024);
    old.push(path);
  }
  const cache = new WaveCache(context.cacheDir);
  const key = 'ffffffffffffffff';
  const columns = 10;
  const peaks = new Float32Array(columns * 2);
  assert.ok((await cache.write(key, 1000, columns, peaks, WaveCache.epoch)));
  assert.ok(files.has(waveCachePath(context.cacheDir, key)));
  // 80 MiB of old entries + the new 80-byte entry: only the oldest is evicted.
  assert.equal(files.has(old[0]), false);
  assert.equal(files.has(old[1]), true);
  assert.equal(files.has(old[2]), true);
  assert.equal(files.has(old[3]), true);
  const total = [...files.values()].reduce((sum, f) => sum + (f.sizeOverride ?? f.data.length), 0);
  assert.ok(total <= WAVE_CACHE_MAX_BYTES, 'cache stays within its bound: ' + total);
  assert.equal(WAVE_CACHE_MAX_BYTES, 64 * 1024 * 1024);
});

test('clearWaveCache 清理有效缓存并阻止清理前开始的写入重建', async () => {
  const { files } = useFs();
  const cache = new WaveCache(context.cacheDir);
  const columns = 10;
  const peaks = new Float32Array(columns * 2);
  const key1 = '1111111111111111';
  const key2 = '2222222222222222';
  assert.ok(await cache.write(key1, 1000, columns, peaks, WaveCache.epoch));
  assert.ok(files.has(waveCachePath(context.cacheDir, key1)));
  // A decode that started before clear captures this epoch.
  const oldEpoch = WaveCache.epoch;
  // Start a write, then clear while it is between its awaits.
  const inFlight = cache.write(key2, 1000, columns, peaks, oldEpoch);
  const removed = await clearWaveCache(context);
  assert.ok(removed >= 1, 'clear removed at least the valid entry');
  assert.equal(await inFlight, false, 'in-flight write must abandon itself');
  assert.equal(files.has(waveCachePath(context.cacheDir, key2)), false);
  assert.equal(files.has(waveCachePath(context.cacheDir, key2).replace(/\.bin$/, '.tmp')), false);
  assert.equal([...files.keys()].filter(p => p.includes('/wave_')).length, 0);
  // A write whose epoch predates clear is refused outright.
  assert.equal(await cache.write(key2, 1000, columns, peaks, oldEpoch), false);
  assert.equal([...files.keys()].some(p => p.includes('/wave_')), false);
  // A decode started after clear can use the cache again.
  assert.ok(await cache.write(key2, 1000, columns, peaks, WaveCache.epoch));
  assert.ok(files.has(waveCachePath(context.cacheDir, key2)));
  assert.ok(await cache.read(key2, 1000, columns));
});

test('超大媒体仅以只读方式访问，换片失败保留前一片，退出不删除所选 URI', async () => {
  const opened = [], closed = [], removed = [];
  fileIo.OpenMode = { READ_ONLY: 11 };
  fileIo.open = async (path, flags) => { opened.push([path, flags]); return { fd: opened.length }; };
  fileIo.stat = async fd => ({ size: fd === 1 ? 1107817801 : 0 });
  fileIo.closeSync = file => closed.push(file.fd);
  fileIo.unlinkSync = path => removed.push(path);
  const m = new MediaFiles(context);
  const uri = 'file://docs/Download/a.mkv';
  await m.load(uri);
  await assert.rejects(m.load('file://docs/Download/b.mp4'));
  assert.equal(m.path, uri);
  m.clear();
  assert.equal(m.path, '');
  assert.deepEqual(opened, [[uri, 11], ['file://docs/Download/b.mp4', 11]]);
  assert.deepEqual(closed, [1, 2]);
  assert.deepEqual(removed, []);
});
