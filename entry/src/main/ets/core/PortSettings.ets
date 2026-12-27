// Aegisub on OHOS -- the port's preferences, stored where the core already looks for them.
//
// ## Why this writes Aegisub's own config file
//
// The core builds an `agi::Options` from `config.json` at startup and calls `ConfigUser()` on it, so a
// value written there is read by the C++ side on the next launch with no new plumbing.  Keeping a
// second, ArkTS-only settings store beside it would mean two answers to "what is the default undo
// limit", and the one the user edits would not be the one the editor obeys.
//
// The file lives at `<filesDir>/aegisub/config.json`.  That subdirectory is not a choice made here: the
// native build sets `AGI_DATA_DIR` to `/data/storage/el2/base/haps/entry/files/aegisub`, which is the
// sandbox path for exactly that directory, and `native/port/options_ohos.cpp` resolves libaegisub's
// `?user` token against it.
//
// ## Merging, not overwriting
//
// The file holds far more than this page can edit -- every colour, every audio display setting.  Writing
// the whole file from defaults would silently discard all of it, so `save` reads what is there, replaces
// only the keys this page owns, and writes the result back.

import { fileIo } from '@kit.CoreFileKit';
import { util } from '@kit.ArkTS';

/// The subdirectory the native build points `AGI_DATA_DIR` at.
const CONFIG_SUBDIR = 'aegisub';
const CONFIG_NAME = 'config.json';

/// Values for the language preference.
///
/// Stored by name rather than by index so the file stays readable and so reordering the list cannot
/// change what a saved file means.
export const LANGUAGE_FOLLOW_SYSTEM = 'system';
export const LANGUAGE_EN = 'en';
export const LANGUAGE_ZH = 'zh';

/// What the settings page edits.
///
/// Every field maps to a key Aegisub itself uses, so the two sides of the port agree on the meaning of a
/// saved file rather than each having its own idea of "the undo limit".
export class PortSettings {
  /// `system`, `en` or `zh`.  Not an Aegisub key -- upstream has no runtime language switch, since the
  /// desktop application re-executes itself.  Stored under `App` with the others.
  language: string = LANGUAGE_FOLLOW_SYSTEM;
  /// Aegisub: `App/Auto/Save`
  autosaveEnabled: boolean = true;
  /// Aegisub: `App/Auto/Save Interval`, in seconds.
  autosaveIntervalSeconds: number = 300;
  /// Aegisub: `App/Undo Levels`.  The core caps its own history; this is what the page lets a user ask
  /// for, and it is why the value is a preference rather than a constant.
  undoLimit: number = 64;
  /// Aegisub: `Audio/Play On Load`
  startAudioOnOpen: boolean = false;

  static defaults(): PortSettings {
    return new PortSettings();
  }

  /// The directory the core reads its configuration from.
  static directoryFor(filesDir: string): string {
    return `${filesDir}/${CONFIG_SUBDIR}`;
  }

  static pathFor(filesDir: string): string {
    return `${PortSettings.directoryFor(filesDir)}/${CONFIG_NAME}`;
  }

  /// The resource qualifier to ask the platform for, or "" to leave the choice to the system.
  ///
  /// `en`/`zh` are the qualifier names, not the stored preference names: the stored value is what the
  /// user chose, this is what the platform understands, and conflating the two would put a platform
  /// identifier into a file the user may read.
  static resourceLanguage(preference: string): string {
    if (preference === LANGUAGE_EN) {
      return 'en';
    }
    if (preference === LANGUAGE_ZH) {
      return 'zh';
    }
    return '';
  }

  private static readNumber(obj: Record<string, Object>, key: string, fallback: number): number {
    const value: Object | undefined = obj[key];
    if (typeof value === 'number') {
      return value as number;
    }
    return fallback;
  }

  private static readBoolean(obj: Record<string, Object>, key: string, fallback: boolean): boolean {
    const value: Object | undefined = obj[key];
    if (typeof value === 'boolean') {
      return value as boolean;
    }
    return fallback;
  }

  private static readString(obj: Record<string, Object>, key: string, fallback: string): string {
    const value: Object | undefined = obj[key];
    if (typeof value === 'string') {
      return value as string;
    }
    return fallback;
  }

  /// Read the settings, falling back to the defaults for anything absent or of the wrong type.
  ///
  /// Missing and malformed are treated the same way on purpose: a settings file that cannot be trusted is
  /// worth no more than no file at all, and refusing to start over one would be worse than the default.
  static load(filesDir: string): PortSettings {
    const out = new PortSettings();
    const path = PortSettings.pathFor(filesDir);

    let text = '';
    try {
      if (!fileIo.accessSync(path)) {
        return out;
      }
      const file = fileIo.openSync(path, fileIo.OpenMode.READ_ONLY);
      try {
        const stat = fileIo.statSync(file.fd);
        const buffer = new ArrayBuffer(stat.size);
        const read = fileIo.readSync(file.fd, buffer);
        const decoder = util.TextDecoder.create('utf-8');
        text = decoder.decodeToString(new Uint8Array(buffer, 0, read));
      }
      finally {
        fileIo.closeSync(file);
      }
    }
    catch (error) {
      return out;
    }
    if (text.trim().length === 0) {
      return out;
    }

    try {
      const root = JSON.parse(text) as Record<string, Object>;
      const app = (root['App'] ?? {}) as Record<string, Object>;
      const audio = (root['Audio'] ?? {}) as Record<string, Object>;
      const auto = (app['Auto'] ?? {}) as Record<string, Object>;

      out.language = PortSettings.readString(app, 'Language', out.language);
      out.autosaveEnabled = PortSettings.readBoolean(auto, 'Save', out.autosaveEnabled);
      out.autosaveIntervalSeconds =
        PortSettings.readNumber(auto, 'Save Interval', out.autosaveIntervalSeconds);
      out.undoLimit = PortSettings.readNumber(app, 'Undo Levels', out.undoLimit);
      out.startAudioOnOpen = PortSettings.readBoolean(audio, 'Play On Load', out.startAudioOnOpen);
    }
    catch (error) {
      // A malformed file is reported by the caller's own status line, but it must not stop the page from
      // opening -- the user is here to fix exactly this kind of thing.
      return out;
    }
    return out;
  }

  /// Merge the editable keys into the existing file and write it back.
  static save(filesDir: string, settings: PortSettings): void {
    const dir = PortSettings.directoryFor(filesDir);
    if (!fileIo.accessSync(dir)) {
      fileIo.mkdirSync(dir, true);
    }
    const path = PortSettings.pathFor(filesDir);

    // Read what is there so nothing outside this page's keys is lost.
    let root: Record<string, Object> = {};
    try {
      if (fileIo.accessSync(path)) {
        const file = fileIo.openSync(path, fileIo.OpenMode.READ_ONLY);
        try {
          const stat = fileIo.statSync(file.fd);
          const buffer = new ArrayBuffer(stat.size);
          const read = fileIo.readSync(file.fd, buffer);
          const decoder = util.TextDecoder.create('utf-8');
          const text = decoder.decodeToString(new Uint8Array(buffer, 0, read));
          if (text.trim().length > 0) {
            root = JSON.parse(text) as Record<string, Object>;
          }
        }
        finally {
          fileIo.closeSync(file);
        }
      }
    }
    catch (error) {
      // Unreadable or malformed: start from an empty object rather than refusing to save.  The user's
      // intent to change a setting is clear, and losing a broken file is not a loss.
      root = {};
    }

    const app = (root['App'] ?? {}) as Record<string, Object>;
    const audio = (root['Audio'] ?? {}) as Record<string, Object>;
    const auto = (app['Auto'] ?? {}) as Record<string, Object>;

    app['Language'] = settings.language;
    app['Undo Levels'] = settings.undoLimit;
    auto['Save'] = settings.autosaveEnabled;
    auto['Save Interval'] = settings.autosaveIntervalSeconds;
    audio['Play On Load'] = settings.startAudioOnOpen;

    app['Auto'] = auto;
    root['App'] = app;
    root['Audio'] = audio;

    const text = JSON.stringify(root, null, '\t');
    const file = fileIo.openSync(path,
      fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
    try {
      fileIo.writeSync(file.fd, text);
    }
    finally {
      fileIo.closeSync(file);
    }
  }
}
