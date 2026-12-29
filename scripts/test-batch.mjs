// 运行：node --test scripts/test-batch.mjs（Node 24）。只加载纯算法文件 BatchEdit.ets，不触碰 native/UI。
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const source = readFileSync(new URL('../entry/src/main/ets/core/BatchEdit.ets', import.meta.url), 'utf8')
  .replace(/^import .*;$/gm, '');
const js = stripTypeScriptTypes(source, { mode: 'transform' });
const mod = await import('data:text/javascript;base64,' + Buffer.from(js).toString('base64'));
const {
  batchShiftTimes, batchSetStyle, batchDeleteLines, splitLineAt, mergeConsecutiveLines, checkSubtitleQuality,
  ShiftPart, MAX_ASS_TIME_MS,
  QUALITY_BLANK, QUALITY_DURATION, QUALITY_SPEED, QUALITY_ORDER, QUALITY_OVERLAP,
  DEFAULT_MIN_DURATION_MS, DEFAULT_MAX_DURATION_MS, DEFAULT_MAX_CPS
} = mod;

let serial = 0;
function line(over = {}) {
  return {
    id: over.id ?? ++serial,
    start: 0, end: 2000, text: '字幕', comment: false, layer: 0,
    actor: '', style: 'Default', effect: '', marginL: 0, marginR: 0, marginV: 0,
    ...over
  };
}
function frozen(list) {
  for (const item of list) { Object.freeze(item); }
  return Object.freeze(list);
}
function snap(list) { return structuredClone(list); }

test('导出常量、平移部位与默认阈值', () => {
  assert.equal(MAX_ASS_TIME_MS, 35999990);
  assert.equal(ShiftPart.Both, 0);
  assert.equal(ShiftPart.Start, 1);
  assert.equal(ShiftPart.End, 2);
  assert.equal(QUALITY_BLANK, 'blank');
  assert.equal(QUALITY_DURATION, 'duration');
  assert.equal(QUALITY_SPEED, 'speed');
  assert.equal(QUALITY_ORDER, 'order');
  assert.equal(QUALITY_OVERLAP, 'overlap');
  assert.equal(DEFAULT_MIN_DURATION_MS, 500);
  assert.equal(DEFAULT_MAX_DURATION_MS, 10000);
  assert.equal(DEFAULT_MAX_CPS, 9);
});

test('批量平移：起止/仅起/仅止，输出全量新数组且不修改入参', () => {
  const input = frozen([
    line({ id: 10, start: 1000, end: 3000, text: '甲', actor: 'A' }),
    line({ id: 11, start: 4000, end: 6000, text: '乙', style: 'Sign', actor: 'B', comment: true, layer: 1,
      marginL: 5, marginR: 6, marginV: 7, effect: 'fx' }),
    line({ id: 12, start: 7000, end: 9000, text: '丙' })
  ]);
  const before = snap(input);
  const both = batchShiftTimes(input, [0, 2], 500);
  assert.deepEqual(input, before);
  assert.notEqual(both, input);
  assert.deepEqual(both.map(l => [l.id, l.start, l.end]), [[10, 1500, 3500], [11, 4000, 6000], [12, 7500, 9500]]);
  assert.notEqual(both[0], input[0]);
  assert.notEqual(both[1], input[1]);
  assert.deepEqual({ ...both[1] }, { ...before[1] });
  assert.deepEqual(batchShiftTimes(input, [1], -250, ShiftPart.Start).map(l => [l.start, l.end]),
    [[1000, 3000], [3750, 6000], [7000, 9000]]);
  assert.deepEqual(batchShiftTimes(input, [1], 250, ShiftPart.End).map(l => [l.start, l.end]),
    [[1000, 3000], [4000, 6250], [7000, 9000]]);
  // 默认 part 为 Both；负平移只要结果合法就允许
  assert.deepEqual(batchShiftTimes(input, [0], -1000).map(l => [l.start, l.end]),
    [[0, 2000], [4000, 6000], [7000, 9000]]);
  // 重复下标去重、顺序无关
  assert.deepEqual(batchShiftTimes(input, [2, 0, 2], 10).map(l => [l.start, l.end]),
    [[1010, 3010], [4000, 6000], [7010, 9010]]);
  // 空选择或 0 平移：返回克隆，不改入参
  const empty = batchShiftTimes(input, [], 500);
  assert.deepEqual(empty, before);
  assert.notEqual(empty, input);
  assert.notEqual(empty[0], input[0]);
  const zero = batchShiftTimes(input, [0, 1, 2], 0);
  assert.deepEqual(zero, before);
  assert.notEqual(zero, input);
  // 恰好到达上下界允许
  const edge = frozen([
    line({ id: 1, start: 1000, end: 2000 }),
    line({ id: 2, start: 35997990, end: 35998990 })
  ]);
  assert.deepEqual(batchShiftTimes(edge, [0], -1000).map(l => [l.start, l.end]), [[0, 1000], [35997990, 35998990]]);
  assert.deepEqual(batchShiftTimes(edge, [1], 1000).map(l => [l.start, l.end]), [[1000, 2000], [35998990, 35999990]]);
  assert.deepEqual(input, before);
});

test('批量平移：拒绝负值、结束不晚于开始、溢出与非整数，且不部分生效', () => {
  const input = frozen([
    line({ id: 1, start: 1000, end: 2000 }),
    line({ id: 2, start: 4000, end: 6000 })
  ]);
  const before = snap(input);
  const bad = [
    () => batchShiftTimes(input, [0], -1001),
    () => batchShiftTimes(input, [0, 1], -1001),
    () => batchShiftTimes(input, [1], -4000, ShiftPart.End),
    () => batchShiftTimes(input, [0], 1000, ShiftPart.Start),
    () => batchShiftTimes(input, [1], 2000, ShiftPart.Start),
    () => batchShiftTimes(input, [1], 35999990),
    () => batchShiftTimes(input, [1], 36000000, ShiftPart.End),
    () => batchShiftTimes(input, [0], 1.5),
    () => batchShiftTimes(input, [0], NaN),
    () => batchShiftTimes(input, [0], Infinity),
    () => batchShiftTimes(input, [0], 100, 9),
    () => batchShiftTimes(input, [-1], 100),
    () => batchShiftTimes(input, [2], 100),
    () => batchShiftTimes(input, [0.5], 100)
  ];
  for (const action of bad) {
    assert.throws(action, Error);
    assert.deepEqual(input, before);
  }
  assert.throws(() => batchShiftTimes(input, [0, 1], -1001), /开始时间为负/);
  assert.throws(() => batchShiftTimes(input, [0], 1000, ShiftPart.Start), /结束时间不晚于开始时间/);
  assert.throws(() => batchShiftTimes(input, [1], 35999990), /超出 ASS 上限/);
  assert.throws(() => batchShiftTimes(input, [0], 1.5), /整数毫秒/);
  assert.throws(() => batchShiftTimes(input, [-1], 100), /行号无效/);
});

test('批量样式与批量删除：选中行生效，非法样式/行号拒绝，入参不变', () => {
  const input = frozen([
    line({ id: 10, start: 0, end: 1000, text: '甲' }),
    line({ id: 11, start: 1100, end: 2100, text: '乙', style: 'Note', comment: true }),
    line({ id: 12, start: 2200, end: 3200, text: '丙' }),
    line({ id: 13, start: 3300, end: 4300, text: '丁' })
  ]);
  const before = snap(input);
  const styled = batchSetStyle(input, [0, 2, 0], 'Sign');
  assert.deepEqual(input, before);
  assert.notEqual(styled, input);
  assert.deepEqual(styled.map(l => l.style), ['Sign', 'Note', 'Sign', 'Default']);
  assert.deepEqual(styled.map(l => l.id), [10, 11, 12, 13]);
  assert.notEqual(styled[1], input[1]);
  assert.deepEqual({ ...styled[1] }, { ...before[1] });
  // 选中的注释行也会改样式
  assert.equal(batchSetStyle(input, [1], 'Sign')[1].style, 'Sign');
  const empty = batchSetStyle(input, [], 'Sign');
  assert.deepEqual(empty, before);
  assert.notEqual(empty, input);
  for (const style of ['', '   ', 'A,B', 'A\nB', 'A\rB']) {
    assert.throws(() => batchSetStyle(input, [0], style), Error);
  }
  assert.throws(() => batchSetStyle(input, [4], 'Sign'), /行号无效/);
  assert.throws(() => batchSetStyle(input, [-1], 'Sign'), /行号无效/);
  assert.deepEqual(input, before);
  // 删除
  const removed = batchDeleteLines(input, [2, 0, 2]);
  assert.deepEqual(input, before);
  assert.deepEqual(removed.map(l => l.id), [11, 13]);
  assert.notEqual(removed[0], input[1]);
  assert.deepEqual(removed, snap([input[1], input[3]]));
  assert.deepEqual(batchDeleteLines(input, [0, 1, 2, 3]), []);
  const untouched = batchDeleteLines(input, []);
  assert.deepEqual(untouched, before);
  assert.notEqual(untouched, input);
  assert.throws(() => batchDeleteLines(input, [0, 4]), /行号无效/);
  assert.throws(() => batchDeleteLines(input, [1.2]), /行号无效/);
  assert.deepEqual(input, before);
});

test('按文本位置拆分：按可见文字权重分配时间，可指定切分时间并沿用字段', () => {
  const input = frozen([
    line({ id: 10, start: 500, end: 1500, text: '前' }),
    line({ id: 20, start: 1000, end: 3000, text: 'Hello World', style: 'Sign', actor: '甲', layer: 2,
      marginL: 1, marginR: 2, marginV: 3, effect: 'fx' }),
    line({ id: 30, start: 4000, end: 5000, text: '后' })
  ]);
  const before = snap(input);
  const out = splitLineAt(input, 1, 5);
  assert.deepEqual(input, before);
  assert.equal(out.length, 4);
  assert.deepEqual(out.map(l => l.id), [10, 20, -1, 30]);
  assert.deepEqual(out.map(l => [l.start, l.end]), [[500, 1500], [1000, 2000], [2000, 3000], [4000, 5000]]);
  assert.equal(out[1].text, 'Hello');
  assert.equal(out[2].text, 'World');
  for (const key of ['style', 'actor', 'comment', 'layer', 'marginL', 'marginR', 'marginV', 'effect']) {
    assert.equal(out[1][key], input[1][key], key);
    assert.equal(out[2][key], input[1][key], key);
  }
  assert.notEqual(out[1], input[1]);
  assert.notEqual(out[2], input[1]);
  assert.notEqual(out[0], input[0]);
  // 显式切分时间（毫秒整数，start < t < end）
  const timed = splitLineAt(input, 1, 5, 1250);
  assert.deepEqual(timed.map(l => [l.start, l.end]), [[500, 1500], [1000, 1250], [1250, 3000], [4000, 5000]]);
  assert.deepEqual(input, before);
  for (const t of [1000, 3000, 999, 3001, 1250.5, NaN]) {
    assert.throws(() => splitLineAt(input, 1, 5, t), Error);
  }
  assert.throws(() => splitLineAt(input, 3, 0), /行号无效/);
  assert.throws(() => splitLineAt(input, -1, 0), /行号无效/);
  assert.throws(() => splitLineAt(input, 0.5, 0), /行号无效/);
  assert.throws(() => splitLineAt(input, 1, -1), /超出字幕文本范围/);
  assert.throws(() => splitLineAt(input, 1, 999), /超出字幕文本范围/);
  // 原行时间无效不能拆
  assert.throws(() => splitLineAt(frozen([line({ start: 2000, end: 2000, text: 'AB' })]), 0, 1), /原行时间无效/);
  assert.throws(() => splitLineAt(frozen([line({ start: 0, end: 1, text: 'AB' })]), 0, 1), /时长过短/);
  assert.throws(() => splitLineAt([line({ start: 0, end: 10, text: 'AB' })], 0, 1), /时长过短/);
  assert.equal(splitLineAt([line({ text: 'A\\{B\\}C' })], 0, 3)[1].text, 'B\\}C');
});

test('拆分边界：不拆标签/控制符/代理对/绘图，去掉边界空白与换行，两侧都要有可见文字', () => {
  // \\N 换行边界
  let input = frozen([line({ id: 1, start: 1000, end: 3000, text: '你好\\N世界' })]);
  let out = splitLineAt(input, 0, 2);
  assert.deepEqual([out[0].text, out[1].text], ['你好', '世界']);
  assert.deepEqual([out[0].end, out[1].start], [2000, 2000]);
  out = splitLineAt(input, 0, 4);
  assert.deepEqual([out[0].text, out[1].text], ['你好', '世界']);
  assert.throws(() => splitLineAt(input, 0, 3), /控制符内部/);
  // \\h 硬空格边界
  input = frozen([line({ id: 2, start: 1000, end: 3000, text: 'A\\hB' })]);
  assert.throws(() => splitLineAt(input, 0, 2), /控制符内部/);
  out = splitLineAt(input, 0, 1);
  assert.deepEqual([out[0].text, out[1].text], ['A', 'B']);
  // {...} 标签边界
  input = frozen([line({ id: 3, start: 1000, end: 3000, text: '{\\i1}你好{\\i0}' })]);
  assert.throws(() => splitLineAt(input, 0, 2), /样式标签内部/);
  assert.throws(() => splitLineAt(input, 0, 5), /左半没有可见文字/);
  out = splitLineAt(input, 0, 6);
  assert.deepEqual([out[0].text, out[1].text], ['{\\i1}你', '好{\\i0}']);
  assert.deepEqual([out[0].end, out[1].start], [2000, 2000]);
  // 绘图：内容中、标签内部、绘图激活处都不能切
  input = frozen([line({ id: 4, start: 1000, end: 3000, text: 'Hello{\\p1}m 0 0 l 10 0{\\p0}World' })]);
  assert.throws(() => splitLineAt(input, 0, 7), /样式标签内部/);
  assert.throws(() => splitLineAt(input, 0, 12), /不能拆分绘图内容/);
  out = splitLineAt(input, 0, 5);
  assert.deepEqual([out[0].text, out[1].text], ['Hello', '{\\p1}m 0 0 l 10 0{\\p0}World']);
  const afterTag = 'Hello{\\p1}m 0 0 l 10 0{\\p0}'.length;
  out = splitLineAt(input, 0, afterTag);
  assert.deepEqual([out[0].text, out[1].text], ['Hello{\\p1}m 0 0 l 10 0{\\p0}', 'World']);
  input = frozen([line({ id: 5, start: 1000, end: 3000, text: '{\\p1}m 0 0 l 10 0{\\p0}' })]);
  assert.throws(() => splitLineAt(input, 0, 10), /不能拆分绘图内容/);
  assert.throws(() => splitLineAt(input, 0, 0), /左半没有可见文字/);
  // 代理对
  input = frozen([line({ id: 6, start: 1000, end: 3000, text: 'A😀B' })]);
  assert.throws(() => splitLineAt(input, 0, 2), /不能拆开一个字符/);
  out = splitLineAt(input, 0, 1);
  assert.deepEqual([out[0].text, out[1].text], ['A', '😀B']);
  out = splitLineAt(input, 0, 3);
  assert.deepEqual([out[0].text, out[1].text], ['A😀', 'B']);
  // 边界空白被去掉；两侧都必须有可见文字
  input = frozen([line({ id: 7, start: 1000, end: 3000, text: 'Hi There' })]);
  out = splitLineAt(input, 0, 3);
  assert.deepEqual([out[0].text, out[1].text], ['Hi', 'There']);
  input = frozen([line({ id: 8, start: 1000, end: 3000, text: '  Hi  ' })]);
  assert.throws(() => splitLineAt(input, 0, 0), /左半没有可见文字/);
  assert.throws(() => splitLineAt(input, 0, 6), /右半没有可见文字/);
  input = frozen([line({ id: 9, start: 1000, end: 3000, text: 'Hi{\\i0}' })]);
  assert.throws(() => splitLineAt(input, 0, 7), /右半没有可见文字/);
  // 未闭合标签之后没有可见文字
  input = frozen([line({ id: 10, start: 1000, end: 3000, text: 'Hi{world' })]);
  assert.throws(() => splitLineAt(input, 0, 2), /右半没有可见文字/);
  // 注释行也可拆，注释标志与样式保留
  input = frozen([line({ id: 11, start: 1000, end: 3000, text: '甲乙', comment: true, style: 'Note' })]);
  out = splitLineAt(input, 0, 1);
  assert.deepEqual(out.map(l => [l.text, l.comment, l.style]), [['甲', true, 'Note'], ['乙', true, 'Note']]);
  // 连续拆分产生不重复的负数占位 id
  input = frozen([line({ id: 7, start: 0, end: 3000, text: 'AAABBB' })]);
  const first = splitLineAt(input, 0, 3);
  assert.deepEqual(first.map(l => l.id), [7, -1]);
  const second = splitLineAt(first, 0, 1);
  assert.deepEqual(second.map(l => [l.id, l.text]), [[7, 'A'], [-2, 'AA'], [-1, 'BBB']]);
  // 输入已含 -1 时新 id 顺延
  input = frozen([line({ id: -1, start: 0, end: 2000, text: 'AB' })]);
  out = splitLineAt(input, 0, 1);
  assert.deepEqual(out.map(l => l.id), [-1, -2]);
});

test('连续行合并：文本换行连接、时间取包络、沿用首行元数据，拒绝非连续与混合注释', () => {
  const input = frozen([
    line({ id: 10, start: 1000, end: 2000, text: '第一句', style: 'A', actor: '甲', layer: 0 }),
    line({ id: 11, start: 2500, end: 3500, text: ' second ', style: 'B', actor: '乙', layer: 1 }),
    line({ id: 12, start: 4000, end: 5000, text: '\\N第三句\\N', style: 'C' }),
    line({ id: 13, start: 6000, end: 7000, text: '不合并' })
  ]);
  const before = snap(input);
  const out = mergeConsecutiveLines(input, [2, 1]);
  assert.deepEqual(input, before);
  assert.equal(out.length, 3);
  assert.deepEqual(out.map(l => l.id), [10, 11, 13]);
  assert.equal(out[1].text, 'second\\N第三句');
  assert.deepEqual([out[1].start, out[1].end], [2500, 5000]);
  assert.deepEqual([out[1].style, out[1].actor, out[1].layer, out[1].comment], ['B', '乙', 1, false]);
  assert.notEqual(out[0], input[0]);
  assert.notEqual(out[1], input[1]);
  // 文本首尾空白/换行去掉，空段跳过
  const parts = frozen([
    line({ id: 1, start: 0, end: 1000, text: 'A' }),
    line({ id: 2, start: 1000, end: 2000, text: '' }),
    line({ id: 3, start: 2000, end: 3000, text: '  \\N  ' }),
    line({ id: 4, start: 3000, end: 4000, text: ' B ' })
  ]);
  assert.equal(mergeConsecutiveLines(parts, [0, 1, 2, 3])[0].text, 'A\\NB');
  // 时间包络不要求行本身按时间排序
  const envelope = frozen([
    line({ id: 1, start: 3000, end: 4000, text: '后' }),
    line({ id: 2, start: 1000, end: 2000, text: '前' })
  ]);
  const merged = mergeConsecutiveLines(envelope, [0, 1]);
  assert.equal(merged.length, 1);
  assert.deepEqual([merged[0].start, merged[0].end, merged[0].id, merged[0].text], [1000, 4000, 1, '后\\N前']);
  // 注释行可以互相合并
  const notes = frozen([
    line({ id: 1, start: 0, end: 1000, text: '注一', comment: true }),
    line({ id: 2, start: 1000, end: 2000, text: '注二', comment: true })
  ]);
  const mergedNote = mergeConsecutiveLines(notes, [0, 1]);
  assert.deepEqual([mergedNote[0].text, mergedNote[0].comment], ['注一\\N注二', true]);
  // 拒绝
  assert.throws(() => mergeConsecutiveLines(input, [0]), /至少选择两行/);
  assert.throws(() => mergeConsecutiveLines(input, []), /至少选择两行/);
  assert.throws(() => mergeConsecutiveLines(input, [0, 2]), /连续/);
  assert.throws(() => mergeConsecutiveLines(input, [0, 1, 3]), /连续/);
  assert.throws(() => mergeConsecutiveLines(input, [0, 4]), /行号无效/);
  const mixed = frozen([
    line({ id: 1, start: 0, end: 1000, text: '对白' }),
    line({ id: 2, start: 1000, end: 2000, text: '注释', comment: true })
  ]);
  assert.throws(() => mergeConsecutiveLines(mixed, [0, 1]), /注释行与对白行不能合并/);
  assert.throws(() => mergeConsecutiveLines(frozen([
    line({ id: 1, start: 0, end: 1000, text: 'A' }),
    line({ id: 2, start: 2000, end: 2000, text: 'B' })
  ]), [0, 1]), /时间无效/);
  assert.deepEqual(input, before);
});

test('质量检查：空白、时长与默认阈值，空白/纯标签/纯换行报 blank，绘图不算空白', () => {
  const clean = frozen([
    line({ id: 1, start: 0, end: 2000, text: '你好' }),
    line({ id: 2, start: 2100, end: 4100, text: '世界' })
  ]);
  const cleanBefore = snap(clean);
  assert.deepEqual(checkSubtitleQuality(clean), []);
  assert.deepEqual(clean, cleanBefore);
  const blanks = frozen([
    line({ id: 1, start: 0, end: 2000, text: '' }),
    line({ id: 2, start: 2100, end: 4100, text: '   \\N\\h  ' }),
    line({ id: 3, start: 4200, end: 6200, text: '{\\an8}{\\i1}' }),
    line({ id: 4, start: 6300, end: 8300, text: '{\\p1}m 0 0 l 10 0 l 10 10{\\p0}' }),
    line({ id: 5, start: 8400, end: 10400, text: '   ', comment: true })
  ]);
  assert.deepEqual(checkSubtitleQuality(blanks).map(i => [i.index, i.kind, i.related, i.value]),
    [[0, 'blank', -1, 0], [1, 'blank', -1, 0], [2, 'blank', -1, 0]]);
  const durations = frozen([
    line({ id: 1, start: 0, end: 400, text: '短' }),
    line({ id: 2, start: 1000, end: 12000, text: '长' }),
    line({ id: 3, start: 12000, end: 12500, text: '刚好' })
  ]);
  assert.deepEqual(checkSubtitleQuality(durations).map(i => [i.index, i.kind, i.value]),
    [[0, 'duration', 400], [1, 'duration', 11000]]);
  // 自定义阈值
  assert.deepEqual(checkSubtitleQuality(frozen([line({ start: 0, end: 400, text: '短' })]),
    { minDurationMs: 200, maxDurationMs: 5000, maxCps: 20 }), []);
  assert.deepEqual(checkSubtitleQuality(durations, { minDurationMs: 600, maxDurationMs: 20000 }).map(i => [i.index, i.kind]),
    [[0, 'duration'], [2, 'duration']]);
  assert.throws(() => checkSubtitleQuality([], { minDurationMs: -1 }), /最短时长/);
  assert.throws(() => checkSubtitleQuality([], { minDurationMs: 600, maxDurationMs: 500 }), /最长时长/);
  assert.throws(() => checkSubtitleQuality([], { maxCps: 0 }), /阅读速度/);
  assert.throws(() => checkSubtitleQuality([], { maxCps: NaN }), /阅读速度/);
  assert.throws(() => checkSubtitleQuality([], { minDurationMs: NaN }), /最短时长/);
  assert.deepEqual(checkSubtitleQuality([]), []);
});

test('质量检查：阅读速度按权重计，标签/绘图/空格不计，双语合并计算', () => {
  // 10 个汉字 / 1s = 10 > 9
  let issues = checkSubtitleQuality(frozen([line({ start: 0, end: 1000, text: '一二三四五六七八九十' })]));
  assert.deepEqual(issues.map(i => [i.index, i.kind, i.value]), [[0, 'speed', 10]]);
  // 10 个拉丁字母 / 1s = 5，不报
  issues = checkSubtitleQuality(frozen([line({ start: 0, end: 1000, text: 'abcdefghij' })]));
  assert.deepEqual(issues, []);
  // 含空格的 20 个拉丁字母 / 1s = 10 > 9
  issues = checkSubtitleQuality(frozen([line({ start: 0, end: 1000, text: 'abcdefghij klmnopqrst' })]));
  assert.deepEqual(issues.map(i => [i.index, i.kind, i.value]), [[0, 'speed', 10]]);
  // 标签、空格、硬空格、换行不计
  issues = checkSubtitleQuality(frozen([line({ start: 0, end: 1000, text: '{\\i1}你 好{\\i0}\\N\\h' })]));
  assert.deepEqual(issues, []);
  // 绘图内容不计：50 个绘图区汉字只当绘图内容；9 个可见汉字/1s = 9 不超
  issues = checkSubtitleQuality(frozen([line({
    start: 0, end: 1000, text: '{\\p1}一二三四五六七八九十甲乙丙丁{\\p0}一二三四五六七八九'
  })]));
  assert.deepEqual(issues, []);
  // 双语：2 个汉字 + 5 个拉丁字母 = 4.5 权重；0.5s -> 9.0 不超，8.9 上限则报
  const bilingual = frozen([line({ start: 0, end: 500, text: '你好\\Nhello' })]);
  assert.deepEqual(checkSubtitleQuality(bilingual), []);
  assert.deepEqual(checkSubtitleQuality(bilingual, { maxCps: 8.9 }).map(i => [i.kind, i.value]), [['speed', 9]]);
  // 全角标点权重 1：6 个字符/1s = 6
  const punct = frozen([line({ start: 0, end: 1000, text: '你好，世界！' })]);
  assert.deepEqual(checkSubtitleQuality(punct), []);
  assert.deepEqual(checkSubtitleQuality(punct, { maxCps: 5 }).map(i => [i.kind, i.value]), [['speed', 6]]);
  // 代理对（emoji）权重 1：5 个 / 0.5s = 10
  issues = checkSubtitleQuality(frozen([line({ start: 0, end: 500, text: '😀😀😀😀😀' })]));
  assert.deepEqual(issues.map(i => [i.kind, i.value]), [['speed', 10]]);
  // 注释行不查速度
  issues = checkSubtitleQuality(frozen([line({ start: 0, end: 500, text: '一二三四五六七八九十', comment: true })]));
  assert.deepEqual(issues, []);
  // 时长过短与速度可同时报（0.25s 内 3 个汉字 = 12）
  issues = checkSubtitleQuality(frozen([line({ start: 0, end: 250, text: '一二三' })]));
  assert.deepEqual(issues.map(i => [i.kind, i.value]), [['duration', 250], ['speed', 12]]);
});

test('质量检查：无效时间、顺序与重叠（考虑注释、绘图、双语、样式、层）', () => {
  // 无效时间 -> duration，不参与顺序/重叠；注释行完全跳过
  let issues = checkSubtitleQuality(frozen([
    line({ start: 2000, end: 2000, text: '零' }),
    line({ start: -10, end: 1000, text: '负' }),
    line({ start: 0, end: 35999991, text: '溢出' }),
    line({ start: 0, end: 1000.5, text: '小数' }),
    line({ start: 500, end: 500, text: '注释', comment: true })
  ]));
  assert.deepEqual(issues.map(i => [i.index, i.kind]), [[0, 'duration'], [1, 'duration'], [2, 'duration'], [3, 'duration']]);
  // 顺序：行 2 的 start 早于此前最大 start；重叠每行一条
  issues = checkSubtitleQuality(frozen([
    line({ start: 0, end: 1500, text: '甲' }),
    line({ start: 500, end: 1800, text: '乙' }),
    line({ start: 100, end: 1200, text: '丙' })
  ]));
  assert.deepEqual(issues.map(i => [i.index, i.kind, i.value, i.related]),
    [[1, 'overlap', 1000, 0], [2, 'order', 400, 1], [2, 'overlap', 700, 1]]);
  // 注释行不参与顺序/重叠
  issues = checkSubtitleQuality(frozen([
    line({ start: 0, end: 2000, text: '甲' }),
    line({ start: 100, end: 1800, text: '注', comment: true }),
    line({ start: 500, end: 2500, text: '乙' })
  ]));
  assert.deepEqual(issues.map(i => [i.index, i.kind, i.value, i.related]), [[2, 'overlap', 1500, 0]]);
  // 双语/叠加：不同样式或不同层不报重叠，相同时间也不报顺序
  issues = checkSubtitleQuality(frozen([
    line({ start: 0, end: 2000, text: '中文', style: 'Default', layer: 0 }),
    line({ start: 0, end: 2000, text: 'English', style: 'Secondary', layer: 0 }),
    line({ start: 0, end: 2000, text: 'Sign', style: 'Sign', layer: 1 })
  ]));
  assert.deepEqual(issues, []);
  // 同层不同样式不报；同一样式不同层不报；同层同一样式才报
  issues = checkSubtitleQuality(frozen([
    line({ start: 0, end: 2000, text: '甲', style: 'Default', layer: 0 }),
    line({ start: 1000, end: 3000, text: '乙', style: 'Default', layer: 1 }),
    line({ start: 1200, end: 2800, text: '丙', style: 'Sign', layer: 0 }),
    line({ start: 1500, end: 2500, text: '丁', style: 'Default', layer: 0 })
  ]));
  assert.deepEqual(issues.map(i => [i.index, i.kind, i.value, i.related]), [[3, 'overlap', 500, 0]]);
  // 绘图行参与顺序与重叠，但不报空白/时长/速度
  issues = checkSubtitleQuality(frozen([
    line({ start: 0, end: 2000, text: '甲' }),
    line({ start: 1000, end: 3000, text: '{\\p1}m 0 0 l 10 0{\\p0}' }),
    line({ start: 500, end: 1200, text: '乙' })
  ]));
  assert.deepEqual(issues.map(i => [i.index, i.kind, i.value, i.related]),
    [[1, 'overlap', 1000, 0], [2, 'order', 500, 1], [2, 'overlap', 200, 1]]);
  // 每行最多一条重叠：取重叠时长最大的伙伴（历史 end 最大者）
  issues = checkSubtitleQuality(frozen([
    line({ start: 0, end: 1000, text: '甲' }),
    line({ start: 400, end: 900, text: '乙' }),
    line({ start: 600, end: 800, text: '丙' })
  ]), { minDurationMs: 0 });
  assert.deepEqual(issues.map(i => [i.index, i.kind, i.value, i.related]),
    [[1, 'overlap', 500, 0], [2, 'overlap', 200, 0]]);
  // 回归：行 1 与行 0 重叠、行 2 与行 1 重叠，三行同一簇时前两行也要各自报一条
  // （不能只因为行 2 的 end 最大就漏掉行 0/1 之间的重叠）
  issues = checkSubtitleQuality(frozen([
    line({ start: 500, end: 600, text: '甲' }),
    line({ start: 100, end: 1000, text: '乙' }),
    line({ start: 0, end: 2000, text: '丙' })
  ]), { minDurationMs: 0, maxCps: 20 });
  assert.deepEqual(issues.map(i => [i.index, i.kind, i.value, i.related]),
    [[1, 'order', 400, 0], [1, 'overlap', 100, 0], [2, 'order', 500, 0], [2, 'overlap', 900, 1]]);
  // 空白行不参与顺序/重叠；首尾相接不算重叠
  issues = checkSubtitleQuality(frozen([
    line({ start: 0, end: 2000, text: '甲' }),
    line({ start: 100, end: 900, text: '   ' }),
    line({ start: 500, end: 1500, text: '乙' }),
    line({ start: 2000, end: 3000, text: '丙' })
  ]));
  assert.deepEqual(issues.map(i => [i.index, i.kind, i.value, i.related]),
    [[1, 'blank', 0, -1], [2, 'overlap', 1000, 0]]);
  // 两行首尾相接不报
  assert.deepEqual(checkSubtitleQuality(frozen([
    line({ start: 0, end: 2000, text: '甲' }),
    line({ start: 2000, end: 4000, text: '乙' })
  ])), []);
  // 大规模连续输入（线性/近线性，无两两比较）
  const many = [];
  for (let i = 0; i < 5000; i++) {
    many.push(line({ id: i + 1, start: i * 3000, end: i * 3000 + 2000, text: '字' }));
  }
  assert.deepEqual(checkSubtitleQuality(frozen(many)), []);
});

test('重叠与顺序判定和暴力对照一致（随机小样本性质测试）', () => {
  let seed = 0x12345678;
  const rand = (n) => {
    seed ^= seed << 13; seed >>>= 0;
    seed ^= seed >>> 17;
    seed ^= seed << 5; seed >>>= 0;
    return seed % n;
  };
  for (let round = 0; round < 300; round++) {
    const count = 2 + rand(14);
    const rows = [];
    for (let i = 0; i < count; i++) {
      const start = rand(40);
      const end = start + 1 + rand(15);
      rows.push(line({
        id: i + 1, start, end, text: '甲',
        style: rand(3) === 0 ? 'B' : 'A', layer: rand(2), comment: rand(11) === 0
      }));
    }
    const data = frozen(rows);
    const issues = checkSubtitleQuality(data, { minDurationMs: 0, maxDurationMs: 100000, maxCps: 1000 });
    const overlaps = issues.filter(i => i.kind === 'overlap');
    // 期望：每个与更早行（同层同样式、非注释）重叠的行恰好一条 overlap
    const expected = [];
    for (let i = 0; i < rows.length; i++) {
      const a = rows[i];
      let found = false;
      for (let j = 0; j < i; j++) {
        const b = rows[j];
        if (a.comment || b.comment) { continue; }
        if (a.layer !== b.layer || a.style !== b.style) { continue; }
        if (Math.max(a.start, b.start) < Math.min(a.end, b.end)) { found = true; break; }
      }
      if (found) { expected.push(i); }
    }
    assert.deepEqual(overlaps.map(i => i.index), expected, 'overlap round ' + round);
    for (const issue of overlaps) {
      assert.ok(issue.related >= 0 && issue.related < issue.index);
      const a = rows[issue.index];
      const b = rows[issue.related];
      assert.equal(a.layer, b.layer);
      assert.equal(a.style, b.style);
      assert.equal(issue.value, Math.min(a.end, b.end) - Math.max(a.start, b.start));
      assert.ok(issue.value > 0);
    }
    const orders = issues.filter(i => i.kind === 'order').map(i => i.index);
    const expectedOrders = [];
    let maxStart = -1;
    for (let i = 0; i < rows.length; i++) {
      const a = rows[i];
      if (a.comment) { continue; }
      if (a.start < maxStart) {
        expectedOrders.push(i);
      } else if (a.start > maxStart) {
        maxStart = a.start;
      }
    }
    assert.deepEqual(orders, expectedOrders, 'order round ' + round);
  }
});
