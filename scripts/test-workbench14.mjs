// Node 24. Exercise production controller methods, replacing ArkUI and the native document only.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const read = name => readFileSync(new URL('../entry/src/main/ets/' + name + '.ets', import.meta.url), 'utf8');
const ix = read('pages/Index');
function take(text, from, to) {
  const a = text.indexOf(from), b = text.indexOf(to, a + from.length);
  assert.ok(a >= 0 && b > a, from); return text.slice(a,b);
}
const code = [
  read('core/SubtitleText'), read('core/BatchEdit'), read('core/TimingSelection'),
  take(read('core/EditSession'), 'export class LineDraft', 'interface RecoveryRecord'),
  take(read('components/SubtitleGrid'), 'export class SubtitleRows', '@Component'),
  'const setTimeout = () => 0, clearTimeout = () => {}; export class Workbench {',
  take(ix, '  private checkpoint(', '  private reload('),
  take(ix, '  private select(', '  private openTool('),
  take(ix, '  private applyRows(', '  private async batchAction('),
  take(ix, '  private async save(', '  private async associate('),
  take(ix, '  private updateLane(', '  private focusText('),
  '}',
].join('\n').replace(/^import .*;$/gm, '');
const M = await import('data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(code, {mode:'transform'})).toString('base64'));

function setup(count = 10000) {
  const rows = new M.SubtitleRows(), events = [], history = [];
  const data = Array.from({length:count}, (_, i) => ({...M.blankLine(),start:i*1000,end:i*1000+500}));
  rows.replace(data.slice());
  rows.registerDataChangeListener({onDataChange:i=>events.push(i), onDataReloaded:()=>events.push(-1), onDataAdd:i=>events.push(i)});
  const core = {
    revision:()=>history.length, lineAt:i=>data[i], serialize:()=>String(history.length),
    commitLine(i,line,advance) {
      if (JSON.stringify(data[i]) !== JSON.stringify(line)) { history.push(data[i]); data[i]=line; }
      return advance ? i+1 : i;
    },
    commitBatch(values) { history.push(data.slice()); data.splice(0,data.length,...values); return true; },
  };
  const app = Object.assign(new M.Workbench(), {
    rows, count, picked:[], anchor:-1, multi:false, mounted:true, current:0, video:'test.mp4', sequence:0,
    core:()=>core, error:e=>{app.lastError=e.message;}, notice:()=>{}, reload:()=>rows.replace(data.slice()),
    session:{dirty:()=>true}, associate:async()=>{},
  });
  app.select(0,false); return {app,events,history,data};
}
test('100 continuous cues update exactly 100 rows without seeking, reloading or losing selection', () => {
  const {app,events,history,data}=setup(); app.toggleContinuous();
  for (let i=0;i<100;i++) {
    app.mark(1000*i+10,1000*i+500); app.mark(1000*i+10,1000*i+480,true);
    assert.equal(app.current,i+1); assert.equal(data[i].end,i*1000+480); assert.ok(app.laneRows.length<=65);
  }
  assert.equal(history.length,100); assert.equal(app.sequence,0);
  assert.deepEqual(events,Array.from({length:100},(_,i)=>i));
  app.mark(99990,100000,true); assert.equal(app.current,100);
  app.toggleContinuous(); app.commit(true); assert.equal(app.command,"seek:101000:1");
});
test('a pointer drop is one edit; unchanged, inverted and out-of-file drops do not publish',()=>{
  const {app,history,data}=setup(3);
  app.dragTime(50,550,true,3000); assert.equal(data[0].start,50);
  app.dragTime(50,550,true,3000); app.dragTime(600,550,false); app.dragTime(50,3510,false,3000);
  assert.equal(history.length,1); assert.equal(history[0].start,0);
});
test('a distant range member prevents partial motion; valid multi-drag is one undo record',()=>{
  const {app,history,data}=setup(); app.beginSelection(0); app.toggleRow(9999);
  assert.deepEqual(app.picked,[0,9999]); app.dragTime(20,520,true,9999500);
  assert.equal(history.length,0); assert.match(app.lastError,/10000/);
  app.dragTime(20,520,true,10000000); assert.equal(history.length,1);
  assert.equal(data[9999].start,9999020); assert.equal(data[0].start,20); assert.equal(data[1].start,1000);
});
test('overwrite failure checkpoints before picker; canceled, dirty, and clean retries handle recovery separately',async()=>{
  for (const state of ["cancel","dirty","saved"]) {
    const {app}=setup(3), calls=[]; app.fileModified=true; app.recoveryDue=true;
    app.session.checkpoint=()=>calls.push("backup"); app.store={clearRecovery:()=>calls.push("clear")};
    app.confirm=async()=>state!=="cancel"; app.session.dirty=()=>state!=="saved";
    app.session.save=async fresh=>{calls.push(fresh?"copy":"overwrite"); if(!fresh)throw Error("quota"); return true;};
    await app.save(); assert.equal(app.busy,"");
    assert.deepEqual(calls.slice(0,3),["backup","overwrite","backup"]);
    assert.deepEqual(calls.slice(3),state==="cancel"?[]:["copy",state==="saved"?"clear":"backup"]);
  }
});
