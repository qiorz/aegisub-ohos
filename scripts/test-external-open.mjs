// Host-side checks, not a substitute for a device's file chooser or URI grant service.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
const read = p => readFileSync(new URL('../entry/src/main/' + p, import.meta.url), 'utf8');
const source = ['core/ExternalOpen', 'core/SrtImport', 'core/DocumentStore', 'core/PrivacyGate', 'entryability/EntryAbility']
  .map(p => read('ets/' + p + '.ets').replace(/^import .*;$/gm, '')).join('\n');
const shim = [
  'const wantConstant = { Flags: {FLAG_AUTH_READ_URI_PERMISSION: 1} };',
  'class UIAbility { context = {applicationInfo:{},eventHub:{on(){},off(){}}}; }',
  'class LocalStorage { setOrCreate(){} set(){} }',
  'export const consent = { allowed:false }; const commonEventManager = {};',
  'const privacyManager = { AppPrivacyType:{PRIVACY_AGREEMENT:1}, AppPrivacyResultType:{FULL_MODE_AGREED:1},',
  '  getAppPrivacyResult: () => consent.allowed ? [{type:1,result:1}] : [] };',
  'const MediaFiles = { sweep(){} }, hilog = { info(){}, warn(){} }, AegisubCore = { instance(){return {};} };',
  'export const fileIo = { OpenMode:{READ_ONLY:1} }, util = {generateRandomUUID:()=>42};'
].join('\n');
const {default: EntryAbility, ExternalOpen: queue, externalSubtitleName: name, DocumentStore, fileIo, consent} =
  await import('data:text/javascript;base64,' + Buffer.from(shim + '\n' + stripTypeScriptTypes(source, { mode: 'transform' })).toString('base64'));
const base = 'file://docs/storage/Users/currentUser/Download/';
const a = base + '%E5%AD%97%20A.ASS', b = base + 'b.ssa', c = base + 'c.srt';
const want = uri => ({action:'ohos.want.action.viewData', uri, flags:1});

test('FileOpen skills refer to declared bundle-specific UTDs, not general text or wildcard', () => {
  const bundle = JSON.parse(read('../../../AppScope/app.json5')).app.bundleName;
  const ability = JSON.parse(read('module.json5')).module.abilities.find(x => x.name === 'EntryAbility');
  assert.equal(ability.exported, true);
  const skill = ability.skills.find(s => s.actions.includes(want(a).action));
  const defs = JSON.parse(read('resources/rawfile/arkdata/utd/utd.json5')).UniformDataTypeDeclarations;
  assert.deepEqual(defs.flatMap(d => d.FilenameExtensions).sort(), ['.ass','.srt','.ssa']);
  assert.deepEqual(skill.uris, defs.map(d => {
    assert.ok(d.TypeId.startsWith(bundle + '.'));
    return {scheme:'file', type:d.TypeId, linkFeature:'FileOpen'};
  }));
});

test('cold and warm launches require consent; foreground, retry and destruction never replay', () => {
  const ability = new EntryAbility(), seen = [];
  ability.launchWant = want(a);
  ability.onCreate(ability.launchWant);
  queue.subscribe(uri => seen.push(uri));
  ability.onForeground(); assert.deepEqual(seen, []);
  consent.allowed = true; ability.onForeground(); ability.onForeground();
  assert.deepEqual(seen, [a]); queue.finish(a);
  ability.onNewWant(want(b)); queue.finish(b);
  consent.allowed = false; ability.onNewWant(want(c));
  assert.deepEqual(seen, [a,b]);
  ability.onDestroy(); queue.subscribe(uri => seen.push(uri)); queue.enable();
  assert.deepEqual(seen, [a,b]); queue.reset();
});

test('latest pending only; duplicate, stale finish and subscription changes cannot double-deliver', () => {
  const seen = []; queue.receive(want(a)); queue.receive(want(b)); queue.enable();
  queue.subscribe(uri => seen.push(uri)); queue.receive(want(b)); queue.receive(want(a)); queue.receive(want(c));
  queue.finish(a); assert.deepEqual(seen, [b]);
  queue.unsubscribe(); queue.finish(b); assert.deepEqual(seen, [b]);
  queue.subscribe(uri => seen.push(uri)); queue.finish(b); queue.finish(c);
  assert.deepEqual(seen, [b,c]); queue.reset();
});

test('reject malformed paths, non-docs providers, secondary streams, non-view and missing read grant', () => {
  assert.equal(name(a), '字 A.ASS'); assert.equal(name(c), 'c.srt');
  const seen = []; queue.enable(); queue.subscribe(uri => seen.push(uri));
  for (const uri of ['/x.ass','file:///x.ass','file://evil/x.srt','https://docs/x.ssa',
    ...['%2e%2e/x.srt','x%00.ass','%ff.ass','a%2fb.ass','a%5cb.ssa','a.txt#b.srt','x?b.ass','x.ass.bak'].map(p => base+p)]) {
    assert.equal(name(uri), ''); queue.receive(want(uri));
  }
  for (const override of [{flags:0},{flags:2},{flags:undefined},{action:'action.system.home'},
    {uri:undefined,parameters:{'ability.params.stream':[b]}}]) queue.receive({...want(a), ...override});
  assert.deepEqual(seen, []); queue.reset();
});

test('only OS-authorized read-only documents are copied; failures never unlink a source', async () => {
  const store = new DocumentStore({cacheDir:'/cache',filesDir:'/files'});
  const opened = [], removed = []; let copies = 0, closes = 0, size = 10;
  Object.assign(fileIo, {
    open(uri, mode) { opened.push([uri, mode]); if (uri === c) throw Error('denied'); return {fd:7}; },
    stat() { return {size, isFile:()=>true}; }, close(){ closes++; },
    copyFile(fd, path) { assert.equal(fd, 7); assert.ok(path.startsWith('/cache/')); copies++; },
    unlinkSync(path){ removed.push(path); }
  });
  await assert.rejects(store.importExternal('/x.ass')); assert.equal(opened.length, 0);
  await assert.rejects(store.importExternal(c), /权限/);
  for (const uri of [a,b]) {
    const input = await store.importExternal(uri);
    assert.deepEqual(input, {path:'/cache/import-42' + uri.slice(-4).toLowerCase(), name:name(uri), uri});
    store.removeImport(input.path);
  }
  size = 33554433; await assert.rejects(store.importExternal(a), /32 MB/);
  assert.deepEqual(opened, [[c,1],[a,1],[b,1],[a,1]]);
  assert.equal(copies, 2); assert.equal(closes, 3); assert.ok(removed.every(p => p.startsWith('/cache/')));
});
