import { fileIo, fileUri, picker } from '@kit.CoreFileKit';
import { zlib } from '@kit.BasicServicesKit';
import { util } from '@kit.ArkTS';
import { common } from '@kit.AbilityKit';
import { fontSuffix, FontRequirement, portableAss, projectName } from './ProjectBundlePlan';

export interface BundleInput {
  script: string;
  fonts: FontRequirement[];
  includeFonts: boolean;
  video: string;
}

const VIDEO_LIMIT: number = 512 * 1024 * 1024;
const FONT_LIMIT: number = 32 * 1024 * 1024;

function removeStage(dir: string): void {
  try { fileIo.unlinkSync(dir + '.zip'); } catch { /* not created, or retry on startup */ }
  try { fileIo.rmdirSync(dir); } catch { /* normal if already removed */ }
}

// Only sweep our dedicated, randomly named staging directories after a terminated export.
export function sweepBundles(cache: string): void {
  try {
    for (const name of fileIo.listFileSync(cache)) {
      if (/^muke-bundle-[a-f0-9]{8}-(?:[a-f0-9]{4}-){3}[a-f0-9]{12}(?:\.zip)?$/i.test(name)) {
        removeStage(cache + '/' + name.replace(/\.zip$/i, ''));
      }
    }
  } catch { /* cache unavailable */ }
}

async function saveText(path: string, text: string): Promise<void> {
  const bytes = new util.TextEncoder().encodeInto(text);
  const file = await fileIo.open(path, fileIo.OpenMode.CREATE | fileIo.OpenMode.WRITE_ONLY);
  try {
    let pos = 0;
    while (pos < bytes.length) {
      const n = await fileIo.write(file.fd, bytes.buffer.slice(pos, Math.min(pos + 262144, bytes.length)));
      if (n <= 0) { throw new Error('无法写入工程副本'); }
      pos += n;
    }
  } finally { await fileIo.close(file); }
}

async function stageFile(source: string, path: string, font: boolean): Promise<string> {
  const input = await fileIo.open(source, fileIo.OpenMode.READ_ONLY);
  try {
    const size = (await fileIo.stat(input.fd)).size;
    if (size <= 0) { throw new Error('所选素材为空'); }
    if (size > (font ? FONT_LIMIT : VIDEO_LIMIT)) { throw new Error(font ? '字体超出上限' : '视频大于 512 MiB，请取消勾选视频'); }
    if (font) {
      const head = new ArrayBuffer(4);
      if (await fileIo.read(input.fd, head) !== 4) { throw new Error('字体副本不完整'); }
      path += fontSuffix(new Uint8Array(head));
      fileIo.lseek(input.fd, 0);
    }
    await fileIo.copyFile(input.fd, path);
    if ((await fileIo.stat(path)).size !== size) { throw new Error('素材复制不完整，未导出'); }
    return path.substring(path.lastIndexOf('/') + 1);
  } finally { await fileIo.close(input); }
}

export async function buildBundle(filesDir: string, dir: string, input: BundleInput): Promise<void> {
  fileIo.mkdirSync(dir);
  let movie = '';
  if (input.video) {
    if (!input.video.startsWith('file://')) { throw new Error('只支持打包通过选择器授权的视频'); }
    const suffix = new fileUri.FileUri(input.video).name.match(/\.(mp4|mov|m4v|mkv)$/i);
    if (!suffix) { throw new Error('请取消勾选未知格式的视频'); }
    movie = await stageFile(input.video, dir + '/video' + suffix[0].toLowerCase(), false);
  }
  await saveText(dir + '/project.ass', portableAss(input.script, movie));
  const report: string[] = ['幕刻 1.3.0 · 字幕工程', '', '用幕刻打开 project.ass。',
    movie ? `视频：${movie}，必要时通过“打开视频”重新关联。` : '未包含视频，请另行关联。',
    '字体按样式与行内字体名匹配。请先确认许可，再导入或分发字体。',
    '字幕中已有的内嵌附件保留在 ASS 中；不提取系统字体。', '', '字体名称 / 随包文件或状态'];
  const used = new Set<number>();
  for (const item of input.fonts) {
    const names: string[] = [];
    if (input.includeFonts) {
      for (const slot of item.slots) {
        if (!Number.isInteger(slot) || slot < 0 || slot >= 16 || used.has(slot)) { throw new Error('字体索引无效'); }
        used.add(slot);
        names.push(await stageFile(`${filesDir}/subtitle-fonts/face-${slot}.sfnt`, `${dir}/font-${slot + 1}`, true));
      }
    }
    const info = names.length ? names.join(', ') : (item.slots.length ? '未选择打包副本' : item.source);
    report.push(item.family.replace(/[\r\n\t]/g, ' ') + '  /  ' + info);
  }
  await saveText(dir + '/README.txt', report.join('\r\n') + '\r\n');
  await zlib.compressFile(dir, dir + '.zip', { level: zlib.CompressLevel.COMPRESS_LEVEL_BEST_SPEED });
}

// The system picker pre-creates an empty file. Do not truncate or unlink an existing document.
export async function writeFreshZip(zip: string, uri: string): Promise<void> {
  if (!uri.startsWith('file://') || !/\.zip$/i.test(new fileUri.FileUri(uri).name)) { throw new Error('请选择 ZIP 文件'); }
  const bytes = (await fileIo.stat(zip)).size;
  if (bytes < 22) { throw new Error('工程压缩失败'); }
  const output = await fileIo.open(uri, fileIo.OpenMode.READ_WRITE);
  try {
    if ((await fileIo.stat(output.fd)).size !== 0) { throw new Error('目标已有内容，未覆盖。请选择新文件名'); }
    try {
      await fileIo.copyFile(zip, output.fd);
      await fileIo.fsync(output.fd);
      if ((await fileIo.stat(output.fd)).size !== bytes) { throw new Error('写入不完整'); }
    } catch {
      try { await fileIo.truncate(output.fd, 0); } catch { throw new Error('导出失败，目标可能不完整，请勿使用'); }
      throw new Error('导出失败，请确认空间和授权后重试');
    }
  } finally { await fileIo.close(output); }
}

export async function exportBundle(context: common.UIAbilityContext, name: string, input: BundleInput): Promise<boolean> {
  const dir = `${context.cacheDir}/muke-bundle-${util.generateRandomUUID()}`;
  try {
    await buildBundle(context.filesDir, dir, input);
    const options = new picker.DocumentSaveOptions();
    options.newFileNames = [projectName(name)];
    options.fileSuffixChoices = ['.zip'];
    const uris = await new picker.DocumentViewPicker(context).save(options);
    if (!uris.length || !uris[0]) { return false; }
    await writeFreshZip(dir + '.zip', uris[0]);
    return true;
  } finally { removeStage(dir); }
}
