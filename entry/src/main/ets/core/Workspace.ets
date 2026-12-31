import { preferences } from '@kit.ArkData';
import { common } from '@kit.AbilityKit';

export const GRIP = 18;
export class Workspace {
  mode: string;
  media: number;
  video: number;

  constructor(mode: string = '标准', media: number = 0.36, video: number = 0.38) {
    this.mode = mode;
    this.media = media;
    this.video = video;
  }
}

export function preset(mode: string, vertical: boolean): Workspace {
  switch (mode) {
    case '翻译': return new Workspace(mode, vertical ? 0.39 : 0.29, vertical ? 0.53 : 0.48);
    case '打轴': return new Workspace(mode, vertical ? 0.52 : 0.46, vertical ? 0.38 : 0.28);
    case '校对': return new Workspace(mode, vertical ? 0.48 : 0.4, vertical ? 0.64 : 0.61);
    default: return vertical ? new Workspace('标准', 0.45, 0.55) : new Workspace();
  }
}

export function stacked(w: number, h: number): boolean {
  return h >= 650 && (h > w || w < 540);
}

export function clampVideo(extent: number, fraction: number, vertical: boolean): number {
  const space = Math.max(0, extent - GRIP);
  const max = Math.max(0, space - (vertical ? 162 : 262));
  const min = Math.min(max, vertical ? 112 : 132);
  return Math.round(Math.max(min, Math.min(max, fraction * space)));
}

// Leave the table header and at least two rows reachable, even with Find open.
export function deckSize(w: number, h: number, reserved: number, fraction: number): number {
  const min = stacked(w, h) ? 112 + GRIP + 162 : 162;
  const max = Math.floor(h - reserved - GRIP - 116);
  if (max < min || (!stacked(w, h) && w < 412)) { return 0; }
  return Math.round(Math.max(min, Math.min(max, h * fraction)));
}

export function decodeLayout(raw: string, vertical: boolean): Workspace {
  try {
    const layout = JSON.parse(raw) as Workspace;
    if (['标准', '翻译', '打轴', '校对'].includes(layout.mode) && Number.isFinite(layout.media) &&
      Number.isFinite(layout.video) && layout.media > 0 && layout.video > 0 && layout.media < 1 && layout.video < 1) {
      return new Workspace(layout.mode, layout.media, layout.video);
    }
  } catch { /* Ignore incomplete preferences. */ }
  return preset('标准', vertical);
}

export class WorkspaceStore {
  private db: preferences.Preferences;
  constructor(context: common.UIAbilityContext) {
    this.db = preferences.getPreferencesSync(context, { name: 'workspace_v1' });
  }
  read(vertical: boolean): Workspace {
    return decodeLayout(this.db.getSync(vertical ? 'portrait' : 'landscape', '') as string, vertical);
  }
  light(): boolean {
    return this.db.getSync('light', false) === true;
  }
  save(vertical: boolean, layout: Workspace, light: boolean): void {
    this.db.putSync(vertical ? 'portrait' : 'landscape', JSON.stringify(layout));
    this.db.putSync('light', light);
    this.db.flushSync();
  }
}
