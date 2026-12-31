import { NativeLine, NativeStyle } from './NativeTypes';

// Numeric fields: X, Y, Z rotation, scale X/Y, clip left/top/right/bottom.
class TagSpan {
  start: number = 0;
  end: number = 0;
  name: string = '';
}

export class VisualModel {
  width: number = 384;
  height: number = 288;
  text: string = '';
  initial: number[] = [];
  spans: TagSpan[] = [];
  clip: boolean = false;
  inverse: boolean = false;
  positioned: boolean = false;
}

function resolution(script: string, model: VisualModel): void {
  const info = /^(?:\uFEFF)?\[Script Info\][^\r\n]*/im.exec(script);
  if (!info) { throw new Error('未找到 ASS 脚本信息'); }
  let w = 0;
  let h = 0;
  for (const line of script.substring(info.index + info[0].length).split(/\r?\n/)) {
    if (/^\s*\[/.test(line)) { break; }
    const match = /^\s*PlayRes([XY])\s*:\s*(.*?)\s*$/i.exec(line);
    if (!match) { continue; }
    const n = Number(match[2]);
    if (!/^\d+$/.test(match[2]) || n < 1 || n > 65535) { throw new Error('PlayRes 分辨率无效或超限'); }
    if (match[1].toUpperCase() === 'X') { w = n; } else { h = n; }
  }
  // libass defaults and historical 1280 × 1024 special case.
  if (w || h) {
    model.width = w || (h === 1024 ? 1280 : Math.floor(h * 4 / 3));
    model.height = h || (w === 1280 ? 1024 : Math.floor(w * 3 / 4));
  }
  if (Math.max(model.width / model.height, model.height / model.width) > 32) { throw new Error('不支持此画幅比例'); }
}

export function visualNumber(input: string): number {
  if (!/^[+-]?(?:\d+(?:\.\d*)?|\.\d+)$/.test(input.trim())) { throw new Error('请输入有效数字'); }
  const value = Number(input);
  if (Math.abs(value) > 100000) { throw new Error('数值范围为 −100000 至 100000'); }
  if (value !== 0 && Math.abs(value) < 0.000001) { throw new Error('数值过小，最小精度为 0.000001'); }
  return value;
}

function validate(v: number[], clip: boolean): void {
  if (v.length !== 9) { throw new Error('参数不完整'); }
  for (const n of v) {
    if (!Number.isFinite(n) || Math.abs(n) > 100000) { throw new Error('参数无效或超限'); }
  }
  if (Math.min(v[3], v[4]) <= 0 || Math.max(v[3], v[4]) > 2000) {
    throw new Error('缩放需大于 0 且不超过 2000%');
  }
  if (clip) {
    for (let i = 5; i < 9; i++) {
      if (!Number.isInteger(v[i])) { throw new Error('矩形边界必须是整数'); }
    }
    if (v[5] >= v[7] || v[6] >= v[8]) { throw new Error('左边须小于右边，上边须小于下边'); }
  }
}

function parseTags(m: VisualModel, alignment: number): number {
  const seen: string[] = [];
  let offset = 0;
  let leading = true;
  const v = m.initial;
  while (offset < m.text.length) {
    if (m.text.charAt(offset) === '}') { throw new Error('覆盖标签括号不匹配'); }
    if (m.text.charAt(offset) !== '{') { leading = false; offset++; continue; }
    const close = m.text.indexOf('}', offset + 1);
    if (close < 0 || m.text.substring(offset + 1, close).includes('{')) { throw new Error('覆盖标签括号不匹配'); }
    const parts = m.text.substring(offset + 1, close).split('\\');
    let start = offset + 1 + parts[0].length;
    for (let k = 1; k < parts.length; k++) {
      const part = parts[k];
      const end = start + 1 + part.length;
      const span: TagSpan = { start: start, end: end, name: '' };
      start = end;
      const raw = part.trim();
      const lower = raw.toLowerCase();
      if (/^(move|org|t|r|frx|fry|fsc(?![xy])|a(?!n|lpha)|p(?!bo|os)|fax|fay)/.test(lower)) {
        throw new Error('不支持此复杂标签：\\' + raw.substring(0, 22));
      }
      const found = /^(pos|iclip|clip|an|frz|fr|fscx|fscy)/.exec(lower);
      if (!found) { continue; }
      const name = found[1];
      const key = name === 'fr' ? 'frz' : name === 'iclip' ? 'clip' : name;
      if (!leading || seen.includes(key) || !part.startsWith(name)) { throw new Error('不支持行中、重复或非标准标签：\\' + name); }
      seen.push(key);
      span.name = key;
      m.spans.push(span);
      const args = raw.substring(name.length).trim();
      if (key === 'pos' || key === 'clip') {
        const numbers = args.substring(1, args.length - 1).split(',');
        if (!args.startsWith('(') || !args.endsWith(')') || numbers.length !== (key === 'pos' ? 2 : 4) || /[a-z]/i.test(args)) {
          throw new Error(key === 'pos' ? '定位坐标格式错误' : '仅支持四个整数的矩形裁剪，不支持矢量路径');
        }
        const base = key === 'pos' ? 0 : 5;
        for (let j = 0; j < numbers.length; j++) { v[base + j] = visualNumber(numbers[j]); }
        if (key === 'pos') { m.positioned = true; } else { m.clip = true; m.inverse = name === 'iclip'; }
      } else if (key === 'an') {
        if (!/^[1-9]$/.test(args)) { throw new Error('对齐标签无效'); }
        alignment = Number(args);
      } else {
        v[key === 'frz' ? 2 : key === 'fscx' ? 3 : 4] = visualNumber(args);
      }
    }
    offset = close + 1;
  }
  return alignment;
}

export function visualRead(script: string, line: NativeLine, styles: NativeStyle[]): VisualModel {
  if (line.comment || !line.text.trim() || line.start >= line.end) { throw new Error('请选择有内容和有效时长的对白'); }
  if (line.effect.trim()) { throw new Error('不支持带 Effect 的对白'); }
  const style = styles.find((s: NativeStyle) => s.name === line.style);
  if (!style) { throw new Error('未找到当前行样式，请先检查样式'); }
  const m = new VisualModel();
  resolution(script, m);
  m.text = line.text;
  m.initial = [0, 0, style.angle, style.scalex, style.scaley, 0, 0, m.width, m.height];
  const an = parseTags(m, style.alignment);
  if (!Number.isInteger(an) || an < 1 || an > 9) { throw new Error('样式对齐方式无效'); }
  if (!m.positioned) {
    const left = line.marginL || style.marginL;
    const right = line.marginR || style.marginR;
    const margin = line.marginV || style.marginV;
    m.initial[0] = an % 3 === 1 ? left : an % 3 === 0 ? m.width - right : (m.width + left - right) / 2;
    m.initial[1] = an > 6 ? margin : an < 4 ? m.height - margin : m.height / 2;
  }
  validate(m.initial, m.clip);
  return m;
}

// Work from the original each time, never from the last rounded/edited preview.
export function visualWrite(m: VisualModel, v: number[], clip: boolean): string {
  validate(v, clip);
  const old = m.initial;
  const tags = ['pos', 'frz', 'fscx', 'fscy', 'clip'];
  const changed = [v[0] !== old[0] || v[1] !== old[1], v[2] !== old[2], v[3] !== old[3], v[4] !== old[4],
    clip !== m.clip || (clip && v.slice(5).join(',') !== old.slice(5).join(','))];
  const values = ['\\pos(' + v[0] + ',' + v[1] + ')', '\\frz' + v[2], '\\fscx' + v[3], '\\fscy' + v[4],
    clip ? (m.inverse ? '\\iclip(' : '\\clip(') + v.slice(5).join(',') + ')' : ''];
  let text = m.text;
  for (let i = m.spans.length - 1; i >= 0; i--) {
    const span = m.spans[i];
    const j = tags.indexOf(span.name);
    if (j < 0 || !changed[j]) { continue; }
    if (!values[j] && text.charAt(span.start - 1) === '{' && text.charAt(span.end) === '}') {
      text = text.substring(0, span.start - 1) + text.substring(span.end + 1);
    } else {
      text = text.substring(0, span.start) + values[j] + text.substring(span.end);
    }
    changed[j] = false;
  }
  let prefix = '';
  for (let i = 0; i < tags.length; i++) { if (changed[i]) { prefix += values[i]; } }
  return prefix ? '{' + prefix + '}' + text : text;
}

export enum VisualMode { Position, Rotate, Scale, Clip }

// Pan offsets are in viewport units; avoid cumulative rounding by using the gesture-start values.
export function visualPan(mode: VisualMode, base: number[], x: number, y: number, dx: number, dy: number,
                          width: number, height: number, m: VisualModel, clip: boolean): number[] {
  const v = base.slice();
  if (width <= 0 || height <= 0) { return v; }
  const sx = m.width / width;
  const sy = m.height / height;
  if (mode === VisualMode.Position) {
    v[0] = Math.round((base[0] + dx * sx) * 10) / 10;
    v[1] = Math.round((base[1] + dy * sy) * 10) / 10;
  } else if (mode === VisualMode.Rotate) {
    v[2] = Math.round((base[2] + dx * 360 / width) * 10) / 10;
  } else if (mode === VisualMode.Scale) {
    const requested = Math.pow(2, 2 * (dx / width - dy / height));
    const factor = Math.min(2000 / Math.max(base[3], base[4]), requested);
    v[3] = Math.min(2000, Math.max(1, Math.round(base[3] * factor * 10) / 10));
    v[4] = Math.min(2000, Math.max(1, Math.round(base[4] * factor * 10) / 10));
  } else {
    // A corner drag fixes the opposite corner. Else draw a new box in any direction.
    const cx = Math.abs(base[5] / sx - x) <= Math.abs(base[7] / sx - x) ? 5 : 7;
    const cy = Math.abs(base[6] / sy - y) <= Math.abs(base[8] / sy - y) ? 6 : 8;
    const corner = clip && Math.abs(base[cx] / sx - x) <= 18 && Math.abs(base[cy] / sy - y) <= 18;
    const a = corner ? base[12 - cx] : Math.round(x * sx);
    const b = corner ? base[14 - cy] : Math.round(y * sy);
    const c = corner ? base[cx] + Math.round(dx * sx) : Math.round((x + dx) * sx);
    const d = corner ? base[cy] + Math.round(dy * sy) : Math.round((y + dy) * sy);
    v[5] = Math.min(a, c); v[6] = Math.min(b, d);
    v[7] = Math.max(a, c, v[5] + 1); v[8] = Math.max(b, d, v[6] + 1);
  }
  return v;
}
