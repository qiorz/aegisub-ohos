import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { stripTypeScriptTypes } from "node:module";

const src = readFileSync(new URL('../entry/src/main/ets/core/ProjectBundlePlan.ets', import.meta.url), 'utf8').replace(/^import .*;$/gm, '');
const mod = await import('data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(src)).toString('base64'));

test('扫描样式、纵排与行内字体：只收已导入的有效槽位', () => {
  const rows = [{text:'\\fn忽略{\\fnA\\b1}{\\fnB}{\\fnC}{\\fn}测试'}];
  const list = mod.collectFonts([{font:'@a'}],rows,[{slot:15,name:'A'},{slot:16,name:'B'},{slot:-1,name:'C'}],['b']);
  assert.deepEqual(list.map(f => [f.family,f.slots,f.source]), [['a',[15],'导入副本'],['B',[],'系统字体，不复制'],['C',[],'未匹配本机字体']]);
});
test('只清理工程媒体路径，保留其他段落和内嵌附件', () => {
  const data = '\ufeff[Script Info]\r\nAudio File: /private/a\r\nTitle: 正文\n[Aegisub Project Garbage]\nVideo File: /private/b\nKeyframes File: /private/c\n[Events]\nDialogue: Video File: 保留\n[Fonts]\nfontname: my.ttf';
  const result = mod.portableAss(data,'video.mp4');
  assert.ok(!result.includes('/private/')); assert.match(result,/Video File: video.mp4\nAudio File: video.mp4/);
  assert.ok(result.endsWith(data.slice(data.indexOf('[Events]'))));
  assert.ok(!mod.portableAss(data,'').includes('video.mp4'));
  assert.throws(() => mod.portableAss('',''));
});
test('文件名不采用素材路径，字体按原生允许的文件头判断', () => {
  assert.equal(mod.projectName('a/b.ass'),'a_b-幕刻工程.zip');
  assert.equal(mod.fontSuffix([0,1,0,0]),'.ttf'); assert.equal(mod.fontSuffix([79,84,84,79]),'.otf');
  assert.throws(() => mod.fontSuffix([116,116,99,102]));
});
