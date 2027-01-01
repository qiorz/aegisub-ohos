import { common } from '@kit.AbilityKit';
import { preferences } from '@kit.ArkData';
import { KeyCode } from '@kit.InputKit';
import { Shortcut, chord, decodeShortcuts, resolveShortcut } from './Shortcuts';

// A panel may be detached between a pointer event and its focus request.
export function requestKeyFocus(ui: UIContext, id: string): void {
  try { ui.getFocusController().requestFocus(id); }
  catch { /* Missing keyboard focus must not cancel the pointer gesture. */ }
}

function keyName(code: number): string {
  if (code >= KeyCode.KEYCODE_A && code <= KeyCode.KEYCODE_Z) {
    return String.fromCharCode(65 + code - KeyCode.KEYCODE_A);
  }
  if (code >= KeyCode.KEYCODE_0 && code <= KeyCode.KEYCODE_9) { return `${code - KeyCode.KEYCODE_0}`; }
  if (code >= KeyCode.KEYCODE_F1 && code <= KeyCode.KEYCODE_F12) { return `F${code - KeyCode.KEYCODE_F1 + 1}`; }
  switch (code) {
    case KeyCode.KEYCODE_DPAD_UP: return 'Up';
    case KeyCode.KEYCODE_DPAD_DOWN: return 'Down';
    case KeyCode.KEYCODE_DPAD_LEFT: return 'Left';
    case KeyCode.KEYCODE_DPAD_RIGHT: return 'Right';
    case KeyCode.KEYCODE_SPACE: return 'Space';
    case KeyCode.KEYCODE_ENTER: return 'Enter';
    case KeyCode.KEYCODE_FORWARD_DEL: return 'Delete';
    case KeyCode.KEYCODE_DEL: return 'Backspace';
    case KeyCode.KEYCODE_INSERT: return 'Insert';
    case KeyCode.KEYCODE_MOVE_HOME: return 'Home';
    case KeyCode.KEYCODE_MOVE_END: return 'End';
    case KeyCode.KEYCODE_PAGE_UP: return 'PageUp';
    case KeyCode.KEYCODE_PAGE_DOWN: return 'PageDown';
    case KeyCode.KEYCODE_COMMA: return ',';
    case KeyCode.KEYCODE_PERIOD: return '.';
    case KeyCode.KEYCODE_SLASH: return '/';
    case KeyCode.KEYCODE_MINUS: return '-';
    case KeyCode.KEYCODE_EQUALS: return '=';
    case KeyCode.KEYCODE_LEFT_BRACKET: return '[';
    case KeyCode.KEYCODE_RIGHT_BRACKET: return ']';
    case KeyCode.KEYCODE_SEMICOLON: return ';';
    case KeyCode.KEYCODE_APOSTROPHE: return "'";
    case KeyCode.KEYCODE_ESCAPE: return 'Esc';
    default: return '';
  }
}

export function eventChord(event: KeyEvent): string {
  if (event.type !== KeyType.Down || event.metaKey) { return ''; }
  const name = keyName(event.keyCode);
  if (!name) { return ''; }
  // Some input sources omit modifier state. Never treat a modified letter as a bare grid command.
  if (!event.getModifierKeyState) { return name === 'Esc' || /^F([1-9]|1[0-2])$/.test(name) ? name : ''; }
  return chord(name, event.getModifierKeyState(['Ctrl']), event.getModifierKeyState(['Alt']),
    event.getModifierKeyState(['Shift']));
}

let lastConfig: string = '';
let bindings: Shortcut[] = decodeShortcuts('');

export function shortcutAction(event: KeyEvent, config: string, grid: boolean, multi: boolean): string {
  const value = eventChord(event);
  if (!value) { return ''; }
  if (lastConfig !== config) {
    bindings = decodeShortcuts(config);
    lastConfig = config;
  }
  return resolveShortcut(bindings, value, grid, multi);
}

export function loadShortcuts(context: common.UIAbilityContext): string {
  try {
    const store = preferences.getPreferencesSync(context, { name: 'keyboard' });
    const config = store.getSync('bindings_v1', '');
    return typeof config === 'string' ? config : '';
  } catch { return ''; }
}

export async function saveShortcuts(context: common.UIAbilityContext, config: string): Promise<void> {
  const store = preferences.getPreferencesSync(context, { name: 'keyboard' });
  const previous = store.getSync('bindings_v1', '');
  store.putSync('bindings_v1', config);
  try { await store.flush(); }
  catch (e) {
    store.putSync('bindings_v1', previous);
    throw e as Error;
  }
}
