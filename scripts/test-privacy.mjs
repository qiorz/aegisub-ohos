import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
const source = path => readFileSync(new URL('../entry/src/main/ets/' + path, import.meta.url), 'utf8');
const gate = source('core/PrivacyGate.ets').replace(/^import .*;$/gm, '');
const about = source('components/AboutMuke.ets');
const link = about.slice(about.indexOf('function hostedStatement'), about.indexOf('@Component'));
const shim = [
  'export const privacyManager = { AppPrivacyType:{PRIVACY_AGREEMENT:1}, AppPrivacyResultType:{FULL_MODE_AGREED:1,REQUIRE_RESIGNING_VERSION_UPDATE:2},',
  '  AppPrivacyMgmtType:{FULL_MODE:1},AppPrivacyLinkType:{PRIVACY_STATEMENT_LINK:1} };',
  'export const commonEventManager = {}; const hilog = {info(){},warn(){}};',
  'const url = {URL: {parseURL: s => new URL(s)}};'
].join('\n');
const compiled = stripTypeScriptTypes(shim + '\n' + gate + '\nexport ' + link, { mode: 'transform' });
const { mayStart, PrivacyState: S, PrivacyGate, hostedStatement, privacyManager: store, commonEventManager: events } =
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
  store.getAppPrivacyResult = () => agreed ? [signed] : [];
  const g = new PrivacyGate(context, () => { opened++; g.refresh(); }, () => {});
  g.foreground(); await Promise.resolve();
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
    store.getAppPrivacyResult = () => ready ? [signed] : [];
    const g = new PrivacyGate(context, () => { opened++; }, () => {});
    g.foreground(); if (destroy) g.stop(); ready = true; resolve(); await Promise.resolve(); notify();
    assert.equal(opened, destroy ? 0 : 1);
  }
});

function fixture(t) {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const ctx = context(), states = [];
  let opened = 0, notify;
  events.createSubscriberSync = () => ({});
  events.subscribeToEvent = async (_, cb) => { notify = cb; };
  events.unsubscribe = () => {};
  store.getAppPrivacyResult = () => [];
  store.requestAppPrivacyConsent = t.mock.fn(async () => ({results:[]}));
  const gate = new PrivacyGate(() => ctx, () => opened++, state => states.push(state));
  t.after(() => gate.stop());
  return {gate, ctx, opened: () => opened, notify: () => notify(), state: () => states.at(-1)};
}

test('首装暂未识别托管：短暂等待后给出恢复入口，不无限轮询或自动请求', async t => {
  const {gate, state, opened} = fixture(t);
  store.getAppPrivacyResult = t.mock.fn(() => { throw {code:1006700003}; });
  gate.foreground(); await Promise.resolve();
  assert.equal(state(), S.Checking);
  t.mock.timers.tick(1200); assert.equal(state(), S.NotRecognized);
  const calls = store.getAppPrivacyResult.mock.callCount();
  t.mock.timers.tick(60000); assert.equal(store.getAppPrivacyResult.mock.callCount(), calls);
  assert.equal(store.requestAppPrivacyConsent.mock.callCount(), 0);
  store.getAppPrivacyResult = () => [];
  gate.refresh(); t.mock.timers.tick(400);
  assert.equal(state(), S.NeedsConsent); assert.equal(opened(), 0);
});

test('单次点击拉起官方弹窗，连点不重复；同意事件和回调交错只初始化一次', async t => {
  const {gate, ctx, state, notify, opened} = fixture(t);
  let resolve, prompts = 0;
  store.requestAppPrivacyConsent = c => {
    assert.equal(c, ctx); prompts++; return new Promise(r => { resolve = r; });
  };
  gate.foreground(); const pending = gate.requestConsent();
  await gate.requestConsent(); gate.refresh();
  assert.equal(prompts, 1); assert.equal(state(), S.Requesting);
  store.getAppPrivacyResult = () => [signed]; notify();
  resolve({results:[signed]}); await pending; notify(); gate.foreground();
  assert.equal(opened(), 1);
});

test('取消或签署回调先于记录，不直接放行；记录同步后自动继续', async t => {
  const {gate, state, opened} = fixture(t);
  gate.foreground(); await gate.requestConsent(); t.mock.timers.tick(400);
  assert.equal(state(), S.NeedsConsent); assert.equal(opened(), 0);
  store.requestAppPrivacyConsent = async () => ({results:[signed]});
  await gate.requestConsent(); assert.equal(opened(), 0);
  store.getAppPrivacyResult = () => [signed]; t.mock.timers.tick(400);
  assert.equal(opened(), 1);
});

test('重签、服务失败与弹窗异常分别提示；签署完成后重查不再拉起弹窗', async t => {
  const {gate, state, opened} = fixture(t);
  store.getAppPrivacyResult = () => [{type:1,result:2}];
  gate.foreground(); assert.equal(state(), S.NeedsRenewal);
  store.getAppPrivacyResult = () => { throw {code:1006700002}; };
  gate.refresh(); t.mock.timers.tick(400); assert.equal(state(), S.Unavailable);
  for (const request of [() => { throw {code:1006700003}; }, async () => { throw {code:1006700001}; }]) {
    store.requestAppPrivacyConsent = request; await gate.requestConsent();
    assert.equal(state(), S.RequestFailed); assert.equal(opened(), 0);
  }
  store.getAppPrivacyResult = () => [signed];
  store.requestAppPrivacyConsent = t.mock.fn(); await gate.requestConsent();
  assert.equal(store.requestAppPrivacyConsent.mock.callCount(), 0); assert.equal(opened(), 1);
});

test('调用挂起后可恢复，旧请求和销毁后回调均不能覆盖当前状态', async t => {
  const {gate, state, opened} = fixture(t);
  const pending = [];
  store.requestAppPrivacyConsent = () => new Promise(r => pending.push(r));
  gate.foreground(); const first = gate.requestConsent(); t.mock.timers.tick(20000);
  assert.equal(state(), S.RequestFailed);
  const second = gate.requestConsent(); pending[0]({results:[]}); await first;
  assert.equal(state(), S.Requesting); gate.stop();
  store.getAppPrivacyResult = () => [signed]; pending[1]({results:[signed]}); await second;
  assert.equal(opened(), 0);
});

test('后台不发起签署、事件不初始化工作台；回到前台只查一次有效记录', async t => {
  const {gate, notify, opened} = fixture(t);
  gate.foreground(); gate.background(); await gate.requestConsent();
  assert.equal(store.requestAppPrivacyConsent.mock.callCount(), 0);
  store.getAppPrivacyResult = () => [signed]; notify(); t.mock.timers.tick(30000);
  assert.equal(opened(), 0); gate.foreground(); assert.equal(opened(), 1);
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
