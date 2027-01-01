import { TimingLane } from './TimingLane';
import { TimingRow } from '../core/TimingDrag';
import { SilenceIndex } from '../core/Silence';
import { frameAt, stepFrame } from '../core/FrameIndex';
import { playbackRange } from '../core/PlaybackRange';
import { gripCursor } from '../core/WorkspaceCursor';
import { GRIP, clampVideo } from '../core/Workspace';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { media } from '@kit.MediaKit';
import { fileIo } from '@kit.CoreFileKit';
import { image } from '@kit.ImageKit';
import { taskpool } from '@kit.ArkTS';
import { KeyCode } from '@kit.InputKit';
import { common } from '@kit.AbilityKit';
import { advanceWave, cancelWave, disposeWave, waveOverview, checkedFrame, MAX_WAVE_MS,
  startWave, waveColumns, WAVE_STEP_BUDGET_MS, indexKeys, releaseKeys } from './DeckTasks';
import { NativeKeyStep, NativeWaveStep } from '../core/NativeTypes';
import { firstKey, KeyIndex, keyTime, spectrumPixels } from '../core/MediaAnalysis';
import { WaveCache, waveCacheKey, waveSourceIdentity } from '../core/MediaFiles';

// Audio and video read the same file. Interleave short low-priority slices
// instead of running two demuxers at full speed alongside preview and playback.
const analysis = new taskpool.SequenceRunner(taskpool.Priority.LOW);

interface AudioChoice {
  id: number;
  label: string;
}

// The editor and karaoke tool remount the deck. No URI or preference is persisted.
interface LastAudio {
  source: string;
  id: number;
}
const lastAudio: LastAudio = { source: '', id: -1 };

const MINT = '#44D5BD';
const DIM = '#A1B2C6';

function stamp(ms: number): string {
  const mm = Math.floor(ms / 60000).toString().padStart(2, '0');
  const ss = (Math.floor(ms / 1000) % 60).toString().padStart(2, '0');
  return mm + ':' + ss + '.' + (Math.floor(ms / 10) % 100).toString().padStart(2, '0');
}

@Component
export struct MediaDeck {
  @Prop @Watch('reload') source: string = '';
  @Prop @Watch('invalidateFrame') script: string = '';
  @Prop @Watch('rangeChanged') startMs: number = 0;
  @Prop @Watch('rangeChanged') endMs: number = 0;
  @Prop @Watch('receive') command: string = '';
  onFocusWave: () => void = () => {};
  onCommit: () => void = () => {};
  @Prop laneRows: TimingRow[] = [];
  @Prop @Watch('rowChanged') laneId: number = -1;
  @Prop laneMulti: boolean = false;
  @Prop @Watch('queuePaint') editable: boolean = true;
  @Prop continuous: boolean = false;
  onDragMark: (start: number, end: number, move: boolean, duration?: number) => void = () => {};
  onLaneSelect: (id: number) => void = () => {};
  onMark: (start: number, end: number, isOut?: boolean) => void = () => {};
  onPosition: (ms: number) => void = () => {};
  onMessage: (message: string) => void = () => {};

  @State private cursorMs: number = 0;
  @State private duration: number = 0;
  @State private running: boolean = false;
  @State private status: string = '';
  @State private opening: boolean = false;
  // Negative means inactive; 100% is reserved for a confirmed end of stream.
  @State private audioProgress: number = -1;
  @State private videoProgress: number = -1;
  private rowTimer: number = -1;
  private waveTimer: number = -1;
  @State private captionMap: image.PixelMap | null = null;
  @State private ratio: number = 16 / 9;
  @State private boxW: number = 0;
  @State private boxH: number = 0;
  private surface: XComponentController = new XComponentController();
  private loaded: boolean = false;
  private active: boolean = false;
  private generation: number = 0;
  private player: media.AVPlayer | undefined = undefined;
  private file: fileIo.File | undefined = undefined;
  private ready: boolean = false;
  @State private failed: boolean = false;
  private timer: number = -1;
  private target: number = -1;
  private seeking: boolean = false;
  private pending: boolean = false;
  private until: number = -1;
  private revision: number = 0;
  private failedRevision: number = -1;
  private rendering: boolean = false;
  private dirty: boolean = false;
  private drawTimer: number = -1;
  private ctx: CanvasRenderingContext2D = new CanvasRenderingContext2D(new RenderingContextSettings(true));
  private waveW: number = 0;
  private waveH: number = 0;
  private peaks: Float32Array = new Float32Array(0);
  private overview: Float32Array = new Float32Array(0);
  private overviewFilled: number = -1;
  private peakFilled: number = 0;
  private waveBusy: boolean = false;
  private pendingWave: number = -1;
  private waveJob: number = 0;
  private wavePaintAt: number = 0;
  private cacheDir: string = '';
  @State private left: number = 0;
  @State private span: number = 12000;
  @State private loopFrom: number = -1;
  @State private before: number = 0;
  @State private after: number = 0;
  @State private speed: number = 1;
  private speedTimer: number = -1;
  @State private showQuiet: boolean = false;
  private quiet: SilenceIndex | undefined = undefined;
  private frames: Int32Array = new Int32Array(0);
  @State private frameCount: number = 0;
  @State private frameFallback: boolean = false;
  private frameSeek: number = -1;
  private frameAnchor: number = -1;
  @State private videoInfo: string = '';
  private videoFps: number = 0;
  private videoCodec: string = '';
  private audioRevision: number = 0;
  private reportedAudio: number = -1;
  @State private tracks: AudioChoice[] = [];
  @State private audioId: number = -1;
  @State private switching: boolean = false;
  private waveRevision: number = 0;
  @State private spectrumMode: boolean = false;
  private spectrum: Uint8Array = new Uint8Array(0);
  private spectrumFilled: number = 0;
  private spectrumMap: image.PixelMap | null = null;
  private spectrumView: string = '';
  private keys: Int32Array = new Int32Array(0);
  @State private keyStatus: string = '暂无视频关键帧';
  @State private keyCount: number = 0;
  private keyPartial: boolean = false;
  private keyAnchor: number = -1;
  private keySeek: number = -1;

  aboutToAppear(): void {
    this.active = true;
    this.reload();
  }

  aboutToDisappear(): void {
    this.active = false;
    this.disconnect();
    this.invalidateFrame();
  }

  private disconnect(): void {
    clearTimeout(this.rowTimer);
    clearTimeout(this.waveTimer);
    this.rowTimer = -1;
    this.waveTimer = -1;
    this.opening = false;
    this.audioProgress = -1;
    this.videoProgress = -1;
    this.generation++;
    clearTimeout(this.speedTimer);
    this.speedTimer = -1;
    this.speed = 1;
    this.loopFrom = -1;
    this.frameCount = 0;
    this.frames = new Int32Array(0);
    this.frameFallback = false;
    this.frameSeek = -1;
    this.frameAnchor = -1;
    this.videoInfo = '';
    this.videoFps = 0;
    this.videoCodec = '';
    this.audioRevision = 0;
    this.tracks = [];
    this.audioId = -1;
    this.switching = false;
    this.waveRevision++;
    this.spectrumMode = false;
    this.spectrum = new Uint8Array(0);
    this.spectrumFilled = 0;
    if (this.spectrumMap) { this.clearSpectrumMap(); }
    this.keys = new Int32Array(0);
    this.keyCount = 0;
    this.keyPartial = false;
    this.keyStatus = '暂无视频关键帧';
    this.keyAnchor = -1;
    this.keySeek = -1;
    clearInterval(this.timer);
    this.running = false;
    this.pending = false;
    this.seeking = false;
    this.ready = false;
    this.until = -1;
    this.target = -1;
    this.peaks = new Float32Array(0);
    this.peakFilled = 0;
    this.overview = new Float32Array(0);
    this.overviewFilled = -1;
    this.quiet = undefined;
    this.pendingWave = -1;
    const job = this.waveJob;
    this.waveJob = 0;
    this.wavePaintAt = 0;
    if (job > 0) { cancelWave(job); }
    const player = this.player;
    const file = this.file;
    this.player = undefined;
    this.file = undefined;
    this.release(player, file);
  }

  private async release(player?: media.AVPlayer, file?: fileIo.File): Promise<void> {
    try {
      if (player) {
        await player.release();
      }
    } catch {
      // The media service may have already invalidated this player.
    } finally {
      if (file) {
        try { fileIo.closeSync(file); } catch {}
      }
    }
  }

  private reload(): void {
    this.disconnect();
    this.failed = false;
    this.duration = 0;
    this.ratio = 16 / 9;
    this.status = this.source ? '加载媒体…' : '字幕预览';
    this.opening = !!this.source;
    this.left = 0;
    this.span = 12000;
    this.invalidateFrame();
    if (this.active) {
      this.locate(Math.max(0, this.startMs));
      if (this.source && this.startMs > 0) { this.target = this.startMs; }
      if (this.loaded && this.source) {
        this.open(this.generation);
      }
    }
  }

  private fail(id: number, code: number = 0): void {
    if (id !== this.generation) { return; }
    this.disconnect();
    this.failed = true;
    this.status = code === 5400106 ? '不支持此格式' : '媒体不可用';
    this.duration = 0;
    this.onMessage(code === 5400106 ? '当前设备不支持此媒体规格。可换用 H.264 / AAC 的 MP4，字幕仍可编辑。' :
      '无法播放，请检查本地文件及视频编码');
    this.paint();
  }

  private async open(id: number): Promise<void> {
    try {
      const p = await media.createAVPlayer();
      if (id !== this.generation) {
        await this.release(p);
        return;
      }
      this.player = p;
      const file = await fileIo.open(this.source, fileIo.OpenMode.READ_ONLY);
      if (id !== this.generation) { fileIo.closeSync(file); return; }
      this.file = file;
      const size = fileIo.statSync(file.fd).size;
      p.on('error', (error) => {
        hilog.error(0xA361, 'Aegisub', 'player error %{public}d', error.code);
        this.fail(id, error.code);
      });
      p.on('videoSizeChange', (width: number, height: number) => {
        if (id === this.generation && width > 0 && height > 0) {
          this.ratio = width / height;
          this.videoInfo = this.describeVideo(width, height, this.videoFps, this.videoCodec);
          this.invalidateFrame();
        }
      });
      p.on('trackChange', (track: number, selected: boolean) => {
        if (id !== this.generation || !selected || !this.tracks.some((item: AudioChoice) => item.id === track)) { return; }
        if (this.switching) { this.reportedAudio = track; }
        else if (track !== this.audioId) { this.confirmAudio(p, id, track); }
      });
      p.on('speedDone', (mode: number) => {
        if (id !== this.generation) { return; }
        clearTimeout(this.speedTimer);
        this.speedTimer = -1;
        this.speed = mode === media.PlaybackSpeed.SPEED_FORWARD_0_50_X ? 0.5 :
          mode === media.PlaybackSpeed.SPEED_FORWARD_0_75_X ? 0.75 : 1;
      });
      p.on('stateChange', (state: string) => {
        if (id !== this.generation) { return; }
        try {
          if (state === 'initialized') {
            p.surfaceId = this.surface.getXComponentSurfaceId();
            p.prepare().catch(() => this.fail(id));
          } else if (state === 'prepared') {
            this.duration = p.duration;
            if (this.duration <= 0) { this.fail(id); return; }
            if (p.width > 0 && p.height > 0) { this.ratio = p.width / p.height; }
            this.invalidateFrame();
            this.span = Math.min(this.span, this.duration);
            this.left = Math.min(this.left, this.duration - this.span);
            this.paint();
            hilog.info(0xA361, 'Aegisub', 'player prepared %{public}dx%{public}d duration=%{public}d',
              p.width, p.height, this.duration);
            this.readTracks(p, id);
          } else if (state === 'playing') {
            clearInterval(this.timer);
            this.timer = setInterval(() => this.sample(p), 32);
          } else if (state === 'paused' || state === 'completed') {
            clearInterval(this.timer);
            if (state === 'completed' && !this.seeking && this.target < 0) {
              if (this.loopFrom >= 0 && this.running) {
                this.target = this.loopFrom;
                this.pump();
              } else {
                this.running = false;
                this.until = -1;
                this.locate(this.duration);
              }
            } else {
              this.sample(p);
            }
          }
        } catch { this.fail(id); }
      });
      p.on('seekDone', (at: number) => {
        if (id !== this.generation) { return; }
        this.seeking = false;
        if (this.target < 0) {
          const actual = p.currentTime;
          this.keyAnchor = this.keySeek;
          this.keySeek = -1;
          const landed = actual >= 0 ? actual : Math.max(0, at);
          if (this.frameSeek >= 0 && Math.abs(landed - this.frameSeek) > 2 &&
            frameAt(this.frames, landed) !== frameAt(this.frames, this.frameSeek)) {
            this.frameFallback = true;
            this.onMessage('播放器未落在目标帧，已改用 40 ms 步进');
          }
          // Some players report the prior millisecond after rounding a PTS.
          // Retain the validated anchor so repeated steps cannot stick there.
          this.frameAnchor = this.frameFallback ? -1 : this.frameSeek;
          this.frameSeek = -1;
          this.locate(landed);
        }
        this.pump();
      });
      p.fdSrc = { fd: file.fd, offset: 0, length: size };
    } catch { this.fail(id); }
  }

  private async readTracks(p: media.AVPlayer, id: number): Promise<void> {
    try {
      const descriptions = await p.getTrackDescription();
      if (id !== this.generation) { return; }
      const audio: AudioChoice[] = [];
      const video: number[] = [];
      for (const info of descriptions) {
        const track = Number(info[media.MediaDescriptionKey.MD_KEY_TRACK_INDEX]);
        const type = Number(info[media.MediaDescriptionKey.MD_KEY_TRACK_TYPE]);
        if (!Number.isInteger(track) || track < 0) { continue; }
        if (type === media.MediaType.MEDIA_TYPE_VID) { video.push(track); }
        if (type !== media.MediaType.MEDIA_TYPE_AUD) { continue; }
        const lang = String(info[media.MediaDescriptionKey.MD_KEY_LANGUAGE] || '');
        const codec = String(info[media.MediaDescriptionKey.MD_KEY_CODEC_MIME] || '').replace('audio/', '');
        audio.push({ id: track, label: '音轨 ' + (audio.length + 1) + '  ' + lang + '  ' + codec });
      }
      let selected: number[] = [];
      try { selected = await p.getSelectedTracks(); } catch {}
      if (id !== this.generation) { return; }
      this.tracks = audio;
      const visible = video.find((v: number) => selected.includes(v));
      const track = visible !== undefined ? visible : video.length === 1 ? video[0] : -1;
      if (track >= 0) {
        const info = descriptions.find((item: media.MediaDescription) =>
          Number(item[media.MediaDescriptionKey.MD_KEY_TRACK_INDEX]) === track);
        if (info) {
          this.videoFps = Number(info[media.MediaDescriptionKey.MD_KEY_FRAME_RATE]);
          this.videoCodec = String(info[media.MediaDescriptionKey.MD_KEY_CODEC_MIME] || '');
          this.videoInfo = this.describeVideo(p.width, p.height, this.videoFps, this.videoCodec);
        }
        this.scanKeys(id, track);
      }
      const current = audio.find((a: AudioChoice) => selected.includes(a.id));
      this.ready = true;
      if (this.source === lastAudio.source && (!current || current.id !== lastAudio.id) &&
        audio.some((a: AudioChoice) => a.id === lastAudio.id)) {
        await this.switchAudio(lastAudio.id, true);
      } else if (current) { this.acceptAudio(current.id); }
      else if (audio.length === 1) { this.acceptAudio(audio[0].id); }
      else { this.status = audio.length ? '请选择音轨' : '无音轨 · 仅时间轴'; }
    } catch {
      if (id === this.generation) { this.status = '无法读取媒体轨道'; }
    } finally {
      // Delay the initial seek/play until the selected track has been restored.
      if (id === this.generation) { this.opening = false; this.ready = true; this.pump(); }
    }
  }

  private resetAnalysis(): void {
    this.audioProgress = -1;
    this.waveRevision++;
    this.quiet = undefined;
    this.pendingWave = -1;
    if (this.waveJob > 0) { cancelWave(this.waveJob); }
    this.peaks = new Float32Array(0);
    this.overview = new Float32Array(0);
    this.overviewFilled = -1;
    this.peakFilled = 0;
    this.wavePaintAt = 0;
    this.spectrum = new Uint8Array(0);
    this.spectrumFilled = 0;
    this.clearSpectrumMap();
    this.paint();
  }

  private acceptAudio(track: number): void {
    if (track === this.audioId) { return; }
    this.audioId = track;
    lastAudio.source = this.source;
    lastAudio.id = track;
    this.resetAnalysis();
    this.status = '准备音频…';
    this.envelope(this.generation);
  }

  // A delayed trackChange can refer to a previous selection. Re-read the player
  // before replacing the waveform and guard against concurrent selections.
  private async confirmAudio(p: media.AVPlayer, id: number, reported: number): Promise<void> {
    const revision = ++this.audioRevision;
    let selected: number[] = [];
    try { selected = await p.getSelectedTracks(); } catch {}
    if (id !== this.generation || revision !== this.audioRevision || this.switching) { return; }
    const current = this.tracks.find((a: AudioChoice) => selected.includes(a.id));
    this.acceptAudio(current ? current.id : reported);
  }

  private async switchAudio(track: number, restoring: boolean = false): Promise<void> {
    const p = this.player;
    const id = this.generation;
    if (!p || !this.ready || this.switching || this.audioId === track ||
      !this.tracks.some((item: AudioChoice) => item.id === track)) { return; }
    if (!restoring && (this.seeking || this.pending || p.state === 'completed')) {
      this.onMessage('请在定位结束后或重新播放时切换音轨');
      return;
    }
    this.audioRevision++;
    this.reportedAudio = -1;
    this.switching = true;
    this.audioId = -1;
    this.resetAnalysis();
    this.status = '切换音轨…';
    try {
      // A requested index is not evidence of playback. Only use a trackChange
      // confirmation or the player’s actual selected list, including on rejection.
      try { await p.selectTrack(track); } catch {}
      if (id !== this.generation) { return; }
      let selected: number[] = [];
      try { selected = await p.getSelectedTracks(); } catch {}
      if (id !== this.generation) { return; }
      const current = this.tracks.find((a: AudioChoice) => selected.includes(a.id));
      if (current) { this.acceptAudio(current.id); }
      else if (this.reportedAudio >= 0) { this.acceptAudio(this.reportedAudio); }
      if (this.audioId < 0) { this.status = '未确认音轨 · 请重选'; }
      if (this.audioId !== track) { this.onMessage('未能确认新音轨，请检查播放状态或重试'); }
    } finally {
      if (id === this.generation) { this.switching = false; this.pump(); }
    }
  }

  private toggleSpectrum(): void {
    if (this.audioId < 0 || !waveColumns(this.duration)) {
      this.onMessage('请先载入时长范围内的可用音轨');
      return;
    }
    this.spectrumMode = !this.spectrumMode;
    if (this.spectrumMode && !this.spectrum.length) {
      this.resetAnalysis();
      this.envelope(this.generation);
      return;
    }
    this.status = this.spectrumMode ? '频谱 · 0–8 kHz' : '音频波形';
    this.paint();
  }

  private describeVideo(width: number, height: number, fps: number, codec: string): string {
    const details: string[] = [];
    if (width > 0 && height > 0) { details.push(width + '×' + height); }
    if (fps > 0 && Number.isFinite(fps)) { details.push(fps.toFixed(3) + ' fps（标称）'); }
    if (codec) { details.push(codec.replace('video/', '')); }
    return details.join(' · ');
  }

  private async scanKeys(id: number, track: number): Promise<void> {
    const index = new KeyIndex();
    let job = 0;
    let lastPaint = 0;
    let scanned = 0;
    let lastUpdate = 0;
    this.videoProgress = 0;
    let complete = true;
    this.keyPartial = true;
    this.keyStatus = '正在读取关键帧…';
    try {
      do {
        const part = await analysis.execute(new taskpool.Task(indexKeys, this.source, track, job)) as NativeKeyStep;
        job = part.job;
        if (id !== this.generation) { return; }
        complete = complete && index.append(part.times, this.duration);
        scanned = Math.max(scanned, part.scannedMs || 0);
        const now = Date.now();
        if (job && now - lastUpdate >= 180) {
          lastUpdate = now;
          this.videoProgress = Math.min(99, Math.floor(100 * scanned / this.duration));
          this.keyStatus = '正在读取关键帧 · ' + index.count;
        }
        if (!job) {
          if (part.frames && part.frames.length >= 2 && part.frames[0] >= 0 &&
            part.frames[part.frames.length - 1] < this.duration) {
            this.frames = part.frames;
            this.frameCount = part.frames.length;
          }
          if (part.fps > 0) { this.videoFps = part.fps; }
          if (part.codec) { this.videoCodec = part.codec; }
          if (part.width > 0 && part.height > 0 || part.codec || part.fps > 0) {
            const width = part.width || this.player?.width || 0;
            const height = part.height || this.player?.height || 0;
            this.videoInfo = this.describeVideo(width, height, this.videoFps, this.videoCodec);
          }
          this.keyPartial = !complete;
          this.keys = index.finish();
          this.keyCount = this.keys.length;
          this.keyStatus = this.keyCount ? (complete ? '关键帧 · ' : '已达上限 · 前 ') + this.keyCount + ' 帧' : '未找到同步帧';
          this.paint();
          break;
        }
        if (Date.now() - lastPaint >= 1000) {
          this.keys = index.prefix();
          this.keyCount = this.keys.length;
          this.paint();
          lastPaint = Date.now();
        }
      } while (job > 0);
    } catch {
      if (id === this.generation) {
        this.keys = index.finish();
        this.keyCount = this.keys.length;
        this.keyStatus = this.keyCount ? '读取中断 · 已找到 ' + this.keyCount + ' 帧' : '此视频的关键帧读取失败';
        this.paint();
      }
    } finally {
      if (id === this.generation) { this.videoProgress = -1; }
      if (job > 0) {
        try { await analysis.execute(new taskpool.Task(releaseKeys, job)); } catch {}
      }
    }
  }

  private keyAction(action: string): void {
    if (!this.keyCount) { this.onMessage(this.keyStatus); return; }
    const anchor = this.keySeek >= 0 ? this.keySeek : this.keyAnchor;
    const direction = action === 'keyPrev' ? -1 : action === 'keyNext' ? 1 : 0;
    const at = anchor >= 0 ? anchor : this.cursorMs;
    const last = this.keys[this.keyCount - 1];
    if (this.keyPartial && (at > last || at === last && direction > 0)) {
      this.onMessage(this.keyStatus);
      return;
    }
    const ms = keyTime(this.keys, at, direction);
    if (ms < 0) { this.onMessage(direction < 0 ? '已是首个关键帧' : '已是最后一个关键帧'); return; }
    if (!direction) {
      if (action === 'keyOut' && ms < 5) { this.onMessage('零时刻不能作为终点'); return; }
      this.mark(ms, action === 'keyIn', true);
    } else {
      this.control('seekKey:' + ms);
    }
  }

  private async envelope(id: number): Promise<void> {
    const revision = this.waveRevision;
    const audio = this.audioId;
    const withSpectrum = this.spectrumMode;
    const columns = waveColumns(this.duration);
    if (!columns) {
      this.status = this.duration > MAX_WAVE_MS ? '超过 3 小时 · 仅时间轴' : '长片 · 仅时间轴';
      this.peaks = new Float32Array(0);
      this.peakFilled = 0;
      this.paint();
      return;
    }
    // A synchronous codec call cannot be preempted. Queue only the newest switch.
    this.audioProgress = 0;
    if (this.waveBusy) { this.pendingWave = id; return; }
    this.waveBusy = true;
    const source = this.source;
    const duration = this.duration;
    const total = columns;
    // Capture the clear-epoch before any await: a manual clearWaveCache() during the
    // decode must stop this result from being written back into the cache.
    const writeEpoch = WaveCache.epoch;
    let job = 0;
    let cache: WaveCache | null = null;
    let key = '';
    try {
      this.peaks = new Float32Array(0);
      this.peakFilled = 0;
      this.status = withSpectrum ? '生成频谱…' : '生成波形…';
      this.paint();
      const cacheDir = this.cacheDirectory();
      if (cacheDir) {
        const identity = await waveSourceIdentity(source);
        if (identity.size > 0 && identity.mtime > 0) {
          const identityKey = audio >= 0 ? 'audio:' + audio + '|' + source : source;
          key = waveCacheKey(identityKey, duration, total, identity.size, identity.mtime);
          const store = new WaveCache(cacheDir);
          cache = store;
          const cached = withSpectrum ? null : await store.read(key, duration, total);
          if (id !== this.generation || revision !== this.waveRevision) { return; }
          if (cached && cached.length === total * 2) {
            this.peaks = cached;
            this.peakFilled = total;
            this.status = '音频波形';
            this.paint();
            return;
          }
        }
      }
      if (id !== this.generation || revision !== this.waveRevision) { return; }
      // Full-length destination with zeros: while decoding, paint() shows the
      // finalised prefix in its real time position and an empty baseline after it.
      const peaks = new Float32Array(total * 2);
      this.peaks = peaks;
      this.peakFilled = 0;
      if (withSpectrum) {
        this.spectrum = new Uint8Array(Math.ceil(duration / 40) * 32);
        this.spectrumFilled = 0;
      }
      const request = audio >= 0 || withSpectrum ? new taskpool.Task(startWave, source, duration, total, audio, withSpectrum) :
        new taskpool.Task(startWave, source, duration, total);
      job = await analysis.execute(request) as number;
      if (id !== this.generation || revision !== this.waveRevision) {
        return; // finally releases the idle job on a worker.
      }
      if (!job || job <= 0) { throw new Error('Waveform start failed'); }
      this.waveJob = job;
      let filled = 0;
      let percent = -1;
      let lastUpdate = 0;
      let lastPainted = 0;
      while (true) {
        const step = await analysis.execute(new taskpool.Task(advanceWave, job, WAVE_STEP_BUDGET_MS)) as NativeWaveStep;
        if (id !== this.generation || revision !== this.waveRevision) {
          return; // finally drains the old job, even if it finished between steps.
        }
        if (!step) { throw new Error('Invalid waveform step'); }
        if (withSpectrum && step.spectrum) {
          const chunk = step.spectrum;
          if (chunk.length % 32 || this.spectrumFilled + chunk.length > this.spectrum.length) {
            throw new Error('Invalid spectrum');
          }
          this.spectrum.set(chunk, this.spectrumFilled);
          this.spectrumFilled += chunk.length;
        }
        if (step.peaks && step.peaks.length) {
          const count = step.peaks.length / 2;
          if (!Number.isInteger(count) || filled + count > total) { throw new Error('Invalid waveform peaks'); }
          peaks.set(step.peaks, filled * 2);
          filled += count;
          this.peakFilled = filled;
          const next = Math.floor(filled * 100 / total);
          const now = Date.now();
          if (next !== percent && now - lastUpdate >= 180) {
            lastUpdate = now;
            percent = Math.min(99, next);
            this.audioProgress = percent;
            this.status = (withSpectrum ? '生成频谱 ' : '生成波形 ') + percent + '%';
          }
          // The progress meter is cheap. Rebuild the canvas only if new data
          // intersects the viewport, not for the rest of a feature-length film.
          if (!step.done && now - this.wavePaintAt >= 400 && filled * duration >= this.left * total &&
            lastPainted * duration < (this.left + this.span) * total) {
            lastPainted = filled;
            this.wavePaintAt = now;
            this.paint();
          }
        }
        if (step.cancelled) {
          job = 0;
          this.waveJob = 0;
          return;
        }
        if (step.done) {
          // Native released the job on completion. A stream shorter than the claimed
          // duration leaves the tail zeroed; that is still a usable waveform.
          job = 0;
          this.waveJob = 0;
          break;
        }
      }
      if (!filled) { throw new Error('Empty waveform'); }
      if (withSpectrum && !this.spectrumFilled) { throw new Error('Empty spectrum'); }
      this.peaks = peaks;
      this.peakFilled = filled;
      this.status = this.spectrumMode ? '频谱 · 0–8 kHz' : '音频波形';
      this.paint();
      // Do not cache padded zeros as silence beyond the actual audio stream.
      if (cache && key && filled === total) {
        // Fire and forget: a failed cache write (full disk, cleared cache) must not
        // turn a decoded waveform into an error. The epoch check inside write() makes
        // a clear during decode win over this late write.
        cache.write(key, duration, total, peaks, writeEpoch).catch(() => {});
      }
    } catch {
      if (id === this.generation && revision === this.waveRevision) {
        this.status = withSpectrum ? '频谱解码失败 · 请重试' : '无波形 · 仅时间轴';
        this.spectrum = new Uint8Array(0);
        this.spectrumFilled = 0;
        this.spectrumMode = false;
        if (this.spectrumMap) { this.clearSpectrumMap(); }
        this.peaks = new Float32Array(0);
        this.peakFilled = 0;
        this.paint();
      }
    } finally {
      if (job > 0) {
        // Failure or an unexpected exit while the job still exists: request cancel.
        cancelWave(job);
        if (this.waveJob === job) { this.waveJob = 0; }
        await disposeWave(job);
      }
      if (id === this.generation && revision === this.waveRevision) { this.audioProgress = -1; }
      this.waveBusy = false;
      const next = this.pendingWave;
      this.pendingWave = -1;
      if (this.active && next === this.generation) { this.envelope(next); }
    }
  }

  private cacheDirectory(): string {
    if (this.cacheDir) { return this.cacheDir; }
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      if (context && context.cacheDir) { this.cacheDir = context.cacheDir; }
    } catch {
      // No UI context (unit fixture or detached component): waveform still works
      // without a cache, it just decodes again next time.
    }
    return this.cacheDir;
  }

  // At most one seek/play/pause in flight. Newer input replaces outstanding intent.
  private async pump(): Promise<void> {
    const p = this.player;
    if (!p || !this.ready || this.pending || this.seeking || this.switching) { return; }
    // A request queued before preparation did not yet know the real duration.
    if (this.running && this.until >= 0 && this.target >= this.duration) {
      this.onMessage('试听起点已超出媒体时长');
      this.stopPreview();
      return;
    }
    const id = this.generation;
    try {
      if (p.state === 'playing' && (!this.running || this.target >= 0)) {
        this.pending = true;
        await p.pause();
      } else if (this.target >= 0) {
        if (this.rowTimer !== -1) { return; }
        const to = Math.min(this.duration - 1, this.target);
        this.target = -1;
        this.seeking = true;
        p.seek(to, media.SeekMode.SEEK_CLOSEST);
        return;
      } else if (this.running && p.state !== 'playing') {
        this.pending = true;
        await p.play();
      } else {
        return;
      }
      if (id === this.generation) {
        this.pending = false;
        this.pump();
      }
    } catch { this.fail(id); }
  }

  // The timer is only a sampler. Never advance by adding elapsed wall time.
  private sample(p: media.AVPlayer): void {
    if (p !== this.player || this.seeking || this.target >= 0) { return; }
    const at = p.currentTime;
    if (at < 0) { return; }
    if (this.until >= 0 && at >= this.until) {
      if (this.loopFrom >= 0) {
        this.target = this.loopFrom;
      } else {
        this.running = false;
        this.target = this.until;
        this.until = -1;
      }
      this.pump();
    } else if (at !== this.cursorMs) {
      this.locate(at);
    }
  }

  private receive(): void {
    if (this.active) { this.control(this.command); }
  }

  private stopPreview(): void {
    if (this.until < 0) { return; }
    this.running = false;
    this.loopFrom = -1;
    this.until = -1;
    this.target = -1;
    this.pump();
  }

  private rowChanged(): void {
    if (this.active) { this.stopPreview(); this.queuePaint(); }
  }

  private setSpeed(rate: number): void {
    const p = this.player;
    if (!p || !this.ready || this.switching || this.speedTimer >= 0) {
      this.onMessage('请等待播放器就绪');
      return;
    }
    const mode = rate === 0.5 ? media.PlaybackSpeed.SPEED_FORWARD_0_50_X :
      rate === 0.75 ? media.PlaybackSpeed.SPEED_FORWARD_0_75_X : media.PlaybackSpeed.SPEED_FORWARD_1_00_X;
    this.speedTimer = setTimeout(() => {
      this.speedTimer = -1;
      this.onMessage('播放器未确认变速，请检查试听效果');
    }, 2000);
    try { p.setSpeed(mode); } catch {
      clearTimeout(this.speedTimer);
      this.speedTimer = -1;
      this.onMessage('播放器不支持此倍速');
    }
  }

  private step(direction: number): void {
    const anchor = this.frameSeek >= 0 ? this.frameSeek : this.frameAnchor >= 0 ? this.frameAnchor : this.cursorMs;
    if (!this.frameCount || this.frameFallback) {
      this.onMessage('逐帧不可用 · 按 40 ms 步进');
      this.control('seek:' + (anchor + direction * 40));
      return;
    }
    const ms = stepFrame(this.frames, anchor, direction);
    if (ms < 0) { this.onMessage(direction < 0 ? '已到首帧' : '已到末帧'); return; }
    this.control('seekFrame:' + ms);
  }

  private control(input: string): void {
    const args = input.split(':');
    const action = args[0];
    if (action === 'spectrum') { this.toggleSpectrum(); return; }
    if (action === 'silence') {
      this.showQuiet = !this.showQuiet;
      if (this.showQuiet) { this.onMessage('金线提示静音候选（≥300 ms、−42 dB），不会自动切行'); }
      else { this.quiet = undefined; }
      this.paint();
      return;
    }
    if (action === 'speed') { this.setSpeed(this.speed === 1 ? 0.75 : this.speed === 0.75 ? 0.5 : 1); return; }
    if (action === 'padding') {
      this.stopPreview();
      this.before = this.before >= 1000 ? 0 : this.before + 250;
      this.after = this.before;
      return;
    }
    if (action === 'framePrev' || action === 'frameNext') { this.step(action === 'framePrev' ? -1 : 1); return; }
    if (action === 'markIn' || action === 'markOut') {
      const at = this.frameAnchor >= 0 ? this.frameAnchor : this.cursorMs;
      this.mark(at, action === 'markIn', false, true);
      return;
    }
    if (['keyPrev', 'keyNext', 'keyIn', 'keyOut'].includes(action)) { this.keyAction(action); return; }
    if (action === 'row' || action === 'seek' || action === 'seekKey' || action === 'seekFrame' || action === 'stop') {
      const ms = action === 'stop' ? 0 : Math.round(Number(args[1]));
      if (!Number.isFinite(ms)) { return; }
      clearTimeout(this.rowTimer);
      this.rowTimer = -1;
      if (action === 'row' && this.source && !this.failed) {
        // Selection and the editor update immediately. Only the expensive exact
        // video seek waits for the last row in a burst (including bilingual pairs).
        if (this.ready && !this.running && !this.seeking && !this.pending && this.target < 0 &&
          this.cursorMs === ms) { return; }
        this.rowTimer = setTimeout(() => {
          this.rowTimer = -1;
          this.pump();
        }, 85);
      }
      this.running = false;
      this.until = -1;
      this.loopFrom = -1;
      this.target = Math.max(0, ms);
      this.keyAnchor = -1;
      this.keySeek = action === 'seekKey' ? this.target : -1;
      this.frameAnchor = -1;
      this.frameSeek = action === 'seekFrame' ? this.target : -1;
      if (!this.source || this.failed) { this.locate(this.target); }
    } else if (['line', 'play', 'loop', 'previewIn', 'previewOut'].includes(action)) {
      clearTimeout(this.rowTimer);
      this.rowTimer = -1;
      if (action === 'loop' && this.loopFrom >= 0) { this.stopPreview(); return; }
      this.keyAnchor = -1;
      this.keySeek = -1;
      this.frameSeek = -1;
      this.frameAnchor = -1;
      if (!this.source || this.failed) {
        this.locate(Math.max(0, this.startMs));
        this.onMessage(this.failed ? '媒体不可用，请换用本机支持的视频' : '请先载入视频');
        return;
      }
      if (action !== 'play') {
        const range = playbackRange(action, this.startMs, this.endMs, this.duration, this.before, this.after);
        if (!range) { this.onMessage('当前区间不可试听，请检查边界与留白'); return; }
        this.target = range.from;
        this.until = range.to;
        this.loopFrom = action === 'loop' ? range.from : -1;
        this.running = true;
      } else {
        this.until = -1;
        this.loopFrom = -1;
        this.running = !this.running;
        if (this.running && this.duration > 0 && this.cursorMs >= this.duration) { this.target = 0; }
      }
    }
    this.pump();
  }

  private locate(ms: number): void {
    this.cursorMs = ms;
    if (ms < this.left || ms >= this.left + this.span) {
      this.center(ms);
      this.queuePaint();
    }
    this.onPosition(ms);
    this.scheduleFrame();
  }

  private rangeChanged(): void {
    if (!this.active) { return; }
    if (this.loopFrom >= 0) { this.stopPreview(); }
    if (!(this.continuous && this.running) && (this.startMs < this.left || this.startMs >= this.left + this.span)) {
      this.center(this.startMs);
    }
    this.queuePaint();
  }

  // One row change updates laneId, start and end in the same UI turn.
  private queuePaint(): void {
    if (!this.active || this.waveTimer !== -1) { return; }
    this.waveTimer = setTimeout(() => {
      this.waveTimer = -1;
      if (this.active) { this.paint(); }
    }, 0);
  }

  private center(ms: number): void {
    const max = this.duration ? this.duration - this.span : ms;
    this.left = Math.max(0, Math.min(max, ms - this.span / 3));
  }

  private zoom(factor: number): void {
    this.span = Math.min(this.duration || 120000, Math.max(1000, this.span * factor));
    this.center(this.cursorMs);
    this.paint();
  }

  private pictureWidth(): number {
    return Math.min(this.boxW, this.boxH * this.ratio);
  }

  private replace(map: image.PixelMap | null): void {
    const previous = this.captionMap;
    this.captionMap = map;
    if (previous) {
      // Let ArkUI detach the previous Image source before releasing its pixels.
      setTimeout(() => { previous.release().catch(() => {}); }, 96);
    }
  }

  private invalidateFrame(): void {
    this.revision++;
    clearTimeout(this.drawTimer);
    this.drawTimer = -1;
    this.dirty = false;
    this.replace(null);
    this.scheduleFrame();
  }

  private scheduleFrame(): void {
    if (!this.active || !this.script || this.pictureWidth() < 2 || this.revision === this.failedRevision) { return; }
    this.dirty = true;
    if (!this.rendering && this.drawTimer < 0) {
      this.drawTimer = setTimeout(() => this.drawFrame(), this.running ? 50 : 16);
    }
  }

  private async drawFrame(): Promise<void> {
    this.drawTimer = -1;
    this.dirty = false;
    this.rendering = true;
    const version = this.revision;
    const at = this.cursorMs;
    try {
      const px = this.getUIContext().vp2px(this.pictureWidth());
      const w = Math.floor(Math.min(px, 960, 540 * this.ratio));
      const h = Math.floor(w / this.ratio);
      if (w < 2 || h < 2) { return; }
      const rgba = await checkedFrame(this.script, at, w, h);
      if (version !== this.revision || !this.running && this.cursorMs !== at) { return; }
      if (!rgba.length) {
        this.replace(null);
        return;
      }
      const buffer = rgba.byteOffset === 0 && rgba.byteLength === rgba.buffer.byteLength ? rgba.buffer : rgba.slice().buffer;
      this.replace(image.createPixelMapSync(buffer, {
        size: { width: w, height: h },
        srcPixelFormat: image.PixelMapFormat.RGBA_8888,
        alphaType: image.AlphaType.PREMUL
      }));
    } catch {
      if (version === this.revision) {
        this.failedRevision = version;
        this.replace(null);
        this.onMessage('字幕预览失败，请检查 ASS 格式与字体');
      }
    } finally {
      this.rendering = false;
      if (this.dirty) { this.scheduleFrame(); }
    }
  }

  private clearSpectrumMap(): void {
    const old = this.spectrumMap;
    this.spectrumMap = null;
    this.spectrumView = '';
    if (old) { setTimeout(() => { old.release().catch(() => {}); }, 96); }
  }

  private paintSpectrum(w: number, h: number): void {
    const width = Math.max(1, Math.min(1024, Math.ceil(w), Math.ceil(this.span / 40)));
    const view = this.left + ':' + this.span + ':' + width + ':' + Math.min(this.spectrumFilled, Math.ceil((this.left + this.span) / 40) * 32);
    if (view !== this.spectrumView) {
      this.clearSpectrumMap();
      this.spectrumView = view;
      const rgba = spectrumPixels(this.spectrum, this.spectrumFilled, this.left, this.span, width);
      try {
        this.spectrumMap = image.createPixelMapSync(rgba.buffer as ArrayBuffer, {
          size: { width: width, height: 32 },
          srcPixelFormat: image.PixelMapFormat.RGBA_8888,
          alphaType: image.AlphaType.OPAQUE
        });
      } catch {
        this.onMessage('频谱绘制失败，请切回波形');
      }
    }
    if (this.spectrumMap) { this.ctx.drawImage(this.spectrumMap, 0, 20, w, h - 20); }
  }

  private paintKeys(scale: number, h: number): void {
    const c = this.ctx;
    c.fillStyle = '#C097FF';
    let i = firstKey(this.keys, this.left);
    while (i < this.keys.length && this.keys[i] < this.left + this.span) {
      const ms = this.keys[i];
      const x = (ms - this.left) * scale;
      c.fillRect(x - 1, 15, 3, 5);
      c.fillRect(x, 20, 1, h - 20);
      // At most one guide per four vp even on all-intra video.
      i = firstKey(this.keys, ms + 4 / scale);
    }
  }

  private paint(): void {
    if (this.waveTimer !== -1) { clearTimeout(this.waveTimer); this.waveTimer = -1; }
    const c = this.ctx;
    const w = this.waveW;
    const height = this.waveH;
    if (!this.active || w < 2 || height < 24) { return; }
    // Reserve TimingLane.strip() for neighboring rows, including in spectrum mode.
    const strip = height >= 90 ? 22 : height >= 58 ? 14 : 0;
    const h = this.laneId >= 0 && this.editable ? height - strip : height;
    const scale = w / this.span;
    const a = (this.startMs - this.left) * scale;
    const b = (this.endMs - this.left) * scale;
    const mid = (h + 20) / 2;
    c.fillStyle = '#0A101A';
    c.fillRect(0, 0, w, height);
    c.fillStyle = '#18313A';
    c.fillRect(Math.max(0, a), 20, Math.max(0, Math.min(b, w) - Math.max(0, a)), h - 20);
    c.fillStyle = '#1A2636';
    c.fillRect(0, 0, w, 20);
    c.font = '11vp sans-serif';
    let step = 100;
    while (step * scale < 76) { step *= 2; }
    for (let t = Math.ceil(this.left / step) * step; t < this.left + this.span; t += step) {
      const x = (t - this.left) * scale;
      c.fillStyle = DIM;
      c.fillText(stamp(t), x + 4, 14);
      c.fillStyle = '#2B394A';
      c.fillRect(x, 16, 1, h - 16);
    }
    c.fillStyle = '#435568';
    c.fillRect(0, mid, w, 1);
    const n = this.peaks.length / 2;
    if (this.spectrumMode && this.spectrumFilled > 0) {
      this.paintSpectrum(w, h);
      c.fillStyle = 'rgba(68,213,189,0.18)';
      c.fillRect(Math.max(0, a), 20, Math.max(0, Math.min(b, w) - Math.max(0, a)), h - 20);
      c.fillStyle = '#FFFFFF';
      c.fillText('8 kHz', 3, 33);
      if (h >= 84) { c.fillText('4 kHz', 3, mid); }
      if (h >= 56) { c.fillText('0 Hz', 3, h - 4); }
    } else if (n && this.duration > 0) {
      const count = Math.min(Math.ceil(w), 1600);
      const stepX = w / count;
      const visible = n * this.span / this.duration;
      // A zoomed-out movie should not scan millions of samples on every playback tick.
      const stride = visible > count * 64 ? 64 : 1;
      if (stride > 1 && this.overviewFilled !== this.peakFilled) {
        this.overview = waveOverview(this.peaks);
        this.overviewFilled = this.peakFilled;
      }
      const source = stride > 1 ? this.overview : this.peaks;
      const available = this.peakFilled > 0 ? Math.ceil(this.peakFilled / stride) : source.length / 2;
      const bins = visible / stride / count;
      const base = n * this.left / this.duration / stride;
      for (let i = 0; i < count; i++) {
        let low = 0;
        let high = 0;
        const last = Math.min(available, Math.ceil(base + (i + 1) * bins));
        for (let j = Math.floor(base + i * bins); j < last; j++) {
          low = Math.min(low, source[2 * j]);
          high = Math.max(high, source[2 * j + 1]);
        }
        const x = i * stepX;
        c.fillStyle = x >= a && x <= b ? MINT : '#699ABE';
        const amplitude = (h - 24) * 0.48;
        c.fillRect(x, mid - high * amplitude, stepX, Math.max(1, (high - low) * amplitude));
      }
    }
    if (this.showQuiet && this.peakFilled > 0) {
      if (!this.quiet) { this.quiet = new SilenceIndex(); }
      const spans = this.quiet.visible(this.peaks, this.peakFilled, this.duration, this.left, this.span);
      c.fillStyle = '#F6D582';
      for (let i = 0; i + 1 < spans.length; i += 2) {
        c.fillRect((spans[i] - this.left) * scale, mid + 3, (spans[i + 1] - spans[i]) * scale, 2);
      }
    }
    if (this.keyCount) { this.paintKeys(scale, h); }
    c.fillStyle = MINT;
    c.fillRect(a, 20, 2, h - 20);
    c.fillRect(a, 20, 7, 6);
    c.fillStyle = '#FFA77C';
    c.fillRect(b - 2, 20, 2, h - 20);
    c.fillRect(b - 7, 20, 7, 6);
  }

  private mark(ms: number, start: boolean, key: boolean = false, atCursor: boolean = false): void {
    if (this.editable === false || this.laneMulti) { this.onMessage('请先选择单行再打点'); return; }
    const at = Math.max(0, Math.round(ms / 10) * 10);
    if (atCursor && !start && this.continuous && at <= this.startMs) {
      this.onMessage('出点必须晚于当前入点，请重新标记');
      return;
    }
    if (start) {
      this.onMark(at, Math.max(this.endMs, at + 10));
    } else {
      this.onMark(Math.max(0, Math.min(this.startMs, at - 10)), Math.max(10, at), atCursor);
    }
    // Cursor marks never seek: ASS rounding must not move a paused PTS or
    // interrupt continuous playback. Mouse and keyframe picks still relocate.
    if (atCursor) { return; }
    this.control(key ? 'seekKey:' + ms : 'seek:' + at);
  }

  @Prop vertical: boolean = false;
  @Prop videoFraction: number = 0.38;
  @Prop @Watch('invalidateFrame') fontRevision: number = 0;
  onSplit: (fraction: number, done: boolean) => void = () => {};
  @State private extent: number = 0;
  @State private waveWidth: number = 0;
  @State private splitting: boolean = false;
  @State private overGrip: boolean = false;
  private dragOrigin: number = 0;

  private pictureExtent(): number {
    return clampVideo(this.extent, this.videoFraction, this.vertical);
  }

  private resizePicture(delta: number, done: boolean): void {
    const usable = this.extent - GRIP;
    if (usable <= 0) { return; }
    const value = clampVideo(this.extent, (this.dragOrigin + delta) / usable, this.vertical);
    if (value > 0) { this.onSplit(value / usable, done); }
  }

  @Builder
  private divider() {
    Stack() {
      Column().width(this.vertical ? 58 : 4).height(this.vertical ? 4 : 58).borderRadius(2)
        .backgroundColor(this.splitting || this.overGrip ? MINT : '#657B91')
    }
    .id('splitVideo').accessibilityText('拖动调整视频和波形')
    .width(this.vertical ? '100%' : GRIP).height(this.vertical ? GRIP : '100%').flexShrink(0)
    .backgroundColor(this.splitting ? '#244752' : '#172334')
    .onHover((over: boolean) => {
      this.overGrip = over; gripCursor(this.getUIContext(), over, this.vertical);
    })
    .onDisAppear(() => { if (this.overGrip) { this.overGrip = false; gripCursor(this.getUIContext(), false, this.vertical); } })
    .gesture(PanGesture({ direction: this.vertical ? PanDirection.Vertical : PanDirection.Horizontal, distance: 1 })
      .onActionStart(() => { this.dragOrigin = this.pictureExtent(); this.splitting = true; })
      .onActionUpdate((e: GestureEvent) => this.resizePicture(this.vertical ? e.offsetY : e.offsetX, false))
      .onActionEnd((e: GestureEvent) => {
        this.splitting = false; this.resizePicture(this.vertical ? e.offsetY : e.offsetX, true);
      })
      .onActionCancel(() => { this.splitting = false; this.resizePicture(0, true); }))
  }

  private keyboard(e: KeyEvent): boolean {
    if (e.type !== KeyType.Down) { return false; }
    if (e.metaKey || (e.getModifierKeyState && (e.getModifierKeyState(['Ctrl']) ||
      e.getModifierKeyState(['Alt']) || e.getModifierKeyState(['Shift'])))) { return false; }
    switch (e.keyCode) {
      case KeyCode.KEYCODE_R:
      case KeyCode.KEYCODE_S:
      case KeyCode.KEYCODE_SPACE: this.control('line'); break;
      case KeyCode.KEYCODE_G:
      case KeyCode.KEYCODE_ENTER: if (this.editable && !this.laneMulti) { this.onCommit(); } break;
      case KeyCode.KEYCODE_DPAD_LEFT: this.control('seek:' + (this.cursorMs - 40)); break;
      case KeyCode.KEYCODE_DPAD_RIGHT: this.control('seek:' + (this.cursorMs + 40)); break;
      case KeyCode.KEYCODE_I: this.control('markIn'); break;
      case KeyCode.KEYCODE_O: this.control('markOut'); break;
      default: return false;
    }
    return true;
  }

  @Builder
  private deckButton(label: string, action: () => void, accent: boolean = false) {
    // Builder arguments are passed by value. Read transport state here so live labels track it.
    Button(label === '播放' && this.running ? '暂停' :
      label === 'AB 循环' && this.loopFrom >= 0 ? '停循环' :
      label === '前一帧' && (!this.frameCount || this.frameFallback) ? '−40 ms' :
      label === '后一帧' && (!this.frameCount || this.frameFallback) ? '+40 ms' : label, { type: ButtonType.Normal })
      .fontSize(12).fontColor(this.buttonActive(label, accent) ? Color.Black : Color.White)
      .backgroundColor(this.buttonActive(label, accent) ? MINT : '#253344').borderRadius(5)
      .height(30).constraintSize({ minWidth: 34 })
      .padding({ left: 8, right: 8 }).onClick(action)
  }

  private buttonActive(label: string, primary: boolean): boolean {
    return primary || (label === 'AB 循环' && this.loopFrom >= 0) || (label === '静音提示' && this.showQuiet);
  }

  private trackLabel(): string {
    const i = this.tracks.findIndex((a: AudioChoice) => a.id === this.audioId);
    return this.switching ? '切换中' : i < 0 ? '音轨 ▾' : '音轨' + (i + 1) + ' ▾';
  }

  private trackMenu(): MenuElement[] {
    const items: MenuElement[] = [];
    for (const a of this.tracks) {
      const track = a.id;
      items.push({ value: (track === this.audioId ? '✓ ' : '') + a.label,
        enabled: !this.switching && track !== this.audioId, action: () => { this.switchAudio(track); } });
    }
    if (!items.length) { items.push({ value: '暂无可用音轨', enabled: false, action: () => {} }); }
    return items;
  }

  private keyMenu(): MenuElement[] {
    const ready = this.keyCount > 0;
    const items: MenuElement[] = [
      { value: this.keyStatus, enabled: false, action: () => {} },
      { value: '上一个关键帧', enabled: ready, action: () => this.keyAction('keyPrev') },
      { value: '下一个关键帧', enabled: ready, action: () => this.keyAction('keyNext') },
      { value: '最近关键帧设为起点', enabled: ready, action: () => this.keyAction('keyIn') },
      { value: '最近关键帧设为终点', enabled: ready, action: () => this.keyAction('keyOut') }
    ];
    return items;
  }

  private paddingMenu(before: boolean): MenuElement[] {
    const items: MenuElement[] = [];
    for (const ms of [0, 100, 250, 500, 750, 1000, 1500, 2000]) {
      items.push({ value: ((before ? this.before : this.after) === ms ? '✓ ' : '') + (before ? '前留白 ' : '后留白 ') + ms + ' ms',
        action: () => {
          this.stopPreview();
          if (before) { this.before = ms; } else { this.after = ms; }
        } });
    }
    items.push({ value: '均为 0 时，边界前后各听 400 ms', enabled: false, action: () => {} });
    return items;
  }

  private speedMenu(): MenuElement[] {
    const items: MenuElement[] = [];
    for (const rate of [0.5, 0.75, 1]) {
      items.push({ value: (rate === this.speed ? '✓ ' : '') + rate + '×', action: () => this.setSpeed(rate) });
    }
    return items;
  }

  private frameLabel(): string {
    if (!this.frameCount) { return '40 ms 步进'; }
    const index = frameAt(this.frames, this.frameAnchor >= 0 ? this.frameAnchor : this.cursorMs);
    const numberText = index >= 0 ? '帧 ' + (index + 1) : '首帧前';
    return numberText + (this.frameFallback ? ' · 40 ms 步进' : ' · PTS 实验');
  }

  private frameMenu(): MenuElement[] {
    const items: MenuElement[] = [
      { value: this.videoInfo || '暂无视频信息', enabled: false, action: () => {} },
      { value: this.frameLabel() + ' · ' + this.cursorMs + ' ms', enabled: false, action: () => {} },
      { value: '← → 固定步进 40 ms · ASS 保存到厘秒', enabled: false, action: () => {} },
      { value: (this.showQuiet ? '✓ ' : '') + '金线提示静音候选（不切行）', action: () => this.control('silence') }
    ];
    return items;
  }

  @Builder
  private transport() {
    Scroll() {
      Row({ space: 5 }) {
        this.deckButton('播放', () => this.control('play'), true)
        this.deckButton('试听', () => this.control('line'))
        this.deckButton('AB 循环', () => this.control('loop'))
        if (this.laneId >= 0 && this.editable && !this.laneMulti) {
          this.deckButton('标入', () => this.control('markIn'))
          this.deckButton('标出', () => this.control('markOut'))
          this.deckButton('确认下一句', () => this.onCommit())
        }
        this.deckButton('停止', () => this.control('stop'))
        this.deckButton('−', () => this.zoom(2))
        this.deckButton('+', () => this.zoom(0.5))
        this.deckButton('听入点', () => this.control('previewIn'))
        this.deckButton('听出点', () => this.control('previewOut'))
        Text('前 ' + this.before + ' ms ▾').fontSize(12).fontColor(MINT).height(30).bindMenu(this.paddingMenu(true))
        Text('后 ' + this.after + ' ms ▾').fontSize(12).fontColor(MINT).height(30).bindMenu(this.paddingMenu(false))
        Text(this.speed + '× ▾').fontSize(12).fontColor(MINT).height(30).bindMenu(this.speedMenu())
        this.deckButton('前一帧', () => this.step(-1))
        this.deckButton('后一帧', () => this.step(1))
        this.deckButton('静音提示', () => this.control('silence'))
      }
    }
    .width('100%').height(32).scrollable(ScrollDirection.Horizontal).align(Alignment.Start).scrollBar(BarState.Auto)
  }

  build() {
    Flex({ direction: this.vertical ? FlexDirection.Column : FlexDirection.Row }) {
      Stack() {
        XComponent({ type: XComponentType.SURFACE, controller: this.surface })
          .width(this.pictureWidth() > 0 ? this.pictureWidth() : '100%')
          .height(this.pictureWidth() > 0 ? this.pictureWidth() / this.ratio : '100%')
          .onLoad(() => {
            this.loaded = true;
            if (this.active && this.source) { this.open(this.generation); }
          })
          .onDestroy(() => {
            this.loaded = false;
            this.disconnect();
          })
        if (!this.source || this.failed) {
          Rect().width('100%').height('100%').fill('#060A11')
        }
        if (this.captionMap !== null) {
          Image(this.captionMap).width(this.pictureWidth()).height(this.pictureWidth() / this.ratio)
            .objectFit(ImageFit.Fill).hitTestBehavior(HitTestMode.None)
        }
      }
      .width(this.vertical ? '100%' : this.pictureExtent()).height(this.vertical ? this.pictureExtent() : '100%')
      .flexShrink(0).backgroundColor(Color.Black).clip(true)
      .onAreaChange((_, area) => {
        this.boxW = Number(area.width);
        this.boxH = Number(area.height);
        this.invalidateFrame();
      })

      this.divider()
      Column({ space: 3 }) {
        Row({ space: 6 }) {
          Scroll() {
            Row({ space: 9 }) {
              Text(this.trackLabel()).id('mediaAudioTrack').fontSize(12).fontColor(MINT).height(24)
                .bindMenu(this.trackMenu()).accessibilityText('选择音轨')
              Text(this.spectrumMode ? '波形' : '频谱').id('mediaSpectrum').fontSize(12).fontColor(MINT).height(24)
                .onClick(() => this.toggleSpectrum()).accessibilityText(this.spectrumMode ? '显示音频波形' : '显示音频频谱')
              Text('关键帧 ▾').id('mediaKeyframes').fontSize(12).fontColor('#C097FF').height(24)
                .bindMenu(this.keyMenu()).accessibilityText('关键帧定位与打轴')
              Text(this.frameLabel() + ' ▾').id('mediaFrameInfo').fontSize(12).fontColor(DIM).height(24)
                .bindMenu(this.frameMenu()).accessibilityText('帧号、帧率、分辨率、编码及静音提示')
              Text(this.videoInfo).fontSize(11).fontColor(DIM)
            }
          }
          .layoutWeight(1).height(24).scrollable(ScrollDirection.Horizontal).align(Alignment.Start).scrollBar(BarState.Off)
          Text(stamp(this.cursorMs)).fontSize(this.waveWidth < 385 ? 12 : 15).fontColor(Color.White).fontWeight(FontWeight.Medium)
          if (this.waveWidth >= 440) {
            Text('/ ' + stamp(this.duration)).fontSize(12).fontColor(DIM)
          }
        }
        .width('100%').height(24)

        Stack() {
          Canvas(this.ctx)
            .width('100%').height('100%').focusable(this.laneId < 0 || !this.editable).focusOnTouch(true)
            .hitTestBehavior(this.laneId >= 0 && this.editable ? HitTestMode.None : HitTestMode.Default)
            .onReady(() => {
              this.waveW = this.ctx.width;
              this.waveH = this.ctx.height;
              this.paint();
            })
            .onAreaChange((_, area) => {
              this.waveW = Number(area.width);
              this.waveH = Number(area.height);
              this.paint();
            })
            .onTouch((e: TouchEvent) => {
              if (e.source !== SourceType.TouchScreen || e.type !== TouchType.Up || !this.waveW ||
                !e.changedTouches.length) { return; }
              const fraction = Math.max(0, Math.min(1, e.changedTouches[0].x / this.waveW));
              this.control('seek:' + (this.left + this.span * fraction));
            })
            .onMouse((e: MouseEvent) => {
              if (e.action !== MouseAction.Press || !this.waveW) { return; }
              const ms = this.left + this.span * e.x / this.waveW;
              if (e.y <= 20 || e.button === MouseButton.Middle) {
                this.control('seek:' + ms);
              } else if (e.button === MouseButton.Left || e.button === MouseButton.Right) {
                this.mark(ms, e.button === MouseButton.Left);
              }
            })
            .onFocus(() => this.onFocusWave())
            .onKeyEvent((e: KeyEvent) => this.keyboard(e))
          // Moving the playhead must not redraw every peak or rescan silence at 30 Hz.
          if (this.cursorMs >= this.left && this.cursorMs < this.left + this.span) {
            Rect().width(1.5).height('100%').fill(Color.White)
              .position({ x: `${100 * (this.cursorMs - this.left) / this.span}%`, y: 0 })
              .hitTestBehavior(HitTestMode.None)
          }
          if (this.laneId >= 0 && this.editable) {
            TimingLane({
              laneRows: this.laneRows, laneId: this.laneId, laneMulti: this.laneMulti,
              onDragMark: (start: number, end: number, move: boolean) => this.onDragMark(start, end, move, this.duration),
              onLaneSelect: this.onLaneSelect,
              startMs: this.startMs, endMs: this.endMs, left: this.left, span: this.span,
              duration: this.duration, cursorMs: this.cursorMs, getKeys: (): Int32Array => this.keys,
              onSeek: (ms: number) => this.control('seek:' + ms),
              onMouseMark: (ms: number, start: boolean) => this.mark(ms, start),
              onFocusWave: this.onFocusWave, onWaveKey: (e: KeyEvent): boolean => this.keyboard(e)
            }).width('100%').height('100%')
          }
        }.width('100%').layoutWeight(1)

        this.transport()
        Row({ space: 6 }) {
          if (this.waveWidth >= 460 || (!this.opening && this.audioProgress < 0 && this.videoProgress < 0)) {
            Text('I ' + stamp(this.startMs)).fontSize(11).fontColor(MINT).maxLines(1)
            Text('O ' + stamp(this.endMs)).fontSize(11).fontColor('#FFA77C').maxLines(1)
          }
          if (this.opening || this.audioProgress >= 0 || this.videoProgress >= 0) {
            if (this.opening) {
              LoadingProgress().width(13).height(13).color(MINT)
              Text('读取媒体信息…').fontSize(11).fontColor(DIM).maxLines(1)
            } else {
              if (this.audioProgress >= 0) {
                Text((this.spectrumMode ? '频谱 ' : '波形 ') + this.audioProgress + '%')
                  .id('audioAnalysisLabel').fontSize(11).fontColor(MINT).maxLines(1)
                Progress({ value: this.audioProgress, total: 100, type: ProgressType.Linear })
                  .id('audioAnalysisBar').layoutWeight(1).color(MINT).backgroundColor('#334655').style({ strokeWidth: 4 })
              }
              if (this.videoProgress >= 0) {
                Text('帧索引 ' + this.videoProgress + '%').id('videoAnalysisLabel').fontSize(11).fontColor('#C097FF').maxLines(1)
                Progress({ value: this.videoProgress, total: 100, type: ProgressType.Linear })
                  .id('videoAnalysisBar').layoutWeight(1).color('#C097FF').backgroundColor('#334655').style({ strokeWidth: 4 })
              }
            }
          } else {
            Text(this.loopFrom >= 0 ? 'AB 循环 · ' + this.speed + '×' : this.status)
              .fontSize(11).fontColor(this.loopFrom >= 0 ? MINT : DIM).maxLines(1).layoutWeight(1)
          }
        }
        .width('100%').height(15)
      }
      .width(this.vertical ? '100%' : Math.max(1, this.extent - GRIP - this.pictureExtent()))
      .height(this.vertical ? Math.max(1, this.extent - GRIP - this.pictureExtent()) : '100%').padding({ top: 4, bottom: 4, left: 8, right: 8 })
      .onAreaChange((_, area) => { this.waveWidth = Number(area.width); })
    }
    .width('100%').height('100%').backgroundColor('#101722')
    .onAreaChange((_, area) => { this.extent = Number(this.vertical ? area.height : area.width); })
  }
}
