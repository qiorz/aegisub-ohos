/**
 * Aegisub on OHOS -- optional launch parameters for scripted verification.
 *
 * Why this exists
 * ---------------
 * The phase-1 features (multi-select, the find/replace panel, the style editor,
 * the timing tools) are only exercised by tapping the UI.  There is no input
 * injection available on the emulator from the command line, so "the build
 * succeeded" would have been the only evidence that the panels work -- and a
 * panel that throws on its first render still builds fine.
 *
 * Instead the ability accepts parameters through `aa start --ps`, records them
 * here, and the page applies them once on first appearance.  That makes the UI
 * drivable from a shell:
 *
 *   hdc shell aa start -a EntryAbility -b org.aegisub.ohos \
 *       --ps panel styles --ps script /data/local/tmp/sample.ass
 *
 * Everything is inert when the parameters are absent, so a normal launch (from
 * the launcher) behaves exactly as before.
 */
export class DebugLaunch {
  /// Panel to open on first appearance: "find", "styles", "timing" or "".
  private static panelRequest: string = '';
  /// Script to load before the first render, or "".
  private static scriptRequest: string = '';
  /// Indices to preselect, so the selection bar and its actions can be seen.
  private static selectRequest: number[] = [];
  /// A find/replace request to run immediately, as "needle|replacement".
  private static findRequest: string = '';
  /// An audio file to open and play immediately, so the transport can be verified
  /// without a tap.  Playback itself needs no input injection, but starting it does.
  private static audioRequest: string = '';
  /// Write a script carrying an `Audio File` property and open it, so the script-driven
  /// audio path can be verified without a writable sandbox.
  private static selftestAudioScriptRequest: boolean = false;
  /// Interrogate the bundled sample video as a container, independently of the panel.
  private static containerProbeRequest: boolean = false;
  /// Open the sample as a video provider, decode frames and check their pixels.
  private static videoProviderProbeRequest: boolean = false;
  /// Open the sample video and exercise the position controller through the UI path.
  private static videoPositionRequestFlag: boolean = false;
  /// Run the font-access probe, which answers how fonts can reach the text stack.
  private static fontAccessRequestFlag: boolean = false;
  /// Render a subtitle line with libass and push it to the waveform view's GL layer.
  ///
  /// This is the only way to see the whole text chain *inside the application*: every other check
  /// runs in a shell program, and the display path (renderer -> flattened layer -> GL texture) only
  /// exists in the app process.
  private static libassRequestFlag: boolean = false;
  /// Diagnostic variant of the subtitle fragment stage: 0 normal, 1 rectangle, 2 texture coordinates.
  ///
  /// Passed as --ps subtitledraw 2 and applied **before** the GL context is built, because the
  /// program is chosen when the context is created.  A launch parameter rather than an environment
  /// variable or a file: the shell's environment does not reach the application, and
  /// /data/local/tmp is outside its sandbox -- both were tried and both failed.
  private static subtitleVariantRequest: number = 0;
  /// Run the standalone GL texture test at startup, before any GL context of ours exists.
  private static glProbeRequestFlag: boolean = false;
  /// Whether to exercise settings and localisation.
  static get settingsProbe(): boolean {
    return DebugLaunch.settingsProbeRequest;
  }

  /// Whether opening a video also takes its audio.  Off: it crashes -- see `Index.loadAudioBesideVideo`.
  static get videoAudioFromVideo(): boolean {
    return DebugLaunch.videoAudioFromVideoFlag;
  }

  /// The three isolation switches for `closeAudio`.  See the note on the fields.
  static get closeSkipPlayer(): boolean {
    return DebugLaunch.closeSkipPlayerFlag;
  }

  static get closeSkipDetach(): boolean {
    return DebugLaunch.closeSkipDetachFlag;
  }

  static get closeSkipHandle(): boolean {
    return DebugLaunch.closeSkipHandleFlag;
  }

  /// Whether the manual audio-import buttons are shown, hidden by default.
  static get audioImport(): boolean {
    return DebugLaunch.audioImportFlag;
  }

  /// Whether loading audio points the wave view at it.
  static get attachWaveAudio(): boolean {
    return DebugLaunch.attachWaveAudioFlag;
  }

  /// Whether to start the embedded player as soon as a video with a path is open.
  static get autoPlay(): boolean {
    return DebugLaunch.consumed ? false : DebugLaunch.autoPlayFlag;
  }

  /// Whether to open a video at frame 0 rather than at the stored position.
  static get videoStartAtZero(): boolean {
    return DebugLaunch.videoStartAtZeroFlag;
  }

  /// The second the player should seek to once it is ready, or 0 for none.
  static get playAt(): number {
    return DebugLaunch.playAtSeconds;
  }

  /// Whether to draw the ArkUI overlay probe over the embedded player.
  static get playerOverlayProbe(): boolean {
    return DebugLaunch.playerOverlayProbeFlag;
  }

  /// Whether to run the seek-unit probe.  Named distinctly from the older `seekProbe` above, which drives
  /// the subtitle preview through a seek and has nothing to do with the player's seek unit.
  static get playerSeekProbe(): boolean {
    return DebugLaunch.consumed ? false : DebugLaunch.seekUnitProbeFlag;
  }

  /// Whether `videoprobe` skips the video open entirely.
  static get videoProbeSkipVideo(): boolean {
    return DebugLaunch.videoProbeSkipVideoFlag;
  }

  /// Whether to open the bundled sample at startup.
  static get autoloadSample(): boolean {
    return DebugLaunch.autoloadSampleFlag;
  }

  /// A video to open at startup, or "" to skip.
  static get autoloadVideo(): string {
    return DebugLaunch.autoloadVideoName;
  }

  /// Whether `videoprobe` should release what it opened.
  static get videoProbeRelease(): boolean {
    return DebugLaunch.videoProbeReleaseFlag;
  }

  /// Whether `videoprobe` should also load the audio.
  static get videoProbeAudio(): boolean {
    return DebugLaunch.videoProbeAudioFlag;
  }

  /// A file inside the sandbox to try opening as a video, or "" to skip.
  ///
  /// The picker needs a touch, so this is how the "picked but will not open" path is exercised from a
  /// shell: point it at a file the picker already copied into the cache.
  static get videoProbeFile(): string {
    return DebugLaunch.videoProbeFileName;
  }

  /// Whether to show the single-control editor so it can be checked on a device.
  ///
  /// Exists because a component that nothing instantiates proves nothing: the ArkTS build can drop it, and
  /// "it compiled" would then be the only claim available.  This flag puts it on screen, so a screenshot
  /// shows whether the colours are actually there.
  static get editProbe(): boolean {
    return DebugLaunch.editProbeRequest;
  }

  /// A language to force at startup, or "" to use the stored preference.
  ///
  /// Exists so the startup branch that applies a language can be exercised from a shell.  The
  /// configuration file lives in the application's private sandbox, which `hdc` cannot write, so the only
  /// value the stored preference could otherwise ever hold is the one it already had -- and a branch that
  /// has only run on its own default is not evidence.  `--ps lang zh` proves that a Chinese preference
  /// resolves Chinese resources before the first page is built.
  static get language(): string {
    return DebugLaunch.languageRequest;
  }

  /// Whether to measure the list and undo costs at scale.
  static get scaleProbe(): boolean {
    return DebugLaunch.scaleProbeRequest;
  }

  /// Whether to drive the subtitle preview through a seek.
  static get seekProbe(): boolean {
    return DebugLaunch.seekProbeRequest;
  }

  /// Whether to write and open the built-in script fixture.
  static get scriptFixture(): boolean {
    return DebugLaunch.scriptFixtureRequest;
  }

  /// Whether to draw the subtitle as geometry rather than as a sampled texture.
  static get subtitleGeometry(): boolean {
    return DebugLaunch.subtitleGeometryFlag;
  }

  /// Which frame the in-context GL probe runs on; -1 means never.
  private static probeFrameRequest: number = -1;
  /// Draw the subtitle as geometry rather than as a sampled texture.
  private static subtitleGeometryFlag: boolean = false;
  /// Write the built-in script fixture into the sandbox and open it.
  private static scriptFixtureRequest: boolean = false;
  /// Drive a seek through the subtitle preview, the way a tap on the waveform does.
  private static seekProbeRequest: boolean = false;
  /// Measure refresh() and the undo snapshot at increasing script sizes.
  private static scaleProbeRequest: boolean = false;
  /// Exercise the settings page and the language switch, and report what resolved.
  private static settingsProbeRequest: boolean = false;
  /// Whether to exercise the [Script Info] editor through the core.
  static get scriptInfoProbe(): boolean {
    return DebugLaunch.scriptInfoProbeRequest;
  }

  /// A language forced by a launch parameter, or empty.
  private static languageRequest: string = '';
  /// Whether to exercise the [Script Info] editor.
  private static scriptInfoProbeRequest: boolean = false;
  /// Whether to show the single-control editor.
  private static editProbeRequest: boolean = false;
  /// A file inside the sandbox to try opening as a video.
  private static videoProbeFileName: string = '';
  /// Whether `videoprobe` also loads the audio, so the two halves can be tested apart.
  private static videoProbeAudioFlag: boolean = true;
  /// Whether `videoprobe` releases what it opened.
  private static videoProbeReleaseFlag: boolean = true;
  /// A video path to open at startup.
  private static autoloadVideoName: string = '';
  /// Whether to open the bundled sample at startup instead of a path.
  private static autoloadSampleFlag: boolean = false;
  /// Whether opening a video also takes the audio out of it.
  ///
  /// **On, and the crash that kept it off is fixed.**  The fault was the decode cap, not the teardown --
  /// and five rounds went into the teardown because its name matched the thing that had just been loaded.
  ///
  /// What the step markers finally showed: `closeVideoSample` ran to completion, **every** step of
  /// `closeAudio` ran to completion, the descriptor close succeeded, and the probe function returned --
  /// and the process still died about twenty seconds later.  Meanwhile `--ps norelease`, which only skips
  /// the free, survived.  Both test files hit `kMaxDecodedBytes` exactly, so **the cap decided how much the
  /// audio path asked for**; lowering it from 1 GiB to 256 MiB removed the crash on the handset.
  ///
  /// Mechanism, stated as what was measured rather than as a theory: the provider advertises
  /// `num_samples` from the buffer it holds, so a **truncated** decode makes that number describe more
  /// audio than the buffer contains, and a reader that trusts it reaches past the end.  A smaller cap does
  /// not fix that arithmetic -- it puts the truncation beyond where any reader goes.  That is a bound, not
  /// a proof, which is why this says "removed the crash" and not "fixed the bug".
  ///
  /// Kept as a switch rather than deleted because the failure mode is worth being able to reproduce:
  /// `--ps novideoaudio 1` restores the old behaviour for one run.
  private static videoAudioFromVideoFlag: boolean = true;
  /// Skip individual steps of `closeAudio`, to find which one crashes.  Each is the full path minus one
  /// operation, which is the comparison that localises a fault; adding flags to a partial path is not.
  private static closeSkipPlayerFlag: boolean = false;
  private static closeSkipDetachFlag: boolean = false;
  private static closeSkipHandleFlag: boolean = false;
  /// Whether the manual audio-import buttons are shown.
  private static audioImportFlag: boolean = false;
  /// Whether `videoprobe` skips the video open, so the audio path can be tested alone.
  private static videoProbeSkipVideoFlag: boolean = false;
  /// Whether loading audio also points the wave view at it.  Off only for one experiment.
  private static attachWaveAudioFlag: boolean = true;
  /// Start the embedded player as soon as a video with a path is open.
  ///
  /// A switch rather than a change to the default: opening a file should show its first frame, not begin
  /// playing.  It exists because starting playback otherwise needs a tap on the Play button -- the same
  /// reason `--ps videopos` exists, since a feature that needs a touch cannot be verified by a machine.
  private static autoPlayFlag: boolean = false;
  /// Start the player and seek to this many seconds, so a screenshot lands on a named line.  Zero means off.
  private static playAtSeconds: number = 0;
  /// Open a video at frame 0 instead of the position stored in the script.
  ///
  /// A stored position costs a full decode pass to reach (19.5 s measured for frame 18730 of a 94 MB file),
  /// so this separates "the player is slow" from "resuming is slow".
  private static videoStartAtZeroFlag: boolean = false;
  /// Draw a loud ArkUI bar over the embedded player, to test whether ArkUI can paint above it.
  ///
  /// The subtitle is invisible during playback because `Video` paints over the native surface.  Whether any
  /// ArkUI content can paint **above** the player decides the fix, and the two candidate fixes differ by
  /// days of work -- so the question is answered by a screenshot rather than by reasoning about layers.
  private static playerOverlayProbeFlag: boolean = false;
  /// Run the seek-unit probe: decide by experiment whether `setCurrentTime` takes milliseconds or seconds.
  ///
  /// Guessing either way gives a wrong picture and no error, which is how "dragging the progress bar jumps
  /// to the end" happened.  See `Index.runSeekUnitProbe`.
  private static seekUnitProbeFlag: boolean = false;

  private static consumed: boolean = false;

  /**
   * Record anything the ability was launched with.
   *
   * Want.parameters is an untyped map, so every value is checked before use: a
   * malformed parameter must not break a launch.
   */
  static consume(want: object): void {
    const params = (want as Record<string, Object>)['parameters'] as Record<string, Object> | undefined;
    if (params === undefined) {
      return;
    }

    const text = (key: string): string => {
      const value = params[key];
      return typeof value === 'string' ? value as string : '';
    };

    const panel = text('panel');
    if (panel.length > 0) {
      DebugLaunch.panelRequest = panel;
    }
    const script = text('script');
    if (script.length > 0) {
      DebugLaunch.scriptRequest = script;
    }
    const find = text('find');
    if (find.length > 0) {
      DebugLaunch.findRequest = find;
    }
    const audio = text('audio');
    if (audio.length > 0) {
      DebugLaunch.audioRequest = audio;
    }
    if (text('fontaccess').length > 0) {
      DebugLaunch.fontAccessRequestFlag = true;
    }
    if (text('libass').length > 0) {
      DebugLaunch.libassRequestFlag = true;
    }
    if (text('glprobe').length > 0) {
      DebugLaunch.glProbeRequestFlag = true;
    }
    if (text('settingsprobe').length > 0) {
      DebugLaunch.settingsProbeRequest = true;
    }
    if (text('videoaudio').length > 0) {
      DebugLaunch.videoAudioFromVideoFlag = true;
    }
    if (text('audioimport').length > 0) {
      DebugLaunch.audioImportFlag = true;
    }
    if (text('nowave').length > 0) {
      DebugLaunch.attachWaveAudioFlag = false;
    }
    if (text('samplevideo').length > 0) {
      DebugLaunch.autoloadSampleFlag = true;
    }
    const autoload = text('video');
    if (autoload.length > 0) {
      DebugLaunch.autoloadVideoName = autoload;
    }
    if (text('closeskipplayer').length > 0) {
      DebugLaunch.closeSkipPlayerFlag = true;
    }
    if (text('closeskipdetach').length > 0) {
      DebugLaunch.closeSkipDetachFlag = true;
    }
    if (text('closeskiphandle').length > 0) {
      DebugLaunch.closeSkipHandleFlag = true;
    }
    if (text('autoplay').length > 0) {
      DebugLaunch.autoPlayFlag = true;
    }
    // `--ps playat 3`: start the player and seek to a given second, so a screenshot lands on a known line.
    //
    // A number rather than a switch, because "somewhere with subtitles" is not a condition a screenshot can
    // be repeated against: the two runs would be at different timestamps and a comparison between them
    // would be meaningless.  Naming the second makes the frame under test the same every time.
    const playAt = text('playat');
    if (playAt.length > 0) {
      const seconds = Number.parseFloat(playAt);
      if (seconds > 0) {
        DebugLaunch.playAtSeconds = seconds;
      }
    }
    if (text('videostart').length > 0) {
      DebugLaunch.videoStartAtZeroFlag = true;
    }
    if (text('overlayprobe').length > 0) {
      DebugLaunch.playerOverlayProbeFlag = true;
    }
    if (text('playerseekprobe').length > 0) {
      DebugLaunch.seekUnitProbeFlag = true;
    }
    if (text('novideo').length > 0) {
      DebugLaunch.videoProbeSkipVideoFlag = true;
    }
    if (text('norelease').length > 0) {
      DebugLaunch.videoProbeReleaseFlag = false;
    }
    if (text('noaudio').length > 0) {
      DebugLaunch.videoProbeAudioFlag = false;
    }
    const vfile = text('videoprobe');
    if (vfile.length > 0) {
      DebugLaunch.videoProbeFileName = vfile;
    }
    if (text('editprobe').length > 0) {
      DebugLaunch.editProbeRequest = true;
    }
    if (text('infoprobe').length > 0) {
      DebugLaunch.scriptInfoProbeRequest = true;
    }
    const requestedLanguage = text('lang');
    if (requestedLanguage.length > 0) {
      DebugLaunch.languageRequest = requestedLanguage;
    }
    if (text('scaleprobe').length > 0) {
      DebugLaunch.scaleProbeRequest = true;
    }
    if (text('seekprobe').length > 0) {
      DebugLaunch.seekProbeRequest = true;
    }
    if (text('scriptfixture').length > 0) {
      DebugLaunch.scriptFixtureRequest = true;
    }
    if (text('subgeom').length > 0) {
      DebugLaunch.subtitleGeometryFlag = true;
    }
    const probeFrame = text('probeframe');
    if (probeFrame.length > 0) {
      DebugLaunch.probeFrameRequest = Number.parseInt(probeFrame, 10);
    }
    const variant = text('subtitledraw');
    if (variant.length > 0) {
      DebugLaunch.subtitleVariantRequest = Number.parseInt(variant, 10);
    }
    if (text('videopos').length > 0) {
      DebugLaunch.videoPositionRequestFlag = true;
    }
    if (text('videoprovider').length > 0) {
      DebugLaunch.videoProviderProbeRequest = true;
    }
    if (text('container').length > 0) {
      DebugLaunch.containerProbeRequest = true;
    }
    if (text('audioscript').length > 0) {
      DebugLaunch.selftestAudioScriptRequest = true;
    }

    const select = text('select');
    if (select.length > 0) {
      const indices: number[] = [];
      for (const part of select.split(',')) {
        const n = Number.parseInt(part.trim(), 10);
        if (!Number.isNaN(n) && n >= 0) {
          indices.push(n);
        }
      }
      DebugLaunch.selectRequest = indices;
    }
  }

  /// True once the requests have been applied, so they are not replayed on every
  /// appearance -- a replayed find/replace would edit the document repeatedly.
  static markApplied(): void {
    DebugLaunch.consumed = true;
  }

  static get panel(): string {
    return DebugLaunch.consumed ? '' : DebugLaunch.panelRequest;
  }

  static get script(): string {
    return DebugLaunch.consumed ? '' : DebugLaunch.scriptRequest;
  }

  static get select(): number[] {
    return DebugLaunch.consumed ? [] : DebugLaunch.selectRequest;
  }

  static get find(): string {
    return DebugLaunch.consumed ? '' : DebugLaunch.findRequest;
  }

  static get audio(): string {
    return DebugLaunch.consumed ? '' : DebugLaunch.audioRequest;
  }

  static get fontAccessRequest(): boolean {
    return DebugLaunch.consumed ? false : DebugLaunch.fontAccessRequestFlag;
  }

  /// Render one subtitle line through libass and show it on the waveform view.
  static get libassRequest(): boolean {
    return DebugLaunch.consumed ? false : DebugLaunch.libassRequestFlag;
  }

  /// Which frame the in-context GL probe runs on; -1 means never.
  static get probeFrame(): number {
    return DebugLaunch.probeFrameRequest;
  }

  /// Whether to run the standalone GL texture test before anything else touches GL.
  static get glProbeRequest(): boolean {
    return DebugLaunch.consumed ? false : DebugLaunch.glProbeRequestFlag;
  }

  /// The diagnostic variant to select before the first draw; 0 means the normal path.
  static get subtitleVariant(): number {
    return DebugLaunch.consumed ? 0 : DebugLaunch.subtitleVariantRequest;
  }

  static get videoPositionRequest(): boolean {
    return DebugLaunch.consumed ? false : DebugLaunch.videoPositionRequestFlag;
  }

  static get videoProviderProbe(): boolean {
    return DebugLaunch.consumed ? false : DebugLaunch.videoProviderProbeRequest;
  }

  static get containerProbe(): boolean {
    return DebugLaunch.consumed ? false : DebugLaunch.containerProbeRequest;
  }

  static get selftestAudioScript(): boolean {
    return DebugLaunch.consumed ? false : DebugLaunch.selftestAudioScriptRequest;
  }
}
