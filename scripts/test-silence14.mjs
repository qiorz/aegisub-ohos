import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { stripTypeScriptTypes } from "node:module";
const read = name => readFileSync(new URL('../entry/src/main/ets/' + name + '.ets', import.meta.url), 'utf8').replace(/\r/g, '');
const load = text => import('data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(text,{mode:'transform'})).toString('base64'));

const {SilenceIndex} = await load(read('core/Silence'));
test('静音提示只读取已解码的连续 300 ms，视口裁剪不丢边界',()=>{
  const q = new SilenceIndex(), p = new Float32Array(200);
  p[0] = -0.009; p[81] = 0.01; p[121] = NaN;
  const get = (n,l=0,w=1000) => q.visible(p,n,1000,l,w);
  assert.deepEqual(get(30), []); assert.deepEqual(get(31),[10,310]);
  assert.deepEqual(get(81),[10,400]); assert.deepEqual(get(100), [10,400,610,1000]);
  assert.deepEqual(get(100,390,240),[390,400,610,630]);
  assert.deepEqual(get(100,400,210), []);
});
test('换轨、重新解码和长度变化清空索引；过短和损坏区间没有提示',()=>{
  const q = new SilenceIndex(), p = new Float32Array(100);
  assert.deepEqual(q.visible(p,50,500,0,500),[0,500]);
  assert.deepEqual(q.visible(p,20,500,0,500),[]);
  assert.deepEqual(q.visible(p,50,250,0,500),[]);
  assert.deepEqual(q.visible(p.slice().fill(0.05),50,500,0,500),[]);
  assert.deepEqual(q.visible(p,51,500,0,500),[]);
  assert.deepEqual(q.visible(p,50,500,0,0),[]);
});
test('三小时数据按增量构建，跳转末端只显示当前视口',()=>{
  const size=2160000,p=new Float32Array(size*2),q=new SilenceIndex();
  for(let i=0;i<size;i+=200) p[i*2]=1;
  for(let i=10000;i<=size;i+=10000) q.visible(p,i,10800000,0,1000);
  assert.deepEqual(q.visible(p,size,10800000,10799000,1000),[10799005,10800000]);
});
