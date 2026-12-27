import { fileIo } from '@kit.CoreFileKit';
import { taskpool } from '@kit.ArkTS';
import nativeAegisub from 'libaegisub_ohos.so';
import { AegisubNative } from '../core/NativeTypes';

// Never pass native handles between runtimes. Only return a compact envelope.
@Concurrent
export function decodePeaks(path: string, duration: number, columns: number): Float32Array {
  const api = nativeAegisub as AegisubNative;
  const file = fileIo.openSync(path, fileIo.OpenMode.READ_ONLY);
  try { return api.decodePeaks(file.fd, duration, columns); }
  finally { fileIo.closeSync(file); }
}

@Concurrent
export function renderFrame(script: string, ms: number, w: number, h: number): Uint8Array {
  const api = nativeAegisub as AegisubNative;
  const result = api.renderSubtitleLine(script, ms, w, h);
  const bytes = result.layer;
  if (!bytes || !result.images || !result.covered || result.width !== w || result.height !== h ||
      bytes.byteLength !== w * h * 4) {
    return new Uint8Array(0);
  }
  return bytes;
}

// Frames share the native renderer. Keep preview and project checks on one queue.
const frames = new taskpool.SequenceRunner();

export async function checkedFrame(script: string, ms: number, w: number, h: number): Promise<Uint8Array> {
  return await frames.execute(new taskpool.Task(renderFrame, script, ms, w, h)) as Uint8Array;
}

@Concurrent
function listFamilies(): string {
  const api = nativeAegisub as AegisubNative;
  return api.subtitleFontNames();
}

export async function availableFonts(): Promise<string[]> {
  const text = await frames.execute(new taskpool.Task(listFamilies)) as string;
  const names: string[] = [];
  for (const name of text.split('\n')) {
    if (name && !names.includes(name)) { names.push(name); }
  }
  return names;
}
