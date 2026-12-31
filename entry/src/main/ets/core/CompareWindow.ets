import { common } from '@kit.AbilityKit';
import { taskpool } from '@kit.ArkTS';
import { window } from '@kit.ArkUI';
import { fileIo, fileUri, picker } from '@kit.CoreFileKit';
import { CompareDocument, parseCompare } from './CompareDocument';

// The picker URI never enters the editor, import cache, undo history or recovery store.
@Concurrent
function readCompare(uri: string, name: string): CompareDocument {
  const file = fileIo.openSync(uri, fileIo.OpenMode.READ_ONLY);
  let bytes: Uint8Array;
  try {
    const size = fileIo.statSync(file.fd).size;
    if (size <= 0) { throw new Error('对照文件为空或无法读取'); }
    if (size > 32 * 1024 * 1024) { throw new Error('对照文件超过 32 MB'); }
    bytes = new Uint8Array(size);
    const block = new ArrayBuffer(Math.min(size, 256 * 1024));
    let offset = 0;
    while (offset < size) {
      const count = fileIo.readSync(file.fd, block, { length: Math.min(size - offset, block.byteLength) });
      if (count <= 0) { throw new Error('未能完整读取对照字幕'); }
      bytes.set(new Uint8Array(block, 0, count), offset);
      offset += count;
    }
  } finally {
    fileIo.closeSync(file);
  }
  return parseCompare(name, bytes);
}

export async function pickCompare(context: common.UIAbilityContext): Promise<CompareDocument | null> {
  const options = new picker.DocumentSelectOptions();
  options.maxSelectNumber = 1;
  options.fileSuffixFilters = ['字幕文件|.ass,.ssa,.srt'];
  const uris = await new picker.DocumentViewPicker(context).select(options);
  if (!uris.length || !uris[0]) { return null; }
  const name = new fileUri.FileUri(uris[0]).name;
  return await taskpool.execute(new taskpool.Task(readCompare, uris[0], name)) as CompareDocument;
}

export async function closeCompare(child: window.Window): Promise<void> {
  try { await child.destroyWindow(); } catch { /* Already closed via the system title bar. */ }
}

export async function openCompare(parentName: string, doc: CompareDocument): Promise<window.Window | null> {
  let child: window.Window | undefined = undefined;
  try {
    const parent = window.findWindow(parentName);
    const rect = parent.getGlobalRect();
    const width = Math.round(rect.width * 0.44);
    const height = Math.round(rect.height * 0.82);
    const storage = new LocalStorage();
    storage.setOrCreate('compareDocument', doc);
    child = await parent.createSubWindowWithOptions(`Compare-${parentName}`, {
      title: '只读对照 · ' + doc.name, decorEnabled: true, isModal: false
    });
    await child.resize(width, height);
    await child.moveWindowToGlobal(rect.left + rect.width - width, rect.top + Math.round(rect.height * 0.09));
    await child.loadContent('pages/Compare', storage);
    await child.showWindow();
    return child;
  } catch {
    if (child) { await closeCompare(child); }
    return null;
  }
}
