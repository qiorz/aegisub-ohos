import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
const src = readFileSync(new URL('../entry/src/main/ets/core/MediaFiles.ets', import.meta.url), 'utf8')
  .replace(/^import .*;$/gm, '');
const code = 'export const fileIo = {};\n' + stripTypeScriptTypes(src);
const { MediaFiles, fileIo } = await import('data:text/javascript;base64,' + Buffer.from(code).toString('base64'));
const context = { cacheDir: '/private/cache', filesDir: '/private/files' };

test('缓存回收只处理旧版播放文件和 UUID 导入副本，跳过未知文件及恢复稿', () => {
  const pending = ['playback_1798358912903_1.mp4', 'playback_77_5.mkv',
    'import-10707dad-7e9c-4437-842a-a21dd08f62c3.ssa'];
  const removed = [];
  fileIo.listFileSync = dir => {
    assert.equal(dir, context.cacheDir);
    return [...pending, 'subtitle-recovery.json', 'playback_movie.mp4', 'import-zh.ass',
      'playback_77_5.mkv.bak', '../playback_1_2.mp4', 'edit.ass', 'user/sub.mp4'];
  };
  fileIo.unlinkSync = path => { removed.push(path); if (removed.length === 1) throw Error('locked'); };
  MediaFiles.sweep(context);
  assert.deepEqual(removed, pending.map(n => context.cacheDir + '/' + n));
});

test('超大媒体仅以只读方式访问，换片失败保留前一片，退出不删除所选 URI', async () => {
  const opened = [], closed = [], removed = [];
  fileIo.OpenMode = { READ_ONLY: 11 };
  fileIo.open = async (path, flags) => { opened.push([path, flags]); return {fd: opened.length}; };
  fileIo.stat = async fd => ({size: fd === 1 ? 1107817801 : 0});
  fileIo.closeSync = file => closed.push(file.fd);
  fileIo.unlinkSync = path => removed.push(path);
  const m = new MediaFiles(context);
  const uri = 'file://docs/Download/a.mkv';
  await m.load(uri);
  await assert.rejects(m.load('file://docs/Download/b.mp4'));
  assert.equal(m.path, uri);
  m.clear();
  assert.equal(m.path, '');
  assert.deepEqual(opened, [[uri,11],['file://docs/Download/b.mp4',11]]);
  assert.deepEqual(closed,[1,2]);
  assert.deepEqual(removed,[]);
});
