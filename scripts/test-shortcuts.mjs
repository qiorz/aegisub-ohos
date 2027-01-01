// node --test scripts/test-shortcuts.mjs (Node 24). Stub only ArkUI events and the Preferences boundary.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const read = name => readFileSync(new URL(`../entry/src/main/ets/${name}.ets`, import.meta.url), 'utf8');
const source = ['core/Shortcuts', 'core/ShortcutKeys'].map(read).join('\n').replace(/^import .*;$/gm, '');
const mock = [
  'const KeyType = { Down: 0 };',
  'const KeyCode = { KEYCODE_A:2017, KEYCODE_Z:2042, KEYCODE_0:2000, KEYCODE_9:2009, KEYCODE_F1:2090, KEYCODE_F12:2101, KEYCODE_FORWARD_DEL:2071, KEYCODE_ESCAPE:2070, KEYCODE_ENTER:2054, KEYCODE_COMMA:2043 };',
  'const preferences = { getPreferencesSync: context => context };'
].join('\n');
const js = stripTypeScriptTypes(source, { mode: 'transform' });
const api = await import('data:text/javascript;base64,' + Buffer.from(mock + '\n' + js).toString('base64'));
const { defaultShortcuts, encodeShortcuts, decodeShortcuts, shortcutError, resolveShortcut, shortcutAction,
  eventChord, saveShortcuts, loadShortcuts } = api;
const defaults = defaultShortcuts();
test('1.3 自定义按键升级后不丢失，新打轴键冲突自动留空', () => {
  const old = defaultShortcuts().slice(0,24);
  old.find(s => s.id === 'save').key = 'F5';
  const cfg = decodeShortcuts(encodeShortcuts(old));
  assert.equal(resolveShortcut(cfg,'F5',false,false),'save');
  assert.equal(cfg.find(s => s.id === 'markIn').key,'');
  assert.equal(resolveShortcut(cfg,'F6',false,false),'markOut');
  assert.equal(resolveShortcut(cfg,'F8',false,true),'');
  assert.deepEqual(decodeShortcuts(encodeShortcuts(cfg)),cfg);
});
const lookup = (items, id) => items.find(x => x.id === id);
const ev = (keyCode, mods = []) => ({ keyCode, type: 0, metaKey: 0, getModifierKeyState: ([k]) => mods.includes(k) });

test('默认键位唯一，保留原生快捷键与重做备用键', () => {
  assert.equal(new Set(defaults.map(x => x.id)).size, defaults.length);
  for (const item of defaults) {
    assert.equal(shortcutError(defaults, item.id, item.key), '');
    assert.equal(resolveShortcut(defaults, item.key, true, item.id === 'merge'), item.id === 'redoAlt' ? 'redo' : item.id);
  }
  assert.equal(resolveShortcut(defaults, 'Ctrl+Shift+Z', false, false), 'redo');
  assert.equal(resolveShortcut(defaults, 'Ctrl+Shift+S', false, false), 'saveAs');
  assert.equal(resolveShortcut(defaults, 'Ctrl+Alt+S', true, false), '');
});

test('冲突提示指出占用命令；全局不可覆盖普通输入；Esc 为保留键', () => {
  assert.match(shortcutError(defaults, 'open', 'Ctrl+S'), /保存/);
  for (const key of ['B', 'Shift+B', 'Shift+Ctrl+S', 'Ctrl+', 'Ctrl+Ctrl+Q', 'F13', 'Esc']) {
    assert.ok(shortcutError(defaults, 'save', key), key);
  }
  assert.equal(shortcutError(defaults, 'up', 'W'), '');
  assert.equal(shortcutError(defaults, 'save', 'Alt+Shift+9'), '');
  assert.equal(shortcutError(defaults, 'save', ''), '');
});

test('键位互换、清除、无序快照与默认恢复互不影响', () => {
  const items = defaultShortcuts();
  lookup(items, 'open').key = 'Ctrl+S';
  lookup(items, 'save').key = 'Ctrl+O';
  lookup(items, 'edit').key = '';
  lookup(items, 'redoAlt').key = '';
  assert.deepEqual(decodeShortcuts(encodeShortcuts(items.slice().reverse())), items);
  assert.equal(resolveShortcut(items, '', true, false), '');
  assert.deepEqual(defaultShortcuts(), defaults);
});

test('损坏配置、重复命令、重复按键与未知项均回退', () => {
  const saved = encodeShortcuts(defaults);
  for (const bad of ['', 'null', '{}', 'x'.repeat(5000), '[', '[null]', saved.replace('open:', 'save:'),
    saved.replace('Ctrl+O', 'Ctrl+S'), saved.replace('open:', 'oops:'), saved.replace('Ctrl+O', 'Q')]) {
    assert.deepEqual(decodeShortcuts(bad), defaults);
  }
});

test('单行命令不抢输入焦点，多选只允许选区操作', () => {
  for (const key of ['Delete', 'Space', 'Enter', 'Up', 'Down', 'Ctrl+A']) {
    assert.equal(resolveShortcut(defaults, key, false, false), '');
  }
  assert.equal(resolveShortcut(defaults, 'Esc', true, true), 'escape');
  assert.equal(resolveShortcut(defaults, 'Delete', true, true), 'delete');
  assert.equal(resolveShortcut(defaults, 'Ctrl+A', true, true), 'selectAll');
  assert.equal(resolveShortcut(defaults, 'Ctrl+J', true, false), '');
  assert.equal(resolveShortcut(defaults, 'Ctrl+J', true, true), 'merge');
  assert.equal(resolveShortcut(defaults, 'Insert', true, true), '');
  assert.equal(resolveShortcut(defaults, 'Ctrl+S', true, true), '');
});

test('事件按实体键映射，忽略抬起、修饰键本身、Meta 和未知键', () => {
  assert.equal(eventChord(ev(2042, ['Shift', 'Ctrl', 'Alt'])), 'Ctrl+Alt+Shift+Z');
  assert.equal(eventChord(ev(2101)), 'F12');
  assert.equal(eventChord(ev(2009)), '9');
  assert.equal(eventChord(ev(2043, ['Ctrl'])), 'Ctrl+,');
  for (const event of [ev(2072), ev(-1), { ...ev(2017), metaKey: 1 }, { ...ev(2017), type: 1 }]) {
    assert.equal(eventChord(event), '');
  }
  assert.equal(shortcutAction(ev(2071), '', false, false), '');
  assert.equal(shortcutAction(ev(2070), '', false, true), 'escape');
});

test('触屏选键均可录入，修饰键与键盘事件顺序一致', () => {
  const keys = api.shortcutKeys();
  assert.equal(new Set(keys).size, keys.length);
  for (const key of keys) {
    assert.equal(shortcutError(defaults, 'find', api.chord(key, true, true, true)), '', key);
  }
  assert.equal(api.chord('Z', true, true, true), eventChord(ev(2042, ['Alt', 'Ctrl', 'Shift'])));
});

test('持久化、热切换、失败回滚与重新加载', async () => {
  const store = new Map();
  const db = { getSync: (k, fallback) => store.get(k) ?? fallback, putSync: (k, v) => store.set(k, v), flush: async () => {} };
  const items = defaultShortcuts();
  lookup(items, 'save').key = 'F12';
  const config = encodeShortcuts(items);
  await saveShortcuts(db, config);
  assert.equal(loadShortcuts(db), config);
  assert.equal(shortcutAction(ev(2101), config, false, false), 'save');
  assert.equal(shortcutAction(ev(2035, ['Ctrl']), config, false, false), '');
  assert.equal(shortcutAction(ev(2035, ['Ctrl']), '', false, false), 'save');
  db.flush = async () => { throw Error('disk'); };
  await assert.rejects(saveShortcuts(db, ''), /disk/);
  assert.equal(loadShortcuts(db), config);
  assert.equal(loadShortcuts(null), '');
});
