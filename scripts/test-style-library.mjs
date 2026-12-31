import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { stripTypeScriptTypes } from "node:module";

const src = readFileSync(new URL('../entry/src/main/ets/core/StyleLibrary.ets', import.meta.url), 'utf8').replace(/^import .*;$/gm, '');
const mod = await import('data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(src)).toString('base64'));

const presets = mod.stylePresets('家族');
test('四个独立预设，完整颜色与样式字段可用', () => {
  assert.equal(new Set(presets.map(s => s.name)).size, 4);
  assert.ok(presets.every(mod.validStyle));
  assert.deepEqual(presets.map(s => s.alignment), [2,8,5,2]);
  assert.ok(mod.validStyle({...presets[0], primary: -1}));
});
test('同名替换须明确授权，收藏和原样式隔离', () => {
  const s = {...presets[0]}; const a = mod.updateLibrary([], s, false);
  s.angle = 33; assert.throws(() => mod.updateLibrary(a, s, false));
  const b = mod.updateLibrary(a, s, true);
  assert.equal(a[0].angle, 0); assert.deepEqual(b, [s]);
});
test('拒绝异常样式、损坏存储和超限追加，满库可替换', () => {
  for (const change of [{font: 'x,y'}, {name:'a\n'}, {primary:2**32}, {fontsize:0}, {alignment:10}, {angle:NaN}, {italic:0}]) {
    assert.throws(() => mod.updateLibrary([], {...presets[0], ...change}, false));
  }
  const a = Array.from({length:48}, (_, i) => ({...presets[0], name:'s'+i}));
  assert.throws(() => mod.updateLibrary(a, presets[1], true));
  assert.equal(mod.updateLibrary(a, a[5], true).length,48);
  const lib = Object.create(mod.StyleLibrary.prototype);
  let data; lib.store = {getSync: (_, empty) => data ?? empty, putSync: (_, v) => data = v, deleteSync: () => data = undefined, flushSync() {}};
  lib.write(a); assert.deepEqual(lib.read(),a);
  data[1] = '{}'; assert.throws(() => lib.read());
  lib.write([]); assert.deepEqual(lib.read(), []);
});
