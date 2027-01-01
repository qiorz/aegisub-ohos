// Debug harness. Copy into entry/src/main/ets/core ONLY in the isolated test build.
import { common } from '@kit.AbilityKit';
import { fileIo } from '@kit.CoreFileKit';
import { taskpool, util } from '@kit.ArkTS';
import { media } from '@kit.MediaKit';
import { image } from '@kit.ImageKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { AegisubCore } from './AegisubCore';
import { DocumentStore } from './DocumentStore';
import { EditSession, LineDraft } from './EditSession';
import { NativeKeyStep, NativeWaveStep } from './NativeTypes';
import { indexKeys, startWave, advanceWave, disposeWave, waveformProbe, waveColumns, checkedFrame } from '../components/DeckTasks';
import { frameAt, stepFrame } from './FrameIndex';
import { timelineWindow, moveSelection } from './TimingSelection';
import { SilenceIndex } from './Silence';

interface Fixture { file: string; ms: number[]; keys: number[]; }
function report(s: string): void {
  hilog.info(0xA361, 'Muke', 'TIMING14 %{public}s', s);
}
function check(pass: boolean, why: string): void { if (!pass) { throw new Error(why); } }
async function copyAsset(context: common.UIAbilityContext, root: string, name: string): Promise<string> {
  const source = await context.resourceManager.getRawFileContent('qa14/' + name);
  const path = root + '/' + name;
  const f = fileIo.openSync(path, fileIo.OpenMode.CREATE | fileIo.OpenMode.WRITE_ONLY);
  try {
    const n = fileIo.writeSync(f.fd, source.buffer.slice(source.byteOffset, source.byteOffset + source.byteLength));
    check(n === source.byteLength, 'asset write');
  } finally { fileIo.closeSync(f); }
  return path;
}

class ProbeStore extends DocumentStore {
  private tmp: string;
  constructor(context: common.UIAbilityContext, root: string) { super(context, root); this.tmp = root; }
  async saveAs(data: string, name: string, forbiddenUri: string): Promise<string> {
    const path = this.tmp + '/edited.ass';
    const f = fileIo.openSync(path, fileIo.OpenMode.CREATE | fileIo.OpenMode.READ_WRITE);
    fileIo.closeSync(f);
    await this.writeExisting(path, data);
    return path;
  }
}

async function checkDocument(context: common.UIAbilityContext, root: string): Promise<void> {
  const source = await copyAsset(context, root, 'long.ass');
  const store = new ProbeStore(context, root);
  const core = AegisubCore.isolated();
  const session = new EditSession(store, core);
  session.importFile({ name: 'long.ass', path: source, uri: source });
  check(core.lineCount() === 10000, '10k import');
  const rows = core.lines();
  check(timelineWindow(rows, 5000, [0, 5000]).length === 65, 'lane bound');
  const original = fileIo.readTextSync(source);
  const frame = await checkedFrame(core.serialize(), 220, 480, 270);
  check(frame.some((x: number) => x > 0), 'font fallback');
  const start = Date.now();
  for (let i = 0; i < 100; i++) {
    const row = rows[i]; row.start += 10; row.end -= 10;
    check(core.commitLine(i, row, true) === i + 1, 'advance');
    if (i % 4 === 0) { await new Promise<void>((resolve) => setTimeout(resolve, 1)); }
  }
  report('edit100 core ms=' + (Date.now() - start));
  const after = core.lines();
  const moved = moveSelection(after, 0, [0, 50, 9999], 30, 630, 7200000);
  check(core.commitBatch(moved, 'move') && core.undo() && core.lines()[9999].start === after[9999].start && core.redo(), 'undo');
  check(await session.save(false), 'save');
  const draft = new LineDraft(core.lines()[9999]);
  draft.text = '未提交'; draft.start = '1:'; session.checkpoint(9999, draft);
  const copy = AegisubCore.isolated();
  const recovered = new EditSession(store, copy);
  const state = recovered.restore(store.readRecovery());
  check(state.draft.text === '未提交' && state.draft.start === '1:' && !recovered.target && recovered.dirty(), 'restore');
  copy.openFile(session.target);
  check(copy.lineCount() === 10000 && copy.lines()[0].start === 30 && copy.lines()[0].text.includes('clip'), 'reopen');
  const f = fileIo.openSync(session.target, fileIo.OpenMode.READ_WRITE);
  try { fileIo.writeSync(f.fd, 'XYZ'); } finally { fileIo.closeSync(f); }
  const edited = fileIo.readTextSync(session.target);
  core.setLineText(1, 'changed');
  let refused = false;
  try { await session.save(false); } catch { refused = true; }
  check(refused && session.dirty() && fileIo.readTextSync(session.target) === edited && fileIo.readTextSync(source) === original, 'external protection');
  report('PASS 10k complex/fallback 100 edits multi undo save restore reopen external guard');
}

async function analyze(path: string, track: number): Promise<number> {
  const worker = new taskpool.SequenceRunner();
  const job = await worker.execute(new taskpool.Task(startWave, path, 3840, 3840, track, true)) as number;
  const bands = new Array<number>(32).fill(0);
  const peaks = new Float32Array(7680);
  let filled = 0;
  try {
    for (let i = 0; i < 36; i++) {
      const step = await worker.execute(new taskpool.Task(advanceWave, job, 350)) as NativeWaveStep;
      const data = step.spectrum;
      if (data) { for (let k = 0; k < data.length; k++) { bands[k % 32] += data[k]; } }
      if (step.peaks) { peaks.set(step.peaks, filled); filled += step.peaks.length; }
      if (step.done) { break; }
    }
  } finally { await disposeWave(job); }
  const silence = new SilenceIndex().visible(peaks, filled / 2, 3840, 1100, 380);
  check(silence.length >= 2, 'silence');
  let best = 0;
  for (let i = 1; i < 32; i++) { if (bands[i] > bands[best]) { best = i; } }
  check(bands[best] > 0, 'no energy'); return best;
}

// Sample the centers of the three burned-in digits, independently of seekDone.
async function readNumber(map: image.PixelMap): Promise<number> {
  const digits = ['75557','26227','71747','71717','55711','74717','74757','71111','75757','75717'];
  const info = await map.getImageInfo();
  const w = info.size.width; const h = info.size.height;
  const stride = map.getBytesNumberPerRow();
  const pixels = new ArrayBuffer(map.getPixelBytesNumber());
  await map.readPixelsToBuffer(pixels);
  const data = new Uint8Array(pixels);
  const channels = info.pixelFormat === image.PixelMapFormat.RGB_565 ? 2 :
    info.pixelFormat === image.PixelMapFormat.RGB_888 ? 3 : stride >= w * 4 ? 4 : 1;
  let result = 0;
  for (let j = 0; j < 3; j++) {
    let digit = '';
    for (let y = 0; y < 5; y++) {
      let mask = 0;
      for (let x = 0; x < 3; x++) {
        const ox = Math.floor((55 + j * 56 + x * 12) * w / 256);
        const oy = Math.floor((36 + y * 12) * h / 144);
        const off = oy * stride + ox * channels;
        if (data[off + (channels === 1 ? 0 : 1)] > 128) { mask |= (4 >> x); }
      }
      digit += mask.toString();
    }
    const d = digits.indexOf(digit);
    if (d < 0) { return -1; }
    result = result * 10 + d;
  }
  return result;
}

async function checkPicture(path: string, times: number[]): Promise<void> {
  const input = fileIo.openSync(path, fileIo.OpenMode.READ_ONLY);
  let generator: media.AVImageGenerator | undefined = undefined;
  let passed = 0;
  const ids: number[] = [];
  try {
    generator = await media.createAVImageGenerator();
    generator.fdSrc = { fd: input.fd };
    for (const i of [23, 24, 25, 24, 47, 48, 49, 48]) {
      const map = await generator.fetchScaledFrameByTime(times[i] * 1000, media.AVImageQueryOptions.AV_IMAGE_QUERY_CLOSEST, { width: 256, height: 144 });
      try {
        const n = await readNumber(map); ids.push(n);
        if (n === i) { passed++; }
      } finally { await map.release(); }
    }
    report('generator digits ' + passed + '/8 ' + ids.join(','));
  } finally {
    if (generator) { try { await generator.release(); } catch {} }
    fileIo.closeSync(input);
  }
}

// Check the same AVPlayer seek mode as the deck, separately from extracted frames.
async function checkPlayer(path: string, fixture: Fixture): Promise<void> {
  const f = fileIo.openSync(path, fileIo.OpenMode.READ_ONLY);
  const surface = AppStorage.get<string>('qa14Surface') || '';
  check(surface.length > 0, 'no test surface');
  const p = await media.createAVPlayer();
  const pictures: number[] = [];
  try {
    await new Promise<void>((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error('init timeout')), 4000);
      p.on('error', () => { clearTimeout(timer); reject(new Error('player')); });
      p.on('stateChange', (state: string) => { if (state === 'initialized') { clearTimeout(timer); resolve(); } });
      p.fdSrc = { fd: f.fd, offset: 0, length: fileIo.statSync(f.fd).size };
    });
    p.surfaceId = surface; await p.prepare(); p.setVolume(0);
    let matched = 0;
    let worst = 0;
    for (const i of [23, 24, 25, 24, 47, 48, 49, 48]) {
      const ms = fixture.ms[i];
      const at = await new Promise<number>((resolve, reject) => {
        const timer = setTimeout(() => reject(new Error('seek timeout')), 3000);
        p.on('seekDone', (landed: number) => {
          clearTimeout(timer); resolve(p.currentTime >= 0 ? p.currentTime : landed);
        });
        p.seek(ms, media.SeekMode.SEEK_CLOSEST);
      });
      p.off('seekDone');
      const diff = Math.abs(at - ms); worst = Math.max(worst, diff);
      if (diff <= 2) { matched++; }
      // Let the compositor present the target before reading this test surface.
      await new Promise<void>((resolve) => setTimeout(resolve, 110));
      try {
        const screen = await image.createPixelMapFromSurface(surface);
        try { pictures.push(await readNumber(screen)); } finally { await screen.release(); }
      } catch { pictures.push(-2); }
    }
    report(fixture.file + ' player seeks ' + matched + '/8 max ms=' + worst + ' digits=' + pictures.join(','));
    if (fixture.file === 'p25.mp4') {
      await p.play();
      for (const speed of [media.PlaybackSpeed.SPEED_FORWARD_0_50_X, media.PlaybackSpeed.SPEED_FORWARD_0_75_X]) {
        const done = await new Promise<number>((resolve, reject) => {
          const timer = setTimeout(() => reject(new Error('speed timeout')), 2500);
          p.on('speedDone', (mode: number) => { clearTimeout(timer); resolve(mode); });
          p.setSpeed(speed);
        });
        p.off('speedDone'); check(done === speed, 'rate');
      }
      report('PASS speeds 0.50 0.75');
      await p.selectTrack(2);
      report('selected tracks ' + (await p.getSelectedTracks()).join(','));
      await p.pause();
    }
  } finally {
    try { await p.release(); } catch {}
    fileIo.closeSync(f);
  }
}

async function checkFrames(context: common.UIAbilityContext, root: string, fixture: Fixture): Promise<void> {
  const path = await copyAsset(context, root, fixture.file);
  const keys: number[] = [];
  let job = 0;
  let frames = new Int32Array(0);
  do {
    const p = await taskpool.execute(new taskpool.Task(indexKeys, path, 0, job)) as NativeKeyStep;
    job = p.job;
    for (let i = 0; i < p.times.length; i++) { keys.push(p.times[i]); }
    if (p.frames.length) { frames = p.frames; }
  } while (job > 0);
  report(fixture.file + ' PTS=' + frames.length + ' first=' + frames[0] + ' last=' + frames[frames.length - 1] + ' keys=' + keys.join(','));
  check(frames.length === fixture.ms.length && keys.length === fixture.keys.length, 'index length');
  for (let k = 0; k < keys.length; k++) {
    check(Math.abs(keys[k] - fixture.keys[k]) <= 1, 'key ' + k);
  }
  for (let i = 0; i < frames.length; i++) {
    check(Math.abs(frames[i] - fixture.ms[i]) <= 1 && frameAt(frames, frames[i]) === i, 'PTS ' + i);
    check(stepFrame(frames, frames[i], -1) === (i === 0 ? -1 : frames[i - 1]), 'prev');
    check(stepFrame(frames, frames[i], 1) === (i === frames.length - 1 ? -1 : frames[i + 1]), 'next');
  }
  report('PASS ' + fixture.file + ' forward/backward PTS');
  try { await checkPlayer(path, fixture); }
  catch (e) { report(fixture.file + ' player diagnostic ' + (e as Error).message.slice(0, 64)); }
  await checkPicture(path, fixture.ms);
}

let busy = false;
export async function timingProbe(context: common.UIAbilityContext, long: boolean): Promise<void> {
  if (busy) { return; }
  busy = true;
  const root = context.cacheDir + '/timing14-' + util.generateRandomUUID();
  try {
    fileIo.mkdirSync(root);
    if (long) {
      const path = await copyAsset(context, root, 'two-hours.mp4');
      report('START long');
      const wave = await waveformProbe(path, 7200000);
      check(wave.columns === waveColumns(7200000) && !wave.cancelled, 'wave complete');
      let hits = 0;
      for (let m = 0; m < 120; m++) {
        const a = Math.floor(wave.columns * m / 120);
        for (let k = a; k < a + 150; k++) { if (wave.peaks[k * 2 + 1] > 0.035) { hits++; break; } }
      }
      report('long wave ' + hits + '/120 pulses, ms=' + wave.elapsedMs + ' columns=' + wave.columns);
      check(hits === 120, 'long pulses');
      report('PASS long'); return;
    }
    report('START short');
    try { await checkDocument(context, root); }
    catch (e) { report('FAIL document ' + (e as Error).message.slice(0, 80)); }
    const fixtures = JSON.parse(fileIo.readTextSync(await copyAsset(context, root, 'frames.json'))) as Fixture[];
    for (const f of fixtures) {
      try { await checkFrames(context, root, f); }
      catch (e) { report('FAIL ' + f.file + ' ' + (e as Error).message.slice(0, 80)); }
    }
    const a = await analyze(root + '/p25.mp4', 1);
    const b = await analyze(root + '/p25.mp4', 2);
    check(a < b, 'track order'); report('PASS tracks / spectrum / quiet ' + a + ' ' + b);
  } catch (e) { report('FAIL ' + (e as Error).message.slice(0, 80)); }
  finally {
    busy = false;
    try { fileIo.rmdirSync(root); } catch {}
    report('DONE');
  }
}
