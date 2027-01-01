// Keep persisted identifiers independent of display labels, key codes and list order.
export class Shortcut {
  id: string;
  title: string;
  key: string;
  grid: boolean;

  constructor(id: string, title: string, key: string, grid: boolean = false) {
    this.id = id;
    this.title = title;
    this.key = key;
    this.grid = grid;
  }
}

export function defaultShortcuts(): Shortcut[] {
  return [
    new Shortcut('open', '打开字幕', 'Ctrl+O'),
    new Shortcut('new', '新建字幕', 'Ctrl+N'),
    new Shortcut('save', '保存', 'Ctrl+S'),
    new Shortcut('saveAs', '另存为', 'Ctrl+Shift+S'),
    new Shortcut('undo', '撤销', 'Ctrl+Z'),
    new Shortcut('redo', '重做', 'Ctrl+Y'),
    new Shortcut('redoAlt', '重做（备用）', 'Ctrl+Shift+Z'),
    new Shortcut('find', '查找替换', 'Ctrl+F'),
    new Shortcut('play', '播放 / 暂停', 'Ctrl+Space'),
    new Shortcut('commit', '确认并下一句', 'Ctrl+Enter'),
    new Shortcut('shift', '平移时间', 'Ctrl+I'),
    new Shortcut('style', '样式 / 字体', 'Ctrl+Shift+M'),
    new Shortcut('check', '字幕质检', 'F7'),
    new Shortcut('shortcuts', '快捷键设置', 'Ctrl+,'),
    new Shortcut('up', '上一行', 'Up', true),
    new Shortcut('down', '下一行', 'Down', true),
    new Shortcut('line', '播放本行', 'Space', true),
    new Shortcut('edit', '编辑本行', 'Enter', true),
    new Shortcut('insert', '插入行', 'Insert', true),
    new Shortcut('split', '拆分字幕', 'Ctrl+Shift+D', true),
    new Shortcut('comment', '切换注释', 'Ctrl+Shift+C', true),
    new Shortcut('delete', '删除行', 'Delete', true),
    new Shortcut('selectAll', '全选字幕', 'Ctrl+A', true),
    new Shortcut('merge', '合并选中行', 'Ctrl+J', true),
    new Shortcut('continuous', '连续打轴开关', 'F4'),
    new Shortcut('markIn', '标记入点', 'F5'),
    new Shortcut('markOut', '标记出点', 'F6'),
    new Shortcut('loop', '本行 A/B 循环', 'F8'),
    new Shortcut('framePrev', '上一帧', 'F9'),
    new Shortcut('frameNext', '下一帧', 'F10'),
    new Shortcut('previewIn', '试听入点', 'Alt+['),
    new Shortcut('previewOut', '试听出点', 'Alt+]')
  ];
}

const EXTRA_KEYS: string[] = ['Up', 'Down', 'Left', 'Right', 'Space', 'Enter', 'Delete', 'Backspace',
  'Insert', 'Home', 'End', 'PageUp', 'PageDown', ',', '.', '/', '-', '=', '[', ']', ';', "'"];

export function shortcutKeys(): string[] {
  const keys = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789'.split('');
  for (let i = 1; i <= 12; i++) { keys.push(`F${i}`); }
  return keys.concat(EXTRA_KEYS);
}

export function chord(key: string, ctrl: boolean, alt: boolean, shift: boolean): string {
  return (ctrl ? 'Ctrl+' : '') + (alt ? 'Alt+' : '') + (shift ? 'Shift+' : '') + key;
}

function validKey(value: string, grid: boolean): boolean {
  if (!value) { return true; }
  const parts = value.split('+');
  const key = parts[parts.length - 1];
  const ctrl = parts.includes('Ctrl');
  const alt = parts.includes('Alt');
  if (value !== chord(key, ctrl, alt, parts.includes('Shift'))) { return false; }
  if (/^F([1-9]|1[0-2])$/.test(key)) { return true; }
  if (!grid && !ctrl && !alt) { return false; }
  return /^[A-Z0-9]$/.test(key) || EXTRA_KEYS.includes(key);
}

export function shortcutError(items: Shortcut[], id: string, value: string): string {
  const item = items.find((s: Shortcut) => s.id === id);
  if (!item || !validKey(value, item.grid)) { return '全局操作请使用 Ctrl、Alt 组合键或 F1–F12'; }
  const other = items.find((s: Shortcut) => s.id !== id && s.key === value);
  if (value && other) { return `${value} 已用于「${other.title}」，请先清除该绑定`; }
  return '';
}

export function encodeShortcuts(items: Shortcut[]): string {
  return JSON.stringify(items.map((s: Shortcut) => `${s.id}:${s.key}`));
}

// Validate the complete snapshot, not one change at a time: two keys may have swapped.
export function decodeShortcuts(config: string): Shortcut[] {
  const items = defaultShortcuts();
  if (!config || config.length > 4096) { return items; }
  try {
    const pairs = JSON.parse(config) as string[];
    // 1.3.x persisted all 24 actions. Keep custom bindings, even on new defaults.
    const legacy = 24;
    if (!Array.isArray(pairs) || (pairs.length !== items.length && pairs.length !== legacy)) { return items; }
    const seen = new Set<string>();
    for (const pair of pairs) {
      if (typeof pair !== 'string') { return defaultShortcuts(); }
      const fields = pair.split(':');
      const item = items.find((s: Shortcut) => s.id === fields[0]);
      if (!item || fields.length !== 2 || seen.has(item.id)) { return defaultShortcuts(); }
      seen.add(item.id);
      item.key = fields[1];
    }
    if (pairs.length === legacy) {
      const old = items.slice(0, legacy);
      if (old.some((s: Shortcut) => !seen.has(s.id))) { return defaultShortcuts(); }
      for (let i = legacy; i < items.length; i++) {
        const binding = items[i];
        if (old.some((s: Shortcut) => s.key === binding.key)) { binding.key = ''; }
      }
    }
    for (const item of items) {
      if (shortcutError(items, item.id, item.key)) { return defaultShortcuts(); }
    }
    return items;
  } catch { return defaultShortcuts(); }
}

export function resolveShortcut(items: Shortcut[], value: string, grid: boolean, multi: boolean): string {
  if (multi && value === 'Esc') { return 'escape'; }
  if (!value) { return ''; }
  const item = items.find((s: Shortcut) => s.key === value);
  if (!item || (item.grid && !grid && !multi)) { return ''; }
  if (multi && !['delete', 'merge', 'selectAll', 'shift'].includes(item.id)) { return ''; }
  if (!multi && item.id === 'merge') { return ''; }
  return item.id === 'redoAlt' ? 'redo' : item.id;
}
