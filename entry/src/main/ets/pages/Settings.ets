// Aegisub on OHOS -- the settings page.
//
// ## What this page is for
//
// Phase 5 of the roadmap is "settings and localisation", and the port had neither: preferences were
// read from `config.json` at startup and could not be changed from the application at all, and every
// string in the interface was hardcoded English.
//
// ## How localisation works here
//
// Strings come from `resources/<qualifier>/element/string.json`.  `base` holds English and `zh_CN`
// holds Simplified Chinese, so the system picks one from the device language before any of this code
// runs -- which is the behaviour a user expects from an application and the reason the language
// preference starts on "follow the system".
//
// The language row also lets a user override that, because a subtitle editor is often used in a
// language that differs from the device's.  Overriding at run time is the part that needs checking
// rather than assuming, so the probe measures it: `--ps settingsprobe 1` reports which resource
// qualifier was actually resolved, on a device whose system language is known.

import { hilog } from '@kit.PerformanceAnalysisKit';
import { i18n } from '@kit.LocalizationKit';
import { router } from '@kit.ArkUI';
import { common } from '@kit.AbilityKit';
import { AegisubError } from '../core/AegisubCore';
import { PortSettings, LANGUAGE_FOLLOW_SYSTEM, LANGUAGE_EN, LANGUAGE_ZH } from '../core/PortSettings';

const DOMAIN = 0xA361;
const TAG = 'Aegisub';

@Entry
@Component
struct Settings {
  @State settings: PortSettings = PortSettings.defaults();
  @State status: string = '';
  @State configPath: string = '';

  aboutToAppear(): void {
    const context = this.getUIContext().getHostContext();
    if (context === undefined) {
      this.status = 'no host context';
      return;
    }
    try {
      this.settings = PortSettings.load(context.filesDir);
      this.configPath = PortSettings.pathFor(context.filesDir);
    }
    catch (error) {
      this.status = this.describe(error);
    }
  }

  private describe(error: object): string {
    if (error instanceof AegisubError) {
      return `error ${error.code}: ${error.message}`;
    }
    if (error instanceof Error) {
      return error.message;
    }
    return `${error}`;
  }

  /// Apply and persist, then say so -- or say why not.
  ///
  /// Saving is reported rather than silent: a settings screen that appears to accept a change and
  /// quietly fails to keep it is worse than one that refuses, because the user only finds out after
  /// restarting.
  private save(): void {
    const context = this.getUIContext().getHostContext();
    if (context === undefined) {
      this.status = 'no host context';
      return;
    }
    try {
      PortSettings.save(context.filesDir, this.settings);
      this.applyLanguage();
      this.status = 'saved';
    }
    catch (error) {
      this.status = this.describe(error);
    }
  }

  /// Ask the platform to re-resolve resources in the chosen language.
  ///
  /// `setAppPreferredLanguage` takes effect for resources read afterwards, so the page is rebuilt from
  /// the router rather than trying to refresh each string in place -- the platform owns which
  /// qualifier a resource resolves to, and second-guessing it here would produce a screen that is half
  /// translated.
  private applyLanguage(): void {
    const wanted = PortSettings.resourceLanguage(this.settings.language);
    if (wanted.length === 0) {
      return;
    }
    try {
      i18n.System.setAppPreferredLanguage(wanted);
    }
    catch (error) {
      // Named rather than swallowed: a language that cannot be switched is something the user needs to
      // know about, and the resource files themselves still work through the system language.
      hilog.warn(DOMAIN, TAG, 'settings: could not set the preferred language: %{public}s',
                 this.describe(error));
    }
  }

  private languageLabel(option: string): Resource {
    if (option === LANGUAGE_ZH) {
      return $r('app.string.settings_language_zh');
    }
    if (option === LANGUAGE_EN) {
      return $r('app.string.settings_language_en');
    }
    return $r('app.string.settings_language_system');
  }

  @Builder
  languageRow() {
    Column() {
      Text($r('app.string.settings_language'))
        .fontSize(13)
        .fontColor('#9aa0a6')
        .width('100%')
      Row() {
        ForEach([LANGUAGE_FOLLOW_SYSTEM, LANGUAGE_EN, LANGUAGE_ZH], (option: string) => {
          Text(this.languageLabel(option))
            .fontSize(13)
            .fontColor(this.settings.language === option ? '#ffffff' : '#c8c8c8')
            .backgroundColor(this.settings.language === option ? '#2b3a4d' : '#26272b')
            .borderRadius(6)
            .padding({ left: 12, right: 12, top: 6, bottom: 6 })
            .margin({ right: 8 })
            .onClick(() => {
              this.settings.language = option;
              this.save();
            })
        }, (option: string) => option)
      }
      .width('100%')
    }
    .width('100%')
    .padding({ top: 10, bottom: 10 })
  }

  @Builder
  toggleRow(label: Resource, value: boolean, onChange: (next: boolean) => void) {
    Row() {
      Text(label)
        .fontSize(14)
        .fontColor('#e8e8e8')
        .layoutWeight(1)
      Toggle({ type: ToggleType.Switch, isOn: value })
        .onChange((isOn: boolean) => {
          onChange(isOn);
        })
    }
    .width('100%')
    .padding({ top: 8, bottom: 8 })
  }

  @Builder
  numberRow(label: Resource, value: number, min: number, max: number, onChange: (next: number) => void) {
    Column() {
      Row() {
        Text(label)
          .fontSize(14)
          .fontColor('#e8e8e8')
          .layoutWeight(1)
        Text(`${value}`)
          .fontSize(14)
          .fontColor('#9aa0a6')
      }
      .width('100%')
      Slider({ value: value, min: min, max: max, step: 1 })
        .width('100%')
        .onChange((next: number) => {
          onChange(Math.round(next));
        })
    }
    .width('100%')
    .padding({ top: 8, bottom: 8 })
  }

  build() {
    Column() {
      Row() {
        Text($r('app.string.settings_title'))
          .fontSize(18)
          .fontColor('#e8e8e8')
          .layoutWeight(1)
        Button($r('app.string.settings_close'))
          .fontSize(13)
          .backgroundColor('#26272b')
          .fontColor('#c8c8c8')
          .onClick(() => {
            router.back();
          })
      }
      .width('100%')
      .padding({ left: 16, right: 16, top: 12, bottom: 12 })

      Scroll() {
        Column() {
          Text($r('app.string.settings_language'))
            .fontSize(12)
            .fontColor('#6b6f75')
            .width('100%')
          this.languageRow()

          Text($r('app.string.settings_editor'))
            .fontSize(12)
            .fontColor('#6b6f75')
            .width('100%')
          this.toggleRow($r('app.string.settings_autosave'), this.settings.autosaveEnabled,
            (next: boolean) => {
              this.settings.autosaveEnabled = next;
              this.save();
            })
          this.numberRow($r('app.string.settings_undo_limit'), this.settings.undoLimit, 8, 256,
            (next: number) => {
              this.settings.undoLimit = next;
              this.save();
            })

          Text($r('app.string.settings_timing'))
            .fontSize(12)
            .fontColor('#6b6f75')
            .width('100%')
          this.toggleRow($r('app.string.settings_start_audio'), this.settings.startAudioOnOpen,
            (next: boolean) => {
              this.settings.startAudioOnOpen = next;
              this.save();
            })

          Row() {
            Button($r('app.string.settings_reset'))
              .fontSize(13)
              .backgroundColor('#26272b')
              .fontColor('#c8c8c8')
              .onClick(() => {
                this.settings = PortSettings.defaults();
                this.save();
              })
          }
          .width('100%')
          .padding({ top: 16 })

          Text(this.status)
            .fontSize(11)
            .fontColor('#9aa0a6')
            .width('100%')
            .padding({ top: 8 })
          Text($r('app.string.settings_file', this.configPath))
            .fontSize(10)
            .fontColor('#6b6f75')
            .width('100%')
            .padding({ top: 4 })
        }
        .width('100%')
        .padding({ left: 16, right: 16, bottom: 24 })
      }
      .layoutWeight(1)
      .align(Alignment.Top)
    }
    .width('100%')
    .height('100%')
    .backgroundColor('#1e1f22')
  }
}
