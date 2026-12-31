import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const dir = new URL('../entry/src/main/ets/core/', import.meta.url);
const code = readFileSync(new URL('Karaoke.ets', dir), 'utf8');
const { karaokeParse: parse, karaokeWrite: write, karaokeBounds: bounds, karaokeMove: move,
  karaokeSplit: split, karaokeMerge: merge, karaokeFit: fit, karaokeMode: mode, karaokeHit: hit, karaokeExpand: expand } =
  await import('data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(code)).toString('base64'));
const labels = beats => beats.map(b => b.label);
const durations = beats => beats.map(b => b.cs);
const raw = beats => beats.map(b => b.raw).join('');

test('中文、扩展汉字、组合音标、变体选择符、肤色、家庭、旗帜不拆开', () => {
  const text = '你𠀋é❤️👩🏽‍🔬👨‍👩‍👧‍👦🇨🇳好';
  const beats = parse(text, 101);
  assert.deepEqual(labels(beats), ['你','𠀋','é','❤️','👩🏽‍🔬','👨‍👩‍👧‍👦','🇨🇳','好']);
  assert.equal(raw(beats), text);
  assert.equal(bounds(beats).at(-1), 101);
  assert.deepEqual(parse(write(beats), 101), beats);
});

test('保留换行、硬空格、转义花括号、绘图、行尾样式和注释', () => {
  const text = String.raw`{注释}{\p1}m 0 0 l 2 3{\p0}甲\N乙\h\{字\}\n{\i0}`;
  const beats = parse(text, 300);
  assert.deepEqual(labels(beats), ['甲','乙',' ','{','字','}']);
  assert.equal(raw(beats), text);
  assert.equal(raw(parse(write(beats), 300)), text);
});

test('已有多种标签与混合块保真、嵌套标签不误读、零时长和空拍保留', () => {
  const text = String.raw`{\an8\k12\i1}你好{\K14}啊{\kf18}{\ko0\t(0,90,\k55)}呀{\i0}`;
  const beats = parse(text, 100);
  assert.deepEqual(durations(beats), [12,14,18,0]);
  assert.deepEqual(beats.map(b => b.tag), ['k','K','kf','ko']);
  assert.deepEqual(labels(beats), ['你好','啊','','呀']);
  assert.equal(raw(beats), String.raw`{\an8}{\i1}你好啊{\t(0,90,\k55)}呀{\i0}`);
  assert.equal(write(parse(write(beats), 100)), write(beats));
});

test('未标注前缀、绝对时间、静音间隔重写后时序稳定', () => {
  const beats = parse(String.raw`序{\kt10\kf20}前{\kt45\k5}后`, 50);
  assert.deepEqual(bounds(beats), [0,0,10,30,45,50]);
  assert.equal(write(parse(write(beats), 50)), write(beats));
  assert.match(write(move(beats, 2, 17, 50)), /kt17/);
});

test('两端及相邻边界夹紧、选中判定、时间舍入不污染原文', () => {
  const a = parse('你好呀', 90);
  assert.deepEqual(durations(move(a, 1, 96, 90)), [59,1,30]);
  assert.deepEqual(durations(move(a, 2, 1, 90)), [30,1,59]);
  assert.deepEqual(durations(move(a, 3, 70.6, 90)), [30,30,11]);
  assert.equal(move(a, 0, 77, 90), a);
  assert.deepEqual(durations(a), [30,30,30]);
  assert.deepEqual([-1,0,29,30,60,90].map(t => hit(bounds(a), t)), [0,0,0,1,2,2]);
});

test('拆分与合并保持样式、字形及总时长，支持局部与全行改模式', () => {
  const a = parse(String.raw`{\ko7}你{\i1}👩‍🎨好`, 7);
  const b = split(a, 0, 2);
  assert.deepEqual(labels(b), ['你👩‍🎨','好']);
  assert.deepEqual(durations(b), [5,2]);
  assert.deepEqual(merge(b,0), a);
  assert.equal(split(b,1,1), b);
  assert.equal(write(mode(b,0,'k')), String.raw`{\k5}你{\i1}👩‍🎨{\ko2}好`);
  assert.deepEqual(mode(b,-1,'kf').map(beat => beat.tag), ['kf','kf']);
});

test('短行自动分组，均分与比例适配精确且可重复', () => {
  assert.deepEqual(labels(parse('甲乙丙丁', 2)), ['甲乙','丙丁']);
  const a = parse(String.raw`{\k0}序{\kf1}甲{\kf99}乙`, 100);
  assert.deepEqual(durations(fit(a, 10, false)), [0,1,9]);
  assert.deepEqual(durations(fit(a, 10, true)), [3,4,3]);
  assert.throws(() => fit(a,2,true));
  for (let i = 2; i <= 500; ++i) {
    const b = fit(a,i,false);
    assert.equal(bounds(b).at(-1),i);
    assert.deepEqual(fit(b,i,false), b);
  }
});

test('拒绝无效时间、空歌词、损坏的标签与时间重叠', () => {
  for (const text of ['', '{注释}', String.raw`{\p1}m 0 0`, String.raw`{\k-1}歌`,
    String.raw`{\k12}词{\kt6\k1}字`, '{未闭合']) assert.throws(() => parse(text, 10));
  assert.throws(() => parse('歌',0));
});

test('单独 kt 继承至下一个绝对起点，整行拆字保留已有词边界和空拍', () => {
  const a = parse(String.raw`{\kt10}叠字{\kt35}一二三`, 100);
  assert.deepEqual(bounds(a), [0,10,35,100]);
  const b = expand(a);
  assert.deepEqual(bounds(b), [0,10,23,35,57,78,100]);
  assert.equal(raw(a),raw(b));
  assert.equal(write(parse(write(b),100)),write(b));
  assert.deepEqual(expand(b),b);
});

test('连续编辑后往返稳定，每一处边界不影响非相邻音节', () => {
  let beats = parse(String.raw`中{\i1}文👨🏽‍🔬字{\i0}幕\N保持不变`, 400);
  const text = raw(beats);
  for (let step = 1; step < 130; ++step) {
    const edge = step % (beats.length - 1) + 1;
    const next = move(beats,edge,step * 17 % 400,400);
    assert.equal(raw(next),text);
    assert.equal(bounds(next).at(-1),400);
    assert.ok(next.every(b => Number.isInteger(b.cs) && b.cs >= 1));
    next.forEach((b,i) => { if (i !== edge && i !== edge - 1) assert.equal(b,beats[i]); });
    assert.equal(write(parse(write(next),400)),write(next));
    beats = next;
  }
});

// Run the actual panel state transitions without a device. Replace only the ArkUI shell,
// canvas and native document source; reuse the project’s real preview and row-copy helpers.
async function makePanel() {
  const helpers = readFileSync(new URL('SubtitleText.ets',dir),'utf8').replace(/^import .*;$/gm,'');
  const panel = readFileSync(new URL('../components/KaraokePanel.ets',dir),'utf8');
  const logic = panel.slice(panel.indexOf('class KaraokeSnapshot'), panel.indexOf('  @Builder'))
    .replace('@Component','').replace('export struct KaraokePanel','export class KaraokePanel')
    .replace(/@StorageProp\([^)]*\)|@State/g,'') + '}';
  const fixtures = [
    'class RenderingContextSettings {}',
    'class CanvasRenderingContext2D {}',
    'const AegisubCore = { instance: () => ({ serialize: () => `[Events]\nDialogue: other\nDialogue: original\n` }) };'
  ].join('\n');
  const source = stripTypeScriptTypes([fixtures,helpers,code,logic].join('\n'));
  const mod = await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'));
  const view = new mod.KaraokePanel();
  view.data = [mod.blankLine(), {...mod.blankLine(), id: 77, text:'中文歌词', start:1250, end:3250, actor:'歌手'}];
  view.current = 1;
  view.aboutToAppear();
  assert.equal(view.warning, "");
  return view;
}

test('拖动预览可取消，一次拖动只产生一次撤销，重做与分支相互隔离', async () => {
  const p = await makePanel();
  p.widthVp = 420;
  p.paint = () => {};
  const original = p.text;
  const event = { fingerList: [{localX: 130}], offsetX: 20 };
  p.beginDrag(event);
  assert.deepEqual(durations(p.draft),[60,40,50,50]);
  p.finishDrag(false);
  assert.equal(p.text,original);
  assert.equal(p.canUndo,false);
  p.beginDrag(event);
  p.drag({...event, offsetX: 30});
  p.finishDrag(true);
  assert.deepEqual(durations(p.beats),[65,35,50,50]);
  p.travel(true);
  assert.equal(p.text,original);
  assert.equal(p.canUndo,false);
  p.travel(false);
  assert.deepEqual(durations(p.beats),[65,35,50,50]);
  p.travel(true);
  p.adjust(-1);
  assert.equal(p.canRedo,false);
});

test('播放区间使用绝对毫秒，预览不改文档，提交只替换选中行的文本', async () => {
  const p = await makePanel();
  p.source = 'local';
  p.select(2);
  p.play(false);
  assert.deepEqual([p.fromMs,p.toMs],[2250,2750]);
  assert.ok(p.command.startsWith("line:"));
  p.play(true);
  assert.deepEqual([p.fromMs,p.toMs],[1250,3250]);
  p.select(2);
  p.mark(2250,2800);
  assert.deepEqual(durations(p.beats),[50,50,55,45]);
  assert.equal(p.data[1].text,'中文歌词');
  assert.ok(p.script.includes(p.text));
  let submitted;
  p.apply = (rows,index) => { submitted = {rows,index}; };
  p.commit();
  assert.equal(submitted.index,1);
  assert.notEqual(submitted.rows,p.data);
  assert.equal(submitted.rows[0],p.data[0]);
  assert.deepEqual(submitted.rows[1], {...p.data[1],text:p.text});
  assert.equal(p.data[1].text,'中文歌词');
});

test('精确时长输入不接受越界或非整厘秒，修改不改变后一段终点', async () => {
  const p = await makePanel();
  for (const invalid of ['0','12','1000','-1','2e2','']) {
    p.duration = invalid;
    p.setDuration();
    assert.ok(p.warning);
    assert.equal(p.canUndo,false);
  }
  p.duration = '840';
  p.setDuration();
  assert.deepEqual(durations(p.beats),[84,16,50,50]);
  assert.equal(p.warning,"");
});

test('无媒体按时钟推进、选段到点停止，面板退出取消计时器', async (t) => {
  const p = await makePanel();
  t.mock.timers.enable({apis:['setInterval','Date'], now:1000});
  p.select(1);
  p.play(false);
  t.mock.timers.tick(120);
  assert.ok(p.command.startsWith('seek:1870:'));
  t.mock.timers.tick(400);
  assert.equal(p.silent,false);
  assert.ok(p.command.startsWith('seek:2250:'));
  p.play(true);
  t.mock.timers.tick(40);
  p.aboutToDisappear();
  const stopped = p.command;
  t.mock.timers.tick(400);
  assert.equal(p.command,stopped);
});
