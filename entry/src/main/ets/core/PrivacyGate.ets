import { privacyManager } from '@kit.AppGalleryKit';
import { BusinessError, commonEventManager } from '@kit.BasicServicesKit';
import { common } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';

const DOMAIN = 0xA361;
const TAG = 'Muke';
const NOT_HOSTED = 1006700003;

// Never treat a missing record, a service failure or a re-sign request as consent.
// Only explicitly local installs can run without a managed agreement.
export function mayStart(context: common.UIAbilityContext): boolean {
  const app = context.applicationInfo;
  try {
    const records = privacyManager.getAppPrivacyResult();
    const agreed = records.some(item => item.type === privacyManager.AppPrivacyType.PRIVACY_AGREEMENT) &&
      records.every(item => item.result === privacyManager.AppPrivacyResultType.FULL_MODE_AGREED);
    if (app.debug) { hilog.info(DOMAIN, TAG, 'privacy: records=%{public}d ready=%{public}s', records.length, String(agreed)); }
    return agreed;
  } catch (err) {
    const code = (err as BusinessError).code;
    // HDC can report NOT_HOSTED before the debug metadata reaches AppGallery.
    const local = app.appDistributionType === 'none' && code === NOT_HOSTED &&
      !context.currentHapModuleInfo.metadata.some(item => item.name === 'appgallery_privacy_hosted' && item.value === '1');
    if (app.debug) { hilog.info(DOMAIN, TAG, 'privacy: status=%{public}d local=%{public}s', code, String(local)); }
    return local;
  }
}

// One gate per ability. A notification is only a reason to re-query, never proof of consent.
export class PrivacyGate {
  private subscriber?: commonEventManager.CommonEventSubscriber;
  private timer: number = -1;
  private attempts: number = 0;
  private stopped: boolean = false;
  private listening: boolean = false;
  private check: () => boolean;
  private open: () => void;

  constructor(check: () => boolean, open: () => void) {
    this.check = check;
    this.open = open;
  }

  refresh(): void {
    if (this.stopped) { return; }
    if (this.check()) {
      this.stop();
      this.open();
      return;
    }
    if (!this.listening) { this.listen(); }
    // Handle delayed delivery and the gap between checking and subscribing.
    if (this.timer < 0 && this.attempts < 5) {
      this.timer = setTimeout(() => {
        this.timer = -1;
        this.refresh();
      }, 350 * (1 << this.attempts++));
    }
  }

  private listen(): void {
    this.listening = true;
    try {
      const sub = commonEventManager.createSubscriberSync({
        events: ['usual.event.PRIVACY_STATE_CHANGED']
      });
      commonEventManager.subscribeToEvent(sub, () => {
        this.attempts = 0;
        this.refresh();
      }).then(() => {
        if (this.stopped) { this.unsubscribe(sub); }
        else { this.subscriber = sub; this.refresh(); }
      }).catch(() => { this.listenFailed(); });
    } catch { this.listenFailed(); }
  }

  private listenFailed(): void {
    this.listening = false;
    this.subscriber = undefined;
    hilog.warn(DOMAIN, TAG, 'Privacy subscription unavailable; recheck on foreground or retry');
  }

  private unsubscribe(sub: commonEventManager.CommonEventSubscriber): void {
    try { commonEventManager.unsubscribe(sub); } catch { /* already gone */ }
  }

  stop(): void {
    this.stopped = true;
    if (this.timer >= 0) { clearTimeout(this.timer); this.timer = -1; }
    if (this.subscriber) { this.unsubscribe(this.subscriber); this.subscriber = undefined; }
  }
}
