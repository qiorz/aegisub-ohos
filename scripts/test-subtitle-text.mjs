import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const dir = new URL('../entry/src/main/ets/core/', import.meta.url);
const text = ['SubtitleText.ets', 'EditSession.ets'].map(file =>
  readFileSync(new URL(file, dir), 'utf8').replace(/^import .*;$/gm, '')).join('\n');
const mod = await import('data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(text)).toString('base64'));
const { milliseconds, stamp, exportSrt, plainDialogue, blankLine, previewLine, LineDraft, EditSession } = mod;

test('ASS 时间往返和精度边界', () => {
  for (const n of [0, 10, 300, 1100, 62000, 3666450, 35999990]) assert.equal(milliseconds(stamp(n)), n);
  assert.equal(milliseconds('1.235'), 1240);
  for (const bad of ['1:05:60.00', '1:61:12.10', 'xxx', '10:00:00.00', '-1']) assert.equal(milliseconds(bad), -1);
});

test('SRT 按时间排序，保留中文换行，过滤注释、标签及绘图', () => {
  const l = { ...blankLine(), start: 120, end: 1010, text: '{\\b1}字幕🎬\\N第二行' };
  const input = [{...l, start: 3666000, end: 3667200, text: '测试'}, l, {...l, comment:true, text:'注释'}];
  assert.equal(exportSrt(input),'1\r\n00:00:00,120 --> 00:00:01,010\r\n字幕🎬\r\n第二行\r\n\r\n2\r\n01:01:06,000 --> 01:01:07,200\r\n测试\r\n');
  assert.equal(plainDialogue('{\\p1}m 100 0 l 0 0{\\p0}A\\hB'), 'A B');
  assert.throws(() => exportSrt([{ ...l, end: 0 }]));
});

test('草稿预览仅替换一条事件，不改变注释和样式表', () => {
  const ass = readFileSync(new URL('../../resources/rawfile/edit-sample.ass',dir),'utf8');
  const next = previewLine(ass,1,{...blankLine(),text:'测试'});
  assert.equal(ass.split('\n').filter((s,i) => s !== next.split('\n')[i]).length, 1);
  assert.ok(next.includes('测试') && next.includes('核对标点'));
  const draft = new LineDraft(); draft.actor = 'a,b'; assert.throws(() => draft.toLine(blankLine()));
});

test('取消和写失败不提交；另存副本后只覆盖该副本，SRT 不改变正式文件', async () => {
  let target = '', saved = false, writes = 0;
  const data = '[Script Info]\n[Events]';
  const core = {openFile(){}, serialize:()=>data, revision:()=>2, markPersisted(){saved=true}, lines:()=>[{...blankLine(), text:'test'}]};
  const store = {async saveAs(d, n, src){ assert.equal(src, 'source.ass'); return target; },
    async writeExisting(file){assert.equal(file,'copy.ass');if(++writes===1)throw Error('denied')} };
  const s = new EditSession(store,core);s.importFile({path:'tmp.ass',name:'source.ass',uri:'source.ass'});
  assert.equal(await s.save(false),false);assert.equal(saved,false);
  target='copy.ass';assert.ok(await s.save(false)); assert.ok(saved);saved=false;
  await assert.rejects(s.save(false));assert.equal(saved,false);
  assert.ok(await s.save(false));assert.ok(saved);saved=false;target='out.srt';
  assert.ok(await s.export());assert.equal(saved,false);assert.equal(s.target,'copy.ass');
});
