import { common } from '@kit.AbilityKit';
import { BusinessError } from '@kit.BasicServicesKit';
import { util } from '@kit.ArkTS';
import { fileIo, fileUri, picker } from '@kit.CoreFileKit';
import { convertSrtBytes } from './SrtImport';
import { externalSubtitleName } from './ExternalOpen';

export interface ImportedScript {
  path: string;
  name: string;
  uri: string;
}

const BLOCK_SIZE: number = 256 * 1024;
const MAX_IMPORT_BYTES: number = 32 * 1024 * 1024;
const MAX_RECOVERY_BYTES: number = 128 * 1024 * 1024;
const TOO_LARGE: string = '文件过大（上限 32 MB）';

function utf8(text: string): Uint8Array {
  return text.length === 0 ? new Uint8Array(0) : new util.TextEncoder().encodeInto(text);
}

function removeQuietly(path: string): void {
  try {
    fileIo.unlinkSync(path);
  } catch {
    // Only for disposable sandbox files; never unlink a picker URI.
  }
}

// Sequential I/O: a short read/write already advances the file pointer.
async function readBytes(fd: number, size: number): Promise<Uint8Array> {
  const result = new Uint8Array(size);
  const block = new ArrayBuffer(Math.min(size, BLOCK_SIZE));
  seekTo(fd, 0);
  let pos = 0;
  while (pos < size) {
    const length = Math.min(block.byteLength, size - pos);
    const count = await fileIo.read(fd, block, { length: length });
    if (!Number.isInteger(count) || count <= 0 || count > length) { throw new Error('文件读取不完整'); }
    result.set(new Uint8Array(block, 0, count), pos);
    pos += count;
  }
  return result;
}

function seekTo(fd: number, position: number): void {
  if (fileIo.lseek(fd, position) !== position) { throw new Error('文件定位失败'); }
}

async function writeRange(fd: number, bytes: Uint8Array, pos: number, limit: number): Promise<void> {
  seekTo(fd, pos);
  while (pos < limit) {
    const end = Math.min(pos + BLOCK_SIZE, limit);
    const block = bytes.buffer.slice(bytes.byteOffset + pos, bytes.byteOffset + end);
    const count = await fileIo.write(fd, block);
    if (!Number.isInteger(count) || count <= 0 || count > block.byteLength) { throw new Error('文件写入不完整'); }
    pos += count;
  }
}

// Keep verification memory bounded even for long scripts with embedded fonts.
async function verifyBytes(fd: number, bytes: Uint8Array): Promise<void> {
  if ((await fileIo.stat(fd)).size !== bytes.length) { throw new Error('文件长度校验失败'); }
  seekTo(fd, 0);
  const block = new ArrayBuffer(Math.min(BLOCK_SIZE, bytes.length));
  const view = new Uint8Array(block);
  let pos = 0;
  while (pos < bytes.length) {
    const length = Math.min(block.byteLength, bytes.length - pos);
    const count = await fileIo.read(fd, block, { length: length });
    if (!Number.isInteger(count) || count <= 0 || count > length) { throw new Error('文件读取不完整'); }
    for (let i = 0; i < count; i++) {
      if (view[i] !== bytes[pos + i]) { throw new Error('文件内容校验失败'); }
    }
    pos += count;
  }
  if ((await fileIo.stat(fd)).size !== bytes.length) { throw new Error('文件长度校验失败'); }
}

async function finishWrite(fd: number, bytes: Uint8Array): Promise<void> {
  if ((await fileIo.stat(fd)).size > bytes.length) { await fileIo.truncate(fd, bytes.length); }
  await fileIo.fsync(fd);
  await verifyBytes(fd, bytes);
}

function storageFailure(code: number, fallback: string): string {
  if (code === 13900025 || code === 13900041) { return '存储空间不足，请清理空间或另存到其他位置'; }
  if (code === 201 || code === 13900001 || code === 13900012 || code === 13900027) {
    return '目标只读或文件授权失效，请另存为新文件';
  }
  return fallback;
}

function extensionOf(path: string): string {
  const slash = Math.max(path.lastIndexOf('/'), path.lastIndexOf('\\'));
  const dot = path.lastIndexOf('.');
  return dot > slash ? path.substring(dot).toLowerCase() : '';
}

function basenameOf(path: string): string {
  const slash = Math.max(path.lastIndexOf('/'), path.lastIndexOf('\\'));
  return path.substring(slash + 1);
}

async function readFileBytes(path: string, maxBytes: number): Promise<Uint8Array> {
  const file = await fileIo.open(path, fileIo.OpenMode.READ_ONLY);
  try {
    const size = (await fileIo.stat(file.fd)).size;
    if (size > maxBytes) { throw new Error(TOO_LARGE); }
    return await readBytes(file.fd, size);
  } finally {
    await fileIo.close(file);
  }
}

function readLocalBytes(path: string, maxBytes: number): Uint8Array {
  let file: fileIo.File | undefined = undefined;
  try {
    try {
      file = fileIo.openSync(path, fileIo.OpenMode.READ_ONLY);
    } catch {
      throw new Error('无法读取字幕文件，请检查文件是否存在和可访问');
    }
    if (file === undefined) { throw new Error('无法读取字幕文件，请检查文件是否存在和可访问'); }
    const size = fileIo.statSync(file.fd).size;
    if (size > maxBytes) { throw new Error(TOO_LARGE); }
    if (size <= 0) { return new Uint8Array(0); }
    const result = new Uint8Array(size);
    const block = new ArrayBuffer(Math.min(size, BLOCK_SIZE));
    let pos = 0;
    while (pos < size) {
      const want = Math.min(block.byteLength, size - pos);
      const count = fileIo.readSync(file.fd, block, { offset: pos, length: want });
      if (count <= 0) { throw new Error('文件读取不完整'); }
      result.set(new Uint8Array(block, 0, count), pos);
      pos += count;
    }
    return result;
  } finally {
    if (file !== undefined) { fileIo.closeSync(file); }
  }
}

function writeLocalBytes(path: string, bytes: Uint8Array): void {
  const file = fileIo.openSync(path, fileIo.OpenMode.WRITE_ONLY | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
  try {
    let pos = 0;
    while (pos < bytes.length) {
      const end = Math.min(pos + BLOCK_SIZE, bytes.length);
      const block = bytes.buffer.slice(bytes.byteOffset + pos, bytes.byteOffset + end);
      const count = fileIo.writeSync(file.fd, block);
      if (count <= 0 || count > block.byteLength) { throw new Error('缓存写入不完整'); }
      pos += count;
    }
    fileIo.fsyncSync(file.fd);
  } finally {
    fileIo.closeSync(file);
  }
}

export class DocumentStore {
  private context: common.UIAbilityContext;
  private recoveryPath: string;
  private imports: Set<string> = new Set<string>();
  private writing: boolean = false;

  constructor(context: common.UIAbilityContext, recoveryDir?: string) {
    this.context = context;
    this.recoveryPath = (recoveryDir ?? context.filesDir) + '/subtitle-recovery.json';
  }

  async pickImport(): Promise<ImportedScript | null> {
    const options = new picker.DocumentSelectOptions();
    options.maxSelectNumber = 1;
    options.fileSuffixFilters = ['字幕文件|.ass,.ssa,.srt'];
    let uri: string;
    let name: string;
    try {
      const uris = await new picker.DocumentViewPicker(this.context).select(options);
      if (uris.length === 0 || !uris[0]) { return null; }
      uri = uris[0];
      name = new fileUri.FileUri(uri).name;
    } catch {
      throw new Error('无法选择字幕文件，请重新选择');
    }
    return this.importUri(uri, name, false);
  }

  async importExternal(uri: string): Promise<ImportedScript> {
    const name = externalSubtitleName(uri);
    if (!name) { throw new Error('无效的字幕文件地址'); }
    return this.importUri(uri, name, true);
  }

  private async importUri(uri: string, name: string, external: boolean): Promise<ImportedScript> {
    const suffix = name.slice(-4).toLowerCase();
    if (suffix !== '.ass' && suffix !== '.ssa' && suffix !== '.srt') { throw new Error('请选择 ASS、SSA 或 SRT 字幕'); }
    const key = util.generateRandomUUID();
    // Only ASS/SSA ever reaches the cache on disk: SRT bytes are converted below and
    // replaced in place, and MediaFiles.sweep already cleans import-*.ass/ssa.
    const cacheSuffix = suffix === '.ssa' ? '.ssa' : '.ass';
    const path = this.context.cacheDir + '/import-' + key + cacheSuffix;
    try {
      // Want flags indicate intent, not authority. Only the OS can grant access;
      // open the original URI read-only and never fall back to a decoded path.
      const source = await fileIo.open(uri, fileIo.OpenMode.READ_ONLY);
      try {
        const stat = await fileIo.stat(source.fd);
        const size = stat.size;
        if (external && (!stat.isFile() || size <= 0)) { throw new Error('文件无效'); }
        if ((external || suffix === '.srt') && size > MAX_IMPORT_BYTES) { throw new Error(TOO_LARGE); }
        await fileIo.copyFile(source.fd, path);
        if ((await fileIo.stat(path)).size !== size || (await fileIo.stat(source.fd)).size !== size) {
          throw new Error('文件长度发生变化');
        }
      } finally {
        await fileIo.close(source);
      }
    } catch (error) {
      removeQuietly(path);
      if (error instanceof Error && error.message === TOO_LARGE) { throw error; }
      throw new Error('导入失败，请检查文件访问权限和可用空间');
    }
    if (suffix === '.srt') {
      // The native SRT reader cannot auto-detect legacy encodings, escapes literal
      // braces or parse dot-decimal millisecond timestamps.  Convert to ASS in the
      // cache and hand the core a normal .ass file; the source SRT is never touched.
      let ass = '';
      try {
        const bytes = await readFileBytes(path, MAX_IMPORT_BYTES);
        ass = convertSrtBytes(bytes, name);
      } catch (error) {
        removeQuietly(path);
        const detail = error instanceof Error ? error.message : '';
        throw new Error(detail.length > 0 ? 'SRT 导入失败：' + detail : 'SRT 导入失败，请检查文件内容');
      }
      try {
        writeLocalBytes(path, utf8(ass));
      } catch {
        removeQuietly(path);
        throw new Error('导入失败，请检查可用空间');
      }
      this.imports.add(path);
      return { path: path, name: name, uri: uri };
    }
    this.imports.add(path);
    return { path: path, name: name, uri: uri };
  }

  /**
   * Prepare a cache-backed import from a readable local file when no picker is involved
   * (on-device probes, share intents).  ASS/SSA are copied verbatim; SRT is decoded and
   * converted to ASS first.  The returned path is always a sandbox copy, so saving can
   * never overwrite `rawPath`; call removeImport(result.path) when finished.
   *
   * Typical probe use:
   *   const input = store.prepareLocalFile(srtPath, 'sample.srt', srtPath);
   *   try { session.importFile(input); } finally { store.removeImport(input.path); }
   */
  prepareLocalFile(rawPath: string, name: string = '', uri: string = ''): ImportedScript {
    if (rawPath.length === 0) { throw new Error('找不到本地字幕文件'); }
    const displayName = name.length > 0 ? name : basenameOf(rawPath);
    const rawExt = extensionOf(rawPath);
    const nameExt = extensionOf(displayName);
    let kind = '';
    if (rawExt === '.srt' || rawExt === '.ass' || rawExt === '.ssa') { kind = rawExt; }
    else if (nameExt === '.srt' || nameExt === '.ass' || nameExt === '.ssa') { kind = nameExt; }
    if (kind.length === 0) { throw new Error('请选择 ASS、SSA 或 SRT 字幕'); }
    const key = util.generateRandomUUID();
    const sourceUri = uri.length > 0 ? uri : rawPath;
    if (kind === '.srt') {
      let bytes: Uint8Array;
      try {
        bytes = readLocalBytes(rawPath, MAX_IMPORT_BYTES);
      } catch (error) {
        const detail = error instanceof Error ? error.message : '';
        throw new Error(detail.length > 0 ? 'SRT 导入失败：' + detail : 'SRT 导入失败，无法读取文件');
      }
      let ass = '';
      try {
        ass = convertSrtBytes(bytes, displayName);
      } catch (error) {
        const detail = error instanceof Error ? error.message : '';
        throw new Error(detail.length > 0 ? 'SRT 导入失败：' + detail : 'SRT 导入失败，请检查文件内容');
      }
      const assPath = this.context.cacheDir + '/import-' + key + '.ass';
      try {
        writeLocalBytes(assPath, utf8(ass));
      } catch {
        removeQuietly(assPath);
        throw new Error('导入失败，请检查可用空间');
      }
      this.imports.add(assPath);
      return { path: assPath, name: displayName, uri: sourceUri };
    }
    let raw: Uint8Array;
    try {
      raw = readLocalBytes(rawPath, MAX_IMPORT_BYTES);
    } catch (error) {
      const detail = error instanceof Error ? error.message : '';
      throw new Error(detail.length > 0 ? '导入失败：' + detail : '导入失败，无法读取字幕文件');
    }
    const path = this.context.cacheDir + '/import-' + key + kind;
    try {
      writeLocalBytes(path, raw);
    } catch {
      removeQuietly(path);
      throw new Error('导入失败，请检查可用空间');
    }
    this.imports.add(path);
    return { path: path, name: displayName, uri: sourceUri };
  }

  removeImport(path: string): void {
    if (this.imports.delete(path)) { removeQuietly(path); }
  }

  async saveAs(data: string, name: string, forbiddenUri: string): Promise<string> {
    const suffix = name.slice(-4).toLowerCase();
    if (suffix !== '.ass' && suffix !== '.srt') { throw new Error('请选择 ASS 或 SRT 格式'); }
    const options = new picker.DocumentSaveOptions();
    options.newFileNames = [name];
    options.fileSuffixChoices = [suffix];
    // Keep picker pre-creation enabled. A URI without an existing file cannot
    // reliably be opened with CREATE via the tablet document provider.
    let uri: string;
    let targetPath: string;
    let targetName: string;
    let originalPath: string;
    try {
      const uris = await new picker.DocumentViewPicker(this.context).save(options);
      if (uris.length === 0 || !uris[0]) { return ''; }
      uri = uris[0];
      const target = new fileUri.FileUri(uri);
      targetPath = target.path;
      targetName = target.name;
      originalPath = forbiddenUri.length > 0 ? new fileUri.FileUri(forbiddenUri).path : '';
    } catch {
      throw new Error('无法选择保存位置，请重试');
    }
    if (uri === forbiddenUri || (originalPath.length > 0 && targetPath === originalPath)) {
      throw new Error('不能覆盖原件，请使用新文件名');
    }
    if (!targetName.toLowerCase().endsWith(suffix)) {
      throw new Error('文件名必须以 ' + suffix + ' 结尾');
    }
    await this.writeDocument(uri, data, true);
    return uri;
  }

  async writeExisting(uri: string, data: string, expected?: string): Promise<void> {
    await this.writeDocument(uri, data, false, expected);
  }

  private async writeDocument(uri: string, data: string, fresh: boolean, expected?: string): Promise<void> {
    if (this.writing) { throw new Error('正在保存，请稍后重试'); }
    this.writing = true;
    let failure = '无法打开目标，请检查文件授权或另存为新文件';
    let uncertain = false;
    try {
      const bytes = utf8(data);
      const file = await fileIo.open(uri, fileIo.OpenMode.READ_WRITE);
      failure = '无法核对原文件，请另存为新文件';
      try {
        const size = (await fileIo.stat(file.fd)).size;
        if (!Number.isSafeInteger(size) || size < 0) { throw new Error(failure); }
        if (fresh && size !== 0) {
          failure = '目标已有内容，请使用新文件名';
          throw new Error(failure);
        }
        // An existing URI may now point at a file modified by another application.
        // Use the last verified serialization for both comparison and rollback.
        let backup: Uint8Array;
        if (expected !== undefined) {
          failure = '副本已改变或无法核对，请另存为新文件';
          backup = utf8(expected);
          await verifyBytes(file.fd, backup);
        } else {
          if (size > MAX_IMPORT_BYTES && size > bytes.length) { throw new Error(failure); }
          backup = await readBytes(file.fd, size);
          if ((await fileIo.stat(file.fd)).size !== size) { throw new Error(failure); }
        }
        // Document grants do not allow atomic rename. Reserve growth *before*
        // overwriting any old content, so ENOSPC only requires trimming the tail.
        let prefixTouched = false;
        failure = '写入或校验失败，请检查空间或另存为新文件';
        try {
          if (bytes.length > size) {
            await writeRange(file.fd, bytes, size, bytes.length);
            if (size > 0) { await fileIo.fsync(file.fd); }
          }
          if (size > 0) {
            prefixTouched = true;
            await writeRange(file.fd, bytes, 0, Math.min(size, bytes.length));
          }
          await finishWrite(file.fd, bytes);
        } catch (error) {
          try {
            if (prefixTouched) { await writeRange(file.fd, backup, 0, size); }
            await finishWrite(file.fd, backup);
          } catch {
            uncertain = true;
          }
          failure = storageFailure((error as BusinessError)?.code, failure);
          throw new Error(failure);
        }
        failure = '关闭文件失败，请核对副本并另存为新文件';
      } finally {
        await fileIo.close(file);
      }
    } catch (error) {
      const reason = storageFailure((error as BusinessError)?.code, failure);
      throw new Error(uncertain ? reason + '；未能确认文件已还原，请保留编辑并另存' : reason);
    } finally {
      this.writing = false;
    }
  }

  saveRecovery(data: string): void {
    if (data.length === 0) { throw new Error('恢复记录不能为空'); }
    if (data.length > MAX_RECOVERY_BYTES) { throw new Error('恢复记录过大，请手动保存'); }
    const temp = this.recoveryPath + '.tmp';
    try {
      const bytes = utf8(data);
      if (bytes.length > MAX_RECOVERY_BYTES) { throw new Error('恢复记录过大'); }
      writeLocalBytes(temp, bytes);
      if (fileIo.readTextSync(temp) !== data) { throw new Error('恢复记录校验失败'); }
      fileIo.renameSync(temp, this.recoveryPath);
    } catch {
      removeQuietly(temp);
      throw new Error('无法保存恢复记录，请检查可用空间');
    }
  }

  readRecovery(): string {
    try {
      if (!fileIo.accessSync(this.recoveryPath)) { return ''; }
      const size = fileIo.statSync(this.recoveryPath).size;
      if (!Number.isSafeInteger(size) || size <= 0 || size > MAX_RECOVERY_BYTES) { throw new Error('恢复记录大小异常'); }
      const data = fileIo.readTextSync(this.recoveryPath);
      if (data.length === 0) { throw new Error('恢复记录为空'); }
      return data;
    } catch {
      throw new Error('无法读取恢复记录，已保留原记录');
    }
  }

  clearRecovery(): void {
    try {
      if (fileIo.accessSync(this.recoveryPath)) { fileIo.unlinkSync(this.recoveryPath); }
    } catch {
      throw new Error('无法清除恢复记录');
    }
  }
}
