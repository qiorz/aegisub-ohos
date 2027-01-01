// Node 24; set CXX to a C++20 compiler for the production demux loop test.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { stripTypeScriptTypes } from 'node:module';
import { spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync, realpathSync, rmdirSync, unlinkSync } from 'node:fs';
import { delimiter, dirname, isAbsolute, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const read = path => readFileSync(new URL('../' + path, import.meta.url), 'utf8');
const code = stripTypeScriptTypes(read('entry/src/main/ets/core/FrameIndex.ets'));
const { frameAt, stepFrame } = await import('data:text/javascript;base64,' + Buffer.from(code).toString('base64'));

test('display order is zero based; stepping uses the current VFR frame, not a fixed interval', () => {
  const pts = Int32Array.of(17, 58, 91, 92, 405, 447);
  assert.equal(frameAt(pts, 16), -1);
  assert.equal(stepFrame(pts, 0, 1), 17);
  assert.equal(stepFrame(pts, 17, -1), -1);
  assert.equal(frameAt(pts, 404), 3);
  assert.equal(stepFrame(pts, 404, -1), 91);
  assert.equal(stepFrame(pts, 404, 1), 405);
  assert.equal(frameAt(pts, 447), 5);
  assert.equal(stepFrame(pts, 500, 1), -1);
  assert.equal(stepFrame(pts, NaN, 1), -1);
  assert.equal(stepFrame(pts, 58, 0), -1);
  assert.equal(frameAt(new Int32Array(0), 0), -1);
  assert.equal(stepFrame(new Int32Array(0), 0, 1), -1);
});

test('23.976, 25 and 29.97 fixture timelines round once and step reversibly', () => {
  for (const [n, d] of [[24000, 1001], [25, 1], [30000, 1001]]) {
    const pts = Int32Array.from({ length: 10001 }, (_, i) => Math.round(i * 1000 * d / n));
    for (let i = 1; i < pts.length; i++) {
      assert.equal(frameAt(pts, pts[i] - 1), i - 1);
      assert.equal(stepFrame(pts, pts[i], -1), pts[i - 1]);
      assert.equal(stepFrame(pts, pts[i - 1], 1), pts[i]);
    }
  }
});

test('native PTS scan: B frames across batches, metadata, incomplete input, limits and cleanup', t => {
  const msys = 'C:/msys64/ucrt64/bin/g++.exe';
  const cxx = process.env.CXX || (existsSync(msys) ? msys : 'c++');
  const env = { ...process.env };
  if (isAbsolute(cxx)) env.PATH = dirname(cxx) + delimiter + env.PATH;
  if (spawnSync(cxx, ['--version'], { env }).error?.code === 'ENOENT') {
    t.skip('Set CXX to run native PTS tests'); return;
  }
  const provider = read('native/api/provider_avcodec_ohos.cpp');
  const header = read('native/api/provider_avcodec.h');
  const between = (text, first, last) => {
    const start = text.indexOf(first), end = text.indexOf(last, start);
    assert.ok(start >= 0 && end > start);
    return text.slice(start, end);
  };
  // Stub the platform only. Compile the real job, metadata extraction, scan and release.
  const source = [
    '#include <algorithm>', '#include <cassert>', '#include <chrono>', '#include <cmath>',
    '#include <cstdint>', '#include <memory>', '#include <mutex>', '#include <string>', '#include <vector>',
    between(header, 'struct MediaKeyResult {', '/// Advance for at most'),
    'enum { AV_ERR_OK=0, AV_ERR_UNKNOWN=-1, AVCODEC_BUFFER_FLAGS_EOS=1, AVCODEC_BUFFER_FLAGS_SYNC_FRAME=2,',
    '  AVCODEC_BUFFER_FLAGS_INCOMPLETE_FRAME=4, AVCODEC_BUFFER_FLAGS_CODEC_DATA=8, AVCODEC_BUFFER_FLAGS_DISCARD=16 };',
    'enum { OH_MD_KEY_TRACK_TYPE, OH_MD_KEY_CODEC_MIME, OH_MD_KEY_FRAME_RATE, OH_MD_KEY_WIDTH, OH_MD_KEY_HEIGHT, MEDIA_TYPE_VID };',
    'struct OH_AVCodecBufferAttr { int64_t pts; int size; uint32_t flags; };',
    'struct OH_AVBuffer {}; struct FdGuard { int fd; }; struct FormatGuard { int p; };',
    'using SourceGuard = FormatGuard; using DemuxerGuard = FormatGuard;',
    'int fakeDup(int fd) { return fd; } struct fakeStat { int st_size; };',
    'int fakeFstat(int, fakeStat *s) { s->st_size = 300; return 0; }',
    '#define dup fakeDup', '#define stat fakeStat', '#define fstat fakeFstat',
    'int OH_AVSource_CreateWithFD(int,int,int){ return 1; }',
    'int OH_AVSource_GetTrackFormat(int,int track){ return track == 3; }',
    'bool OH_AVFormat_GetIntValue(int,int key,int32_t *v){',
    '  *v = key==OH_MD_KEY_TRACK_TYPE ? MEDIA_TYPE_VID : key==OH_MD_KEY_WIDTH ? 1920 : 1080; return true; }',
    'bool OH_AVFormat_GetStringValue(int,int,const char **v){ *v="video/avc"; return true; }',
    'void OH_AVFormat_GetDoubleValue(int,int,double *v){ *v=23.976; }',
    'int OH_AVDemuxer_CreateWithSource(int){ return 1; } int OH_AVDemuxer_SelectTrackByID(int,int){ return 0; }',
    'OH_AVBuffer *OH_AVBuffer_Create(int){ return new OH_AVBuffer; } void OH_AVBuffer_Destroy(OH_AVBuffer *p){ delete p; }',
    'std::vector<OH_AVCodecBufferAttr> packets; size_t pos = 0;',
    'int OH_AVDemuxer_ReadSampleBuffer(int,int track,OH_AVBuffer*) { assert(track==3); return pos<packets.size()?0:-1; }',
    'int OH_AVBuffer_GetBufferAttr(OH_AVBuffer*,OH_AVCodecBufferAttr *out){ *out=packets.at(pos++); return 0; }',
    'namespace {', between(provider, 'struct KeyScanner {', '#endif // AGI_HAVE_MEDIA_STACK'),
    'int main(){',
    '  const OH_AVCodecBufferAttr eos{0,0,1}; MediaKeyResult a,b;',
    '  assert(!MediaKeyStart(0,2)); int id=MediaKeyStart(0,3); assert(id>0);',
    '  assert(!MediaKeyStep(id+1,a));',
    // IDR bundled with codec config (10) is a frame; config alone (8) is not.
    '  packets={{0,10,10},{337501,10,2},{40000,10,0},{39999,10,0},{11000,0,0},{1000,10,8},{4000,10,14},{5000,10,26},',
    '           {2000,10,16},{3000,10,4},{-1,10,2},{INT64_MAX,10,0},{99999,10,32},eos};',
    '  assert(MediaKeyStep(id,a) && a.done); assert(a.codec=="video/avc" && a.fps==23.976 && a.width==1920 && a.height==1080);',
    '  assert((a.times==std::vector<int32_t>{0,338})); assert((a.frames==std::vector<int32_t>{0,40,100,338}));',
    '  MediaKeyRelease(id); assert(!MediaKeyStep(id,b));',
    '  id=MediaKeyStart(0,3); packets.clear(); pos=0;',
    '  for(int i=0;i<8192;i++) packets.push_back({i*41000,10,0});',
    '  packets.insert(packets.end(),{{33000,10,0},{41000,10,0},eos});',
    '  a={}; assert(MediaKeyStep(id,a) && !a.done && a.frames.empty());',
    '  assert(MediaKeyStep(id,b) && b.done && b.frames.size()==8193 && b.frames[1]==33 && b.frames[2]==41);',
    '  assert(a.scanned_ms==8191*41 && b.scanned_ms==41);',
    '  id=MediaKeyStart(0,3); pos=0; packets={{0,10,2},{41000,10,0}}; a={};',
    '  assert(MediaKeyStep(id,a) && a.done && a.frames.empty() && a.times.size()==1);',
    '  id=MediaKeyStart(0,3); pos=0; scanner->frames.resize(1048576); packets={{33000,10,2},eos}; a={};',
    '  assert(MediaKeyStep(id,a) && a.done && a.frames.empty() && a.times[0]==33 && scanner->frames.empty());',
    '  MediaKeyRelease(id); assert(!scanner);',
    '}',
  ].join('\n');
  const root = realpathSync(fileURLToPath(new URL('../native/api/', import.meta.url)));
  const dir = mkdtempSync(join(root, '.pts-test-'));
  const binary = join(dir, process.platform === 'win32' ? 'pts.exe' : 'pts');
  try {
    const build = spawnSync(cxx, ['-std=c++20', '-O1', '-x', 'c++', '-', '-o', binary], { env, input: source, encoding: 'utf8' });
    assert.equal(build.status, 0, build.stderr);
    const run = spawnSync(binary, [], { env, encoding: 'utf8', timeout: 15000 });
    assert.equal(run.status, 0, run.stderr);
  } finally {
    assert.equal(dirname(realpathSync(dir)), root);
    if (existsSync(binary)) { assert.equal(dirname(realpathSync(binary)), dir); unlinkSync(binary); }
    rmdirSync(dir);
  }
});
