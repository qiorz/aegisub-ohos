import { privacyManager } from '@kit.AppGalleryKit';
import { BusinessError, commonEventManager } from '@kit.BasicServicesKit';
import { common } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';

const PRIVACY_DOMAIN = 0xA361;
const PRIVACY_TAG = 'Muke';
const NOT_HOSTED = 1006700003;

export enum PrivacyState {
  Checking,
  Ready,
  NeedsConsent,
  NeedsRenewal,
  NotRecognized,
  Unavailable,
  Requesting,
  RequestFailed
}

function privacyState(context: common.UIAbilityContext): PrivacyState {
  const app = context.applicationInfo;
  try {
    const records = privacyManager.getAppPrivacyResult();
    if (records.some(item => item.result === privacyManager.AppPrivacyResultType.REQUIRE_RESIGNING_VERSION_UPDATE)) {
      return PrivacyState.NeedsRenewal;
    }
    const agreed = records.some(item => item.type === privacyManager.AppPrivacyType.PRIVACY_AGREEMENT) &&
      records.every(item => item.result === privacyManager.AppPrivacyResultType.FULL_MODE_AGREED);
    return agreed ? PrivacyState.Ready : PrivacyState.NeedsConsent;
  } catch (err) {
    const code = (err as BusinessError).code;
    if (app.debug) { hilog.info(PRIVACY_DOMAIN, PRIVACY_TAG, 'privacy: status=%{public}d', code); }
    if (code !== NOT_HOSTED) { return PrivacyState.Unavailable; }
    // HDC may report NOT_HOSTED before preset metadata reaches AppGallery.
    const local = app.appDistributionType === 'none' &&
      !context.currentHapModuleInfo.metadata.some(item => item.name === 'appgallery_privacy_hosted' && item.value === '1');
    return local ? PrivacyState.Ready : PrivacyState.NotRecognized;
  }
}

export function mayStart(context: common.UIAbilityContext): boolean {
  return privacyState(context) === PrivacyState.Ready;
}

// Only a fresh query can enable the workbench. Neither a broadcast nor a dialog result is a grant.
export class PrivacyGate {
  private subscriber?: commonEventManager.CommonEventSubscriber;
  private timer: number = -1;
  private requestTimer: number = -1;
  private requestId: number = 0;
  private stopped: boolean = false;
  private listening: boolean = false;
  private active: boolean = false;
  private context: () => common.UIAbilityContext;
  private open: () => void;
  private report: (state: PrivacyState) => void;

  constructor(context: () => common.UIAbilityContext, open: () => void, report: (state: PrivacyState) => void) {
    this.context = context;
    this.open = open;
    this.report = report;
  }

  foreground(): void {
    this.active = true;
    this.refresh();
  }

  background(): void {
    this.active = false;
    this.cancelRetry();
  }

  private cancelRetry(): void {
    if (this.timer !== -1) { clearTimeout(this.timer); this.timer = -1; }
  }

  private admit(state: PrivacyState): boolean {
    if (state !== PrivacyState.Ready) { return false; }
    this.stop();
    this.open();
    return true;
  }

  refresh(attempt: number = 0): void {
    if (this.stopped || !this.active) { return; }
    this.cancelRetry();
    const state = privacyState(this.context());
    if (this.admit(state)) { return; }
    if (!this.listening) { this.listen(); }
    if (this.requestTimer !== -1) { return; }
    // A new install may start before AppGallery registers the bundle. Allow one settling
    // check, not an endless poll of NOT_HOSTED. Transient failures get bounded backoff.
    const delays = state === PrivacyState.NotRecognized ? [1200] : [400, 1000, 2500, 5000];
    if (attempt < delays.length) {
      this.timer = setTimeout(() => this.refresh(attempt + 1), delays[attempt]);
    }
    this.report(attempt === 0 && state !== PrivacyState.NeedsRenewal ? PrivacyState.Checking : state);
  }

  // Invoked exclusively by the foreground page button. AppGallery owns the first-launch dialog.
  async requestConsent(): Promise<void> {
    if (!this.active || this.stopped || this.requestTimer !== -1) { return; }
    if (this.admit(privacyState(this.context()))) { return; }
    this.cancelRetry();
    const id = ++this.requestId;
    this.requestTimer = setTimeout(() => this.finishRequest(id, true), 20000);
    this.report(PrivacyState.Requesting);
    try {
      await privacyManager.requestAppPrivacyConsent(this.context());
    } catch (err) {
      hilog.warn(PRIVACY_DOMAIN, PRIVACY_TAG, 'Privacy dialog unavailable: %{public}d', (err as BusinessError).code);
      this.finishRequest(id, true);
      return;
    }
    this.finishRequest(id, false);
  }

  private finishRequest(id: number, failed: boolean): void {
    if (this.stopped || this.requestId !== id || this.requestTimer === -1) { return; }
    clearTimeout(this.requestTimer);
    this.requestTimer = -1;
    if (!this.active) { return; }
    if (!failed) { this.refresh(); return; }
    if (!this.admit(privacyState(this.context()))) { this.report(PrivacyState.RequestFailed); }
  }

  private listen(): void {
    this.listening = true;
    try {
      const sub = commonEventManager.createSubscriberSync({
        events: ['usual.event.PRIVACY_STATE_CHANGED']
      });
      commonEventManager.subscribeToEvent(sub, () => {
        this.refresh();
      }).then(() => {
        if (this.stopped) { this.unsubscribe(sub); }
        else {
          this.subscriber = sub;
          // Cover consent delivered between the first query and subscription.
          if (this.active) { this.admit(privacyState(this.context())); }
        }
      }).catch(() => { this.listenFailed(); });
    } catch { this.listenFailed(); }
  }

  private listenFailed(): void {
    this.listening = false;
    this.subscriber = undefined;
    hilog.warn(PRIVACY_DOMAIN, PRIVACY_TAG, 'Privacy subscription unavailable; recheck on foreground or retry');
  }

  private unsubscribe(sub: commonEventManager.CommonEventSubscriber): void {
    try { commonEventManager.unsubscribe(sub); } catch { /* already gone */ }
  }

  stop(): void {
    this.stopped = true;
    this.cancelRetry();
    if (this.requestTimer !== -1) { clearTimeout(this.requestTimer); this.requestTimer = -1; }
    if (this.subscriber) { this.unsubscribe(this.subscriber); this.subscriber = undefined; }
  }
}
