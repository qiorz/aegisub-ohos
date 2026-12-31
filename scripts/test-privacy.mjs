import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
const source = path => readFileSync(new URL('../entry/src/main/ets/' + path, import.meta.url), 'utf8');
const gate = source('core/PrivacyGate.ets').replace(/^import .*;$/gm, '');
const about = source('components/AboutMuke.ets');
const link = about.slice(about.indexOf('function hostedStatement'), about.indexOf('@Component'));
const shim = [
  'export const privacyManager = { AppPrivacyType:{PRIVACY_AGREEMENT:1}, AppPrivacyResultType:{FULL_MODE_AGREED:1},',
  '  AppPrivacyMgmtType:{FULL_MODE:1},AppPrivacyLinkType:{PRIVACY_STATEMENT_LINK:1} };',
  'export const commonEventManager = {}; const hilog = {info(){},warn(){}};',
  'const url = {URL: {parseURL: s => new URL(s)}};'
].join('\n');
const compiled = stripTypeScriptTypes(shim + '\n' + gate + '\nexport ' + link);
const { mayStart, PrivacyGate, hostedStatement, privacyManager: store, commonEventManager: events } =
  await import('data:text/javascript;base64,' + Buffer.from(compiled).toString('base64'));
const context = (type = 'app_gallery', metadata = []) => ({
  applicationInfo: { appDistributionType: type, debug: type === 'none' }, currentHapModuleInfo: { metadata }
});
const signed = { type: 1, result: 1 };

test('必须有已同意的隐私政策，拒绝、缺失、仅用户协议及待重签均不可进入', () => {
  for (const records of [[], [{type:2,result:1}], [{type:1,result:0}], [{type:1,result:2}], [signed,{type:2,result:0}]]) {
    store.getAppPrivacyResult = () => records;
    assert.equal(mayStart(context()), false);
    assert.equal(mayStart(context('none')), false);
  }
  store.getAppPrivacyResult = () => [signed];
  assert.equal(mayStart(context()), true);
});

test('1006700003 仅放行未预置托管的本地自签版；服务错误不是同意', () => {
  store.getAppPrivacyResult = () => { throw { code: 1006700003 }; };
  for (const type of ['app_gallery','crowdtesting','internaltesting','']) assert.equal(mayStart(context(type)), false);
  assert.equal(mayStart(context('none', [{name:'appgallery_privacy_hosted',value:'1'}])), false);
  assert.equal(mayStart(context('none')), true);
  store.getAppPrivacyResult = () => { throw { code: 1006700001 }; };
  assert.equal(mayStart(context('none')), false);
  assert.equal(mayStart(context()), false);
});

test('公共事件只触发重新查询，重入与重复通知不重复启动', async () => {
  let agreed = false, opened = 0, release = 0, notify;
  events.createSubscriberSync = info => {
    assert.deepEqual(info.events,['usual.event.PRIVACY_STATE_CHANGED']); return {};
  };
  events.subscribeToEvent = async (_, cb) => { notify = cb; };
  events.unsubscribe = () => { release++; };
  const g = new PrivacyGate(() => agreed, () => { opened++; g.refresh(); });
  g.refresh(); await Promise.resolve();
  notify({resultType:1}); assert.equal(opened, 0);
  agreed = true; notify(); g.refresh(); notify();
  assert.equal(opened, 1); assert.equal(release, 1);
});

test('订阅建立前刚签署也能进入，销毁后迟到的通知不初始化', async () => {
  for (const destroy of [false, true]) {
    let resolve, ready = false, opened = 0, notify;
    events.createSubscriberSync = () => ({});
    events.subscribeToEvent = (_, cb) => { notify = cb; return new Promise(r => { resolve = r; }); };
    events.unsubscribe = () => {};
    const g = new PrivacyGate(() => ready, () => { opened++; });
    g.refresh(); if (destroy) g.stop(); ready = true; resolve(); await Promise.resolve(); notify();
    assert.equal(opened, destroy ? 0 : 1);
  }
});

test('仅展示 HTTPS 托管隐私政策，不误开用户协议或非安全链接', () => {
  const statement = url => ({ type:1, url });
  const ok = 'https://example.org/privacy';
  store.getAppPrivacyMgmtInfo = () => ({ type:1, privacyInfo:[{type:2,url:ok+1},statement(ok)] });
  assert.equal(hostedStatement(), ok);
  for (const url of ['http://example.org','file:///tmp/a','https://user@example.org','not a URL']) {
    store.getAppPrivacyMgmtInfo = () => ({type:1, privacyInfo:[statement(url)]});
    assert.equal(hostedStatement(), '');
  }
  store.getAppPrivacyMgmtInfo = () => { throw new Error(); };
  assert.equal(hostedStatement(), '');
});
