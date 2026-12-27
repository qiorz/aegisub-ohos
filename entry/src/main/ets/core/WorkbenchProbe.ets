import { common } from '@kit.AbilityKit';
import { fileIo } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { util } from '@kit.ArkTS';
import { AegisubCore } from './AegisubCore';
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
    hilog.info(0xA361, 'Aegisub', 'WORKBENCH PASS: import / undo / save twice / restore / SRT / reopen / 20 cues');
  } catch (e) {
    hilog.error(0xA361, 'Aegisub', 'WORKBENCH FAIL %{public}s: %{public}s', phase, (e as Error).message);
  } finally {
    try { fileIo.rmdirSync(root); } catch { /* private cache */ }
  }
}
