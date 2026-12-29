// @file SrtImport.ets
// @brief Safe SubRip (.srt) decoding and conversion into the ASS document model.
//
// Why this layer exists:
//   The native SRT reader only recognises BOM-based encodings, accepts just the
//   comma millisecond form and copies literal '{' / '\' sequences into ASS text
//   without escaping.  Importing through that reader would mis-decode GBK/Big5/
//   Shift_JIS/EUC-KR files, reject dot-decimal timestamps and could silently lose
//   user text through ASS override parsing.
//
//   This file does the decoding and parsing in ArkTS and emits a complete ASS
//   script.  DocumentStore only ever hands that generated ASS (never the original
//   SRT) to AegisubCore, so the editor, save-as ASS and SRT export all work on the
//   normal ASS path and the source file stays untouched.

import { util } from '@kit.ArkTS';

/// Largest timestamp expressible by Aegisub's 10-hour ASS time range (centiseconds).
const MAX_SRT_MS: number = 35999990;
const ZERO_WIDTH: string = '\u200B';
// Small frequency sets used only to break ties between plausible legacy code pages.
// They matter for very short cues (for example GBK '你好' is also valid EUC-KR).
const COMMON_HAN: string =
  '的一是不了在人有我他这个們中來上大為和國地到以說時要就出會可也你對生能而子那得於著下自之年過發後作裡用道行所然家種事成方多經麼去法學如都同現當沒動面起看定天分還進好小部其些主樣理心她本前開但因只從想實日軍者意無力它與長把機十民第公此已工使情明性知全三又關點正業外將兩高間由問很最重並物手應戰向頭文體政美相見被利什二等產或新己制身果加西斯月話合回特代內信表化老給世位次度門任常先前海通教兒原東聲提立及比員解水名真論處走義各入幾口認條平系氣題活爾更別打女變四神總何電數安少報才結反受目太量再感建務做接必場件計管期市直德資命山金指克許統區保至隊形社便空決治展馬科司五基眼書非則聽白卻界達光放強即像難且權思王象完設式色路記南品住告類求據程北邊死張該交規萬取拉格望覺術領共確傳師觀清今切院讓識候帶導爭運笑飛風步改收根幹造言聯持組每濟車親極林服快辦議往元英士證近失轉夫令準布始怎呢存未遠叫臺單影具羅字愛擊流備兵連調深商算質團集百需價花黨華城石級整府離況亞請技際約示復病息究線似官火斷精滿支視消越器容照須九增研寫稱企八功嗎包片史委乎查輕易早曾除農找裝廣顯吧阿李標談吃圖念六引歷首醫局突專費號盡另周較註語僅考落青隨選列武紅響雖推勢參希古眾構房半節土投某案黑維革劃敵致陳律足態護七興派孩驗責營星夠章音跟志底站嚴巴例防族供效續施留講型料終答緊黃絕奇察母京段依批群項故按河米圍江織害鬥雙境客紀採舉殺攻父蘇密低朝友訴止細願千值仍男錢破網熱助倒育屬坐帝限船臉職速刻樂否剛威毛狀率甚獨球般普怕彈校苦創假久錯承印晚蘭試股拿腦預誰益陽若哪微尼繼送急血驚傷素藥適波夜省初喜衛源食險待述陸習置居勞財環排福納歡雷警獲模充負雲停木遊龍樹疑層冷洲衝射略範竟句室異激漢村哈策演簡卡罪判擔州靜退既衣您宗積餘痛檢差富靈協角佔配徵修皮揮勝降階審沉堅善媽劉讀啊超免壓銀買皇養伊懷執副亂抗犯追幫宣佛歲航優怪香田鐵控稅左右份穿藝背陣草腳概惡塊頓敢守酒島托央戶烈洋哥索胡款靠評版寶座釋景顧弟登貨互付伯慢歐換聞危忙核暗姐介壞討麗良序升監臨亮露永呼味野架域沙掉括艦魚雜誤灣吉減編楚肯測敗屋跑夢散溫困劍漸封救貴槍缺樓縣尚毫移娘朋畫班智亦耳恩短掌恐遺固席松秘謝魯遇康慮幸均銷鐘詩藏趕劇票損忽巨炮舊端探湖錄葉春鄉附吸予禮港雨呀板庭婦歸睛飯額含順輸搖招婚脫補謂督毒油療旅澤材滅逐莫筆亡鮮詞聖擇尋廠睡博勒煙授諾倫岸奧唐賣俄炸載洛健堂旁宮喝借君禁陰園謀避抓榮姑孫逃牙束跳頂玉鎮雪午練迫爺篇肉嘴館遍凡礎洞卷坦牛寧紙諸訓私莊祖絲翻暴森塔默握戲隱熟骨訪弱蒙歌店鬼軟典欲薩夥遭盤爸擴蓋弄雄穩忘億刺擁徒姆楊齊賽趣曲刀床迎冰虛玩析窗醒妻透購替塞努休虎揚途侵刑綠兄迅套貿畢唯谷輪庫跡尤競街促延震棄甲偉麻川申緩潛閃售燈針哲絡抵朱埃抱鼓植純夏忍頁傑築折鄭貝尊吳秀混臣雅振染盛怒舞圓搞狂措姓殘秋培迷誠寬宇猛擺梅毀伸摩盟末乃悲拍丁趙硬麥蔣操耶阻訂彩抽贊魔紛沿喊違妹浪匯幣豐藍殊獻桌啦瓦萊援譯奪汽燒距裁偏符勇觸課敬哭懂牆召罰俠廳拜巧側韓冒債曼融慣享戴童猶乘掛獎紹厚縱障訊涉徹刊丈爆烏役描洗瑪患妙鏡唱煩簽仙彼弗症仿傾牌陷鳥轟咱菜閉奮慶撤淚茶疾緣播朗杜奶季丹狗尾儀偷奔珠蟲駐孔宜艾橋淡翼恨繁寒伴嘆旦愈潮糧縮罷聚徑恰挑袋灰捕徐珍幕映裂泰隔啟尖忠累炎暫估泛荒償橫拒憶孤鼻鬧羊呆厲衡胞零窮舍碼赫婆魂災洪腿膽津俗辯胸曉勁貧仁偶輯邦恢賴圈摸仰潤堆碰艇稍遲輛廢淨凶署壁御奉旋冬礦抬蛋晨伏吹雞倍糊秦盾杯租騎乏隆診奴攝喪污渡旗甘耐憑扎搶緒粗肩梁幻菲皆碎宙叔岩蕩綜爬荷悉蒂返井壯薄悄掃敏礙殖詳迪矛霍允幅撒剩顆罵賞液番箱貼漫酸郎腰舒眉憂浮辛戀餐嚇挺勵辭艘鍵伍峰尺昨黎輩貫偵滑券崇擾憲繞趨慈喬閱汗枝拖墨脅插箭臘粉泥氏拔騙鳳';
const COMMON_HANGUL: string = '이다는은의에하가고지를로사아나야어게도만한있없것수거보않되겠들그저우리너무잘내영화자막국말안녕세요감합랑좋시같생각정진금여기하지만때문입법니습계';

export interface DecodedSubtitle {
  text: string;
  encoding: string;
}

export interface SrtCue {
  /// Cue number found in the file (or its 1-based position when numbering is absent).
  index: number;
  start: number;
  end: number;
  /// Plain cue text; lines are separated by '\n'.
  text: string;
}

interface TextStats {
  han: number;
  kana: number;
  hangul: number;
  full: number;
  halfKana: number;
  privateUse: number;
  latin: number;
  odd: number;
  control: number;
  replacement: number;
  commonHan: number;
  commonHangul: number;
}

interface DecodedCandidate {
  encoding: string;
  text: string;
  score: number;
}

interface FontAttribs {
  face: string;
  size: string;
  color: string;
}

function codePointToString(cp: number): string {
  if (cp <= 0xFFFF) { return String.fromCharCode(cp); }
  const v = cp - 0x10000;
  return String.fromCharCode(0xD800 + Math.floor(v / 0x400), 0xDC00 + (v % 0x400));
}

function decodeWith(encoding: string, bytes: Uint8Array, fatal: boolean): string {
  const options: util.TextDecoderOptions = { fatal: fatal, ignoreBOM: true };
  const decoder = util.TextDecoder.create(encoding, options);
  return decoder.decodeToString(bytes);
}

function decodeUtf32(bytes: Uint8Array, littleEndian: boolean): string {
  if (bytes.length % 4 !== 0) { throw new Error('UTF-32 文件长度损坏'); }
  let out = '';
  for (let i = 0; i < bytes.length; i += 4) {
    let cp = 0;
    if (littleEndian) {
      cp = (bytes[i] | (bytes[i + 1] << 8) | (bytes[i + 2] << 16) | (bytes[i + 3] << 24)) >>> 0;
    } else {
      cp = ((bytes[i] << 24) | (bytes[i + 1] << 16) | (bytes[i + 2] << 8) | bytes[i + 3]) >>> 0;
    }
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { throw new Error('UTF-32 包含无效字符'); }
    out += codePointToString(cp);
  }
  return out;
}

// UTF-16 without a BOM is still common in Windows-authored subtitle files.  ASCII
// timestamps and newlines make the zero high byte easy to spot without guessing.
function guessUtf16(bytes: Uint8Array): string {
  if (bytes.length < 4 || bytes.length % 2 !== 0) { return ''; }
  const limit = Math.min(bytes.length, 4096);
  let evenZero = 0;
  let oddZero = 0;
  for (let i = 0; i < limit; i++) {
    if (bytes[i] !== 0) { continue; }
    if (i % 2 === 0) { evenZero++; } else { oddZero++; }
  }
  const pairs = limit / 2;
  if (oddZero > pairs * 0.15 && evenZero < pairs * 0.03) { return 'utf-16le'; }
  if (evenZero > pairs * 0.15 && oddZero < pairs * 0.03) { return 'utf-16be'; }
  return '';
}

function normalizeDecoded(text: string): string {
  let value = text;
  if (value.length > 0 && value.charCodeAt(0) === 0xFEFF) { value = value.substring(1); }
  value = value.replace(/\r\n/g, '\n').replace(/\r/g, '\n');
  value = value.replace(/\u0000/g, '');
  return value;
}

function statText(text: string): TextStats {
  const stats: TextStats = { han: 0, kana: 0, hangul: 0, full: 0, halfKana: 0, privateUse: 0,
    latin: 0, odd: 0, control: 0, replacement: 0, commonHan: 0, commonHangul: 0 };
  for (let i = 0; i < text.length; i++) {
    const code = text.charCodeAt(i);
    if (code >= 0xD800 && code <= 0xDBFF && i + 1 < text.length) {
      const next = text.charCodeAt(i + 1);
      if (next >= 0xDC00 && next <= 0xDFFF) { i++; }
      continue;
    }
    if (code >= 0xFF61 && code <= 0xFF9F) {
      stats.halfKana++;
    } else if (code === 0x3000 || (code >= 0x3000 && code <= 0x303F) ||
      (code >= 0xFF00 && code <= 0xFF60) || (code >= 0xFFE0 && code <= 0xFFEF)) {
      stats.full++;
    } else if ((code >= 0x4E00 && code <= 0x9FFF) || (code >= 0x3400 && code <= 0x4DBF) ||
      (code >= 0xF900 && code <= 0xFAFF)) {
      stats.han++;
      if (COMMON_HAN.indexOf(text.charAt(i)) >= 0) { stats.commonHan++; }
    } else if (code >= 0x3040 && code <= 0x30FF) {
      stats.kana++;
    } else if (code >= 0xAC00 && code <= 0xD7A3) {
      stats.hangul++;
      if (COMMON_HANGUL.indexOf(text.charAt(i)) >= 0) { stats.commonHangul++; }
    } else if (code >= 0xE000 && code <= 0xF8FF) {
      stats.privateUse++;
    } else if (code === 0xFFFD) {
      stats.replacement++;
    } else if ((code < 0x20 && code !== 9 && code !== 10 && code !== 13) || (code >= 0x7F && code <= 0x9F)) {
      stats.control++;
    } else if ((code >= 0xC0 && code <= 0x24F) || (code >= 0x2000 && code <= 0x206F)) {
      stats.latin++;
    } else if (code > 0x7F) {
      stats.odd++;
    }
  }
  return stats;
}

function scoreCandidate(encoding: string, stats: TextStats): number {
  let score = stats.han * 1 + stats.commonHan * 2 + stats.kana * 2 + stats.hangul
    + stats.commonHangul * 2 + stats.full * 3
    - stats.privateUse * 8 - stats.halfKana * 1 - stats.latin * 0.2
    - stats.odd * 1.5 - stats.control * 20 - stats.replacement * 20;
  if (encoding === 'shift_jis') { score += stats.kana * 2; }
  if (encoding === 'euc-kr') { score += stats.hangul - Math.min(stats.han, stats.hangul) * 4; }
  return score;
}

function adjacentHighBytes(bytes: Uint8Array): number {
  let pairs = 0;
  for (let i = 0; i + 1 < bytes.length; i++) {
    if (bytes[i] >= 0x80 && bytes[i + 1] >= 0x80) { pairs++; }
  }
  return pairs;
}

/// Decode raw SRT bytes to Unicode text.  BOMs, UTF-8, UTF-16/32 and the common
/// legacy CJK code pages are supported; the returned encoding is for diagnostics.
export function decodeSrtBytes(bytes: Uint8Array): DecodedSubtitle {
  if (bytes.length === 0) { return { text: '', encoding: 'utf-8' }; }
  const b0 = bytes[0];
  const b1 = bytes.length > 1 ? bytes[1] : -1;
  const b2 = bytes.length > 2 ? bytes[2] : -1;
  const b3 = bytes.length > 3 ? bytes[3] : -1;
  if (b0 === 0xFF && b1 === 0xFE && b2 === 0x00 && b3 === 0x00) {
    return { text: normalizeDecoded(decodeUtf32(bytes.slice(4), true)), encoding: 'utf-32le' };
  }
  if (b0 === 0x00 && b1 === 0x00 && b2 === 0xFE && b3 === 0xFF) {
    return { text: normalizeDecoded(decodeUtf32(bytes.slice(4), false)), encoding: 'utf-32be' };
  }
  if (b0 === 0xEF && b1 === 0xBB && b2 === 0xBF) {
    try {
      const text = normalizeDecoded(decodeWith('utf-8', bytes.slice(3), true));
      if (text.indexOf('\uFFFD') >= 0) { throw new Error('bad utf-8'); }
      return { text: text, encoding: 'utf-8' };
    } catch {
      throw new Error('SRT 文件带有 UTF-8 BOM，但内容不是有效的 UTF-8');
    }
  }
  if (b0 === 0xFF && b1 === 0xFE) {
    try {
      const text = normalizeDecoded(decodeWith('utf-16le', bytes.slice(2), true));
      if (text.indexOf('\uFFFD') >= 0) { throw new Error('bad utf-16le'); }
      return { text: text, encoding: 'utf-16le' };
    } catch {
      throw new Error('SRT 文件带有 UTF-16LE BOM，但内容损坏');
    }
  }
  if (b0 === 0xFE && b1 === 0xFF) {
    try {
      const text = normalizeDecoded(decodeWith('utf-16be', bytes.slice(2), true));
      if (text.indexOf('\uFFFD') >= 0) { throw new Error('bad utf-16be'); }
      return { text: text, encoding: 'utf-16be' };
    } catch {
      throw new Error('SRT 文件带有 UTF-16BE BOM，但内容损坏');
    }
  }
  const utf16 = guessUtf16(bytes);
  if (utf16.length > 0) {
    try {
      const text = normalizeDecoded(decodeWith(utf16, bytes, true));
      if (text.length > 0 && text.indexOf('\uFFFD') < 0) { return { text: text, encoding: utf16 }; }
    } catch {
      // Fall through to the UTF-8 and legacy readers.
    }
  }
  try {
    const strict = normalizeDecoded(decodeWith('utf-8', bytes, true));
    if (strict.indexOf('\uFFFD') < 0) { return { text: strict, encoding: 'utf-8' }; }
  } catch {
    // Not UTF-8: try the legacy code pages below.
  }
  const encodings: string[] = ['gb18030', 'big5', 'shift_jis', 'euc-kr'];
  let best: DecodedCandidate | null = null;
  for (const encoding of encodings) {
    try {
      const decoded = decodeWith(encoding, bytes, true);
      if (decoded.indexOf('\uFFFD') >= 0) { continue; }
      const candidate: DecodedCandidate = {
        encoding: encoding,
        text: decoded,
        score: scoreCandidate(encoding, statText(decoded))
      };
      if (best === null || candidate.score > best.score) { best = candidate; }
    } catch {
      // This code page cannot represent the byte stream.
    }
  }
  const adjacent = adjacentHighBytes(bytes);
  const cjkPlausible = best !== null && best.score > 0 && (best.score >= 4 || adjacent >= 2);
  if (cjkPlausible && best !== null) {
    return { text: normalizeDecoded(best.text), encoding: best.encoding };
  }
  try {
    const latin = normalizeDecoded(decodeWith('windows-1252', bytes, true));
    const latinStats = statText(latin);
    if (best === null || latinStats.control === 0 || best.score <= 0) {
      return { text: latin, encoding: 'windows-1252' };
    }
  } catch {
    // Fall through to the best CJK candidate.
  }
  if (best !== null) {
    return { text: normalizeDecoded(best.text), encoding: best.encoding };
  }
  throw new Error('无法识别 SRT 文件编码，请另存为 UTF-8 后重试');
}

function pad2(value: number): string {
  return value.toString().padStart(2, '0');
}

function formatAssTime(ms: number): string {
  // ASS stores centiseconds.  Round once here; the native model exposes centisecond times.
  const cs = Math.round(ms / 10);
  const h = Math.floor(cs / 360000);
  const m = Math.floor(cs / 6000) % 60;
  const s = Math.floor(cs / 100) % 60;
  const c = cs % 100;
  return h + ':' + pad2(m) + ':' + pad2(s) + '.' + pad2(c);
}

function parseTimestamp(hours: string, minutes: string, seconds: string, fraction: string): number {
  const h = Number(hours);
  const m = Number(minutes);
  const s = Number(seconds);
  if (!Number.isFinite(h) || !Number.isFinite(m) || !Number.isFinite(s)) { return -1; }
  if (m > 59 || s > 59) { return -1; }
  const ms = ((h * 60 + m) * 60 + s) * 1000 + Number(fraction.padEnd(3, '0'));
  if (!Number.isFinite(ms) || ms < 0 || ms > MAX_SRT_MS) { return -1; }
  return ms;
}

const TIMING_PATTERN = /^\s*(\d{1,3}):(\d{1,2}):(\d{1,2})[,.](\d{1,3})\s*-->\s*(\d{1,3}):(\d{1,2}):(\d{1,2})[,.](\d{1,3})(?:\s+.*)?$/;

function isNumericLine(line: string): boolean {
  return /^\s*\d+\s*$/.test(line);
}

function cleanBodyLine(line: string): string {
  let value = line.replace(/\u0000/g, '');
  value = value.replace(/[\u0000-\u0008\u000B\u000C\u000E-\u001F\u007F]/g, '');
  return value.trim();
}

/// Parse SubRip text into cues.  Tolerates BOMs (already stripped by the decoder),
/// CRLF/CR/LF, dot or comma milliseconds, 1-3 fractional digits, optional cue
/// numbers, missing trailing newlines, blank text lines inside a cue, and cues
/// that follow each other without a blank separator.
export function parseSrt(source: string): SrtCue[] {
  const text = normalizeDecoded(source);
  if (text.trim().length === 0) { throw new Error('SRT 文件为空'); }
  const lines: string[] = text.split('\n');
  const timingLines: number[] = [];
  for (let i = 0; i < lines.length; i++) {
    if (TIMING_PATTERN.test(lines[i])) { timingLines.push(i); }
    else if (/^\s*\d+:\d+:[^\n]*-->/.test(lines[i])) {
      throw new Error('第 ' + (i + 1) + ' 行时间轴格式不正确，应为 00:00:01,000 --> 00:00:02,000');
    }
  }
  if (timingLines.length === 0) {
    for (let i = 0; i < lines.length; i++) {
      if (lines[i].indexOf('-->') >= 0) {
        throw new Error('第 ' + (i + 1) + ' 行时间轴格式不正确，应为 00:00:01,000 --> 00:00:02,000');
      }
    }
    throw new Error('没有找到 SRT 时间轴（形如 00:00:01,000 --> 00:00:02,000）');
  }
  const cues: SrtCue[] = [];
  for (let k = 0; k < timingLines.length; k++) {
    const lineNo = timingLines[k];
    const nextLineNo = k + 1 < timingLines.length ? timingLines[k + 1] : lines.length;
    const match = TIMING_PATTERN.exec(lines[lineNo]);
    if (match === null) { continue; }
    const start = parseTimestamp(match[1], match[2], match[3], match[4]);
    const end = parseTimestamp(match[5], match[6], match[7], match[8]);
    const cueNo = cues.length + 1;
    if (start < 0 || end < 0) {
      throw new Error('第 ' + cueNo + ' 条字幕时间格式或范围不正确（最长 09:59:59,990）');
    }
    if (end < start) { throw new Error('第 ' + cueNo + ' 条字幕结束时间早于开始时间'); }
    let index = cueNo;
    if (lineNo > 0 && isNumericLine(lines[lineNo - 1])) {
      index = Number(lines[lineNo - 1].trim());
    }
    let body = lines.slice(lineNo + 1, nextLineNo);
    let endPos = body.length;
    while (endPos > 0 && body[endPos - 1].trim() === '') { endPos--; }
    if (k + 1 < timingLines.length && endPos > 0 && isNumericLine(body[endPos - 1])) {
      const numeric = Number(body[endPos - 1].trim());
      const blankBefore = endPos >= 2 && body[endPos - 2].trim() === '';
      // A bare number can be the entire dialogue, not the following cue number.
      const numbered = lineNo > 0 && isNumericLine(lines[lineNo - 1]);
      const compactIndex = numbered && endPos > 1 && numeric === index + 1;
      if (endPos === body.length && (blankBefore || compactIndex)) {
        endPos--;
        while (endPos > 0 && body[endPos - 1].trim() === '') { endPos--; }
      }
    }
    body = body.slice(0, endPos);
    let beginPos = 0;
    while (beginPos < body.length && body[beginPos].trim() === '') { beginPos++; }
    body = body.slice(beginPos);
    const cleaned: string[] = [];
    for (let j = 0; j < body.length; j++) { cleaned.push(cleanBodyLine(body[j])); }
    const cueText = cleaned.join('\n');
    if (cueText.trim().length === 0) { continue; }
    cues.push({ index: index, start: start, end: end, text: cueText });
  }
  if (cues.length === 0) { throw new Error('SRT 中没有可导入的字幕文本'); }
  return cues;
}

function sanitizeOverrideValue(value: string): string {
  return value.replace(/[\\{}\[\]\r\n\t]/g, '').trim();
}

function parseHexColor(value: string): string {
  let raw = value.trim();
  if (raw.length > 0 && raw.charAt(0) === '#') { raw = raw.substring(1); }
  if (raw.length === 3) {
    raw = raw.charAt(0) + raw.charAt(0) + raw.charAt(1) + raw.charAt(1) + raw.charAt(2) + raw.charAt(2);
  }
  if (!/^[0-9a-fA-F]{6}$/.test(raw)) { return ''; }
  const r = raw.substring(0, 2).toUpperCase();
  const g = raw.substring(2, 4).toUpperCase();
  const b = raw.substring(4, 6).toUpperCase();
  return '&H' + b + g + r + '&';
}

function decodeEntity(entity: string): string {
  const lower = entity.toLowerCase();
  if (lower === 'amp') { return '&'; }
  if (lower === 'lt') { return '<'; }
  if (lower === 'gt') { return '>'; }
  if (lower === 'quot') { return '"'; }
  if (lower === 'apos') { return "'"; }
  if (lower === 'nbsp') { return '\u00A0'; }
  if (entity.length > 2 && entity.charAt(0) === '#') {
    const hex = entity.charAt(1) === 'x' || entity.charAt(1) === 'X';
    const digits = hex ? entity.substring(2) : entity.substring(1);
    if (digits.length === 0 || digits.length > 8) { return ''; }
    const valid = hex ? /^[0-9a-fA-F]+$/.test(digits) : /^[0-9]+$/.test(digits);
    if (!valid) { return ''; }
    const cp = parseInt(digits, hex ? 16 : 10);
    if (!Number.isFinite(cp) || cp <= 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { return ''; }
    return codePointToString(cp);
  }
  return '';
}

// Escape literal text for an ASS Dialogue field.  libass treats \{, \}, \N, \n
// and \h specially, so literal braces/backslash sequences must be protected; a
// zero-width space isolates a literal backslash from the following N/n/h.
function escapeAssText(text: string): string {
  let out = '';
  for (let i = 0; i < text.length; i++) {
    const ch = text.charAt(i);
    if (ch === '{') {
      out += '\\{';
    } else if (ch === '}') {
      out += '\\}';
    } else if (ch === '\\') {
      const next = i + 1 < text.length ? text.charAt(i + 1) : '';
      if (next === 'N' || next === 'n' || next === 'h') {
        out += '\\' + ZERO_WIDTH + next;
        i++;
      } else {
        out += '\\';
      }
    } else if (ch === '\n' || ch === '\r') {
      out += '\\N';
    } else {
      out += ch;
    }
  }
  return out;
}

function parseFontAttributes(attrs: string, current: FontAttribs): FontAttribs {
  const result: FontAttribs = { face: current.face, size: current.size, color: current.color };
  const pattern = /(face|size|color)\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+))/gi;
  let found = pattern.exec(attrs);
  while (found !== null) {
    const name = found[1].toLowerCase();
    let value = found[2] !== undefined ? found[2] : (found[3] !== undefined ? found[3] : (found[4] !== undefined ? found[4] : ''));
    if (name === 'color') {
      const color = parseHexColor(value);
      if (color.length > 0) { result.color = color; }
    } else {
      value = sanitizeOverrideValue(value);
      if (name === 'face' && value.length > 0) { result.face = value; }
      if (name === 'size' && /^[0-9]+(?:\.[0-9]+)?$/.test(value)) { result.size = value; }
    }
    found = pattern.exec(attrs);
  }
  return result;
}

function fontOverride(change: FontAttribs, previous: FontAttribs): string {
  let out = '';
  if (change.face !== previous.face) {
    out += change.face.length > 0 ? '{\\fn' + change.face + '}' : '{\\fn}';
  }
  if (change.size !== previous.size) {
    out += change.size.length > 0 ? '{\\fs' + change.size + '}' : '{\\fs}';
  }
  if (change.color !== previous.color) {
    out += change.color.length > 0 ? '{\\c' + change.color + '}' : '{\\c}';
  }
  return out;
}

function emptyFont(): FontAttribs {
  return { face: '', size: '', color: '' };
}

/// Convert SRT cue markup (HTML-style b/i/u/s/font tags and entities) into ASS
/// Dialogue text.  Unknown tags and lone '&' stay literal, and literal braces or
/// backslash escapes from the source are preserved instead of becoming ASS tags.
export function srtTextToAss(text: string): string {
  let out = '';
  let plain = '';
  const toggleLevels: number[] = [0, 0, 0, 0]; // bold, italic, underline, strikeout
  const toggleTags: string[] = ['b', 'i', 'u', 's'];
  const fontStack: FontAttribs[] = [];
  let i = 0;
  while (i < text.length) {
    const ch = text.charAt(i);
    if (ch === '<') {
      const close = text.indexOf('>', i + 1);
      if (close > i) {
        const raw = text.substring(i + 1, close).trim();
        const lower = raw.toLowerCase();
        let handled = true;
        let simple = '';
        if (lower === 'b' || lower === 'i' || lower === 'u' || lower === 's') {
          simple = lower;
        } else if (lower === '/b' || lower === '/i' || lower === '/u' || lower === '/s') {
          simple = lower.substring(1);
        }
        if (simple.length > 0) {
          const slot = toggleTags.indexOf(simple);
          if (simple === lower && raw.charAt(0) !== '/') {
            if (toggleLevels[slot] === 0) {
              if (plain.length > 0) { out += escapeAssText(plain); plain = ''; }
              out += '{\\' + simple + '1}';
            }
            toggleLevels[slot]++;
          } else {
            if (toggleLevels[slot] > 0) {
              toggleLevels[slot]--;
              if (toggleLevels[slot] === 0) {
                if (plain.length > 0) { out += escapeAssText(plain); plain = ''; }
                out += '{\\' + simple + '0}';
              }
            }
          }
        } else if (lower === 'font' || /^font\s/.test(lower)) {
          if (plain.length > 0) { out += escapeAssText(plain); plain = ''; }
          const previous: FontAttribs = fontStack.length > 0 ? fontStack[fontStack.length - 1] : emptyFont();
          const next = parseFontAttributes(raw.substring(4), previous);
          out += fontOverride(next, previous);
          fontStack.push(next);
        } else if (lower === '/font') {
          if (fontStack.length > 0) {
            if (plain.length > 0) { out += escapeAssText(plain); plain = ''; }
            const current = fontStack.pop();
            const previous: FontAttribs = fontStack.length > 0 ? fontStack[fontStack.length - 1] : emptyFont();
            if (current !== undefined) { out += fontOverride(previous, current); }
          }
        } else if (lower === 'br' || lower === '/br' || lower === 'br/' || lower === 'br /') {
          plain += '\n';
        } else {
          handled = false;
        }
        if (handled) { i = close + 1; continue; }
      }
      plain += ch;
      i++;
      continue;
    }
    if (ch === '&') {
      const semi = text.indexOf(';', i + 1);
      if (semi > i + 1 && semi - i <= 12) {
        const entity = text.substring(i + 1, semi);
        const decoded = decodeEntity(entity);
        if (decoded.length > 0) {
          plain += decoded;
          i = semi + 1;
          continue;
        }
      }
      plain += ch;
      i++;
      continue;
    }
    plain += ch;
    i++;
  }
  if (plain.length > 0) { out += escapeAssText(plain); plain = ''; }
  return out;
}

function sanitizeTitle(title: string): string {
  let value = title.replace(/[\r\n\t\u0000-\u001F]/g, ' ').trim();
  if (value.length > 120) { value = value.substring(0, 120); }
  return value.length > 0 ? value : 'SRT 导入';
}

/// Build a complete ASS script for an SRT text.  The generated document uses the
/// same default style catalog the native reader uses, keeps cue order, and stores
/// millisecond input with ASS centisecond precision.
export function srtToAss(source: string, title: string = 'SRT 导入'): string {
  const cues = parseSrt(source);
  const lines: string[] = [
    '[Script Info]',
    'Title: ' + sanitizeTitle(title),
    'ScriptType: v4.00+',
    'WrapStyle: 0',
    'ScaledBorderAndShadow: yes',
    '',
    '[V4+ Styles]',
    'Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding',
    'Style: Default,Arial,48,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,100,100,0,0,1,2,2,2,10,10,10,1',
    '',
    '[Events]',
    'Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text'
  ];
  for (const cue of cues) {
    lines.push('Dialogue: 0,' + formatAssTime(cue.start) + ',' + formatAssTime(cue.end) +
      ',Default,,0,0,0,,' + srtTextToAss(cue.text));
  }
  return lines.join('\r\n') + '\r\n';
}

/// Decode SRT bytes and convert them to a self-contained ASS script.
export function convertSrtBytes(bytes: Uint8Array, title: string = 'SRT 导入'): string {
  const decoded = decodeSrtBytes(bytes);
  return srtToAss(decoded.text, title);
}
