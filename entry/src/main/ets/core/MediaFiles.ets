import { common } from '@kit.AbilityKit';
import { fileIo, picker } from '@kit.CoreFileKit';
import { preferences } from '@kit.ArkData';
import nativeAegisub from 'libaegisub_ohos.so';
import { AegisubNative } from './NativeTypes';

interface Binding {
  script: string;
  media: string;
}

// ---------------------------------------------------------------------------
// Bounded on-disk waveform cache
// ---------------------------------------------------------------------------
// Waveform peaks are the only thing cached: no audio samples, no file name and no
// picker URI ever reach the cache file.  The key is a 64-bit hash of the source
// identity (path/URI, byte size, mtime) plus the request shape, so a replaced or
// edited media file cannot hit an old waveform.  Files live in the application's
// cacheDir as wave_v<version>_<16 hex>.bin (24-byte header with payload checksum) and
// are written through a .tmp file and an atomic rename.  A 64 MiB budget is enforced LRU on write; entries touched by a
// read become newest.  The cache survives restarts so a long film's waveform is
// decoded once, but clearWaveCache() removes it immediately and bumps an epoch
// captured by in-progress writes, so a decode that finishes after a manual clear
// cannot recreate the file it just removed.

export const WAVE_CACHE_VERSION: number = 1;
export const WAVE_CACHE_MAX_BYTES: number = 64 * 1024 * 1024;
export const WAVE_CACHE_TTL_MS: number = 30 * 24 * 60 * 60 * 1000;
const WAVE_HEADER_BYTES: number = 24;
const WAVE_MAGIC: number = 0x4d4b5756;
const WAVE_KEY_PATTERN: RegExp = /^[0-9a-f]{16}$/;
const WAVE_NAME_PATTERN: RegExp = /^wave_v([0-9]+)_([0-9a-f]{16})[.](bin|tmp(?:-[0-9]+)?)$/;

interface WaveCacheName {
  version: number;
  key: string;
  ext: string;
}

interface WaveCacheEntry {
  path: string;
  size: number;
  mtime: number;
}

/** Identity of the media file a waveform belongs to.  mtime is Stat.mtime (seconds). */
export interface WaveSourceIdentity {
  size: number;
  mtime: number;
}

function fnv1a(text: string, seed: number): number {
  let hash = seed >>> 0;
  for (let i = 0; i < text.length; i++) {
    hash ^= text.charCodeAt(i);
    // FNV prime 16777619 = 1 + 2 + 16 + 128 + 256 + 2^24, written as shifts so
    // no 32-bit multiply helper is needed.
    hash = (hash + ((hash << 1) + (hash << 4) + (hash << 7) + (hash << 8) + (hash << 24))) >>> 0;
  }
  return hash >>> 0;
}

function hex8(value: number): string {
  return ('00000000' + (value >>> 0).toString(16)).slice(-8);
}

function checksum(buffer: ArrayBuffer): number {
  return (nativeAegisub as AegisubNative).waveChecksum(buffer);
}

function validWaveKey(key: string): boolean {
  return WAVE_KEY_PATTERN.test(key);
}

function unlinkQuietly(path: string): boolean {
  try {
    fileIo.unlinkSync(path);
    return true;
  } catch {
    return false;
  }
}

/**
 * Hash the source identity and request shape into 16 hex characters.
 *
 * The raw path is an input to the hash and never an output, so cache names reveal
 * neither the file name nor its directory.  mtime is compared in milliseconds to
 * avoid floating-point seconds producing different keys for the same Stat value.
 */
export function waveCacheKey(source: string, duration: number, columns: number,
                             size: number, mtime: number): string {
  const text = WAVE_CACHE_VERSION + '|' + duration + '|' + columns + '|' +
    Math.floor(size) + '|' + Math.floor(mtime * 1000) + '|' + source;
  return hex8(fnv1a(text, 0x811c9dc5)) + hex8(fnv1a(text, 0x9e3779b9));
}

/** Absolute path of a committed cache entry. */
export function waveCachePath(dir: string, key: string): string {
  return dir + '/wave_v' + WAVE_CACHE_VERSION + '_' + key + '.bin';
}

let nextTemporary: number = 0;
function waveCacheTmpPath(dir: string, key: string): string {
  return dir + '/wave_v' + WAVE_CACHE_VERSION + '_' + key + '.tmp-' + (++nextTemporary);
}

function parseWaveCacheName(name: string): WaveCacheName | null {
  const match = name.match(WAVE_NAME_PATTERN);
  if (!match) { return null; }
  const version = Number(match[1]);
  if (!Number.isInteger(version) || version < 0) { return null; }
  const parsed: WaveCacheName = { version: version, key: match[2], ext: match[3] };
  return parsed;
}

/** Read the source's size and mtime through the same read-only permission as playback. */
export async function waveSourceIdentity(path: string): Promise<WaveSourceIdentity> {
  try {
    const file = await fileIo.open(path, fileIo.OpenMode.READ_ONLY);
    try {
      const stat = fileIo.statSync(file.fd);
      const identity: WaveSourceIdentity = { size: stat.size, mtime: stat.mtime };
      return identity;
    } finally {
      fileIo.closeSync(file);
    }
  } catch {
    return { size: 0, mtime: 0 };
  }
}

export class WaveCache {
  /** Bumped by clearWaveCache(); writes started under an older epoch are discarded. */
  static epoch: number = 0;
  private dir: string;

  constructor(dir: string) {
    this.dir = dir;
  }

  /**
   * Load a cache entry, or null when it is absent, stale, corrupt or cleared mid-read.
   * A hit refreshes mtime so the LRU prune treats it as recently used.
   */
  async read(key: string, duration: number, columns: number): Promise<Float32Array | null> {
    if (!this.dir || !validWaveKey(key) || !Number.isInteger(duration) || duration < 1 ||
      !Number.isInteger(columns) || columns < 1) {
      return null;
    }
    const epoch = WaveCache.epoch;
    const path = waveCachePath(this.dir, key);
    const bytes = columns * 8;
    let payload: ArrayBuffer | null = null;
    let savedChecksum = 0;
    try {
      const file = await fileIo.open(path, fileIo.OpenMode.READ_ONLY);
      try {
        if (fileIo.statSync(file.fd).size !== WAVE_HEADER_BYTES + bytes) { return null; }
        const header = new ArrayBuffer(WAVE_HEADER_BYTES);
        let headerRead = 0;
        const headerBlock = new ArrayBuffer(WAVE_HEADER_BYTES);
        while (headerRead < WAVE_HEADER_BYTES) {
          const count = await fileIo.read(file.fd, headerBlock, { length: WAVE_HEADER_BYTES - headerRead });
          if (count <= 0 || count > WAVE_HEADER_BYTES - headerRead) { return null; }
          new Uint8Array(header, headerRead, count).set(new Uint8Array(headerBlock, 0, count));
          headerRead += count;
        }
        const view = new DataView(header);
        const magic = view.getUint32(0, true);
        const version = view.getUint32(4, true);
        const savedDuration = view.getUint32(8, true);
        const savedColumns = view.getUint32(12, true);
        const savedBytes = view.getUint32(16, true);
        savedChecksum = view.getUint32(20, true);
        if (magic !== WAVE_MAGIC || version !== WAVE_CACHE_VERSION || savedDuration !== duration ||
          savedColumns !== columns || savedBytes !== bytes) {
          return null;
        }
        const body = new ArrayBuffer(bytes);
        const block = new ArrayBuffer(Math.min(bytes, 1024 * 1024));
        let pos = 0;
        while (pos < bytes) {
          const want = Math.min(block.byteLength, bytes - pos);
          const count = await fileIo.read(file.fd, block, { length: want });
          if (count <= 0 || count > want) { return null; }
          new Uint8Array(body, pos, count).set(new Uint8Array(block, 0, count));
          pos += count;
        }
        payload = body;
      } finally {
        fileIo.closeSync(file);
      }
    } catch {
      return null;
    }
    if (!payload || epoch !== WaveCache.epoch) { return null; }
    if (checksum(payload) !== savedChecksum) { return null; }
    try { await fileIo.utimes(path, Date.now()); } catch { /* LRU is advisory. */ }
    return epoch === WaveCache.epoch ? new Float32Array(payload) : null;
  }

  /**
   * Write peaks as one entry.  `epoch` must be the value captured before the decode
   * started (WaveCache.epoch at that point); if clearWaveCache() runs meanwhile, this
   * write aborts and removes its temporary file instead of rebuilding the cache.
   * Returns true only after the atomic rename, so callers can report cache state.
   */
  async write(key: string, duration: number, columns: number, peaks: Float32Array,
              epoch: number = WaveCache.epoch): Promise<boolean> {
    if (!this.dir || !validWaveKey(key) || !Number.isInteger(duration) || duration < 1 ||
      !Number.isInteger(columns) || columns < 1 || !peaks || peaks.length !== columns * 2) {
      return false;
    }
    const bytes = columns * 8;
    let body: ArrayBuffer;
    if (peaks.byteOffset === 0 && peaks.byteLength === peaks.buffer.byteLength) {
      body = peaks.buffer as ArrayBuffer;
    } else {
      body = peaks.slice().buffer as ArrayBuffer;
    }
    const header = new ArrayBuffer(WAVE_HEADER_BYTES);
    const view = new DataView(header);
    view.setUint32(0, WAVE_MAGIC, true);
    view.setUint32(4, WAVE_CACHE_VERSION, true);
    view.setUint32(8, duration, true);
    view.setUint32(12, columns, true);
    view.setUint32(16, bytes, true);
    view.setUint32(20, checksum(body), true);
    const tmp = waveCacheTmpPath(this.dir, key);
    const dest = waveCachePath(this.dir, key);
    if (epoch !== WaveCache.epoch) { return false; }
    let complete = false;
    try {
      const file = await fileIo.open(tmp,
        fileIo.OpenMode.WRITE_ONLY | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
      try {
        if (epoch === WaveCache.epoch) {
          const headerWritten = await fileIo.write(file.fd, header);
          if (headerWritten !== WAVE_HEADER_BYTES) { throw new Error('波形缓存头写入不完整'); }
          let pos = 0;
          while (pos < body.byteLength && epoch === WaveCache.epoch) {
            const chunk = pos === 0 ? body : body.slice(pos);
            const count = await fileIo.write(file.fd, chunk);
            if (count <= 0 || count > chunk.byteLength) { throw new Error('波形缓存写入不完整'); }
            pos += count;
          }
          if (pos === body.byteLength && epoch === WaveCache.epoch) {
            await fileIo.fsync(file.fd);
            complete = true;
          }
        }
      } finally {
        fileIo.closeSync(file);
      }
    } catch {
      unlinkQuietly(tmp);
      return false;
    }
    if (!complete || epoch !== WaveCache.epoch) {
      unlinkQuietly(tmp);
      return false;
    }
    try {
      if (epoch !== WaveCache.epoch) { unlinkQuietly(tmp); return false; }
      if (!WaveCache.prune(this.dir, dest, bytes + WAVE_HEADER_BYTES)) { unlinkQuietly(tmp); return false; }
      if (epoch !== WaveCache.epoch) { unlinkQuietly(tmp); return false; }
      fileIo.renameSync(tmp, dest);
    } catch {
      unlinkQuietly(tmp);
      return false;
    }
    return true;
  }

  /**
   * Delete temporary and expired entries.  Valid current-version entries are kept:
   * startup must not throw away a waveform that is still usable.  Sweep is also safe
   * while a write is in flight: its .tmp file can disappear, and the writer then sees
   * the failed rename and retries on a later open instead of publishing a partial file.
   */
  static sweep(dir: string): number {
    let names: string[] = [];
    try { names = fileIo.listFileSync(dir); } catch { return 0; }
    const now = Date.now();
    let removed = 0;
    for (const name of names) {
      const parsed = parseWaveCacheName(name);
      if (!parsed) { continue; }
      const path = dir + '/' + name;
      if (parsed.ext !== 'bin' || parsed.version !== WAVE_CACHE_VERSION) {
        if (unlinkQuietly(path)) { removed++; }
        continue;
      }
      try {
        const stat = fileIo.statSync(path);
        if (stat.mtime * 1000 < now - WAVE_CACHE_TTL_MS && unlinkQuietly(path)) { removed++; }
      } catch {
        // Leave entries whose age cannot be read for a later sweep.
      }
    }
    return removed;
  }

  /**
   * Manual clear: bump the epoch first, then delete every waveform cache file.  The
   * epoch bump is what prevents an already running decode from writing its result
   * back after this call returns.
   */
  static clear(dir: string): number {
    WaveCache.epoch++;
    let names: string[] = [];
    try { names = fileIo.listFileSync(dir); } catch { return 0; }
    let removed = 0;
    for (const name of names) {
      if (!parseWaveCacheName(name)) { continue; }
      if (unlinkQuietly(dir + '/' + name)) { removed++; }
    }
    return removed;
  }

  /** Evict least-recently-used entries until adding `incoming` fits the budget. */
  private static prune(dir: string, keepPath: string, incoming: number): boolean {
    let names: string[] = [];
    try { names = fileIo.listFileSync(dir); } catch { return false; }
    const entries: WaveCacheEntry[] = [];
    let total = incoming;
    for (const name of names) {
      const parsed = parseWaveCacheName(name);
      if (!parsed || parsed.ext !== 'bin' || parsed.version !== WAVE_CACHE_VERSION) { continue; }
      const path = dir + '/' + name;
      if (path === keepPath) { continue; }
      try {
        const stat = fileIo.statSync(path);
        total += stat.size;
        const entry: WaveCacheEntry = { path: path, size: stat.size, mtime: stat.mtime };
        entries.push(entry);
      } catch {
        return false; // Cannot guarantee the budget when sizes are unknown.
      }
    }
    if (total <= WAVE_CACHE_MAX_BYTES) { return true; }
    entries.sort((a: WaveCacheEntry, b: WaveCacheEntry): number =>
      a.mtime !== b.mtime ? a.mtime - b.mtime : (a.path < b.path ? -1 : 1));
    for (const entry of entries) {
      if (total <= WAVE_CACHE_MAX_BYTES) { break; }
      if (unlinkQuietly(entry.path)) { total -= entry.size; }
    }
    return total <= WAVE_CACHE_MAX_BYTES;
  }
}

/**
 * Remove every waveform cache entry and stop in-progress decodes from writing back.
 * Returns how many files were deleted.  Export this for the privacy/settings action;
 * normal cold start uses MediaFiles.sweep(), which keeps valid entries.
 */
export async function clearWaveCache(context: common.UIAbilityContext): Promise<number> {
  return WaveCache.clear(context.cacheDir);
}

export class MediaFiles {
  private context: common.UIAbilityContext;
  uri: string = '';
  path: string = '';
  private sequence: number = 0;

  constructor(context: common.UIAbilityContext) {
    this.context = context;
  }

  // Only direct children generated by our importer or playback cache. Never
  // recurse, touch filesDir (recovery/preferences), or unlink picker URIs.
  // Waveform caches are handled by WaveCache.sweep: temporary and expired entries
  // go, valid entries stay so the next launch can reuse a long film's waveform.
  static sweep(context: common.UIAbilityContext): void {
    const dir = context.cacheDir;
    let names: string[];
    try { names = fileIo.listFileSync(dir); } catch { return; }
    for (const name of names) {
      const playback = /^playback_[0-9]+_[0-9]+[.](mp4|mkv)$/.test(name);
      const imported = /^import-[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}[.](ass|ssa)$/i.test(name);
      if (!playback && !imported) { continue; }
      try { fileIo.unlinkSync(`${dir}/${name}`); } catch { /* Retry on next cold start. */ }
    }
    WaveCache.sweep(dir);
  }

  /** Manual privacy cleanup (settings/about); also blocks in-flight cache writes. */
  static async clearWaveCache(context: common.UIAbilityContext): Promise<number> {
    return WaveCache.clear(context.cacheDir);
  }

  private bindings(): Binding[] {
    const db = preferences.getPreferencesSync(this.context, { name: 'media_links' });
    const text = db.getSync('recent', '[]') as string;
    return JSON.parse(text) as Binding[];
  }

  previous(script: string): string {
    try {
      for (const binding of this.bindings()) {
        if (binding.script === script) { return binding.media; }
      }
    } catch { /* Optional local history never blocks ASS import. */ }
    return '';
  }

  async associate(script: string): Promise<void> {
    if (!script || !this.uri) { return; }
    const db = preferences.getPreferencesSync(this.context, { name: 'media_links' });
    const links = this.bindings().filter((item: Binding) => item.script !== script);
    links.unshift({ script: script, media: this.uri });
    db.putSync('recent', JSON.stringify(links.slice(0, 10)));
    await db.flush();
  }

  async forgetLinks(): Promise<void> {
    const db = preferences.getPreferencesSync(this.context, { name: 'media_links' });
    db.deleteSync('recent');
    await db.flush();
  }

  async example(): Promise<string> {
    const path = `${this.context.cacheDir}/playback_${Date.now()}_${++this.sequence}.mp4`;
    const data = await this.context.resourceManager.getRawFileContent('sample-video.mp4');
    const file = fileIo.openSync(path, fileIo.OpenMode.CREATE | fileIo.OpenMode.READ_WRITE);
    try {
      const buffer = data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength);
      if (fileIo.writeSync(file.fd, buffer) !== data.byteLength) { throw new Error('样片不完整'); }
    } catch {
      this.remove(path);
      throw new Error('示例视频写入失败');
    } finally { fileIo.closeSync(file); }
    this.clear();
    this.path = path;
    return path;
  }

  async pick(): Promise<boolean> {
    const options = new picker.DocumentSelectOptions();
    options.maxSelectNumber = 1;
    options.fileSuffixFilters = ['视频文件|.mp4,.mkv,.mov,.m4v'];
    const selected = await new picker.DocumentViewPicker(this.context).select(options);
    if (selected.length === 0) { return false; }
    await this.load(selected[0]);
    return true;
  }

  async load(uri: string): Promise<void> {
    // Check the same read-only permission the player and waveform worker will use.
    // Each opens its own descriptor, so queued work cannot outlive a borrowed fd.
    const file = await fileIo.open(uri, fileIo.OpenMode.READ_ONLY);
    try {
      if ((await fileIo.stat(file.fd)).size <= 0) { throw new Error('视频为空'); }
    } finally { fileIo.closeSync(file); }
    this.clear();
    this.uri = uri;
    this.path = uri;
  }

  private remove(path: string): void {
    if (!path.startsWith(`${this.context.cacheDir}/playback_`)) { return; }
    try { fileIo.unlinkSync(path); } catch { /* This is a disposable playback copy. */ }
  }

  clear(): void {
    if (!this.uri) { this.remove(this.path); }
    this.uri = '';
    this.path = '';
  }
}
