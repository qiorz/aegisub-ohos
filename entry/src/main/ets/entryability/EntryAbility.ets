/**
 * Aegisub on OHOS -- application entry ability.
 *
 * The ability is deliberately thin: it installs the window, then hands control
 * to the ArkUI page.  All subtitle state lives in AegisubCore (a singleton
 * owned by the ArkTS side and backed by the native document).
 */

import { AbilityConstant, ConfigurationConstant, UIAbility, Want } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { window } from '@kit.ArkUI';
import { i18n } from '@kit.LocalizationKit';
import { AegisubCore } from '../core/AegisubCore';
import { runWorkbenchProbe, runLongWaveProbe } from '../core/WorkbenchProbe';
import { MediaFiles } from '../core/MediaFiles';
import { PortSettings } from '../core/PortSettings';

const DOMAIN = 0xA361;
const TAG = 'Muke';

export default class EntryAbility extends UIAbility {
  onCreate(want: Want, launchParam: AbilityConstant.LaunchParam): void {
    // Touching the singleton here proves the native library loaded before the
    // first page is built: if libaegisub_ohos.so failed to load, this throws
    // with a clear stack instead of failing later inside a click handler.
    const core = AegisubCore.instance();
    if (this.context.applicationInfo.debug) { hilog.info(DOMAIN, TAG, 'Core %{public}s ready', core.version); }

    // onDestroy is not guaranteed after a force-stop or a system kill.
    MediaFiles.sweep(this.context);
    this.checkProbe(want);

    // Apply the stored language preference **before the first page is built**.
    //
    // A preference that is saved but never acted on is not a preference, and the settings page would
    // look correct while the interface stayed in whatever language the device happened to use.  Doing it
    // here rather than in a page matters: resources are resolved when a page is constructed, so setting
    // this later would leave the first screen in the old language until it was rebuilt.
    //
    // Failing is not fatal: an application that will not start because a language tag is malformed is
    // worse than one that starts in the system language, so the error is logged and the launch continues.
    try {
      const stored = PortSettings.load(this.context.filesDir);
      const preferred = stored.language;
      const wanted = PortSettings.resourceLanguage(preferred);
      if (wanted.length > 0) {
        i18n.System.setAppPreferredLanguage(wanted);
        hilog.info(DOMAIN, TAG, 'applying the stored language preference: %{public}s', wanted);
      }
      else {
        // `default` is how the platform is told to follow the system again; an empty string is rejected.
        i18n.System.setAppPreferredLanguage('default');
        hilog.info(DOMAIN, TAG, 'language preference is "follow the system"');
      }
    }
    catch (error) {
      const detail = error instanceof Error ? error.message : `${error}`;
      hilog.warn(DOMAIN, TAG, 'could not apply the language preference, using the system language: %{public}s',
                 detail);
    }

    this.context.getApplicationContext().setColorMode(ConfigurationConstant.ColorMode.COLOR_MODE_NOT_SET);
  }

  onNewWant(want: Want, launchParam: AbilityConstant.LaunchParam): void {
    this.checkProbe(want);
  }

  private checkProbe(want: Want): void {
    if (this.context.applicationInfo.debug && want.parameters?.['workbenchProbe'] === '1') {
      runWorkbenchProbe(this.context);
    } else if (this.context.applicationInfo.debug && want.parameters?.['workbenchProbe'] === 'wave-2h') {
      runLongWaveProbe(this.context);
    }
  }

  onWindowStageCreate(windowStage: window.WindowStage): void {
    windowStage.loadContent('pages/Index', (err) => {
      if (err.code) {
        hilog.error(DOMAIN, TAG, 'failed to load the content: %{public}s', JSON.stringify(err));
        return;
      }
      hilog.info(DOMAIN, TAG, 'content loaded');
    });
  }

  onDestroy(): void {
    MediaFiles.sweep(this.context);
    hilog.info(DOMAIN, TAG, 'ability destroyed');
  }
}
