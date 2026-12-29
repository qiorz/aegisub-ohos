/**
 * 幕刻 · 批量编辑与字幕质量检查（纯 ArkTS，可脱离设备测试）
 *
 * 本文件只依赖 NativeLine 类型，不持有 AegisubCore、不调用原生接口、不写文件、不修改入参。
 * 每个写操作都返回一份全新的全量 NativeLine[]，由调用方（提交事务层）决定如何提交或保存。
 *
 * 约定：
 *  - indices 是 lines 的 0 起行下标（与 UI 行号一致）；重复下标忽略，顺序无关。
 *  - 非整数或越界的行号直接抛 Error（消息为中文，可直接展示）。
 *  - 输入数组与其中每个 NativeLine 都不会被修改；返回的数组及其行对象与输入不共享引用。
 *  - 时间一律是整数毫秒，取值范围 0..MAX_ASS_TIME_MS（9:59:59.99，与 SubtitleText.LAST_ASS_MS 一致）。
 */

import { NativeLine } from './NativeTypes';

/** ASS 可表示的最大毫秒时间（9:59:59.99），与 SubtitleText.LAST_ASS_MS 一致。 */
export const MAX_ASS_TIME_MS: number = 35999990;

/** 时间平移的部位。 */
export enum ShiftPart {
  Both = 0,
  Start = 1,
  End = 2
}

/** 质量检查问题类别；issue.kind 直接等于这些字符串值。 */
export const QUALITY_BLANK: string = 'blank';
export const QUALITY_DURATION: string = 'duration';
export const QUALITY_SPEED: string = 'speed';
export const QUALITY_ORDER: string = 'order';
export const QUALITY_OVERLAP: string = 'overlap';

/** 默认阈值：最短 500ms、最长 10000ms、阅读速度 9 个加权字/秒。 */
export const DEFAULT_MIN_DURATION_MS: number = 500;
export const DEFAULT_MAX_DURATION_MS: number = 10000;
export const DEFAULT_MAX_CPS: number = 9;

export interface QualityOptions {
  /** 最短显示时长（毫秒），默认 500。 */
  minDurationMs?: number;
  /** 最长显示时长（毫秒），默认 10000。 */
  maxDurationMs?: number;
  /** 阅读速度上限（加权字/秒），默认 9。 */
  maxCps?: number;
}

export interface QualityIssue {
  /** QUALITY_BLANK / QUALITY_DURATION / QUALITY_SPEED / QUALITY_ORDER / QUALITY_OVERLAP。 */
  kind: string;
  /** 出问题的行下标（0 起）。 */
  index: number;
  /** 关联行下标；无关联时为 -1。 */
  related: number;
  /** 实测值：时长毫秒、重叠毫秒、阅读速度（字/秒）、时间提前毫秒数；blank 为 0。 */
  value: number;
  /** 可直接展示的中文说明。 */
  message: string;
}

interface ParsedText {
  /** 阅读量权重：非空白 CJK/全角/假名/谚文等 1，其他非空白字符 0.5；空白与绘图不计。 */
  weight: number;
  /** 是否存在非空白的绘图内容（{\pN} N != 0 到 {\p0} 或行尾）。 */
  hasDrawing: boolean;
}

interface RowAnalysis {
  parsed: ParsedText;
  validTime: boolean;
  renderable: boolean;
  textCue: boolean;
  timeProblem: string;
  orderRelated: number;
  orderValue: number;
}

interface TimedRow {
  index: number;
  start: number;
  end: number;
}

function cloneLine(line: NativeLine): NativeLine {
  return {
    id: line.id,
    comment: line.comment,
    layer: line.layer,
    marginL: line.marginL,
    marginR: line.marginR,
    marginV: line.marginV,
    start: line.start,
    end: line.end,
    style: line.style,
    actor: line.actor,
    effect: line.effect,
    text: line.text
  };
}

function cloneLines(lines: NativeLine[]): NativeLine[] {
  const copy: NativeLine[] = [];
  for (const line of lines) {
    copy.push(cloneLine(line));
  }
  return copy;
}

function checkedIndices(lines: NativeLine[], indices: number[]): number[] {
  const seen = new Set<number>();
  const result: number[] = [];
  for (const raw of indices) {
    if (!Number.isInteger(raw) || raw < 0 || raw >= lines.length) {
      throw new Error(`行号无效：${raw}（共 ${lines.length} 行）`);
    }
    if (!seen.has(raw)) {
      seen.add(raw);
      result.push(raw);
    }
  }
  result.sort((a: number, b: number): number => a - b);
  return result;
}

/**
 * 批量平移选中行的时间，返回全量新数组。
 *
 * part 决定平移起点、终点还是两者；负的 deltaMs 允许，只要每一行平移后的结果仍在
 * [0, MAX_ASS_TIME_MS] 内、结束时间仍晚于开始时间。任一行不满足就整批抛错，不会部分生效。
 * 不检查也不修正平移后与未选中行之间的重叠或行序，这些由各调用方/质量检查决定。
 * 选中的注释行同样平移；空选择或 deltaMs 为 0 时返回克隆后的原样数组。
 */
export function batchShiftTimes(lines: NativeLine[], indices: number[], deltaMs: number,
  part: ShiftPart = ShiftPart.Both): NativeLine[] {
  if (!Number.isInteger(deltaMs)) {
    throw new Error('时间平移量必须是整数毫秒');
  }
  if (part !== ShiftPart.Both && part !== ShiftPart.Start && part !== ShiftPart.End) {
    throw new Error('未知的时间平移部位');
  }
  const selected = checkedIndices(lines, indices);
  const result = cloneLines(lines);
  if (selected.length === 0 || deltaMs === 0) {
    return result;
  }
  for (const index of selected) {
    const line = result[index];
    let start = line.start;
    let end = line.end;
    if (part === ShiftPart.Both || part === ShiftPart.Start) {
      start += deltaMs;
    }
    if (part === ShiftPart.Both || part === ShiftPart.End) {
      end += deltaMs;
    }
    const row = index + 1;
    if (!Number.isInteger(start) || !Number.isInteger(end)) {
      throw new Error(`第 ${row} 行平移后的时间不是整数毫秒`);
    }
    if (start < 0) {
      throw new Error(`第 ${row} 行平移后的开始时间为负（${start} 毫秒）`);
    }
    if (end < 0) {
      throw new Error(`第 ${row} 行平移后的结束时间为负（${end} 毫秒）`);
    }
    if (start > MAX_ASS_TIME_MS || end > MAX_ASS_TIME_MS) {
      const worst = start > end ? start : end;
      throw new Error(`第 ${row} 行平移后的时间超出 ASS 上限（${worst} > ${MAX_ASS_TIME_MS} 毫秒）`);
    }
    if (end <= start) {
      throw new Error(`第 ${row} 行平移后结束时间不晚于开始时间（${start} → ${end} 毫秒）`);
    }
    line.start = start;
    line.end = end;
  }
  return result;
}

/**
 * 把选中行的样式字段统一改成 style，返回全量新数组。
 * style 不能为空/纯空白，也不能含英文逗号或换行（ASS 字段分隔符）；
 * 本函数不校验样式是否在文档样式表中。空选择返回克隆后的原样数组。
 */
export function batchSetStyle(lines: NativeLine[], indices: number[], style: string): NativeLine[] {
  if (style.trim().length === 0) {
    throw new Error('样式名不能为空');
  }
  if (/[,\r\n]/.test(style)) {
    throw new Error('样式名不能包含英文逗号或换行');
  }
  const selected = checkedIndices(lines, indices);
  const result = cloneLines(lines);
  for (const index of selected) {
    result[index].style = style;
  }
  return result;
}

/** 删除选中行，保留其余行的相对顺序，返回全量新数组。空选择返回克隆后的原样数组。 */
export function batchDeleteLines(lines: NativeLine[], indices: number[]): NativeLine[] {
  const selected = checkedIndices(lines, indices);
  if (selected.length === 0) {
    return cloneLines(lines);
  }
  const drop = new Set<number>();
  for (const index of selected) {
    drop.add(index);
  }
  const result: NativeLine[] = [];
  for (let i = 0; i < lines.length; i++) {
    if (!drop.has(i)) {
      result.push(cloneLine(lines[i]));
    }
  }
  return result;
}

function isWhitespaceCode(code: number): boolean {
  return code === 0x20 || code === 0x09 || code === 0x0A || code === 0x0D || code === 0x0B || code === 0x0C ||
    code === 0xA0 || code === 0x1680 || (code >= 0x2000 && code <= 0x200A) ||
    code === 0x2028 || code === 0x2029 || code === 0x202F || code === 0x205F || code === 0x3000 || code === 0xFEFF;
}

function isCjkCode(code: number): boolean {
  return (code >= 0x1100 && code <= 0x11FF) ||
    (code >= 0x2E80 && code <= 0x2FDF) ||
    (code >= 0x2FF0 && code <= 0x33FF) ||
    (code >= 0x3400 && code <= 0x4DBF) ||
    (code >= 0x4E00 && code <= 0x9FFF) ||
    (code >= 0xA000 && code <= 0xA4CF) ||
    (code >= 0xAC00 && code <= 0xD7AF) ||
    (code >= 0xF900 && code <= 0xFAFF) ||
    (code >= 0xFE30 && code <= 0xFE4F) ||
    (code >= 0xFF00 && code <= 0xFFEF) ||
    (code >= 0x20000 && code <= 0x3FFFF);
}

function codeWeight(code: number): number {
  if (isWhitespaceCode(code)) {
    return 0;
  }
  if (isCjkCode(code)) {
    return 1;
  }
  if (code > 0xFFFF) {
    return 1;
  }
  return 0.5;
}

/**
 * 把 ASS 原始文本解析成阅读量：去掉 {...} 覆盖块与绘图段；
 * 覆盖块外 \\N/\\n 是换行、\\h 是空格（均为空白，不计权重）；
 * 未闭合的 '{' 之后保守地不计阅读量。
 */
function parseText(text: string): ParsedText {
  text = text.replace(/\\[{}]/g, 'x').replace(/\u200B/g, ''); // SRT literal braces are visible, not ASS tags.
  let weight = 0;
  let hasDrawing = false;
  let drawing = false;
  let i = 0;
  const length = text.length;
  while (i < length) {
    if (text.charCodeAt(i) === 123) {
      const close = text.indexOf('}', i + 1);
      if (close < 0) {
        break;
      }
      const block = text.substring(i + 1, close);
      const switches = block.match(/\\p\d+/g);
      if (switches !== null && switches.length > 0) {
        drawing = Number(switches[switches.length - 1].substring(2)) !== 0;
      }
      i = close + 1;
      continue;
    }
    let next = text.indexOf('{', i);
    if (next < 0) {
      next = length;
    }
    if (drawing) {
      if (text.substring(i, next).trim().length > 0) {
        hasDrawing = true;
      }
      i = next;
      continue;
    }
    let j = i;
    while (j < next) {
      const code = text.charCodeAt(j);
      if (code === 92 && j + 1 < next) {
        const escaped = text.charCodeAt(j + 1);
        if (escaped === 78 || escaped === 110 || escaped === 104) {
          j += 2;
          continue;
        }
      }
      let cp = code;
      let step = 1;
      if (code >= 0xD800 && code <= 0xDBFF && j + 1 < next) {
        const low = text.charCodeAt(j + 1);
        if (low >= 0xDC00 && low <= 0xDFFF) {
          cp = (code - 0xD800) * 0x400 + (low - 0xDC00) + 0x10000;
          step = 2;
        }
      }
      weight += codeWeight(cp);
      j += step;
    }
    i = next;
  }
  return { weight: weight, hasDrawing: hasDrawing };
}

function isBoundarySpace(code: number): boolean {
  return code === 0x20 || code === 0x09 || code === 0x0A || code === 0x0D || code === 0xA0 || code === 0x3000;
}

function isEscapeLetter(code: number): boolean {
  return code === 78 || code === 110 || code === 104;
}

function trimLeadingSeparators(text: string): string {
  let i = 0;
  while (i < text.length) {
    const code = text.charCodeAt(i);
    if (code === 92 && i + 1 < text.length && isEscapeLetter(text.charCodeAt(i + 1))) {
      i += 2;
      continue;
    }
    if (isBoundarySpace(code)) {
      i++;
      continue;
    }
    break;
  }
  return text.substring(i);
}

function trimTrailingSeparators(text: string): string {
  let end = text.length;
  while (end > 0) {
    if (isEscapeLetter(text.charCodeAt(end - 1)) && end >= 2 && text.charCodeAt(end - 2) === 92) {
      end -= 2;
      continue;
    }
    if (isBoundarySpace(text.charCodeAt(end - 1))) {
      end--;
      continue;
    }
    break;
  }
  return text.substring(0, end);
}

function isHighSurrogate(code: number): boolean {
  return code >= 0xD800 && code <= 0xDBFF;
}

function isLowSurrogate(code: number): boolean {
  return code >= 0xDC00 && code <= 0xDFFF;
}

/** 返回空串表示 offset 可以安全切分；否则返回中文原因。 */
function cutProblem(text: string, offset: number): string {
  if (text.charCodeAt(offset - 1) === 92 && (text.charAt(offset) === '{' || text.charAt(offset) === '}')) {
    return '拆分位置不能位于转义字符内部';
  }
  text = text.replace(/\\[{}]/g, 'xx'); // Preserve offsets while skipping escaped braces.
  if (!Number.isInteger(offset) || offset < 0 || offset > text.length) {
    return '拆分位置超出字幕文本范围';
  }
  if (offset > 0 && offset < text.length &&
    isHighSurrogate(text.charCodeAt(offset - 1)) && isLowSurrogate(text.charCodeAt(offset))) {
    return '拆分位置不能拆开一个字符';
  }
  let drawing = false;
  let i = 0;
  while (i < text.length) {
    if (offset === i && drawing) {
      return '不能拆分绘图内容';
    }
    if (text.charCodeAt(i) === 123) {
      const close = text.indexOf('}', i + 1);
      const blockEnd = close < 0 ? text.length : close + 1;
      if (offset > i && offset < blockEnd) {
        return '拆分位置不能位于 {...} 样式标签内部';
      }
      if (close < 0) {
        break;
      }
      const switches = text.substring(i + 1, close).match(/\\p\d+/g);
      if (switches !== null && switches.length > 0) {
        drawing = Number(switches[switches.length - 1].substring(2)) !== 0;
      }
      i = blockEnd;
      continue;
    }
    let next = text.indexOf('{', i);
    if (next < 0) {
      next = text.length;
    }
    if (drawing && offset >= i && offset <= next) {
      return '不能拆分绘图内容';
    }
    if (offset > i && offset < next && offset > 0 && offset < text.length && text.charCodeAt(offset - 1) === 92) {
      const escaped = text.charCodeAt(offset);
      if (isEscapeLetter(escaped)) {
        return '拆分位置不能位于换行或空格控制符内部';
      }
    }
    i = next;
  }
  return '';
}

function freshLineId(lines: NativeLine[]): number {
  const used = new Set<number>();
  for (const line of lines) {
    used.add(line.id);
  }
  let id = -1;
  while (used.has(id)) {
    id--;
  }
  return id;
}

function autoSplitTime(start: number, end: number, leftWeight: number, rightWeight: number): number {
  const duration = end - start;
  if (duration < 20) { throw new Error('原行时长过短，拆分后每段至少需要 0.01 秒'); }
  const total = leftWeight + rightWeight;
  if (total <= 0) {
    throw new Error('拆分行没有可见文字');
  }
  let offset = Math.round((duration * leftWeight / total) / 10) * 10;
  if (offset < 10) {
    offset = 10;
  }
  if (offset > duration - 10) {
    offset = duration - 10;
  }
  // The minimum duration check ensures each side has at least one centisecond.
  return start + offset;
}

/**
 * 按用户文本位置拆分一行：offset 是 line.text 的 UTF-16 下标（与 ArkUI TextArea 光标一致）。
 * 返回全量新数组，原位置替换为两行（长度 +1）。
 *
 *  - offset 位于 {...} 标签、换行/空格控制符内部、代理对中间、或绘图处于开启状态时抛错；
 *  - 切分边界紧邻的空白与换行/空格控制符会被去掉；其余文本原样保留，标签留在各自一侧，
 *    不会自动为右侧补全左侧生效中的样式状态；
 *  - 拆完后两侧都必须仍有可见对白文字（绘图不算），否则抛错；
 *  - 左半保留原行 id 和原 start，右半使用未占用的负数占位 id（通常 -1；已占用则 -2…），
 *    提交事务插入后由内核分配真实 id；其余字段两半都沿用原行。
 *  - 原行必须满足 0 <= start < end <= MAX_ASS_TIME_MS。
 *  - splitTimeMs 省略时，按两侧可见文字权重（CJK 等 1，其他非空白 0.5）比例分配并对齐 10ms；
 *    原行不足 20ms 时拒绝自动拆分。指定时必须为整数且 start < t < end。
 */
export function splitLineAt(lines: NativeLine[], index: number, offset: number,
  splitTimeMs?: number): NativeLine[] {
  if (!Number.isInteger(index) || index < 0 || index >= lines.length) {
    throw new Error(`行号无效：${index}（共 ${lines.length} 行）`);
  }
  const line = lines[index];
  if (!Number.isInteger(line.start) || !Number.isInteger(line.end) || line.start < 0 ||
    line.end > MAX_ASS_TIME_MS || line.end <= line.start) {
    throw new Error('原行时间无效，无法拆分');
  }
  const text = line.text;
  const problem = cutProblem(text, offset);
  if (problem.length > 0) {
    throw new Error(problem);
  }
  const leftText = trimTrailingSeparators(text.substring(0, offset));
  const rightText = trimLeadingSeparators(text.substring(offset));
  const leftInfo = parseText(leftText);
  const rightInfo = parseText(rightText);
  if (leftInfo.weight <= 0) {
    throw new Error('拆分后左半没有可见文字，请把光标移到两段文字之间');
  }
  if (rightInfo.weight <= 0) {
    throw new Error('拆分后右半没有可见文字，请把光标移到两段文字之间');
  }
  let split = 0;
  if (splitTimeMs !== undefined) {
    if (!Number.isInteger(splitTimeMs)) {
      throw new Error('切分时间必须是整数毫秒');
    }
    if (splitTimeMs <= line.start || splitTimeMs >= line.end || splitTimeMs < 0 || splitTimeMs > MAX_ASS_TIME_MS) {
      throw new Error(`切分时间必须晚于开始时间且早于结束时间（${line.start} < 切分 < ${line.end}）`);
    }
    split = splitTimeMs;
  } else {
    split = autoSplitTime(line.start, line.end, leftInfo.weight, rightInfo.weight);
  }
  const first = cloneLine(line);
  first.text = leftText;
  first.end = split;
  const second = cloneLine(line);
  second.id = freshLineId(lines);
  second.text = rightText;
  second.start = split;
  const result: NativeLine[] = [];
  for (let i = 0; i < index; i++) {
    result.push(cloneLine(lines[i]));
  }
  result.push(first);
  result.push(second);
  for (let i = index + 1; i < lines.length; i++) {
    result.push(cloneLine(lines[i]));
  }
  return result;
}

/**
 * 合并连续选中的行：indices 至少 2 个，排序去重后必须连续；合并后占第一行的位置。
 *  - 文本：每段去掉首尾空白与换行/空格控制符，跳过空段，用换行控制符连接；
 *  - 时间：取所选行最早的 start 和最晚的 end（每行自身时间必须有效）；
 *  - 元数据：全部沿用所选第一行（id、style、actor、effect、layer、边距、comment 等）；
 *  - 注释行与对白行不能混合合并；样式/层不同不拒绝，但以第一行为准（调用方可在 UI 先提示）。
 */
export function mergeConsecutiveLines(lines: NativeLine[], indices: number[]): NativeLine[] {
  if (indices.length < 2) {
    throw new Error('至少选择两行才能合并');
  }
  const selected = checkedIndices(lines, indices);
  if (selected.length < 2) {
    throw new Error('至少选择两行才能合并');
  }
  for (let i = 1; i < selected.length; i++) {
    if (selected[i] !== selected[i - 1] + 1) {
      throw new Error('只能合并连续的字幕行');
    }
  }
  const first = lines[selected[0]];
  for (const index of selected) {
    const line = lines[index];
    if (line.comment !== first.comment) {
      throw new Error('注释行与对白行不能合并');
    }
    if (!Number.isInteger(line.start) || !Number.isInteger(line.end) || line.start < 0 ||
      line.end > MAX_ASS_TIME_MS || line.end <= line.start) {
      throw new Error(`第 ${index + 1} 行时间无效，无法合并`);
    }
  }
  let start = first.start;
  let end = first.end;
  for (const index of selected) {
    const line = lines[index];
    if (line.start < start) {
      start = line.start;
    }
    if (line.end > end) {
      end = line.end;
    }
  }
  if (end <= start || start < 0 || end > MAX_ASS_TIME_MS) {
    throw new Error('合并后的时间范围无效');
  }
  const parts: string[] = [];
  for (const index of selected) {
    const trimmed = trimTrailingSeparators(trimLeadingSeparators(lines[index].text));
    if (trimmed.length > 0) {
      parts.push(trimmed);
    }
  }
  const merged = cloneLine(first);
  merged.text = parts.join('\\N');
  merged.start = start;
  merged.end = end;
  const result: NativeLine[] = [];
  for (let i = 0; i < selected[0]; i++) {
    result.push(cloneLine(lines[i]));
  }
  result.push(merged);
  for (let i = selected[selected.length - 1] + 1; i < lines.length; i++) {
    result.push(cloneLine(lines[i]));
  }
  return result;
}

/**
 * 字幕质量检查（纯读取，不修改入参）。按行下标升序返回问题；同一行内顺序为：
 * 时间无效 -> 空白 -> 时长过短/过长 -> 阅读速度 -> 顺序 -> 重叠。
 *
 * 规则：
 *  - 注释行（comment=true）完全跳过。
 *  - 非注释行：时间必须是整数毫秒、0 <= start < end <= MAX_ASS_TIME_MS，否则报 duration；
 *    这类行不参与顺序与重叠检查。
 *  - 解析 ASS 原始文本：去掉 {...} 覆盖块；控制符换行/空格不计文字；绘图段（p 参数非 0 至
 *    关闭或行尾）不计文字；没有可见文字且没有非空绘图 => blank。
 *  - 有可见文字的行（含绘图+文字）：时长低于 minDurationMs 或高于 maxDurationMs 报 duration；
 *    阅读速度 = 加权字数 / 秒数，超过 maxCps 报 speed。纯绘图行不检查时长与速度。
 *  - 顺序：所有非注释、时间有效且可渲染（有文字或绘图）的行，按行序 start 不得小于此前
 *    最大 start；否则报 order，related 为产生最大 start 的行，value 为提前的毫秒数。
 *  - 重叠：仅对同 layer 且同 style 的可渲染行检查时间交叠（不同层或不同样式视为有意
 *    叠加/双语，不报）；按行号顺序、用树状数组按 start 前缀维护最大 end，O(n log n)。
 *    每行最多报一条 overlap：related 为一个较早行（行号较小），主行为当前行；凡是与
 *    更早的行发生交叠的行都会报一条。重叠严格大于 0 才报，首尾相接不算。
 */
export function checkSubtitleQuality(lines: NativeLine[], options?: QualityOptions): QualityIssue[] {
  let minDuration = DEFAULT_MIN_DURATION_MS;
  let maxDuration = DEFAULT_MAX_DURATION_MS;
  let maxCps = DEFAULT_MAX_CPS;
  if (options !== undefined) {
    if (options.minDurationMs !== undefined) {
      minDuration = options.minDurationMs;
    }
    if (options.maxDurationMs !== undefined) {
      maxDuration = options.maxDurationMs;
    }
    if (options.maxCps !== undefined) {
      maxCps = options.maxCps;
    }
  }
  if (!Number.isFinite(minDuration) || minDuration < 0) {
    throw new Error('最短时长阈值无效');
  }
  if (!Number.isFinite(maxDuration) || maxDuration < minDuration) {
    throw new Error('最长时长阈值无效');
  }
  if (!Number.isFinite(maxCps) || maxCps <= 0) {
    throw new Error('阅读速度阈值无效');
  }
  const rows: RowAnalysis[] = [];
  const groups = new Map<string, TimedRow[]>();
  const groupKeys: string[] = [];
  let maxStart = -1;
  let maxIndex = -1;
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    const row: RowAnalysis = {
      parsed: { weight: 0, hasDrawing: false },
      validTime: false,
      renderable: false,
      textCue: false,
      timeProblem: '',
      orderRelated: -1,
      orderValue: 0
    };
    if (!line.comment) {
      const parsed = parseText(line.text);
      row.parsed = parsed;
      const integerTimes = Number.isInteger(line.start) && Number.isInteger(line.end);
      const ordered = line.end > line.start;
      const inRange = line.start >= 0 && line.end <= MAX_ASS_TIME_MS;
      if (!integerTimes) {
        row.timeProblem = `时间不是整数毫秒（${line.start} → ${line.end}）`;
      } else if (!ordered) {
        row.timeProblem = `结束时间不晚于开始时间（${line.start} → ${line.end}）`;
      } else if (!inRange) {
        row.timeProblem = `时间超出 ASS 可表示范围（${line.start} → ${line.end}）`;
      }
      row.validTime = row.timeProblem.length === 0;
      row.renderable = row.validTime && (parsed.weight > 0 || parsed.hasDrawing);
      row.textCue = row.validTime && parsed.weight > 0;
      if (row.renderable) {
        if (maxIndex >= 0 && line.start < maxStart) {
          row.orderRelated = maxIndex;
          row.orderValue = maxStart - line.start;
        } else if (maxIndex < 0 || line.start > maxStart) {
          maxStart = line.start;
          maxIndex = i;
        }
      }
      if (row.renderable) {
        const key = line.layer + '|' + line.style;
        let group = groups.get(key);
        if (group === undefined) {
          group = [];
          groups.set(key, group);
          groupKeys.push(key);
        }
        group.push({ index: i, start: line.start, end: line.end });
      }
    }
    rows.push(row);
  }
  const overlapRelated: number[] = [];
  const overlapValue: number[] = [];
  for (let i = 0; i < lines.length; i++) {
    overlapRelated.push(-1);
    overlapValue.push(0);
  }
  for (const key of groupKeys) {
    const group = groups.get(key);
    if (group === undefined) {
      continue;
    }
    // group 构建时按行号升序推入，所以遍历顺序就是行号顺序，后处理的行号总是更大。
    // 用树状数组（Fenwick）在 start 坐标前缀上维护“已处理行（行号较小）的最大 end”：
    // 对当前行查询所有 start < end 的较早行里 end 最大的一行；若其 end > start 即重叠。
    // 每个与更早行重叠的行恰好报一条，不会漏报，也不做两两全量比较。
    // 复杂度：坐标排序 O(m log m) + 每行查询/插入 O(log m)，全表 O(n log n)。
    const sortedStarts: number[] = [];
    for (const item of group) {
      sortedStarts.push(item.start);
    }
    sortedStarts.sort((a: number, b: number): number => a - b);
    const uniqueStarts: number[] = [];
    for (const value of sortedStarts) {
      if (uniqueStarts.length === 0 || uniqueStarts[uniqueStarts.length - 1] !== value) {
        uniqueStarts.push(value);
      }
    }
    const size = uniqueStarts.length;
    const treeEnd: number[] = [];
    const treeIndex: number[] = [];
    for (let k = 0; k <= size; k++) {
      treeEnd.push(-1);
      treeIndex.push(-1);
    }
    for (const current of group) {
      let low = 0;
      let high = size;
      while (low < high) {
        const mid = Math.floor((low + high) / 2);
        if (uniqueStarts[mid] < current.end) {
          low = mid + 1;
        } else {
          high = mid;
        }
      }
      let bestEnd = -1;
      let bestIndex = -1;
      let cursor = low;
      while (cursor > 0) {
        if (treeEnd[cursor] > bestEnd) {
          bestEnd = treeEnd[cursor];
          bestIndex = treeIndex[cursor];
        }
        cursor -= cursor & -cursor;
      }
      if (bestEnd > current.start && bestIndex >= 0) {
        const partner = lines[bestIndex];
        const overlap = Math.min(current.end, bestEnd) - Math.max(current.start, partner.start);
        if (overlap > 0) {
          overlapValue[current.index] = overlap;
          overlapRelated[current.index] = bestIndex;
        }
      }
      // 把当前行插入其 start 坐标；只在 end 更大时覆盖（end 相同保留行号较小者）。
      low = 0;
      high = size;
      while (low < high) {
        const mid = Math.floor((low + high) / 2);
        if (uniqueStarts[mid] < current.start) {
          low = mid + 1;
        } else {
          high = mid;
        }
      }
      let position = low + 1;
      while (position <= size) {
        if (current.end > treeEnd[position]) {
          treeEnd[position] = current.end;
          treeIndex[position] = current.index;
        }
        position += position & -position;
      }
    }
  }
  const issues: QualityIssue[] = [];
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    const row = rows[i];
    if (line.comment) {
      continue;
    }
    if (row.timeProblem.length > 0) {
      issues.push({
        kind: QUALITY_DURATION, index: i, related: -1, value: line.end - line.start, message: row.timeProblem
      });
    }
    if (row.parsed.weight <= 0 && !row.parsed.hasDrawing) {
      issues.push({
        kind: QUALITY_BLANK, index: i, related: -1, value: 0, message: '空白字幕：没有可见文字'
      });
    }
    if (row.textCue) {
      const duration = line.end - line.start;
      if (duration < minDuration) {
        issues.push({
          kind: QUALITY_DURATION, index: i, related: -1, value: duration,
          message: `时长 ${duration} 毫秒，少于 ${minDuration} 毫秒`
        });
      } else if (duration > maxDuration) {
        issues.push({
          kind: QUALITY_DURATION, index: i, related: -1, value: duration,
          message: `时长 ${duration} 毫秒，超过 ${maxDuration} 毫秒`
        });
      }
      if (row.parsed.weight * 1000 > maxCps * duration) {
        const cps = Math.round((row.parsed.weight * 1000 / duration) * 100) / 100;
        issues.push({
          kind: QUALITY_SPEED, index: i, related: -1, value: cps,
          message: `阅读速度 ${cps} 字/秒，超过上限 ${maxCps} 字/秒`
        });
      }
    }
    if (row.orderRelated >= 0) {
      issues.push({
        kind: QUALITY_ORDER, index: i, related: row.orderRelated, value: row.orderValue,
        message: `开始时间早于第 ${row.orderRelated + 1} 行 ${row.orderValue} 毫秒，时间顺序异常`
      });
    }
    if (overlapRelated[i] >= 0) {
      issues.push({
        kind: QUALITY_OVERLAP, index: i, related: overlapRelated[i], value: overlapValue[i],
        message: `与第 ${overlapRelated[i] + 1} 行重叠 ${overlapValue[i]} 毫秒（同层同一样式）`
      });
    }
  }
  return issues;
}
