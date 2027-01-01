# 精准打轴复测（仅限独立调试工程）

1. 在工程根目录运行 `node --test scripts/test-*.mjs`（Node 24、C++20）。使用 `python scripts/fixtures14.py OUT --ffmpeg /path/to/ffmpeg --long` 在空目录生成样本；FFmpeg 需含 libx264、AAC，旁边需有 ffprobe。`frames.json` 来自成片的 ffprobe 输出，而非假设的恒定帧率。
2. 另建一个无签名的工程副本，复制 `OUT` 的七个文件到 `entry/src/main/resources/rawfile/qa14/`。仅在这个副本中把 `TimingProbe.ets` 复制到 `entry/src/main/ets/core/`。普通发行工程不包含这个入口、探针和素材。
3. 在该副本的 Index 页面导入 `timingProbe`，增加一个仅调试可用的 `XComponentController`。用户已完成隐私流程、工作台就绪后，从专用测试开关挂载独立 `XComponent`，不要复用主播放器。示意：

```ts
XComponent({ type: XComponentType.SURFACE, controller: this.qaController })
  .width('256px').height('144px').onLoad(() => {
    AppStorage.setOrCreate('qa14Surface', this.qaController.getXComponentSurfaceId());
    timingProbe(this.getUIContext().getHostContext() as common.UIAbilityContext, false).finally(() => {
      AppStorage.setOrCreate('qa14Run', false);
    });
  })
```

4. 在副本的 EntryAbility 调试分支中，`workbenchProbe=timing14` 令 `AppStorage` 的 `qa14Run` 置真；Index 使用同名 `@StorageProp` 控制上面的节点。`long14` 则直接调用 `timingProbe(this.context, true)`。两者都须先校验 `this.context.applicationInfo.debug`。仅经设备所有者授权部署本地调试签名包，在空白工作台、无视频分析任务时依次执行，每段等待 `TIMING14 DONE`：

```text
hdc -t <USB目标> shell aa start -a EntryAbility -b io.github.qiorz.muke --ps workbenchProbe timing14
hdc -t <USB目标> shell aa start -a EntryAbility -b io.github.qiorz.muke --ps workbenchProbe long14
hdc -t <USB目标> shell hilog -x -T Muke
```

5. 对照四份样片的 `PTS=96`、关键帧及前后索引结果；每组 `player seeks` 应为 `8/8`，还需独立核对 `digits=23,24,25,24,47,48,49,48`。只核对时间回调不能证明视频表面显示了正确的一帧。`generator digits` 是不同的静帧提取通道，`-1` 表示未读出编号，不能算通过；切轨后即时读数也不能代替异步切换确认。
6. 长片应检出 120 个脉冲。万行稿、恢复记录和输出仅在随机隔离子目录中创建，测试结束尝试清理。不得将带测试钩子的工程用作发布工程。
