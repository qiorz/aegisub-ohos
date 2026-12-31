import { test } from 'node:test';
import assert from 'node:assert/strict';
import { stripTypeScriptTypes } from 'node:module';
import { readFileSync } from 'node:fs';
const src = name => readFileSync(new URL('../entry/src/main/ets/core/' + name + '.ets', import.meta.url), 'utf8');
const load = code => import('data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(code)).toString('base64'));
const data = `export const cache = new Map(); const preferences = {getPreferencesSync:()=>({
  getSync:(k,d)=>cache.get(k) ?? d, putSync:(k,v)=>cache.set(k,v), flushSync:()=>{} })};`;
const { preset, stacked, deckSize, clampVideo, GRIP, WorkspaceStore, decodeLayout } =
  await load(data + src('Workspace').replace(/^import .*;$/gm, ''));

test('以窗口而非设备方向分栏；打轴放大波形，校对放大画面，翻译留出输入空间', () => {
  assert.equal(stacked(1024, 720), false); assert.equal(stacked(720, 1024), true);
  assert.equal(stacked(500, 850), true); assert.equal(stacked(500, 450), false);
  for (const v of [true, false]) {
    const [edit, time, review] = ['翻译','打轴','校对'].map(m => preset(m, v));
    assert.ok(edit.media < review.media && review.media < time.media);
    assert.ok(time.video < edit.video && edit.video < review.video);
  }
});

test('拖动越界或打开查找时，字幕表、视频和波形不互相挤占', () => {
  for (const w of [360,480,768,1024,1600]) for (const h of [300,480,620,720,900,1250,1600]) {
    for (const reserved of [159,224,261,309]) for (const ratio of [-1,0,0.1,0.36,0.9,2]) {
      const height = deckSize(w, h, reserved, ratio);
      if (!height) continue;
      assert.ok(h - reserved - height - GRIP >= 116);
      const v = stacked(w, h); const extent = v ? height : w;
      const video = clampVideo(extent, ratio, v);
      assert.ok(video >= (v ? 112 : 132));
      assert.ok(extent - GRIP - video >= (v ? 162 : 262));
    }
  }
  assert.equal(deckSize(850, 410, 224, 0.9), 0);
  assert.ok(deckSize(850, 660, 224, 0.4) > deckSize(850, 660, 224, 0.2));
});

test('横竖屏独立记忆拖动比例、主题跨窗口共享，无效持久数据回退', () => {
  const first = new WorkspaceStore({});
  const h = preset('翻译', false); h.video = 0.573; h.media = 0.33;
  const v = preset('校对', true); v.video = 0.621;
  first.save(false, h, false); first.save(true, v, true);
  const next = new WorkspaceStore({});
  assert.deepEqual(next.read(false), h); assert.deepEqual(next.read(true), v); assert.ok(next.light());
  for (const raw of ['null','{','{}','{"mode":"标准","media":-1,"video":3}']) {
    assert.deepEqual(decodeLayout(raw, true), preset('标准', true));
  }
});

test('两个主题的正文、按钮和选中行具备可读对比度', async () => {
  const { theme } = await load(src('Theme'));
  function luminance(hex) {
    return hex.slice(1).match(/../g).map(x=>parseInt(x,16)/255).map(x=>x<=0.04045?x/12.92:((x+0.055)/1.055)**2.4)
      .reduce((sum,x,i)=>sum+x*[0.2126,0.7152,0.0722][i],0);
  }
  for (const t of [theme(true),theme(false)]) {
    for (const [fg,bg] of [['text','button'],['text','panel'],['text','selection'],['accent','selection'],
      ['base','accent'],['muted','panel'],['error','base'],['warning','bar'],['time','odd']]) {
      const [a,b] = [luminance(t[fg]),luminance(t[bg])].sort((x,y)=>x-y);
      assert.ok((b+0.05)/(a+0.05) >= 4.5, `${fg} / ${bg}`);
    }
  }
});
