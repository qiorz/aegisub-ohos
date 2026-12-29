import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const dir = new URL('../entry/src/main/ets/core/', import.meta.url);
const text = ['SrtImport.ets', 'SubtitleText.ets', 'EditSession.ets'].map(file =>
  readFileSync(new URL(file, dir), 'utf8').replace(/^import .*;$/gm, '')).join('\n');
const shim = 'const util = { TextDecoder: { create: (enc, opts) => { ' +
  'const d = new TextDecoder(enc, opts); return { decodeToString: (b) => d.decode(b) }; } } };\n';
const mod = await import('data:text/javascript;base64,' + Buffer.from(shim + stripTypeScriptTypes(text)).toString('base64'));
const { milliseconds, stamp, exportSrt, plainDialogue, blankLine, previewLine, LineDraft, EditSession, srtToAss, convertSrtBytes } = mod;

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

test('SRT 导入生成的 ASS 经 plainDialogue/exportSrt 往返保留特殊字符与换行', () => {
  const utf8 = (s) => new TextEncoder().encode(s);
  const source = '1\r\n00:00:01,000 --> 00:00:02,000\r\n<i>斜体</i> &amp; {literal} \\N\\h &lt;tag&gt;\r\n第二行\r\n';
  const ass = convertSrtBytes(utf8(source), 'special.srt');
  const dialogue = ass.split('\r\n').find(line => line.startsWith('Dialogue: '));
  assert.ok(dialogue);
  const fields = dialogue.split(',');
  const text = fields.slice(9).join(',');
  assert.equal(text, '{\\i1}斜体{\\i0} & \\{literal\\} \\\u200BN\\\u200Bh <tag>\\N第二行');
  assert.equal(plainDialogue(text), '斜体 & {literal} \\N\\h <tag>\n第二行');
  const line = { ...blankLine(), start: 1000, end: 2000, text: text };
  assert.equal(exportSrt([line]), '1\r\n00:00:01,000 --> 00:00:02,000\r\n斜体 & {literal} \\N\\h <tag>\r\n第二行\r\n');
  assert.equal(plainDialogue('{\\p1}m 0 0{\\p0}\\{x\\}'), '{x}');
  assert.equal(plainDialogue('A \\\u200BN X\\hY'), 'A \\N X Y');
  assert.equal(plainDialogue('hello {world'), 'hello {world');
});

test('SRT 来源默认另存 ASS、导出不重名且不覆盖原稿；导入失败保留当前工程', async () => {
  const calls = [];
  const data = '[Script Info]\n[Events]';
  const source = 'content://docs/sample.srt';
  const core = {
    opened: '',
    openFile(path) { if (path === 'bad.ass') { throw new Error('bad srt'); } this.opened = path; },
    serialize: () => data, revision: () => 2, markPersisted() {}, isDirty: () => true,
    lines: () => [{ ...blankLine(), text: '测试' }]
  };
  const store = {
    async saveAs(d, n, forbidden) { calls.push([d, n, forbidden]); return n.endsWith('.srt') ? 'content://out/' + n : 'content://out/' + n; },
    async writeExisting(file) { calls.push(['writeExisting', file]); }
  };
  const s = new EditSession(store, core);
  s.importFile({ path: '/cache/import-x.ass', name: 'sample.srt', uri: source });
  assert.equal(core.opened, '/cache/import-x.ass');
  assert.equal(s.name, 'sample.srt');
  assert.equal(s.source, source);
  assert.ok(await s.export());
  const firstExport = calls.pop();
  assert.equal(firstExport[1], 'sample-导出.srt'); assert.equal(firstExport[2], source);
  assert.ok(firstExport[0].includes('-->'));
  assert.equal(s.name, 'sample.srt');
  assert.equal(s.target, '');
  assert.ok(await s.save(false));
  assert.deepEqual(calls.pop(), [data, 'sample-编辑版.ass', source]);
  assert.equal(s.target, 'content://out/sample-编辑版.ass');
  assert.equal(s.name, 'sample-编辑版.ass');
  assert.equal(await s.save(false), true);
  assert.deepEqual(calls.pop(), ['writeExisting', 'content://out/sample-编辑版.ass']);
  assert.ok(await s.export());
  const secondExport = calls.pop();
  assert.equal(secondExport[1], 'sample-编辑版.srt'); assert.equal(secondExport[2], source);
  assert.ok(secondExport[0].includes('测试'));
  const before = [s.name, s.source, s.target, core.opened];
  assert.throws(() => s.importFile({ path: 'bad.ass', name: 'broken.srt', uri: 'content://docs/broken.srt' }), /bad srt/);
  assert.deepEqual([s.name, s.source, s.target, core.opened], before);
  assert.equal(s.dirty(), true);
});
