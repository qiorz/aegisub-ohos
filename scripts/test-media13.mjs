// node --test scripts/test-media13.mjs (Node >= 22.13); set CXX to a C++20 compiler.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { stripTypeScriptTypes } from 'node:module';
import { spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync, realpathSync, rmdirSync, unlinkSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { delimiter, dirname, join, isAbsolute } from 'node:path';
const read = path => readFileSync(new URL('../' + path, import.meta.url), 'utf8');
const deck = read('entry/src/main/ets/components/MediaDeck.ets');
const task = read('entry/src/main/ets/components/DeckTasks.ets');
const provider = read('native/api/provider_avcodec_ohos.cpp');
const between = (source, a, b) => {
  const start = source.indexOf(a), end = source.indexOf(b, start + a.length);
  assert.ok(start >= 0 && end > start, a + ' .. ' + b);
  return source.slice(start, end);
};

// Run production ArkTS methods without an ArkUI window. Only OS I/O is stubbed.
const code = [
  read('entry/src/main/ets/core/MediaAnalysis.ets'),
  between(task, 'export const MAX_WAVE_MS', '@Concurrent'),
  between(deck, 'interface LastAudio', 'const MINT'),
  'const media = { MediaType: { MEDIA_TYPE_AUD: 0, MEDIA_TYPE_VID: 1 }, MediaDescriptionKey: {',
  '  MD_KEY_TRACK_INDEX: "index", MD_KEY_TRACK_TYPE: "type", MD_KEY_LANGUAGE: "lang", MD_KEY_CODEC_MIME: "mime" } };',
  'export const jobs = [], keys = [], writes = [], reads = [], cancels = [];',
  'function startWave() {} function advanceWave() {} function indexKeys() {} function releaseKeys() {}',
  'function cancelWave(id) { cancels.push(id); } async function disposeWave() {}',
  'const taskpool = { Task: class { constructor(fn, ...args) { this.fn = fn; this.args = args; } } };',
  'const waves = { execute(task) { return new Promise(resolve => jobs.push({ task, resolve })); } };',
  'const keyWorkers = { execute(task) { return new Promise(resolve => keys.push({ task, resolve })); } };',
  'const analysis = {execute(task) {return (task.fn===indexKeys || task.fn===releaseKeys ? keyWorkers : waves).execute(task);}};',
  'async function waveSourceIdentity() { return {size:5, mtime:1}; }',
  'function waveCacheKey(source) { return source; }',
  'class WaveCache { static epoch=9; async read(key) { reads.push(key); return null; }',
  '  async write(key) { writes.push(key); } }',
  'export class Deck {',
  between(deck,'private async readTracks','private async pump'),
  between(deck,'private control(', 'private locate('),
  between(deck,'private mark(', '@Prop vertical'),
  '  pump() {} paint() {} clearSpectrumMap() {}',
  '}',
].join('\n');
const M = await import('data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(code)).toString('base64'));
const flush = () => new Promise(resolve => setImmediate(resolve));
function makeDeck(source) {
  return Object.assign(new M.Deck(), { source, active: true, ready: true, generation: 1, duration: 1000,
    tracks: [], audioId: -1, cacheDir: '/cache', waveRevision: 0, waveJob: 0, pendingWave: -1, spectrumMode: false,
    keySeek: -1, keyAnchor: -1, cursorMs: 0, startMs: 0, endMs: 1000, messages: [], marks: [],
    onMessage(text) { this.messages.push(text); }, onMark(a,b) { this.marks.push([a,b]); } });
}

test('non-contiguous playback ids, failed selection, same-source remount and stale selection', async () => {
  let selected = 7;
  const player = { state: 'prepared', async getTrackDescription() { return [
    {index:2,type:1}, {index:3,type:0,lang:'zh'}, {index:7,type:0,lang:'en'}]; },
    async getSelectedTracks() { return [2,selected]; }, async selectTrack(i) { selected=i; } };
  const open = async name => {
    const d = makeDeck(name); d.player = player; d.scanKeys = (_,v) => d.video = v;
    d.envelope = () => d.decoded = d.audioId; await d.readTracks(player,1); return d;
  };
  const first = await open('first');
  assert.equal(first.decoded,7); assert.equal(first.video,2);
  await first.switchAudio(3); assert.equal(first.decoded,3); assert.equal(selected,3);
  selected=7; const reopened = await open('first');
  assert.equal(reopened.decoded,3); assert.equal(selected,3);
  selected=7; const other = await open('second'); assert.equal(other.decoded,7);
  player.selectTrack = async () => { throw Error('denied'); };
  await other.switchAudio(3); assert.equal(other.decoded,7); assert.ok(other.messages.length);
  player.selectTrack = async () => { other.generation++; };
  await other.switchAudio(3); assert.equal(other.audioId,-1);
});

test('track switch cancels old decode, namespaces cache, spectrum bypasses peak-only hit', async () => {
  const d = makeDeck('movie'); d.acceptAudio(4); await flush();
  const first=M.jobs.shift(); assert.deepEqual(first.task.args,['movie',1000,1000,4,false]);
  first.resolve(11); await flush(); const old = M.jobs.shift();
  d.acceptAudio(6); assert.ok(M.cancels.includes(11));
  old.resolve({done:true,peaks:new Float32Array(2000).fill(0.9)}); await flush();
  assert.equal(d.peakFilled,0); assert.deepEqual(M.writes,[]);
  const next=M.jobs.shift(); assert.equal(next.task.args[3],6); next.resolve(12); await flush();
  M.jobs.shift().resolve({done:true,peaks:new Float32Array(2000)}); await flush();
  assert.deepEqual(M.reads,['audio:4|movie','audio:6|movie']); assert.deepEqual(M.writes,['audio:6|movie']);
  d.control('spectrum:2'); await flush(); assert.equal(M.reads.length,2);
  const fft=M.jobs.shift(); assert.deepEqual(fft.task.args.slice(3),[6,true]); fft.resolve(13); await flush();
  const data = new Uint8Array(800); data[3]=200;
  M.jobs.shift().resolve({done:true,peaks:new Float32Array(2000),spectrum:data}); await flush();
  assert.equal(d.spectrumFilled,800); assert.ok(d.spectrumMode);
  const pixels=M.spectrumPixels(d.spectrum,800,0,1000,25);
  assert.ok(pixels[(28*25)*4+1] > pixels[(28*25+1)*4+1]);
  assert.equal(Math.ceil(M.MAX_WAVE_MS/40)*32,8688000);
  d.toggleSpectrum(); d.toggleSpectrum(); assert.equal(M.jobs.length,0);
});

test('invalid spectrum block releases decoder and never commits the corrupt result', async () => {
  const d=makeDeck('corrupt'); d.audioId=2; d.spectrumMode=true; const before=M.writes.length;
  const run=d.envelope(1); await flush(); M.jobs.shift().resolve(60); await flush();
  M.jobs.shift().resolve({done:true,peaks:new Float32Array(2000),spectrum:new Uint8Array(33)});
  await run; assert.ok(M.cancels.includes(60)); assert.equal(d.spectrum.length,0);
  assert.equal(d.spectrumMode,false); assert.equal(M.writes.length,before);
});

test('video progress tracks the furthest decoded PTS, not keyframe counts, and retires on completion',async()=>{
  const d=makeDeck('film');const run=d.scanKeys(1,5);
  M.keys.shift().resolve({job:12,scannedMs:640,times:Int32Array.of(0)});await flush();
  assert.equal(d.videoProgress,64);
  M.keys.shift().resolve({job:12,scannedMs:420,times:Int32Array.of(260)});await flush();
  assert.equal(d.videoProgress,64);
  M.keys.shift().resolve({job:0,times:Int32Array.of(740)});await run;assert.equal(d.videoProgress,-1);
});

test('partial index allows early navigation without falsely snapping unscanned regions',async () => {
  const d=makeDeck('large'); const run=d.scanKeys(1,5);
  M.keys.shift().resolve({job:20,times:Int32Array.of(0,100,200)}); await flush();
  d.keyAction('keyNext'); assert.equal(d.target,100);
  d.control('seek:700'); d.cursorMs=700; d.keyAction('keyIn'); assert.equal(d.marks.length,0);
  M.keys.shift().resolve({job:0,times:Int32Array.of(740)}); await run;
  d.keyAction('keyIn'); assert.equal(d.marks[0][0],740);
});

test('sync timestamps sort/dedupe, strict previous/next, nearest centisecond in/out, exact seek', async () => {
  const d = makeDeck('timeline'); const run=d.scanKeys(1,5);
  assert.deepEqual(M.keys[0].task.args,['timeline',5,0]);
  M.keys.shift().resolve({job:19,times:Int32Array.of(337,0,-1,337)}); await flush();
  assert.equal(M.keys[0].task.args[2],19);
  M.keys.shift().resolve({job:0,times:Int32Array.of(990,777,1000)}); await run;
  assert.deepEqual([...d.keys],[0,337,777,990]);
  d.control('keyNext:1'); assert.equal(d.target,337);
  d.control('keyIn:2'); assert.deepEqual(d.marks.at(-1),[340,1000]); assert.equal(d.target,337);
  d.control('keyNext:3'); d.control('keyOut:4'); assert.deepEqual(d.marks.at(-1),[0,780]);
  d.control('keyPrev:5'); assert.equal(d.target,337);
  d.control('seek:900'); d.cursorMs=900; d.control('keyIn'); assert.equal(d.target,990);
  assert.equal(M.keyTime(d.keys,990,1),-1); assert.equal(M.keyTime(d.keys,0,-1),-1);
});

test('superseded video releases scanner without publishing stale keyframes', async () => {
  const d=makeDeck('old'); const run=d.scanKeys(1,2); d.generation++;
  M.keys.shift().resolve({job:39,times:Int32Array.of(333)}); await flush();
  const cleanup=M.keys.shift(); assert.deepEqual(cleanup.task.args,[39]); cleanup.resolve(); await run;
  assert.equal(d.keys,undefined);
});

test('native production PCM streaming and STFT distinguish equal-amplitude tones; sync flags use PTS', t => {
  const msys='C:/msys64/ucrt64/bin/g++.exe';
  const cxx=process.env.CXX || (existsSync(msys) ? msys : 'c++');
  const env={...process.env};
  if (isAbsolute(cxx)) env.PATH=dirname(cxx)+delimiter+env.PATH;
  if (spawnSync(cxx,['--version'],{env}).error?.code==='ENOENT') { t.skip('Set CXX for native DSP tests'); return; }
  const root=realpathSync(fileURLToPath(new URL('../native/api/',import.meta.url)));
  const dir=mkdtempSync(join(root,'.media-test-'));
  const binary=join(dir,process.platform==='win32'?'tone.exe':'tone');
  try {
    const source=[
      '#include "media_spectrum.h"', '#include <cstring>', '#include <cassert>', '#include <mutex>', '#include <chrono>',
      between(provider,'struct DecodedAudio {','/// Map a sample-format'),
      between(provider,'struct StreamingPeaks {','/// Decode the whole track through'),
      '#include <string>',
      'struct OH_AVSource {}; struct FormatGuard { int p; };',
      'enum { MEDIA_TYPE_AUD, OH_MD_KEY_TRACK_COUNT, OH_MD_KEY_TRACK_TYPE, OH_MD_KEY_CODEC_MIME,',
      '       OH_MD_KEY_AUD_SAMPLE_RATE, OH_MD_KEY_AUD_CHANNEL_COUNT };',
      'int OH_AVSource_GetSourceFormat(OH_AVSource*) {return 1;}',
      'int OH_AVSource_GetTrackFormat(OH_AVSource*,uint32_t i){return i+1;}',
      'bool OH_AVFormat_GetIntValue(int p,int key,int32_t* v){',
      '  *v=key==OH_MD_KEY_TRACK_COUNT?8:key==OH_MD_KEY_TRACK_TYPE?(p==4||p==8?MEDIA_TYPE_AUD:1):2;return true;}',
      'bool OH_AVFormat_GetStringValue(int,int,const char **s){*s="audio/aac";return true;}',
      between(provider,'bool find_audio_track(', '/// Upper bound on decoded output.'),
      'struct OH_AVCodecBufferAttr { int64_t pts; int size; int flags; };',
      'constexpr int AV_ERR_OK=0, AV_ERR_UNKNOWN=-1, AVCODEC_BUFFER_FLAGS_SYNC_FRAME=2, AVCODEC_BUFFER_FLAGS_EOS=1, AVCODEC_BUFFER_FLAGS_CODEC_DATA=8;',
      'struct Stub { int samples=0, track=7; struct { int p=0; } demuxer; struct { int get(){return 0;} } buffer; };',
      'Stub state; Stub *scanner=&state; int key_id=2; std::mutex key_mutex;',
      'int OH_AVDemuxer_ReadSampleBuffer(int,int track,int) { assert(track==7); return 0; }',
      'int OH_AVBuffer_GetBufferAttr(int,OH_AVCodecBufferAttr *out){',
      '  OH_AVCodecBufferAttr in[]={{0,10,2},{40000,10,0},{337501,10,2},{999000,0,1}};',
      '  *out=in[state.samples-1]; return 0; }',
      between(provider,'bool MediaKeyStep(', 'void MediaKeyRelease('),
      'void tone(int rate,int hz,int packet){',
      '  DecodedAudio pcm; pcm.channels=2; pcm.sample_rate=rate; pcm.bytes_per_sample=2;',
      '  MediaSpectrum fft; std::vector<float> peaks(2000); StreamingPeaks s{1000,1000,peaks.data()}; s.spectrum=&fft;',
      '  std::vector<int16_t> data(rate*2);',
      '  for(int i=0;i<rate;++i) data[2*i]=data[2*i+1]=int16_t(16000*std::sin(i*hz*6.283185307179586/rate));',
      '  for(int i=0;i<rate;i+=packet) assert(s.append(pcm,reinterpret_cast<uint8_t*>(data.data()+2*i),4*std::min(packet,rate-i)));',
      '  fft.finish(rate); assert(s.column==1000 && fft.bytes.size()==25*32);',
      '  for(int i=0;i<25;++i){auto p=fft.bytes.begin()+i*32; auto best=std::max_element(p,p+32);',
      '    if(hz==0) assert(*best==0); else {assert(best-p==hz/250); assert(*best>200);}',
      '  }',
      '}',
      'int main(){for(int rate:{16000,22050,44100,48000,96000}){tone(rate,0,1024);tone(rate,440,277);tone(rate,3130,1011);}',
      '  OH_AVSource source; std::string mime; uint32_t track=0; int rate=0, channels=0;',
      '  assert(find_audio_track(&source,&track,&mime,&rate,&channels) && track==3);',
      '  assert(find_audio_track(&source,&track,&mime,&rate,&channels,7) && track==7);',
      '  assert(!find_audio_track(&source,&track,&mime,&rate,&channels,2));',
      '  assert(!find_audio_track(&source,&track,&mime,&rate,&channels,8));',
      '  DecodedAudio pcm; pcm.channels=1; pcm.sample_rate=48000; pcm.bytes_per_sample=2;',
      '  float peaks[2000]{}; MediaSpectrum fft; StreamingPeaks s{1000,1000,peaks}; s.delay_us=200000; s.spectrum=&fft;',
      '  std::vector<int16_t> block(1920,16000); assert(s.append(pcm,reinterpret_cast<uint8_t*>(block.data()),3840));',
      '  assert(s.column==240 && peaks[399]==0 && peaks[401]>0.4 && fft.bytes.size()==6*32);',
      '  assert(*std::max_element(fft.bytes.begin(),fft.bytes.begin()+5*32)==0);',
      '  std::vector<int32_t> times; bool done=false; assert(!MediaKeyStep(3,times,done));',
      '  assert(MediaKeyStep(2,times,done)); assert(done && times.size()==2 && times[0]==0 && times[1]==338); }',
    ].join('\n');
    const build=spawnSync(cxx,['-std=c++20','-O1','-I',root,'-x','c++','-','-o',binary],{env,input:source,encoding:'utf8'});
    assert.equal(build.status,0,build.stderr);
    const run=spawnSync(binary,[],{env,encoding:'utf8',timeout:15000});
    assert.equal(run.status,0,run.stderr);
  } finally {
    assert.equal(dirname(realpathSync(dir)),root);
    if (existsSync(binary)) { assert.equal(dirname(realpathSync(binary)),dir); unlinkSync(binary); }
    rmdirSync(dir);
  }
});
