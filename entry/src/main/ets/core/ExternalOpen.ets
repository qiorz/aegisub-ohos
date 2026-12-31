import { Want, wantConstant } from '@kit.AbilityKit';

// File Manager uses the docs provider. Never interpret a path, another app’s
// sandbox URI, or a secondary stream parameter as the selected document.
export function externalSubtitleName(uri: string): string {
  const prefix = 'file://docs/';
  if (typeof uri !== 'string' || !uri.startsWith(prefix) || uri.length > 8192 || /[?#]/.test(uri)) { return ''; }
  const parts = uri.substring(prefix.length).split('/');
  let name = '';
  try {
    for (const part of parts) {
      name = decodeURIComponent(part);
      if (!name || name === '.' || name === '..' || /[\x00-\x1f\x7f/\\]/.test(name)) { return ''; }
    }
  } catch { return ''; }
  return name.length > 4 && /\.(ass|ssa|srt)$/i.test(name) ? name : '';
}

// EntryAbility is a singleton. Keep only the latest request while consent,
// workbench initialization or a previous user decision is outstanding.
export class ExternalOpen {
  private static ready: boolean = false;
  private static pending: string = '';
  private static active: string = '';
  private static listener: ((uri: string) => void) | undefined = undefined;

  static receive(want: Want): void {
    const uri = want.uri ?? '';
    if (want.action !== 'ohos.want.action.viewData' ||
      ((want.flags ?? 0) & wantConstant.Flags.FLAG_AUTH_READ_URI_PERMISSION) === 0 ||
      !externalSubtitleName(uri) || uri === ExternalOpen.active) { return; }
    ExternalOpen.pending = uri;
    ExternalOpen.dispatch();
  }

  static enable(): void {
    ExternalOpen.ready = true;
    ExternalOpen.dispatch();
  }

  static subscribe(listener: (uri: string) => void): void {
    ExternalOpen.listener = listener;
    ExternalOpen.dispatch();
  }

  static unsubscribe(): void {
    ExternalOpen.listener = undefined;
  }

  static finish(uri: string): void {
    if (uri !== ExternalOpen.active) { return; }
    ExternalOpen.active = '';
    ExternalOpen.dispatch();
  }

  static reset(): void {
    ExternalOpen.unsubscribe();
    ExternalOpen.ready = false;
    ExternalOpen.pending = '';
    ExternalOpen.active = '';
  }

  private static dispatch(): void {
    const listener = ExternalOpen.listener;
    if (!ExternalOpen.ready || !listener || !ExternalOpen.pending || ExternalOpen.active) { return; }
    ExternalOpen.active = ExternalOpen.pending;
    ExternalOpen.pending = '';
    listener(ExternalOpen.active);
  }
}
