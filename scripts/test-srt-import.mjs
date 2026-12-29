// node scripts/test-srt-import.mjs — pure ArkTS SRT decoder/parser/converter tests.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const dir = new URL('../entry/src/main/ets/core/', import.meta.url);
function loadEts(files, preamble = '') {
  const source = files.map(file =>
    readFileSync(new URL(file, dir), 'utf8').replace(/^import .*;$/gm, '')).join('\n');
  const code = preamble + stripTypeScriptTypes(source);
  return import('data:text/javascript;base64,' + Buffer.from(code).toString('base64'));
}
const shim = 'const util = { TextDecoder: { create: (enc, opts) => { ' +
  'const d = new TextDecoder(enc, opts); return { decodeToString: (b) => d.decode(b) }; } } };\n';
const { decodeSrtBytes, parseSrt, srtToAss, srtTextToAss, convertSrtBytes } = await loadEts(['SrtImport.ets'], shim);

const utf8 = (s) => new TextEncoder().encode(s);
const b64 = (s) => new Uint8Array(Buffer.from(s, 'base64'));
const withBom = (prefix, bytes) => {
  const out = new Uint8Array(prefix.length + bytes.length);
  out.set(prefix, 0); out.set(bytes, prefix.length); return out;
};
const basic = '1\r\n00:00:01,000 --> 00:00:02,500\r\n你好，世界！\r\n';

// Fixtures made with Windows code pages 936 (GBK), 950 (Big5), 932 (Shift_JIS), 949 (EUC-KR).
const fixtures = {
  gb: 'MQ0KMDA6MDA6MDEsMDAwIC0tPiAwMDowMDowMiw1MDANCsTjusOjrMrAveejodXiyse88szl1tDOxNfWxLuhow0K',
  big5: 'MQ0KMDA6MDA6MDEsMDAwIC0tPiAwMDowMDowMiw1MDANCqdBpm6hQaVArMmhSbNvrE/BY8XppKSk5aZyufWhQw0K',
  sjis: 'MQ0KMDA6MDA6MDEsMDAwIC0tPiAwMDowMDowMiw1MDANCoKxgvGCyYK/gs2BQZCiikWBSYKxguqCzZP6lnuM6oLMjpqWi4LFgreBQg0K',
  kr: 'MQ0KMDA6MDA6MDEsMDAwIC0tPiAwMDowMDowMiw1MDANCr7Is+fHz7y8v+QsILy8sOghIMfRsbm+7iDA2ri3wNS0z7TZLg0K',
  gbShort: 'MQ0KMDA6MDA6MDEsMDAwIC0tPiAwMDowMDowMiw1MDANCsTjusMNCg==',
  gbShortWorld: 'MQ0KMDA6MDA6MDEsMDAwIC0tPiAwMDowMDowMiw1MDANCsTjusPKwL3nDQo=',
  big5Short: 'MQ0KMDA6MDA6MDEsMDAwIC0tPiAwMDowMDowMiw1MDANCqdBpm4NCg==',
  sjisShort: 'MQ0KMDA6MDA6MDEsMDAwIC0tPiAwMDowMDowMiw1MDANCoKxgvGCyYK/gs0NCg==',
  krShort: 'MQ0KMDA6MDA6MDEsMDAwIC0tPiAwMDowMDowMiw1MDANCr7Is+fHz7y8v+QNCg==',
  latin1: 'MQ0KMDA6MDA6MDEsMDAwIC0tPiAwMDowMDowMiw1MDANCkNhZukgZOlq4CB2dSwgbmHvdmUgZmHnYWRlLg0K'
};

test('解码：UTF-8/BOM、UTF-16LE/BE（有无 BOM）、UTF-32', () => {
  const plain = decodeSrtBytes(utf8(basic));
  assert.equal(plain.encoding, 'utf-8');
  assert.equal(plain.text, basic.replace(/\r\n/g, '\n'));
  const utf8bom = decodeSrtBytes(withBom([0xEF, 0xBB, 0xBF], utf8(basic)));
  assert.equal(utf8bom.encoding, 'utf-8');
  assert.ok(!utf8bom.text.startsWith('\uFEFF'));
  const text = basic.replace(/\r\n/g, '\r\n');
  const le = new Uint8Array(text.length * 2);
  const be = new Uint8Array(text.length * 2);
  for (let i = 0; i < text.length; i++) {
    const c = text.charCodeAt(i);
    le[i * 2] = c & 0xFF; le[i * 2 + 1] = c >> 8;
    be[i * 2] = c >> 8; be[i * 2 + 1] = c & 0xFF;
  }
  assert.equal(decodeSrtBytes(withBom([0xFF, 0xFE], le)).encoding, 'utf-16le');
  assert.equal(decodeSrtBytes(withBom([0xFF, 0xFE], le)).text, basic.replace(/\r\n/g, '\n'));
  assert.equal(decodeSrtBytes(withBom([0xFE, 0xFF], be)).encoding, 'utf-16be');
  assert.equal(decodeSrtBytes(withBom([0xFE, 0xFF], be)).text, basic.replace(/\r\n/g, '\n'));
  assert.equal(decodeSrtBytes(le).encoding, 'utf-16le');
  assert.equal(decodeSrtBytes(be).encoding, 'utf-16be');
  const le32 = new Uint8Array(text.length * 4);
  const be32 = new Uint8Array(text.length * 4);
  for (let i = 0; i < text.length; i++) {
    const c = text.charCodeAt(i);
    le32[i * 4] = c & 0xFF; le32[i * 4 + 1] = (c >> 8) & 0xFF;
    be32[i * 4 + 2] = (c >> 8) & 0xFF; be32[i * 4 + 3] = c & 0xFF;
  }
  assert.equal(decodeSrtBytes(withBom([0xFF, 0xFE, 0x00, 0x00], le32)).encoding, 'utf-32le');
  assert.equal(decodeSrtBytes(withBom([0x00, 0x00, 0xFE, 0xFF], be32)).encoding, 'utf-32be');
  assert.equal(decodeSrtBytes(withBom([0x00, 0x00, 0xFE, 0xFF], be32)).text, basic.replace(/\r\n/g, '\n'));
});

test('解码：GBK/GB18030、Big5、Shift_JIS、EUC-KR 与 Windows-1252', () => {
  const expected = {
    gb: '你好，世界！这是简体中文字幕。',
    big5: '你好，世界！這是繁體中文字幕。',
    sjis: 'こんにちは、世界！これは日本語の字幕です。',
    kr: '안녕하세요, 세계! 한국어 자막입니다.',
    gbShort: '你好',
    gbShortWorld: '你好世界',
    big5Short: '你好',
    sjisShort: 'こんにちは',
    krShort: '안녕하세요',
    latin1: 'Café déjà vu, naïve façade.'
  };
  for (const key of Object.keys(expected)) {
    const decoded = decodeSrtBytes(b64(fixtures[key]));
    assert.ok(decoded.text.includes(expected[key]), key + ' -> ' + decoded.encoding + ' ' + decoded.text);
    const cues = parseSrt(decoded.text);
    assert.equal(cues.length, 1, key);
    assert.equal(cues[0].start, 1000, key);
    assert.equal(cues[0].end, 2500, key);
    assert.equal(cues[0].text, expected[key], key);
  }
  assert.equal(decodeSrtBytes(b64(fixtures.gb)).encoding, 'gb18030');
  assert.equal(decodeSrtBytes(b64(fixtures.big5)).encoding, 'big5');
  assert.equal(decodeSrtBytes(b64(fixtures.sjis)).encoding, 'shift_jis');
  assert.equal(decodeSrtBytes(b64(fixtures.kr)).encoding, 'euc-kr');
  assert.equal(decodeSrtBytes(b64(fixtures.big5Short)).encoding, 'big5');
  assert.equal(decodeSrtBytes(b64(fixtures.sjisShort)).encoding, 'shift_jis');
  assert.equal(decodeSrtBytes(b64(fixtures.krShort)).encoding, 'euc-kr');
  assert.equal(decodeSrtBytes(b64(fixtures.latin1)).encoding, 'windows-1252');
});

test('解析：毫秒、点号、短毫秒、多行、无序号、无空行、无末尾换行', () => {
  const text = [
    '1',
    '00:00:01,000 --> 00:00:02,500',
    '第一行',
    '<i>第二行</i>',
    '',
    '2',
    '0:00:03.25 --> 0:00:04,1',
    'A &amp; B',
    '',
    '3',
    '00:00:05,005 --> 00:00:06,010 X1:1 X2:2',
    '最后一行'
  ].join('\r\n');
  const cues = parseSrt(text);
  assert.equal(cues.length, 3);
  assert.deepEqual(cues.map(c => [c.index, c.start, c.end]), [[1, 1000, 2500], [2, 3250, 4100], [3, 5005, 6010]]);
  assert.equal(cues[0].text, '第一行\n<i>第二行</i>');
  assert.equal(cues[2].text, '最后一行');
  const noBlank = '1\r\n00:00:01,000 --> 00:00:02,000\r\nOne\r\n2\r\n00:00:03,000 --> 00:00:04,000\r\nTwo\r\n3\r\n00:00:05,000 --> 00:00:06,000\r\nThree';
  const compact = parseSrt(noBlank);
  assert.deepEqual(compact.map(c => c.text), ['One', 'Two', 'Three']);
  assert.deepEqual(compact.map(c => c.index), [1, 2, 3]);
  const noIndex = '00:00:01,000 --> 00:00:02,000\nOne\n\n00:00:03,000 --> 00:00:04,000\nTwo\n';
  const bare = parseSrt(noIndex);
  assert.deepEqual(bare.map(c => c.text), ['One', 'Two']);
  const internalBlank = '1\n00:00:01,000 --> 00:00:02,000\nA\n\nB\n';
  assert.equal(parseSrt(internalBlank)[0].text, 'A\n\nB');
  const overlapping = '1\n00:00:05,000 --> 00:00:08,000\nLater\n\n2\n00:00:01,000 --> 00:00:03,000\nEarlier\n';
  assert.deepEqual(parseSrt(overlapping).map(c => [c.start, c.end]), [[5000, 8000], [1000, 3000]]);
  const numericBody = '1\n00:00:01,000 --> 00:00:02,000\nLine\n42\n\n2\n00:00:03,000 --> 00:00:04,000\nNext\n';
  assert.equal(parseSrt(numericBody)[0].text, 'Line\n42');
});

test('无编号纯数字对白不丢失，混合坏时间轴拒绝，实体不能产生新事件', () => {
  const a = '00:00:01,000 --> 00:00:02,000';
  const b = '00:00:03,000 --> 00:00:04,000';
  assert.deepEqual(parseSrt(`${a}\n42\n\n${b}\n下一行`).map(c => c.text), ['42', '下一行']);
  assert.throws(() => parseSrt(`${a}\nOK\n\n2\n00:00:03 --> 00:00:04\nBad`), /第 5 行/);
  assert.equal(srtTextToAss('A&#13;B<br />C'), 'A\\NB\\NC');
});

test('特殊字符转义为 ASS 且保留文本', () => {
  const ass = srtTextToAss('A {b} \\N \\h \\x');
  assert.equal(ass, 'A \\{b\\} \\\u200BN \\\u200Bh \\x');
  assert.equal(srtTextToAss('{\\an8}plain'), '\\{\\an8\\}plain');
  assert.equal(srtTextToAss('<b>粗</b>'), '{\\b1}粗{\\b0}');
  assert.equal(srtTextToAss('<i>斜体</i><u>下划线</u><s>删除</s>'), '{\\i1}斜体{\\i0}{\\u1}下划线{\\u0}{\\s1}删除{\\s0}');
  assert.equal(srtTextToAss('<b>a<b>b</b>c</b>'), '{\\b1}abc{\\b0}');
  assert.equal(srtTextToAss('<font color="#ff0000" face="Arial" size="24">红</font>'),
    '{\\fnArial}{\\fs24}{\\c&H0000FF&}红{\\fn}{\\fs}{\\c}');
  assert.equal(srtTextToAss('&lt;b&gt; &amp; &quot;x&quot; &#39;y&#x1F3AC;'), '<b> & "x" \'y🎬');
  assert.equal(srtTextToAss('&unknown; & lone'), '&unknown; & lone');
  assert.equal(srtTextToAss('unknown <tag> stays'), 'unknown <tag> stays');
  assert.equal(srtTextToAss('first<br>second'), 'first\\Nsecond');
  assert.equal(srtTextToAss('A\nB'), 'A\\NB');
});

test('生成完整 ASS：结构、时间取整、顺序与标题净化', () => {
  const srt = '2\r\n00:00:03.25 --> 00:00:04,000\r\nSecond\r\n\r\n1\r\n00:00:01,235 --> 00:00:02,500\r\n第一行\r\n{literal}\r\n';
  const ass = convertSrtBytes(utf8(srt), 'bad\r\nTitle');
  assert.ok(ass.startsWith('[Script Info]\r\nTitle: bad  Title\r\nScriptType: v4.00+\r\n'));
  assert.ok(ass.includes('[V4+ Styles]\r\nFormat: Name, Fontname'));
  assert.ok(ass.includes('Style: Default,Arial,48,'));
  assert.ok(ass.includes('[Events]\r\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text'));
  const dialogues = ass.split('\r\n').filter(line => line.startsWith('Dialogue: '));
  assert.equal(dialogues.length, 2);
  assert.equal(dialogues[0], 'Dialogue: 0,0:00:03.25,0:00:04.00,Default,,0,0,0,,Second');
  assert.equal(dialogues[1], 'Dialogue: 0,0:00:01.24,0:00:02.50,Default,,0,0,0,,第一行\\N\\{literal\\}');
  assert.ok(ass.endsWith('\r\n'));
  assert.ok(!ass.includes('\u200B'));
  assert.ok(srtToAss('1\n00:00:01,000 --> 00:00:02,000\nok\n', '').includes('Title: SRT 导入'));
});

test('错误输入给出明确错误且不返回半成品', () => {
  assert.throws(() => parseSrt(''), /SRT 文件为空/);
  assert.throws(() => parseSrt('hello'), /没有找到 SRT 时间轴/);
  assert.throws(() => parseSrt('1\n00:00:01 --> 00:00:02\nbad'), /第 2 行时间轴格式不正确/);
  assert.throws(() => parseSrt('1\n00:00:61,000 --> 00:00:62,000\nbad'), /时间格式或范围不正确/);
  assert.throws(() => parseSrt('1\n00:00:02,000 --> 00:00:01,000\nbad'), /结束时间早于开始时间/);
  assert.throws(() => parseSrt('1\n10:00:00,000 --> 10:00:01,000\nbad'), /时间格式或范围不正确/);
  assert.throws(() => parseSrt('1\n00:00:01,000 --> 00:00:02,000\n\n'), /没有可导入的字幕文本/);
  assert.throws(() => convertSrtBytes(new Uint8Array(0)), /SRT 文件为空/);
});
