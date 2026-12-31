import { preferences } from '@kit.ArkData';
import { common } from '@kit.AbilityKit';
import { NativeStyle } from './NativeTypes';

const LIMIT: number = 48;

export function validStyle(s: NativeStyle): boolean {
  if (!s || typeof s.name !== 'string' || typeof s.font !== 'string' || !s.name.trim() || !s.font.trim() ||
    s.name.length > 128 || s.font.length > 256 || /[,\x00\r\n]/.test(s.name + s.font)) { return false; }
  return [s.bold, s.italic, s.underline, s.strikeout].every((v: boolean) => typeof v === 'boolean') &&
    [s.primary, s.secondary, s.outline, s.shadow].every((v: number) => Number.isInteger(v) && v >= -2147483648 && v <= 4294967295) &&
    [s.marginL, s.marginR, s.marginV, s.encoding, s.alignment, s.borderstyle].every((v: number) => Number.isInteger(v)) &&
    [s.fontsize, s.scalex, s.scaley, s.spacing, s.angle, s.outlineWidth, s.shadowWidth].every((v: number) => Number.isFinite(v)) &&
    s.fontsize >= 1 && s.fontsize <= 999 && s.alignment >= 1 && s.alignment <= 9 && s.outlineWidth >= 0 && s.outlineWidth <= 100 &&
    s.marginV >= 0 && s.marginV <= 9999;
}

export function cloneStyle(s: NativeStyle): NativeStyle {
  return JSON.parse(JSON.stringify(s)) as NativeStyle;
}

export function stylePresets(font: string): NativeStyle[] {
  const dialogue: NativeStyle = {
    name: '白描对白', font: font, fontsize: 48, primary: 0xFFFFFFFF, secondary: 0xFF44D5BD,
    outline: 0xFF18120F, shadow: 0x78000000, bold: false, italic: false, underline: false, strikeout: false,
    scalex: 100, scaley: 100, spacing: 0, angle: 0, borderstyle: 1, outlineWidth: 2.5, shadowWidth: 1,
    alignment: 2, marginL: 24, marginR: 24, marginV: 32, encoding: 1
  };
  const note = cloneStyle(dialogue);
  note.name = '顶部注释'; note.alignment = 8; note.fontsize = 34; note.primary = 0xFF95DEFF;
  const title = cloneStyle(dialogue);
  title.name = '片名居中'; title.alignment = 5; title.bold = true; title.spacing = 4; title.fontsize = 72;
  const lyric = cloneStyle(dialogue);
  lyric.name = '双色歌词'; lyric.primary = 0xFFBDD544; lyric.secondary = 0xFFFFFFFF; lyric.bold = true; lyric.marginV = 56;
  return [dialogue, note, title, lyric];
}

export function updateLibrary(items: NativeStyle[], style: NativeStyle, replace: boolean): NativeStyle[] {
  if (!validStyle(style)) { throw new Error('样式字段无效，未加入样式库'); }
  const same = items.findIndex((item: NativeStyle) => item.name === style.name);
  if (same >= 0 && !replace) { throw new Error('已有同名收藏，请改名或确认替换'); }
  const next = items.slice();
  if (same >= 0) { next.splice(same, 1); }
  if (next.length >= LIMIT) { throw new Error('样式库已满，请先移除部分收藏'); }
  next.unshift(cloneStyle(style));
  return next;
}

// Store independent entries so a single preferences string never contains the whole library.
export class StyleLibrary {
  private store: preferences.Preferences;
  constructor(context: common.UIAbilityContext) {
    this.store = preferences.getPreferencesSync(context, { name: 'muke_styles_v1' });
  }
  read(): NativeStyle[] {
    const data = this.store.getSync('styles', []) as string[];
    const result: NativeStyle[] = [];
    if (!Array.isArray(data) || data.length > LIMIT) { throw new Error('无法读取样式库'); }
    for (const entry of data) {
      const s = JSON.parse(entry) as NativeStyle;
      if (!validStyle(s)) { throw new Error('样式库包含无效记录，未改动原库'); }
      result.push(s);
    }
    return result;
  }
  write(items: NativeStyle[]): void {
    if (items.length > LIMIT || !items.every(validStyle)) { throw new Error('无法保存这些样式'); }
    if (items.length === 0) { this.store.deleteSync('styles'); }
    else { this.store.putSync('styles', items.map((s: NativeStyle) => JSON.stringify(s))); }
    this.store.flushSync();
  }
}
