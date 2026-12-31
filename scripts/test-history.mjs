// node scripts/test-history.mjs (Node 24). Exercise the shipped facade, not a port.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { stripTypeScriptTypes } from "node:module";
import { test } from "node:test";

let serial = 0;
const ok = { ok: true };
const fail = { ok: false, code: -1, error: "refused" };
const line = (text = "") => ({
  id: ++serial, text, start: 0, end: 2000, style: "Default", actor: "", effect: "",
  comment: false, layer: 0, marginL: 0, marginR: 0, marginV: 0
});
const create = () => ({ rows: [line()], styles: [{ name: "Default" }, { name: "注释" }], files: [] });
const mock = {
  create, clone: structuredClone, clearChanges() {}, lastError: () => "refused",
  timingCreate: doc => ({ doc }), timingCommit: () => true, timingDestroy() {},
  replace(d, needle, replacement) {
    let linesChanged = 0;
    for (const row of d.rows) {
      if (!row.text.includes(needle)) continue;
      row.text = row.text.replaceAll(needle, replacement); linesChanged++;
    }
    return { linesChanged };
  },
  load: text => text === "bad" ? null : { ...create(), rows: text.split("\n").map(line) },
  loadFile: path => path === "bad" ? undefined : mock.load(path),
  saveFile: (_, path) => path === "bad" ? fail : ok,
  lineCount: d => d.rows.length, lines: d => structuredClone(d.rows),
  lineAt: (d, i) => structuredClone(d.rows[i] ?? null),
  styles: d => structuredClone(d.styles), attachments: d => structuredClone(d.files),
  attachmentInsert(d, name) { d.files.push(name); return ok; },
  removeStyle(d, i) { d.styles.splice(i, 1); return 0; },
  addStyle(d, name) { return d.styles.some(s => s.name === name) ? -1 : d.styles.push({name}) - 1; },
  updateStyle(d, i, style) { d.styles[i] = structuredClone(style); return style.font ? ok : fail; },
  insertLine(d, i) { d.rows.splice(i, 0, line()); return i; },
  removeLine(d, i) { d.rows.splice(i, 1); return ok; },
  removeLines(d, ids) {
    const drop = new Set(ids), before = d.rows.length;
    d.rows = d.rows.filter(row => !drop.has(row.id));
    return before - d.rows.length;
  },
  moveLine(d, id, index) {
    const i = d.rows.findIndex(row => row.id === id);
    if (i < 0) return -1;
    d.rows.splice(index, 0, ...d.rows.splice(i, 1));
    return index;
  },
  shiftTimes(d, delta) {
    for (const row of d.rows) { row.start += delta; row.end += delta; }
    return ok;
  },
  setLineTimes(d, i, start, end) {
    if (start > end) return fail;
    Object.assign(d.rows[i], { start, end }); return ok;
  },
  setLineMargins(d, i, marginL, marginR, marginV) {
    Object.assign(d.rows[i], { marginL, marginR, marginV }); return ok;
  }
};
for (const key of ["text", "style", "actor", "effect", "comment", "layer"]) {
  mock["setLine" + key[0].toUpperCase() + key.slice(1)] = (d, i, value) => {
    d.rows[i][key] = key === "comment" ? Boolean(value) : value;
    if (value === "throw") throw Error("native exception");
    return ok;
  };
}

const path = new URL("../entry/src/main/ets/core/AegisubCore.ets", import.meta.url);
const source = readFileSync(path, "utf8").replace(/^import .*;$/gm, "");
const js = stripTypeScriptTypes("const nativeAegisub = globalThis.historyMock;\n" + source);
globalThis.historyMock = mock;
const { AegisubCore } = await import("data:text/javascript;base64," + Buffer.from(js).toString("base64"));
delete globalThis.historyMock;
const make = () => AegisubCore.isolated();
test('从库中新建完整样式只需撤销一次，失败保留重做栈', () => {
  const core = make(), initial = core.styles();
  const style = {name: '译文', font: 'Example', bold: true, spacing: 5};
  core.createStyle(style); assert.deepEqual(core.styles(), [...initial, style]);
  assert.ok(core.undo()); assert.deepEqual(core.styles(), initial);
  assert.throws(() => core.createStyle({...style, font:''}));
  assert.throws(() => core.createStyle(initial[0])); assert.deepEqual(core.styles(), initial);
  assert.ok(core.redo()); assert.deepEqual(core.styles(), [...initial, style]);
});

test("整句所有字段、末尾追加、撤销与重做均保持行 ID", () => {
  const c = make(), original = c.lines();
  const edited = { ...original[0], text: "{\\i1}你好", actor: "甲", effect: "fx", style: "注释",
    start: 300, end: 2300, comment: true, layer: 4, marginL: 1, marginR: 2, marginV: 3 };
  assert.equal(c.commitLine(0, edited, true), 1);
  assert.equal(c.undoDepth, 1);
  const after = c.lines();
  assert.deepEqual(after[0], edited);
  assert.deepEqual([after[1].text, after[1].style, after[1].start, after[1].end], ["", "注释", 2300, 4300]);
  assert.ok(c.undo()); assert.deepEqual(c.lines(), original);
  assert.ok(c.redo()); assert.deepEqual(c.lines(), after);
  assert.equal(c.commitLine(0, edited, true), 1);
  assert.equal(c.commitLine(0, edited, false), 0);
  c.setLineText(0, edited.text); c.setLineTimes(0, edited.start, edited.end);
  c.setLineStyle(0, edited.style); c.setLineComment(0, edited.comment);
  assert.equal(c.undoDepth, 1);
});

test("保存点、分支和失败事务不污染重做", () => {
  const c = make();
  c.openTextAt("A\nB", "first.ass");
  c.setLineText(0, "C"); c.markPersisted();
  const saved = c.revision(), before = c.lines();
  c.setLineText(0, "D"); const oldBranch = c.revision();
  assert.ok(c.isDirty()); c.undo(); assert.equal(c.isDirty(), false);
  for (const action of [
    () => c.commitLine(0, { ...before[0], text: "bad", start: 4000 }, false),
    () => c.commitLine(0, { ...before[0], text: "bad", actor: "throw" }, false),
    () => c.moveLine(-1, 0), () => c.openText("bad"), () => c.openFile("bad"), () => c.save("bad")
  ]) {
    assert.throws(action); assert.deepEqual(c.lines(), before);
    assert.equal(c.currentPath, "first.ass"); assert.equal(c.revision(), saved);
    assert.ok(c.canRedo); assert.equal(c.undoDepth, 1);
  }
  c.commitLine(0, before[0], false); assert.ok(c.redo()); assert.ok(c.isDirty());
  c.undo(); c.setLineText(0, "E"); assert.notEqual(c.revision(), oldBranch);
  assert.equal(c.redo(), false); c.save(); assert.equal(c.isDirty(), false);
  c.undo(); assert.ok(c.isDirty()); c.redo(); assert.equal(c.isDirty(), false);
});

test("跨文档清空两个栈并重置保存点", () => {
  const c = make();
  for (const open of [() => c.openFile("x.ass"), () => c.openTextAt("y", "y.ass"),
    () => c.openText("z"), () => c.newScript()]) {
    c.setLineText(0, "1"); c.setLineText(0, "2"); c.undo();
    open(); assert.equal(c.undo(), false); assert.equal(c.redo(), false); assert.equal(c.isDirty(), false);
  }
});

test("4096 行批删与整稿平移可连续往返", () => {
  const c = make();
  c.openText(Array.from({ length: 8192 }, (_, i) => String(i)).join("\n"));
  const before = c.lines();
  assert.equal(c.deleteRows(Array.from({ length: 4096 }, (_, i) => 2 * i)), 4096);
  const half = c.lines(); assert.deepEqual(half, before.filter((_, i) => i % 2));
  c.shiftTimes(900); const shifted = c.lines(); assert.ok(shifted.every(r => r.start === 900 && r.end === 2900));
  c.undo(); assert.deepEqual(c.lines(), half); c.undo(); assert.deepEqual(c.lines(), before);
  c.redo(); assert.deepEqual(c.lines(), half); c.redo(); assert.deepEqual(c.lines(), shifted);
});

test("空稿连续听写 20 句并逐句往返", () => {
  const c = make();
  for (let i = 0; i < 20; i++) {
    assert.equal(c.commitLine(i, { ...c.lineAt(i), text: `句 ${i}` }, true), i + 1);
  }
  const after = c.lines(); assert.equal(after.length, 21);
  for (let i = 20; i > 0; i--) { assert.ok(c.undo()); assert.equal(c.lineCount(), i); }
  assert.equal(c.isDirty(), false);
  for (let i = 0; i < 20; i++) assert.ok(c.redo());
  assert.deepEqual(c.lines(), after);
});

test("插入下标零、移动、删除、样式与附件", () => {
  const c = make();
  const state = () => [c.lines(), c.styles(), c.attachments()];
  const before = state();
  c.insertLine(0); c.moveRow(1, -1); c.removeLine(0); c.removeStyle(1); c.attachFile("a.ttf");
  const after = state(); assert.equal(c.undoDepth, 5);
  for (let i = 0; i < 5; i++) assert.ok(c.undo());
  assert.deepEqual(state(), before);
  for (let i = 0; i < 5; i++) assert.ok(c.redo());
  assert.deepEqual(state(), after);
});

test("替换、计时草稿隔离及跨版本拒绝提交", () => {
  const c = make(); c.openText("A\nAA");
  const t = c.createTiming();
  t.doc.rows[0].start = 500; assert.equal(c.lineAt(0).start, 0);
  assert.ok(c.commitTiming(t)); assert.equal(c.lineAt(0).start, 500);
  assert.ok(c.commitTiming(t)); assert.equal(c.undoDepth, 1);
  c.replaceAll("A", "B"); assert.equal(c.lineAt(1).text, "BB");
  t.doc.rows[0].start = 700; assert.equal(c.commitTiming(t), false);
  c.undo(); assert.equal(c.lineAt(0).start, 500); assert.equal(c.lineAt(1).text, "AA");
  c.replaceAll("Z", "Q"); assert.ok(c.canRedo);
  c.undo(); assert.equal(c.lineAt(0).start, 0); c.destroyTiming(t);
});

test("历史容量有界且重做可达最新版本", () => {
  const c = make();
  for (let i = 0; i < 100; i++) c.setLineText(0, String(i));
  assert.equal(c.undoDepth, 32);
  while (c.undo()) {}
  assert.equal(c.lineAt(0).text, "67");
  while (c.redo()) {}
  assert.equal(c.lineAt(0).text, "99");
});

test("批量调整、删合、拆分各记一次，保留未修改行身份", () => {
  const c = make(); c.openText("甲\n乙\n丙");
  const rows = c.lines();
  assert.equal(c.commitBatch(rows, "无改动"), false);
  assert.equal(c.undoDepth, 0);
  const changed = rows.map(r => ({ ...r, start: 120, end: 2120, style: "注释" }));
  assert.equal(c.commitBatch(changed, "批改"), true);
  assert.deepEqual(c.lines(), changed); assert.equal(c.undoDepth, 1);
  const merge = [{ ...changed[0], text: "甲\\N乙" }, changed[2]];
  c.commitBatch(merge, "合并"); assert.deepEqual(c.lines(), merge);
  assert.equal(c.undo(), true); assert.deepEqual(c.lines(), changed);
  const split = [{ ...changed[0], end: 1000 }, { ...changed[0], id: -1, start: 1000, text: "新行" }, ...changed.slice(1)];
  c.commitBatch(split, "拆分"); const after = c.lines();
  assert.equal(after.length, 4); assert.ok(after[1].id > 0);
  assert.deepEqual(after[1], { ...split[1], id: after[1].id });
  assert.deepEqual(after.slice(2), changed.slice(1));
  assert.ok(c.undo()); assert.deepEqual(c.lines(), changed);
  assert.ok(c.undo()); assert.deepEqual(c.lines(), rows);
});

test("批量失败不会污染文档、历史或重做栈", () => {
  const c = make(); c.openText("甲\n乙"); const rows = c.lines();
  c.setLineText(0, "可重做"); c.undo();
  assert.throws(() => c.commitBatch([{ ...rows[0], text: "X" }, { ...rows[1], text: "throw" }], "失败"));
  assert.throws(() => c.commitBatch([rows[1], rows[0]], "错序"));
  assert.deepEqual(c.lines(), rows); assert.equal(c.undoDepth, 0);
  assert.ok(c.redo()); assert.equal(c.lines()[0].text, "可重做");
});
