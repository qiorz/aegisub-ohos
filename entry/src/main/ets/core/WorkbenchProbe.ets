import { common } from '@kit.AbilityKit';
import { fileIo } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { util } from '@kit.ArkTS';
import { AegisubCore } from './AegisubCore';
import { NativeLine } from './NativeTypes';
import { batchDeleteLines, batchSetStyle, batchShiftTimes, checkSubtitleQuality, mergeConsecutiveLines, QualityIssue, splitLineAt } from './BatchEdit';
import { waveColumns, waveformProbe, waveOverview } from '../components/DeckTasks';
import { WaveCache, waveCacheKey, waveSourceIdentity } from './MediaFiles';
import { DocumentStore } from './DocumentStore';
import { EditSession, LineDraft } from './EditSession';
import { blankLine, duplicateLine, milliseconds, previewLine, stamp } from './SubtitleText';

// Only the system picker is substituted. The document engine and byte-level writes are real.
class SandboxStore extends DocumentStore {
  private root: string;
  constructor(context: common.UIAbilityContext, path: string) {
    super(context, path);
    this.root = path;
  }

  async saveAs(data: string, name: string, forbiddenUri: string): Promise<string> {
    const target = this.root + (name.endsWith('.ass') ? '/copy.ass' : '/out.srt');
    check(target !== forbiddenUri, 'source protected');
    const file = fileIo.openSync(target, fileIo.OpenMode.CREATE | fileIo.OpenMode.READ_WRITE);
    fileIo.closeSync(file);
    await this.writeExisting(target, data);
    return target;
  }
}

function check(ok: boolean, test: string): void {
  if (!ok) { throw new Error(test); }
}

export async function runWorkbenchProbe(context: common.UIAbilityContext): Promise<void> {
  const root = context.cacheDir + '/probe-' + util.generateRandomUUID();
  let phase = 'fixture';
  try {
    fileIo.mkdirSync(root);
    const store = new SandboxStore(context, root);
    const core = AegisubCore.isolated();
    const session = new EditSession(store, core);
    const input = root + '/source.ass';
    const body = await context.resourceManager.getRawFileContent('edit-sample.ass');
    const bytes = body.buffer.slice(body.byteOffset, body.byteOffset + body.byteLength);
    const f = fileIo.openSync(input, fileIo.OpenMode.CREATE | fileIo.OpenMode.READ_WRITE);
    try { fileIo.writeSync(f.fd, bytes); } finally { fileIo.closeSync(f); }
    const original = fileIo.readTextSync(input);
    phase = 'import';
    session.importFile({ name: 'demo.ass', path: input, uri: input });
    check(core.lineCount() === 5 && core.styles().length === 2 && core.lines()[2].comment, 'structure');
    phase = 'style update';
    const face = core.styles()[0];
    face.font = 'HarmonyOS Sans SC';
    core.updateStyle(0, face);
    check(core.lines()[0].style === 'Default' && core.styles()[0].name === 'Default' &&
      core.styles()[0].font === face.font && core.undo(), 'style identity');
    const row = duplicateLine(core.lines()[0]);
    row.text = '{\\b1}字幕🎬\\N第二行';
    row.start = 120; row.end = 1010;
    check(previewLine(core.serialize(), 0, row).includes(row.text), 'preview patch');
    core.commitLine(0, row, true);
    phase = 'history';
    check(core.undo() && core.lineCount() === 5 && core.lines()[0].text.includes('出发'), 'undo');
    check(core.redo() && core.lines()[0].text === row.text, 'redo');
    phase = 'save';
    check(await session.save(false) && !session.dirty(), 'save as');
    const draft = new LineDraft(core.lines()[1]); draft.text = '未提交';
    session.checkpoint(1, draft);
    const restored = new EditSession(store, AegisubCore.isolated());
    const recovered = restored.restore(store.readRecovery());
    check(recovered.draft.text === draft.text && restored.dirty() && !restored.target, 'recovery');
    store.clearRecovery();
    core.setLineText(4, '完成');
    check(await session.save(false), 'save again');
    check(fileIo.readTextSync(input) === original, 'original changed');
    check(!fileIo.readTextSync(session.target).includes('/private/'), 'local information leaked');
    phase = 'srt';
    check(await session.export(), 'export');
    const srt = fileIo.readTextSync(root + '/out.srt');
    check(srt.includes('00:00:00,120 --> 00:00:01,010') && srt.includes('字幕🎬\r\n第二行') &&
      !srt.includes('核对') && !srt.includes('{'), 'srt content');
    phase = 'reopen';
    core.openFile(session.target);
    check(!core.canUndo && core.lines()[4].text === '完成' && core.styles().length === 2 &&
      core.lines()[0].text === row.text && core.lines()[0].start === 120 && core.lines()[2].comment, 'ASS roundtrip');
    phase = '20 cues';
    session.reset();
    for (let i = 0; i < 20; i++) {
      const cue = blankLine();
      cue.text = `对白 ${i + 1}`; cue.start = i * 1100; cue.end = cue.start + 1000;
      check(milliseconds(stamp(cue.start)) === cue.start, 'centiseconds');
      check(core.commitLine(i, cue, i !== 19) === (i === 19 ? i : i + 1), 'next line');
    }
    check(core.lineCount() === 20 && await session.save(false), '20/save');
    core.openFile(session.target);
    check(core.lineCount() === 20 && core.lines()[19].text === '对白 20', '20/reopen');
    phase = 'SRT to ASS';
    const src = root + '/test.srt';
    const sample = '1\r\n00:00:01,230 --> 00:00:03,420\r\n第一句\r\nSecond\r\n\r\n2\r\n00:00:03,310 --> 00:00:04,420\r\n第二句';
    const sf = fileIo.openSync(src, fileIo.OpenMode.CREATE | fileIo.OpenMode.READ_WRITE);
    try { fileIo.writeSync(sf.fd, sample); } finally { fileIo.closeSync(sf); }
    const imported = store.prepareLocalFile(src, 'test.srt', src);
    try { session.importFile(imported); } finally { store.removeImport(imported.path); }
    const rows = core.lines();
    check(rows.length === 2 && rows[0].text === '第一句\\NSecond' && rows[0].start === 1230, 'SRT text and time');
    check(checkSubtitleQuality(rows).some((issue: QualityIssue) => issue.kind === 'overlap'), 'overlap detection');
    phase = 'batch';
    core.commitBatch(batchShiftTimes(rows, [0, 1], 1500), '平移');
    check(core.lines()[0].start === 2730 && core.lines()[1].end === 5920 && core.undoDepth === 1, 'time shift');
    check(core.undo() && core.lines()[1].end === 4420 && core.redo(), 'single undo');
    core.commitBatch(splitLineAt(core.lines(), 0, 3, 3600), '拆分');
    check(core.lineCount() === 3 && core.lines()[1].text === 'Second' && core.lines()[1].start === 3600, 'split');
    core.commitBatch(mergeConsecutiveLines(core.lines(), [0, 1]), '合并');
    check(core.lineCount() === 2 && core.lines()[0].text === rows[0].text, 'merge');
    core.addStyle('QAStyle');
    core.commitBatch(batchSetStyle(core.lines(), [0, 1], 'QAStyle'), '批量样式');
    check(core.lines().every((r: NativeLine) => r.style === 'QAStyle'), 'style');
    core.commitBatch(batchDeleteLines(core.lines(), [0]), '删除');
    check(core.lineCount() === 1 && core.undo() && core.lineCount() === 2, 'delete');
    core.commitBatch(batchDeleteLines(core.lines(), [0, 1]), '全部删除');
    check(core.lineCount() === 0 && core.undo() && core.lineCount() === 2, 'delete all and undo');
    phase = 'SRT save and reopen';
    check(await session.export() && await session.save(false), 'export and save');
    check(fileIo.readTextSync(root + '/out.srt').includes('00:00:02,730') && fileIo.readTextSync(src) === sample, 'preserve SRT');
    core.openFile(session.target);
    check(core.lineCount() === 2 && core.lines()[1].style === 'QAStyle' && core.lines()[1].end === 5920, 'reopen edited ASS');
    hilog.info(0xA361, 'Muke', 'EDIT11 PASS SRT / quality / shift / split / merge / style / delete / undo / save / reopen');
    hilog.info(0xA361, 'Aegisub', 'WORKBENCH PASS: import / undo / save twice / restore / SRT / reopen / 20 cues');
  } catch (e) {
    hilog.error(0xA361, 'Aegisub', 'WORKBENCH FAIL %{public}s: %{public}s', phase, (e as Error).message);
  } finally {
    try { fileIo.rmdirSync(root); } catch { /* private cache */ }
  }
}

// Debug-only, opt-in: use the synthetic four-loop calibration clip in the private sandbox.
export async function runLongWaveProbe(context: common.UIAbilityContext): Promise<void> {
  const input = context.cacheDir + '/muke11-qa-2h-7c82.mp4';
  const temp = context.cacheDir + '/wave-probe-' + util.generateRandomUUID();
  const ms = 7200000;
  let phase = 'fixture';
  try {
    const stat = await waveSourceIdentity(input);
    check(stat.size === 62386091, 'expected the generated two-hour calibration video');
    fileIo.mkdirSync(temp);
    phase = 'overview boundary';
    const small = new Float32Array(134);
    small[2] = -1; small[129] = 0.75; small[130] = -0.5; small[131] = 1;
    const bars = waveOverview(small.subarray(2, 132));
    check(bars.length === 4 && bars[0] === -1 && bars[1] === 0.75 && bars[2] === -0.5 && bars[3] === 1, 'last pair');
    hilog.info(0xA361, 'Muke', 'WAVE11 overview boundary pass');
    phase = 'cancel';
    const partial = await waveformProbe(input, ms, 0, 300, 2);
    check(partial.cancelled && partial.steps >= 2, 'cancel request');
    hilog.info(0xA361, 'Muke', 'WAVE11 cancel pass %{public}d ms', partial.elapsedMs);
    phase = 'decode';
    const full = await waveformProbe(input, ms);
    check(!full.cancelled && full.steps > 1 && full.columns === waveColumns(ms), 'incremental decode');
    phase = 'overview';
    const overview = waveOverview(full.peaks);
    check(overview.length === 2 * Math.ceil(full.columns / 64), 'overview size');
    const times: number[] = [2000, 900000, 1798000, 3602000, 4500000, 7198000];
    let worst = 0;
    for (const time of times) {
      const column = Math.floor(time * full.columns / ms);
      let first = -1;
      for (let i = column - 75; i < column + 75; ++i) {
        if (Math.max(Math.abs(full.peaks[2 * i]), Math.abs(full.peaks[2 * i + 1])) > 0.03) { first = i; break; }
      }
      check(first >= 0, 'missing pulse at ' + time);
      const bin = Math.floor(first / 64) * 2;
      check(overview[bin] <= full.peaks[2 * first] && overview[bin + 1] >= full.peaks[2 * first + 1], 'overview extrema');
      worst = Math.max(worst, Math.abs(first * ms / full.columns - time));
    }
    hilog.info(0xA361, 'Muke', 'WAVE11 decode %{public}d ms / %{public}d steps / %{public}d cols / worst %{public}d ms',
      full.elapsedMs, full.steps, full.columns, Math.round(worst));
    check(worst <= 100, 'pulse drift >100ms');
    phase = 'cache';
    const key = waveCacheKey(input, ms, full.columns, stat.size, stat.mtime);
    const cache = new WaveCache(temp);
    check(await cache.write(key, ms, full.columns, full.peaks, WaveCache.epoch), 'write cache');
    WaveCache.sweep(temp);
    const started = Date.now();
    const hit = await new WaveCache(temp).read(key, ms, full.columns);
    if (!hit || hit.length !== full.peaks.length) { throw new Error('read cache'); }
    const elapsed = Date.now() - started;
    for (let j = 0; j < hit.length; ++j) {
      if (hit[j] !== full.peaks[j]) { throw new Error('cache mismatch'); }
    }
    check(WaveCache.clear(temp) === 1 && !(await cache.read(key, ms, full.columns)), 'clear cache');
    hilog.info(0xA361, 'Muke', 'WAVE11 PASS cache %{public}d ms / clear / full equality', elapsed);
  } catch (e) {
    hilog.error(0xA361, 'Muke', 'WAVE11 FAIL %{public}s: %{public}s', phase, (e as Error).message);
  } finally {
    try { fileIo.rmdirSync(temp); } catch { /* disposable QA sandbox */ }
  }
}
