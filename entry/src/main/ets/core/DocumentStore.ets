import { common } from '@kit.AbilityKit';
import { util } from '@kit.ArkTS';
import { fileIo, fileUri, picker } from '@kit.CoreFileKit';

export interface ImportedScript {
  path: string;
  name: string;
  uri: string;
}

const BLOCK_SIZE: number = 256 * 1024;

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
  fileIo.lseek(fd, 0);
  let pos = 0;
  while (pos < size) {
    const count = await fileIo.read(fd, block, { length: Math.min(block.byteLength, size - pos) });
    if (count <= 0) { throw new Error('文件读取不完整'); }
    result.set(new Uint8Array(block, 0, count), pos);
    pos += count;
  }
  return result;
}

async function replaceBytes(fd: number, bytes: Uint8Array): Promise<void> {
  fileIo.lseek(fd, 0);
  let pos = 0;
  while (pos < bytes.length) {
    const end = Math.min(pos + BLOCK_SIZE, bytes.length);
    const block = bytes.buffer.slice(bytes.byteOffset + pos, bytes.byteOffset + end);
    const count = await fileIo.write(fd, block);
    if (count <= 0 || count > block.byteLength) { throw new Error('文件写入不完整'); }
    pos += count;
  }
  // Do not discard the old tail until every new byte has been written.
  if ((await fileIo.stat(fd)).size > bytes.length) {
    await fileIo.truncate(fd, bytes.length);
  }
  await fileIo.fsync(fd);
  if ((await fileIo.stat(fd)).size !== bytes.length) { throw new Error('文件长度校验失败'); }
  const actual = await readBytes(fd, bytes.length);
  for (let i = 0; i < bytes.length; i++) {
    if (actual[i] !== bytes[i]) { throw new Error('文件内容校验失败'); }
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
    options.fileSuffixFilters = ['字幕文件|.ass,.ssa'];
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
    const suffix = name.slice(-4).toLowerCase();
    if (suffix !== '.ass' && suffix !== '.ssa') { throw new Error('请选择 ASS 或 SSA 字幕'); }
    const path = this.context.cacheDir + '/import-' + util.generateRandomUUID() + suffix;
    try {
      const source = await fileIo.open(uri, fileIo.OpenMode.READ_ONLY);
      try {
        const size = (await fileIo.stat(source.fd)).size;
        await fileIo.copyFile(source.fd, path);
        if ((await fileIo.stat(path)).size !== size || (await fileIo.stat(source.fd)).size !== size) {
          throw new Error('文件长度发生变化');
        }
      } finally {
        await fileIo.close(source);
      }
    } catch {
      removeQuietly(path);
      throw new Error('导入失败，请检查文件访问权限和可用空间');
    }
    this.imports.add(path);
    return { path: path, name: name, uri: uri };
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

  async writeExisting(uri: string, data: string): Promise<void> {
    await this.writeDocument(uri, data, false);
  }

  private async writeDocument(uri: string, data: string, fresh: boolean): Promise<void> {
    if (this.writing) { throw new Error('正在保存，请稍后重试'); }
    this.writing = true;
    let failure = '无法打开目标，请检查文件授权或另存为新文件';
    try {
      const bytes = utf8(data);
      const file = await fileIo.open(uri, fileIo.OpenMode.READ_WRITE);
      failure = '无法核对原文件，请另存为新文件';
      try {
        const size = (await fileIo.stat(file.fd)).size;
        if (fresh && size !== 0) {
          failure = '目标已有内容，请使用新文件名';
          throw new Error(failure);
        }
        // URI grants do not generally allow atomic rename. Snapshot before changing any bytes.
        const backup = await readBytes(file.fd, size);
        if ((await fileIo.stat(file.fd)).size !== size) { throw new Error(failure); }
        try {
          failure = '写入或校验失败，请检查空间或另存为新文件';
          await replaceBytes(file.fd, bytes);
        } catch {
          try {
            await replaceBytes(file.fd, backup);
          } catch {
            failure = '写入失败，未能确认文件已还原，请保留当前编辑并另存';
          }
          throw new Error(failure);
        }
      } finally {
        await fileIo.close(file);
      }
    } catch {
      throw new Error(failure);
    } finally {
      this.writing = false;
    }
  }

  saveRecovery(data: string): void {
    if (data.length === 0) { throw new Error('恢复记录不能为空'); }
    const temp = this.recoveryPath + '.tmp';
    try {
      const bytes = utf8(data);
      const file = fileIo.openSync(temp, fileIo.OpenMode.WRITE_ONLY | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
      try {
        let pos = 0;
        while (pos < bytes.length) {
          const end = Math.min(pos + BLOCK_SIZE, bytes.length);
          const block = bytes.buffer.slice(bytes.byteOffset + pos, bytes.byteOffset + end);
          const count = fileIo.writeSync(file.fd, block);
          if (count <= 0 || count > block.byteLength) { throw new Error('恢复记录写入不完整'); }
          pos += count;
        }
        fileIo.fsyncSync(file.fd);
      } finally {
        fileIo.closeSync(file);
      }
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
