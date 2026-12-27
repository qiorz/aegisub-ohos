# OHOS 移植进展与已知问题

> 本文件记录**实际执行过程**中的事实：已经验证过什么、剩下什么、每个错误怎么解的。
> 架构与方案见 [ARCHITECTURE.md](ARCHITECTURE.md)，可行性评估见 [PORTING.md](PORTING.md)。

---

## ⚠️ 事故与恢复：误删 3000 行源码（已完全恢复）

**这一条放在最前面，因为它比任何性能数字都重要。**

### 事故

用 PowerShell 做"从标记 A 到标记 B 整块删除"清理临时诊断代码，而结束标记是
一段在多处出现的 `}\n}`；`IndexOf(marker, start)` 返回的是**最后一个**匹配，
于是删除范围从"一小块实验代码"变成了"到文件末尾"，**约 3000 行**
（含整个 `build()`、`lineItem()`、共 84 个方法）被删。**项目没有 git。**

### 恢复

ArkTS 增量编译缓存的 `.msgpack` 里保存了 **`originalCode`——转换前的完整源码**：

```
entry/build/default/cache/default/default@CompileArkTS/esmodule/debug/compiler.cache/modules/
    Index.ets-<hash>.msgpack
```

从中切出 `import {` 到 `struct Index` 结尾的明文，与幸存的文件头部拼装，
**108 个方法全部恢复**，设备端复测全部通过。

### 判据（可复用）

1. **不要用 `IndexOf(marker, start)` 做范围删除**——它不保证返回最近的匹配。
   改为 `Replace(待删的完整文本, '')`：要么精确命中一次，要么不命中，**不可能误伤**。
2. **动刀前备份**，不是损坏之后。
3. **编译缓存是源码的隐藏副本**：`.msgpack` 的 `originalCode` 是转换前源码；
   同目录的 `.ts` 是转换后版本，可作参照。

### 后续要求

`Index.ets` 现在 **4116 行 / 108 个方法**，事故正源于在这么大的文件上做字符串手术。
**下次开工第一件事是拆分它**，拆分前不要再做手术式编辑。

---

## ✅ 真机反馈修复：「打开视频」打不开——**真因是主线程被卡死 20 秒**

**真机反馈**：文件选择器能弹出，选中文件后打不开。真机是 **QXS-W00 / API 26**，
连上后可以直接抓日志（这也证实了签名 profile 里第一条 UDID 就是它）。

### 证据链

1. **缓存目录里文件在位**：`in_418-720p.mp4` 98,872,498 字节 —— **`copyInto` 是好的**，
   所以失败不在选择器、不在复制。
2. **内核日志**：`FREEZE_HALF_HIVIEW_LOG` / **`THREAD_BLOCK_3S`** /
   `appFreeze happend, durationTime: 20932` —— **主线程被阻塞 20.9 秒**。
3. **探针实测（同一文件）**：`opened 1280x720, 19779 frames, 659285 ms` ——
   **视频其实打开成功了**。用户看到的"打不开"是 ANR。

### 根因：打开时构建关键帧索引

`agi_video_open_fd` 会**解复用整份文件**收集 sync 帧来建关键帧列表。
94 MB / 19779 帧 ⇒ **约四万次 `ReadSampleBuffer`**。

原注释写着理由："一遍采样头比解码便宜得多"——**对 770 KB 的示例视频成立，对真实文件不成立**。
这正是"当初为示例验证过的路径，遇到真实输入就崩"的又一处。

**关键发现：这份索引根本不在取帧路径上。** 取帧用的是
`OH_AVDemuxer_SeekToTime(..., SEEK_MODE_PREVIOUS_SYNC)`——**平台自己找前一个关键帧**。
`keyframes` 只被四处读：`keyframe_count` / `keyframes` / `keyframe_at_or_before` /
控制器的上一个下一个关键帧。**打开文件和画一帧都不需要它。**

### 修法：移到按需

索引改为**第一次被问到时**构建。**工作没有省掉，只是移到了需要它的那一刻。**
代价是"大文件上第一次按关键帧按钮会停顿"，而这个代价**被测量并报告**出来
（`agi_video_keyframes_build_ms`），不再是估计。

| 指标 | 之前 | 现在 |
|---|---|---|
| 打开视频（94 MB / 19779 帧） | **>20 000 ms**（判 ANR） | **62 ms** |
| 关键帧列表 | 打开时构建 | 按需，**1393 ms** |
| `THREAD_BLOCK_3S` / `appFreeze` | 有 | **无** |

### 顺带修掉三处相关缺陷

1. **`adoptVideo` 没检查 `openVideo` 返回 null**——把 `videoOpen` 直接设 true 并在空句柄上继续调用，
   所以真实的失败原因（"未知格式"/"没有视频轨"）**从来没到过界面**。
2. **`lastError` 没有 NAPI 绑定**——内核 `agi_last_error()` 一直在，但没有暴露。
   没有它，被拒绝的打开**只能报成"什么都没发生"**，这正是真机反馈的原话。
3. **`videoFrameCount` 没有绑定**——C API 里一直有，只是没接。

### ⚠️ 验证状态

- ✅ **真机设备端验证**（`192.168.1.4:38247`，QXS-W00，API 26）
- ✅ 打开 62 ms、按需构建 1393 ms、无 ANR——**都在真机上实测**
- ❌ **"选择器选完能播"这一步未测**——选择器需要触摸，探针注入不了。
  但探针打开的是**选择器已经复制好的同一个文件**，所以除"点选择器"之外整条路径都已覆盖。

### 一条方法论

这个缺陷的所有特征都指向"解码器不支持"——而这**完全错了**。
真正的信号是内核日志里那三行 ANR，不在应用的日志里。
**当应用日志一片空白时，应该去看系统日志**，因为"应用什么都没记"本身常常就是症状
（日志是在主线程空闲后才刷出来的，而主线程正卡着）。

---

## 🐞 真机反馈修复：「打开视频」不弹文件选择框（上一轮）

**真机上发现**：timing 面板的 `Open video` 点击后没有文件选择框，无法指定视频文件。

**根因**：那个按钮绑的是 `openVideoSample()`——它打开的是 **HAP 内打包的示例视频**，
本来就没有选择器。真机上的表现正是代码所做的事。

**为什么所有检查都没发现**：按钮**是工作的**——它确实打开了视频、画出了帧、通过了显示探针。
错的是**打开的是哪一个**，而"打开示例"的探针**分辨不出这个差别**。
**一个写着「打开视频」却打开固定文件的控件，只有拿着设备的人能发现。**

### 修法

- 新增 `openVideoWithPicker()`：`DocumentSelectOptions`（`.mp4/.mkv/.webm/.m4v/.mov/.avi/.ts/.m2ts`）
  → `copyInto` 复制进沙箱 → 用 fd 打开。复制是必要的：解码器要的 fd 必须活过选择器的授权期。
- 抽出 `adoptVideo(fd, offset, length)`：示例与选择文件**共用**打开之后的全部逻辑
  （尺寸、定位、恢复上次位置、状态行）。**先前的重复正是让那个按钮指向示例的原因。**
- 示例保留独立按钮，**标签改成 `Sample`**，`Open video...` 归给真正的选择器。
- 顺带补上 `videoFrameCount` 的 NAPI 绑定与 TS 封装——C API 里一直有
  `agi_video_frame_count`，只是没绑定；状态行要显示选中文件有多少帧。

### ⚠️ 验证状态（如实写）

- ✅ 编译通过、**签名验证通过**（`verify-app success`，debug profile）
- ✅ `arm64-v8a` 与 `x86_64` 的原生库都在包内
- ❌ **未设备端验证**——模拟器已按要求关闭；而且**文件选择器需要一个触摸**，
  本项目的探针无法注入。**这一项只能由你自己在真机上确认。**
- ❌ `videoFrameCount` 的新绑定同样**未在设备上调过**（只是编译链接通过）

### 一条方法论

这个缺陷**不属于任何一类自动化检查能覆盖的范围**：不是崩溃、不是断言失败、不是性能退化，
而是**控件的行为与它的标签不符**。见心得 130。

---

## ✅ 视频预览 + 字幕叠加：真机截图确认

**目标形态已经成立**：上方 `preview` 表面显示视频帧，字幕**叠在视频上**，
下方波形表面按 `showVideo` 半透明叠同一帧。

### 三个真机专属缺陷，模拟器上一个都发现不了

| 缺陷 | 症状 | 模拟器为什么看不见 |
|---|---|---|
| `OH_VideoDecoder_Configure` 拒绝强制的 `YUVI420`（`AV_ERR_UNSUPPORT = 9`） | **完全不显示画面** | 模拟器接受 YUVI420 |
| `layoutWaveform` 收到 0×0 后 `Math.max(1,0)` 把尺寸**钉死在 1×1**，早退判断让后续回调全成空操作 | **什么都不画** | 模拟器报真实尺寸 |
| 默认的字幕**纹理路径在真机上什么都不画** | 视频在、**字幕不在** | 模拟器上纹理路径正常 |

**前两个已修**，第三个把几何路径改成默认（`g_subtitle_geometry = true`；
纹理路径仍可用 `--ps subgeom 0` 测量）。

### 证据

```
HCODEC: configured pixel format is NV12
frame push: 2764800 bytes, coded 1280x720, preview(ready=y 3086x440) wave(ready=y 1402x119)
subtitle geometry: source 819200 bytes for 1280 x 160, built 8592 vertices (1432 quads)
```

截图：`p3-video-preview-working.jpeg`、`p3-user-mp4-working.jpeg`、
`p3-subtitle-over-video-default.jpeg`

### ❌ 遗留：字幕的缩放与位置

fixture 的 `PlayResY` 是 **160**，视频是 **720p**，所以字比帧还大。
**叠加成立，缩放没做**——需要按 `PlayRes` 与视频显示尺寸的比例缩放/定位。

---

## 🎯 「打开视频」原来是**两个问题叠在一起**

### 第一层：20 秒主线程卡死（✅ 已修，真机验证）

`agi_video_open_fd` 打开时**解复用整份文件**建关键帧索引，而那份索引**不在取帧路径上**
（取帧用 `OH_AVDemuxer_SeekToTime(..., SEEK_MODE_PREVIOUS_SYNC)`）。改成按需构建。

| 指标 | 之前 | 现在 |
|---|---|---|
| 打开 94 MB MP4 | **>20 000 ms**（系统判 ANR） | **62 ms** |
| 打开 195 MB MKV | — | **29 ms** |
| `THREAD_BLOCK_3S` / `appFreeze` | 有 | **无** |

### 第二层：**这台设备解不了那个视频的编码**（❌ 软件无法修）

```
videoFrameRgb: agi_video_frame_rgb: the decoder refused the track format (9)
```

**容器能打开、元数据能读（1280x720、19779 帧、659 秒），但解码器拒绝视频轨。**
大概率是 HEVC Main10 之类的编码/档次，平台解码器不带。**用户的文件很可能就是这样。**

**要区分"文件不支持"和"应用坏了"，只需用 `Sample` 按钮试内置示例（770 KB，已验证可解码）。**

### ✅ 这个原因现在**会显示在界面上**（之前只进日志）

界面上原本写着 `adoptVideo` 成功、`0:00:00.00 (frame 0)`，**画面是黑的**——
读起来像渲染故障，我因此花两轮查表面、视口和 GL，而**答案一直在日志里**。
现在状态栏直接写：`this video cannot be decoded on this device: ...`。
截图 `docs/screenshots/p3-decode-refused-message.jpeg`。

### ✅ 顺带修掉：真机上表面尺寸被钉死在 1×1

`layoutWaveform` 收到 0×0 后 `Math.max(1, 0)` 把尺寸定成 **1×1**，
紧随的早退判断让**后续所有布局回调成为空操作**。现在 0 被视为"还没量到"并回退到显示宽度。
真机确认：`waveform layout: 1402.7 x 120.0 vp`。
**这个缺陷模拟器上永远发现不了**——症状是"什么都不显示"，看起来像渲染坏了。

---

## 🟡 视频预览表面：布局就位，画面受第二层阻塞

新建了**第二个 view 与第二个 XComponent**（`PREVIEW_COMPONENT_ID`），位置在波形**上方**，
`previewView` **不接音频**——因为 `build_waveform` 已经容忍无音频（`!view.audio` 时提前返回），
所以**无音频的 view 天然就是"只画视频+字幕"**，不需要改渲染代码。
取帧改成**解一次、送两个表面**（预览不透明，波形半透明）。

**画面本身还没出现，因为第二层（解码被拒）挡住了**——而这不是预览的问题：
波形表面同样没有画面。**预览这条路径本身已接通**（日志确认两个表面都 attach 成功、
尺寸正确、`frame push` 进入且条件满足）。

---

## ✅ P1 三项进展：脚本信息编辑器完成，附件完成，单控件编辑评估后不做

### 脚本信息编辑器 ✅（设备端验证）

**先纠正一个事实**：ROADMAP 原先写"`[Script Info]` 缺写入 API"。**是错的**——
`agi_doc_info_set` 一直都在。缺的是 NAPI 绑定与 UI。**文档里的"缺什么"和"主要成本"一样，
都是待验证假设。**

补的内容：内核 `agi_doc_info_remove`、NAPI `setInfo`/`removeInfo`、`details` 面板里的
可编辑列表（点值编辑、确认/取消、删除、新增）。**按 key 而非 index 记住编辑目标**——
列表每次编辑后重建，用 index 会让输入落到别的键上。

```
infoprobe CHECK PASSED: [Script Info] writes, overwrites, removes, undoes,
  and a no-op removal records no history
```

内核检查从 43 → **78 项 0 失败**。

### 附件 ✅（设备端验证，含撤销/重做）

核心 C API（6 个函数）+ NAPI 绑定 + `details` 面板里的附件列表（字体/图形分类、名称、大小、
提取到缓存目录、删除、通过文件选择器添加）。内核检查覆盖
"名字在调用返回后仍有效""提取字节与原文件一致""越界返回 null 而非读内存"。

```
attachmentprobe: a new script has no attachments
attachmentprobe: attaching shows in the list (62 bytes stored)
attachmentprobe: extracting reproduces the original bytes
attachmentprobe: removing an attachment is undoable
attachmentprobe: and redoable
```

### 单控件内高亮编辑 ❌ 评估后**不做**（有实测证据）

**原假设是错的**：交接文档说需要自绘文本（Canvas + 自实现光标/选择）。
实际上 ArkUI 从 API 10 起就有 `RichEditor`，本项目 API 26 可用——
这本来是**控件选型**问题。

**但实测发现**（截图 `docs/screenshots/p1-rich-editor-probe.jpeg`）：
组件能构造、能渲染、不崩溃，**但 RichEditor 里的文字是单色**，
而紧挨着的只读视图用**同一份 spans** 着色正确。
**失败点精确定位在"`addTextSpan` 的样式不生效"。**

另有一处真实风险：`onCut`/`onCopy` 可 `preventDefault`，**`onPaste` 不行**——
粘贴绕过 `editBuffer`，而 `commitEdit` 写回的正是它，
**粘贴后按 Apply 会静默提交粘贴前的文本**。

完整理由与"以后要做从哪开始"见 **`docs/P1-3-single-control-editor.md`**。

### 这一轮修掉的两个通用缺陷

**都影响所有"非增量"编辑的撤销，与脚本信息功能无关，且都由新探针发现。**

1. **快照在编辑之后才拍 → 撤销什么都不做。** `recordStep` 发现记录不可用时才克隆，
   而那时已是编辑之后。第一次修补用编辑前的 `lastChangesComplete()` **仍然错**——
   **变更记录描述的是尚未发生的编辑**。最终由**调用方声明**是否需要快照。
2. **空操作也占一步历史。** 删除不存在的键内核不提交任何东西，前端却无条件 `pushStep`。

### 一条方法论教训

`agi_doc_info_get` 返回**共享的 `thread_local` 缓冲区**。我的检查同时持有两次返回值再比较——
**两者指向同一缓冲区，必然相等**，据此我一度断定"克隆里是编辑后的值"，
还去查了 `AssFile` 的拷贝语义（它其实是**正确的深拷贝**）。
**纠正后 4 项克隆检查全过。** 规则：返回值**必须在调用后立刻拷成稳定类型**。

同类的第二个坑（`attachment_list` 返回局部 `std::string` 的 `c_str()`）
**是内核检查当场抓到的**——所以每加一个 C API，先写检查再用。

---

## ✅ 适配器读不到页面访问器：根因已确定并修复

**症状**：探针拆分后，适配器读 `Index` 的访问器全部得到 `undefined`，
而读它的**属性**正常。这个缺口**伪装成产品缺陷**——"移除没有走整份重建路径"
看起来像刷新逻辑错了，而刷新逻辑是对的。

**根因**：**ArkTS 里跨类把 getter 当属性读会返回 `undefined`**。

```ts
// Index 里
get wholeDocumentFetches(): number { return this.coreLinesFetches; }
// 适配器里 —— 读不到
return this.page.wholeDocumentFetches;      // undefined
// 改成普通方法 —— 正常
wholeDocumentFetches(): number { return this.coreLinesFetches; }
```

**三个假设，前两个被实验排除，第三个成立**：

| 假设 | 实验 | 结论 |
|---|---|---|
| 名字与接口成员冲突 | 改名加 `live*`/`snapshot*` | ❌ 没修好 |
| 接口把成员当数据字段 | 把接口成员**全改成方法** | ❌ 没修好 |
| **getter 当属性跨类读** | 页面访问器改成**普通方法** | ✅ **修好** |

**把范围缩到唯一形式的那条观测**：同一适配器上，读页面**属性**（`rows.length`、`core`）
与调用页面**方法**都正常，**只有读 getter 失败**。
"属性行、方法行、getter 不行"这个组合只剩一种解释。

**顺带记一条关于"通过"的**：中途改用另一个读数（fetch 计数）判断时，它打印了
`a removal correctly took the whole-document path`——看着是通过，
**实际是 `undefined <= undefined` 为 false 造成的偶然通过**。
**凡是用读不回来的值做的断言，无论通过还是失败都不可信。**

**结果**：断言现在有**两个独立读数**，都通过——

```
scale: a removal correctly took the whole-document path (7999 rows, matching the document)
scale: whole-document fetches so far: 8 (read again: 8)
```

任何一方将来与另一方矛盾，本身就是发现。

---

## ✅ 整份刷新：251 ms → 122 ms（分段测量找到的真因）

**目标第 2 项写的是"`lines()` 整份搬运是整表路径的主要成本"——测量证明这句话是错的。**

### 先分段测量

把整份重建切成三段，设备端读数：

```
1000 行: fetch 6 ms,  build rows 22 ms,  apply 8 ms
4000 行: fetch 23 ms, build rows 81 ms,  apply 24 ms
8000 行: fetch 21–27 ms, build rows 80–230 ms, apply 0–30 ms
```

**`lines()` 只占 21–27 ms**，真正的成本是**构建行对象**——而 `makeRow` 里最贵的是
`Index.stripTags()`，每行一次。

### `stripTags` 的二次复杂度

原实现有两处问题：`out += c` **逐字符拼接**（每次追加都分配新字符串），
之后又用**三次 `replace`** 扫描结果。改为**数组累积 + 单次扫描**。

### 结果（同一次运行内）

| 指标 | 之前 | 之后 |
|---|---|---|
| 整份文档刷新（8000 行） | **251 ms** | **133 ms** |
| build rows | 140–230 ms | 80–110 ms |
| `stripTags` 本体（2000 行，最小 5 次） | 15 ms | **7 ms** |

### 正确性：与旧实现逐字符比对

`stripTags` 的快速重写最容易悄悄改变行为，所以**保留了旧实现**并逐字符比对 **42 个用例**：
覆盖块外的转义、块内的转义、不配对的花括号、行尾反斜杠、空串，
以及**文档自己的行**。

```
scale: stripTags CHECK PASSED -- identical on 42 cases, including the own lines of the document
```

### ⚠️ 方法教训：第一次改完看起来更慢

首轮 `build rows` 从 140–230 ms 变成 **280–426 ms**。**那是设备负载造成的假象**——
同一配置重跑即 80–110 ms。所以我没有回退，而是**把两种实现放进同一次运行内直接对比**
（各取 5 次最小值），得到可信的 7 ms vs 15 ms。

**跨运行的绝对值仍不可比**；收益只用同一次运行内的配对对比陈述。

---

## ✅ 上一轮规模优化：`summary()` 的 32 ms 已消除

**按 `docs/下次继续.md` 的第一优先项做的。**

### 先测量，再改（同一次运行内的基线）

交接文档估计 `refreshChrome()` 是增量路径 37 ms 的主要构成——方向对，
但**拆分测量指出了更具体的目标**：

```
chrome at 8000 lines -- styles(1) 0 ms, info(3) 0 ms, summary(8000 lines) 32 ms, undo flags 0 ms
at 8000 lines -- whole document 236 ms, after an edit 30 ms, with no edit 29 ms
```

**`summary()` 一项 32 ms，等于整个增量路径的 30 ms**；styles / info / undo 标志全是 0 ms。
所以真正的目标不是"让 chrome 变懒"，而是 `summary()` 里的 O(n) 遍历。

**根因**：`summary()` 报告 `characterCount`，而 `agi_doc_character_count()` 遍历
**每个非注释行的每个字符**——每次刷新都算。

### 做法：内核按需计算 + 缓存

`agi_doc` 增加 `character_count` 与 `character_count_valid`；任何记录到的修改都
**保守地**清掉标志（不分类，宁可多算一次），真正被问到时才重算。

### 复测（同一次运行内）

| 指标 | 优化前 | 优化后 |
|---|---|---|
| **`summary()` 单项** | **32 ms** | **0 ms** |
| 无编辑时刷新 | 29 ms | **2–3 ms** |
| 编辑后刷新 | 30 ms | 25 ms |
| 整份文档 | 236 ms | 152 ms |

### 缓存正确性已单独验证（43 项检查 0 失败）

缓存唯一的失效模式是**陈旧**——一个错的数字看起来毫无异样。检查用**不变量**而非期望值表：
每次编辑后，**文档总数的变化必须等于该行自身字数的变化**。

```
[ ok ] the character count is computed on the first ask
[ ok ] the cached total tracks a line edit exactly (longer / shorter / empty / override blocks)
[ ok ] the cached total drops by exactly a removed line's count
[ ok ] after twenty consecutive edits the cached total still equals a fresh count
```

### 仍未解决：编辑后剩下的 24 ms **不在内核**

逐段计时把增量分支切开：

```
guard 0 ms, change loop 2 ms, chrome 24 ms      ← 每次编辑后稳定复现
```

但把同一件事**拆成读与赋值**分别测：

```
reading the chrome 0 ms, assigning it to the state 0 ms
```

**读 0 ms、赋值 0 ms，而函数整体 24 ms——差额是 ArkUI 的响应式重算**：
一次编辑让 `modified` 从 false 变成 true，`@State` 真的变了，框架于是工作；
"无编辑刷新"没有任何状态变化，所以只要 2–3 ms。

**这不是内核成本，也不是数据获取成本**，所以"让 chrome 变懒"对它无效。已定位，未解决。

### 仍未做

`lines()` 的整份搬运（整表路径 152 ms 的主要成本）——第 2 优先项，本轮未动。

---

## ✅ 第一轮规模性问题：两项均已完成并设备端验证

用户要求解决两处规模性问题。**先测基线，再改，再复测同一指标。**

### 基线（设备端实测）

```
refresh 1000 行 17 ms → 10000 行 147 ms        ← 列表成本，线性
撤销快照 1136 KB/步（万行文档）                ← 栈上限 64 步 ⇒ 约 70 MB
一次编辑含快照 1–2 ms
```

**如果只看时间，会得出"撤销已很快、不用改"**——1–2 ms 完全可接受。
但内存是**每次快照 1.1 MB**。
**同一操作有两种代价（时间与内存）时，必须两种都测。**

### ✅ 内核变更记录 + 行旧值

**问题**：内核一直知道每次修改动了什么（`commit()` 带 `COMMIT_*` 位掩码、还带那一行的指针），
**但没有任何途径把它说出来**，所以前端只能整份克隆。

**做法**：`agi_doc` 记录被改的行**及其修改前的完整内容**。设备端检查 **36 项 0 失败**。

**旧值必须由内核在提交时捕获**——8 个 setter 在赋值**之前**调用 `capture_line()`。
（`AssDialogue` 含侵入式链表钩子**不能整体拷贝**，故用普通字段快照。）

### ✅ 撤销栈已改增量

| 指标 | 基线 | 现在 |
|---|---|---|
| 撤销内存/步 | **1136 KB** | **0 KB**（低于 1 KB 测量精度） |
| 撤销栈深度 | 41 步 | **64 步**（满栈而占用更低） |
| 撤销正确性 | 正确 | `undo CHECK PASSED`：编辑 / 单行移除 / 插入 / 八行批量移除**全部精确还原** |

### ✅ 列表增量刷新（按需渲染）

新增**索引缓存**（id / 纯文本 / 起始时间），未变化时**不跨 NAPI 取整份文档**；
再比对这三项，只重建**内容真的变了**的行（层、演员、边距的改动不产生新行）。
行数变化或记录无法用索引描述时，走整份重建。

**同一次运行内的两条路径对比（8000 行）**：

```
whole document 339 ms | after an edit 42 ms | with no edit 38 ms      ← 约 8×
```

**整份重建曲线**（行数与标签一一对应，检查保证）：

```
1000 行 5 ms · 2000 行 8 ms · 4000 行 17 ms · 8000 行 33 ms
```

**一次编辑+刷新**：66 ms → **40 ms**。

**诚实说明**：两条路径的绝对值不能跨运行比较——基线的整表是 144 ms，
而同一条整表路径在这次运行里是 339 ms（模拟器变慢）。
所以收益用**同一次运行内的对比**陈述（339 vs 42），而不是用跨运行的 144 vs 33。

### 已无未解决项

批量移除的撤销曾失败（`8003 -> 7995` 后撤销仍是 7995），根因是
`recordStep` 遇到批量移除先写的**汇总条目（索引 -1）**就退回快照，而快照在移除**之后**取。
汇总条目已被逐行记录取代，应**跳过**——现在 `undo CHECK PASSED`。

**仍存在的技术债**（不阻塞，未在本轮处理）：
`refreshChrome()` 在每条路径上都会执行，是增量路径 42 ms 的主要构成；
`lines()` 的整份搬运在整表路径上仍是主要成本。



用户要求解决两处规模性问题。**先测基线，再改，再复测同一指标。**

### 基线（设备端实测）

```
refresh 1000 行 17 ms → 10000 行 147 ms        ← 列表成本，线性
撤销快照 1136 KB/步（万行文档）                ← 栈上限 64 步 ⇒ 约 70 MB
一次编辑含快照 1–2 ms
```

**如果只看时间，会得出"撤销已很快、不用改"**——1–2 ms 完全可接受。
但内存是**每次快照 1.1 MB**。
**同一操作有两种代价（时间与内存）时，必须两种都测。**

### ✅ 内核变更记录 + 行旧值（`agi_doc_changes_*` / `agi_doc_change_prior`）

**问题**：内核一直知道每次修改动了什么（`commit()` 带 `COMMIT_*` 位掩码、还带那一行的指针），
**但没有任何途径把它说出来**，所以前端只能整份克隆。

**做法**：在 `agi_doc` 上记录被改的行**及其修改前的完整内容**。设备端检查 **40 项 0 失败**。

**旧值必须由内核在提交时捕获**——这正是第一轮失败的原因：前端在修改**之后**才去读，旧值已被覆盖，
于是每一步的逆向操作都是空的、被当作无变化丢弃，**撤销会静默地什么都不做**。
现在 8 个 setter 在赋值**之前**调用 `capture_line()`，批量移除也逐行记录被删行的索引与内容。

### ✅ 撤销栈已改增量，内存改善已确证

| 指标 | 基线 | 现在 |
|---|---|---|
| 撤销内存/步 | **1136 KB** | **0 KB**（低于 1 KB 的测量精度） |
| 撤销栈深度 | 41 步 | **64 步**（上限，且总内存更小） |
| 撤销正确性 | 正确 | 编辑 / 单行移除 / 插入 **三项全部精确还原** |

`stack 64` 配 `0 KB/步` 是关键：**栈更深而占用更低**，因为每步只存变化的行而不是整份文档。

### ✅ 列表增量刷新

行数不变且记录指明变化行时，只重建那几行并**保持数组同一性**，让 ArkUI 不必 diff 八千行。

**但整表重建的耗时与改写前相当**（8000 行 176–212 ms）。
说明 `refresh()` 的成本主要在 **`lines()` 跨 NAPI 搬运整份文档**，而不是行对象构造。
**这是本轮测量出来但尚未解决的**——下一步应该让 `refresh()` 不必整份读取。

### ❌ 未解决：批量移除的撤销

单行移除已修复（曾因 `applyStepBackward` 用 `edit.index >= lineCount` 判断"行是否缺失"而失败——
从 8000 行删掉索引 5 后文档有 7999 行，`5 < 7999`，于是它**不插入**，只是把旧值写到另一行上）。

**批量移除仍未还原**：`8003 -> 7995` 后撤销，行数仍是 7995。
记录本身现在是正确的（`complete=1, changes=18`），所以问题在撤销的应用路径，
**已定位到 `applyStepBackward` 未按预期处理该步骤，尚未查清**。

### 本轮修掉的真实缺陷（都不是我原本要改的地方）

- **`changes()` 空缓冲区被当作失败**：`napi_create_arraybuffer(env, 0, ...)` 合法地给出 `nullptr`，
  我却把 `!owned` 抛了异常 → "打开文档后的第一次刷新"必然失败，表现为列表为空。
- **`lineCount` 与 `summary()` 的属性同名**：调用不报编译错，只是 `undefined`，异常中断启动路径。
- **`applyStepBackward` 用索引判断"行是否缺失"**：批量/单行移除之后该判断为假，导致不插入。
- **`all_lines` 被误设**：守卫读了**解析前**的索引覆盖值（移除时为 -1），
  使每次单行移除都被当作批量操作 → 走快照路径，而快照在移除**之后**取，撤销等于没做。



用户要求解决两处规模性问题。**先测基线，再改**——判断全部来自设备读数。

### 基线（设备端实测）

```
refresh 1000 行 → 17 ms      10000 行 → 147 ms        ← 线性，卡顿源
50 次编辑 → RSS +56808 KB  = 1136 KB 每次快照         ← 万行文档每步克隆约 1.1 MB
一次编辑含撤销快照 → 1–2 ms
```

**如果只看时间，会得出"撤销已很快、不用改"**——1–2 ms 完全可接受。
但内存是**每次快照 1.1 MB**，撤销栈 64 步上限就是**约 70 MB**。
**同一操作有两种代价时，必须两种都测。**

### ✅ 已完成并验证：内核的变更记录（`agi_doc_changes_*`）

**问题**：内核一直知道每次修改动了什么（`commit()` 带 `COMMIT_*` 位掩码、单行修改还带那一行的指针），
**但没有任何途径把它说出来**，所以前端只能整份克隆、整表重建。

**做法**：在 `agi_doc` 上记录被改的行 + 五个查询函数。
新增检查 `native/probe/change_checks.cpp`，设备端 **27 项 0 失败**：

```
单行编辑 → 1 条、索引正确、类型正确，且不置 "all"
重排 / 样式 / 脚本信息 → 置 "all"（无法用行索引表达，必须明说）
移除 → 索引为 -1（行没了），靠类型掩码区分
被拒绝 / 越界的编辑 → 记录为空
清理后编辑 → 恰好那一次；不清理 → 累积（不丢改动）
```

契约是**"先清空，再修改"**；不清理时累积是**更安全**的默认（累积记录不丢改动，悄悄重置的会丢）。

**这组检查抓到的三个问题（都是我写的）**：注释写的契约与实现不符（我写"每次编辑"，实际是累积）；
`agi_doc_new()` **自带一条默认行**导致夹具多插一行；检查函数放在命名空间里而 CLI 在全局找它。

### ✅ 已完成并验证：列表增量刷新

`refresh()` 现在读内核的变更记录：**行数不变且记录指明了变化行时，只重建那几行并保持数组同一性**，
让 ArkUI 不必 diff 八千行；行数变化（插入/删除/重排）时整表重建。

**列表刷新耗时曲线（整表重建路径，与基线同口径）**：

```
1000 行 23 ms · 2000 行 41 ms · 4000 行 90 ms · 8000 行 176 ms
```

一次单行编辑后的刷新只重建一行。**但整表重建的耗时与改写前相当**——
说明 `refresh()` 的成本主要在 `lines()` 跨 NAPI 搬运整份文档，而不是行对象构造。
这一点是本轮**测量出来但尚未解决**的，见下。

### ❌ 未完成：撤销栈改增量（已回退到正确行为）

增量撤销**写了但不工作**。设备端读数：

```
recordStep: edit text count 8000 -> 8000, changes 2, captured 0
```

**根因**：`snapshotChangedLines()` 在修改**之前**读变更记录来学习"哪些行会动"，
但记录在修改发生前是空的，修改之后旧值已被覆盖。
于是每一步的逆向操作都是空的，被当作无变化丢弃——**撤销会静默地什么都不做**。

**这比它要省的内存更糟**，所以已回退为整份快照，撤销行为正确（`undo CHECK PASSED`，
编辑/删除/插入都能精确还原）。

**正确修法**：内核在提交时保存每行的旧值——这是 setter 层的改动，不是前端能做的。

**还发现一个独立缺陷**：批量删除多行后撤销，**行没有回来**（`the bulk removal did not take effect`）。
已记录，未修。

### 🔍 本轮最大的教训：诊断本身在骗我

这一轮我花掉了很多轮次，因为**三个连续的诊断缺陷伪装成了产品缺陷**：

1. **`refresh()` 的 `catch` 把异常变成空**。`changes()` 在**无变更**时返回长度 0 的缓冲，
   `napi_create_arraybuffer(env, 0, ...)` 合法地给出 `nullptr`，而我把 `!owned` 当失败抛异常。
   于是"打开文档后的第一次刷新"必然失败，表现为**列表为空 + 刷新 0 ms**——
   看起来像增量分支写错了。`changes 2, captured 0` 那条线索最终把它挖出来。
2. **`hilog` 占位符 5 个但只传 4 个参数**——调用抛异常，落在刚做测量的循环里，
   于是**被测量的 `refresh()` 从未执行**。读数"rows 0, refresh 0 ms"再次像产品缺陷。
3. **`lineCount` 与 `summary()` 上的属性同名**——调用不报编译错，只是 `undefined`，
   抛出的异常中断了整个启动路径，看起来像卡死。

**共同形状：一个诊断失败，产生了与产品缺陷一模一样的读数。**
与之前几轮"探针干扰被测对象""探针共用门控"是同一类，但这次是**三层叠加**，
所以每修一层都像是修好了，实际只是露出了下一层。

### 净结果（相对基线）

| 指标 | 基线 | 现在 |
|---|---|---|
| 变更记录 | 不存在 | ✅ 27 项检查 0 失败 |
| 列表刷新（整表） | 8000 行 144 ms | 8000 行 176 ms（同量级） |
| 单行编辑后的刷新 | 重建全部行 | 只重建变化的行 |
| 撤销内存/步 | 1136 KB | 904 KB（仍为快照，未改） |
| 撤销正确性 | 正确 | 正确（已回退，未被破坏） |

**没有达到预期**：撤销内存只降了约 20%（因为仍是快照），列表整表重建耗时未降。
增量撤销未完成，批量删除撤销有缺陷。



用户要求解决两处规模性问题。**先测基线，再改**——这一项的判断全部来自设备读数。

### 基线（万行脚本，设备端实测）

```
scale: refresh with 1000 lines takes 17 ms
scale: refresh with 4000 lines takes 57 ms
scale: refresh with 10000 lines takes 147 ms     ← 线性，卡顿源
scale: 50 edits changed RSS by 56808 KB (1136 KB per snapshot)
scale: one edit with undo snapshot takes 1 ms
```

两条结论：

1. **列表刷新随行数线性增长，万行 147 ms**——每输入一个字符就重建全部 10001 个 row 对象，
   并整体替换 `@State` 数组；
2. **撤销快照每次约 1.1 MB**（万行文档），撤销栈 64 步上限 ⇒ 约 70 MB。
   **时间只有 1–2 ms 而内存是真的**——这正是"只用时间判断会得出错误结论"的例子：
   1 MB 的拷贝在 1 ms 内完成是合理的，而用户付出的是内存。

### 已完成：内核的变更记录（`agi_doc_changes_*`）

**问题**：内核一直知道每次修改动了什么——`commit()` 带着 `COMMIT_*` 位掩码，
单行修改还带着那一行的指针——**但没有任何途径把它说出来**。
所以前端只能整份克隆、整表重建。

**做法**：在 `agi_doc` 上记录被改的行，并加五个查询函数。设备端检查覆盖：

```
单行编辑 → 记录 1 条、索引正确、类型正确，且不置 "all"
重排 / 样式 / 脚本信息 → 置 "all"（无法用行索引表达，必须明说）
移除 → 索引为 -1（行没了，没有可命名的索引），靠类型掩码区分
被拒绝或越界的编辑 → 记录为空
清理后编辑 → 描述恰好那一次；不清理则累积（不丢改动）
```

**契约是"先清空，再修改"**。不清理时记录累积——**这是更安全的默认**：
累积的记录仍包含每一次改动，而悄悄重置的记录会丢掉一些。

**新增检查** `native/probe/change_checks.cpp`，设备端 **27 项 0 失败**。
记录是前端一切增量行为的地基；它错了会表现为"某行显示陈旧文本"或
"撤销恢复了错误的东西"，而那两种症状很难回溯到一个缺失的索引——
**所以先单独验证记录，再让 UI 依赖它。**

**检查抓到的三个问题（都是我写的）**：

- 记录语义与我注释里写的不符（我写"每次编辑"，实际是累积）→ 改为明确契约并断言两种行为；
- `agi_doc_new()` **自带一条默认行**，我的夹具多插了一行 → 计数检查当场抓住；
- 检查文件把函数放在命名空间里而 CLI 在全局找它 → 链接错误。

### 未完成

- `agi_doc_changes_*` **尚未接到 NAPI 与 ArkTS**；
- **撤销栈尚未改为逆操作**（仍是每次 `native.clone`）；
- **列表刷新尚未改为增量**（仍重建全部 row）；
- 因此**优化后的对比数字尚未产生**。


---


## ✅ 显示验证已纳入自动化回归（`device-verify.ps1`）

---

## ✅ 视频显示（P2-D）：已完成（视频帧画在波形面板上）

新增 `display probes on device` 步骤，每次跑 `device-verify.ps1` 都会：
启动应用带齐探针开关、等待图层与视频就绪、**读判定而不是解释数字**。

```
[ ok ] subtitle preview follows the timeline
[ ok ] subtitle preview follows a seek
[ ok ] the video frame reaches the screen
[ ok ] the subtitle layer reaches the framebuffer
DISPLAY PROBES PASSED
```

除四条"必须出现"外，还有**负向断言**，它们才是关键：

- `subtitle preview:` 必须出现 —— **一次都没跑的探针，与跑通了的探针无法区分**；
- `video probe:` 必须出现；
- `NOT READY` 出现即失败（"没测"不能当"通过"）；
- `CHECK FAILED` 出现即失败。

### 这一步立刻抓到了两个真 bug

**① 视频探针从未运行。** 它和字幕探针共用同一个门控（要求字幕纹理就绪）——
而一次运行里字幕来得晚、视频来得早，于是视频根本没测。**两个独立功能共用一个门。**

**② 修好①之后它仍需要 `--ps probeframe`。** 而这个参数的来历是：
**字幕**探针会覆盖帧缓冲所以只能在选定帧跑一次；
**视频**探针只读、不留下任何东西、靠自己的标志只跑一次。
**要求帧号是从它曾经的邻居那里继承来的，不是它自身的需要。**

于是视频探针改为**无条件运行**——**不需要参数的诊断，才不会被忘记武装**。

### 顺带修正的一个行为缺陷

拖动/点击时间轴定位后，字幕**不会更新**：
`refreshSubtitlePreview` 只被播放轮询和波形就绪调用。
而且它读的是 `playbackPositionMs`（播放器位置）而非 `playheadMs`（光标位置）——
**暂停时两者会不一致**，屏幕上两个东西会声称不同的时间。

改为以 `playheadMs` 为准（与光标同源），并在定位处刷新。



视频帧经 `OH_VideoDecoder` 解码成 RGB24，上传为纹理，**画在字幕之下、波形之上**，
按并集缩放并居中（不拉伸）。

设备端证据：

```
videopos: 0:00:00.00 (frame 0) -> next -> frame 1 -> frame 2 -> prev -> frame 1
videopos after keyframe: 0:00:03.80 (frame 95)
videopos stored in the script: 95
video rect: view 1084 x 120 frame 320 x 176 -> draw 218 x 120 at 433,0 aspect 1.818182 vs 9.033333
video probe: frame 320 x 176 drawn 218 x 120 at 433,0, 26160 pixels sampled,
             321 distinct colours -> a picture is on screen
```

截图 `docs/_vid_zoom.png` 可见真实画面（320×176，等比缩放为 218×120，位置 433,0——
与 `video rect` 的计算完全一致）。

### 为什么用"不同颜色数"而不是"亮点数"

字幕的度量是**覆盖像素计数**，因为它的内容是稀疏文字。视频正相反：
**它把矩形填满**，所以亮点计数会饱和，说不出**画的是哪一帧**。

不同颜色数能区分两种失败：矩形是**单一平色**说明四边形画了但纹理没读到内容；
**颜色很多**说明画面真的到了。背景是单一色，所以超过十几个颜色就只能是视频。

### 这一项的结构值得记

**整条链路早就写好了**——`videoFrameRgb`（NAPI）、`setWaveVideoFrame`（NAPI + 视图侧）、
`sync_video_frame`/`draw_video_frame`（渲染器）、`video_rgb`/`video_dirty`/`video_opacity`
（视图状态）、`showVideoFrameOnWaveform`（ArkTS）、内置 `sample-video.mp4`——
**而从来没有验证过它是否画得出来**。P2-D 一直标着"未开始"。

接上验证后一次运行就通过了。这与本项里反复出现的主题相反：
**这一次不是"以为在起作用但其实没接线"，而是"接线完整但从未验证"**——
前者是谎报，后者是空缺，两者都会让人对状态判断错误。

**用法**：`--ps panel timing --ps videopos 1`。

---

## ✅ 实时字幕预览：已完成（按时间轴渲染真实字幕行）

---

## ✅ P3 字幕渲染预览：已完成（字幕出现在屏幕上）

在 P3 完成（字幕能上屏）之后接上的第一项：预览**不再渲染内置示例文本**，
而是读取**当前打开的文档**、按**播放位置**选择对白行、用 libass 渲染、经几何路径上屏。

设备端证据（`--ps panel timing --ps subgeom 1 --ps scriptfixture 1`）：

```
script fixture: wrote 704 bytes to the sandbox
script fixture: opened with 2 lines
subtitle preview: 2 lines, chose 1000..3000, rendering at 2000 ms
subtitle preview: chosen text is first line of the preview
subtitle preview: at 0 ms -> 2 images, 1280 x 160, covered 9221
frame 7: framebuffer: bright(>200)=3208, max=255
```

截图（`docs/_liveok_zoom.png`）可见 **"first line of the preview"**。

### 像素断言：预览真的跟随时间

截图只能说明"屏幕上有一行字"，**说不出这一行是不是该时刻的那一行**——
停在某一行的预览，在看图时与正确的预览完全一样。所以两行各自渲染、
逐项比较测量值：

```
preview timeline: 2000ms covered=9221  box 319,89..961,151
                  5000ms covered=10627 box 273,89..1007,151
                  3500ms covered=0
preview timeline CHECK PASSED: two lines differ, the gap between them is empty
```

三条断言：**两行中点渲染出不同的覆盖与包围盒**（是不同文本）、
**行间空隙渲染为 0**（不是一直画着某一行）。

### 过程中发现的三个真问题

1. **`--ps script` 从未被应用消费。** `DebugLaunch` 一直在解析它，
   但只有 shell 程序用了它——所以在应用里 `--ps script <路径>` **静默无效**。
   一个存在、有文档、却没接线的参数；这正是这一系列工作反复遇到的形状。
2. **应用沙箱读不到 `/data/local/tmp`**（`rwxrwx--x`，其他用户不可读），
   而 **`hdc file send` 写不进应用沙箱**（`rwxrwx---`）。两条路都不通，
   所以夹具由**应用自己写入沙箱**——与 `selftest-tone.aac` 已有的约定一致。
3. **空白默认行会被选中。** 新文档带一条文本为空、跨整个时间轴的对白行，
   它满足"时间合法、覆盖当前位置"，渲染出来什么都没有——
   于是预览报 `0 images` 却看起来像找到了行。选择条件因此加上"文本非空"。



设备端截图（`docs/_sub3_zoom.png`）可见 **"Hello from libass"**，方向正确，
画在波形面板上；逐像素读数为 `bright(>200)=2638, max=255`（修复前是 0 / 27）。

**根因不是渲染代码，而是测量顺序**：帧末读回器在几何绘制**之前**执行，
所以此前所有"字幕画不出"的读数**从未观测过字幕**。详见 §3.20。

**走的路线是几何路径**（覆盖率掩膜按行展开成横条，经 `flush` 走与波形相同的
实心管线），不是纹理路径。纹理路径至今未被解释，但**已不再是阻塞点**。

用 `--ps subgeom 1` 走几何路径；不传该参数则走原来的纹理路径，两者可用同一构建对比。

---

## 1. 当前状态

| 里程碑 | 状态 | 证据 |
|---|---|---|
| OHOS 工具链交叉编译 + 链接 | ✅ | `scripts/probe-native.ps1` 产出 arm64-v8a 与 x86_64 两种 ABI 的真实 OHOS ELF，`NEEDED` 正确指向 `libicu.so` / `libz.so` / `libc++_shared.so` / `libc.so` |
| wxWidgets 兼容层 | ✅ | 探针内 10 项 `wxString`/`wxArrayString` 断言随二进制编译链接通过 |
| Boost 头文件获取 | ✅ | 逐模块抓取（见 §3），`third_party/boost` 现有 **7,293 个头文件 / 58 个模块** |
| 端口自身实现文件编译 | ✅ | `scripts/check-port.ps1`：**22 / 22 通过，0 失败** |
| **完整核心构建（`libaegisub_ohos.so`）** | ✅ | `scripts/build-native.ps1` 成功产出 `libaegisub_ohos.so` 与 `libaegisub_core.a`（arm64-v8a 与 x86_64 两种 ABI） |
| **真机/模拟器运行（探针）** | ✅ | 在 2in1 模拟器镜像上 `aegisub_probe` **全部通过**（见 §2.2） |
| **真机/模拟器运行（完整内核）** | ✅ | `aegisub_cli` 在设备上跑完整字幕流水线：**53 项检查全部通过**（见 §2.3） |
| **HAP 打包 + 签名 + 安装 + 启动** | ✅ | 见 §2.4：签名 HAP 安装成功，应用启动，ArkTS 加载 NAPI 模块并读到内核版本 |
| **P1 编辑 UI（多选/剪贴板/查找替换/样式/时间轴工具）** | ✅ | 内核与 UI 均已在设备上验证，见 §2.5 |
| **P1 标签高亮编辑器** | ✅ | 复用上游词法，设备上 220 项检查全过 + 换算自检 8/8，见 §2.8 |

### 2.8 标签高亮编辑器

**高亮规则来自上游，不是重写。** 核心能力本来就存在于移植进来的
`libaegisub/ass/dialogue_parser.cpp`：

```
TokenizeDialogueBody()  把字幕正文切开
MarkDrawings()          把 \p1... 的图形命令标成 DRAWING_*
SplitWords()            把 TEXT 里的词单独切出来
SyntaxHighlight()       把每个 token 映射到一个 SyntaxStyle
```

`agi_doc_highlight()` 只做了两件事：把 `std::vector<DialogueToken>`（只有 length）
补成带 offset 的连续区间，以及把样式索引原样透传。**词法一条规则都没重写**——
重写词法正是移植版与上游逐渐分叉的典型路径。

设备端结果（`aegisub_cli`，`HIGHLIGHT CHECK`）：

```
-- highlight: offsets and coverage --
  token 区间连续、完整覆盖整串、verify 一致：空串 / 纯 ASCII / override 对 /
  双参数标签 / \N / 图形 / 颜色标签 / 汉字 / 汉字在花括号内 / 汉字夹在 \N 之间 / emoji 包围标签
  offset 确实是字节偏移：4 个汉字之后的 { 位于第 12 字节
-- highlight: classification --
  \i -> TAG，1 -> PARAMETER，{} -> OVERRIDE，hello -> NORMAL
  \pos(960,540) -> TAG + PUNCTUATION
  \N -> LINE_BREAK（token 就是 \N 本身）
  {\p1}m 0 0 l 100 0{\p0} -> DRAWING_CMD + DRAWING_X/Y
-- highlight: robustness --
  未闭合的块 / 游离花括号 / 单个反斜杠 / 非法 UTF-8 / 4000 字节长行：全部连续完整
  空指针被拒绝；null / 零容量缓冲区返回 0
HIGHLIGHT CHECK PASSED: 75 checks, 0 failures
```

加上既有的 CORE 53 项与 PHASE 1 92 项，设备上合计 **220 项检查，0 失败**。

**界面**：[editor-highlight.jpeg](screenshots/editor-highlight.jpeg)

编辑器采用左右分栏：左侧 `TextArea` 编辑含标签的原始文本，右侧实时渲染高亮结果。
ArkUI 的 `TextArea` 是原生文本控件、**无法内嵌 Span**，所以"同一控件内既高亮又可编辑"
做不到；分栏比上下堆叠更好用——左右都是等宽的等宽字体，输入时可以逐字符对照。
配色见 `entry/src/main/ets/core/SyntaxPalette.ets`，只列常用类别（十四类全列出来就没人看了）。

### 2.9 起点自检抓到的一个真 bug

字节偏移（内核）与 UTF-16 索引（ArkUI）的换算无法靠肉眼验证：**ASCII 下两者相同**，
所以一个 off-by-N 会通过所有 ASCII 测试，然后让每一行含中文或 emoji 的字幕错位。

为此加了 `AegisubCore.auditHighlight()`：把算出的 UTF-16 区间切片，**重新编码回 UTF-8**，
字节数必须等于内核报的 token 长度。启动时对 8 个样本自动跑一遍并写进 hilog。

它第一次运行就报出：

```
highlight audit FAILED for "😀{\i1}x{\i0}😀": spans cover 14 units but the text is 15
```

根因：构建字节→单元映射表时，我对代理对（surrogate pair）**在记录后半个单元之前
就把字节计数加了 4**，导致一个 UTF-16 位置被虚增，凡是含增补平面字符（emoji）的行
都会整体偏移一位。修法是前后两个单元记录**同一个**字节偏移——它们本来就共享起始位置。

汉字样本当时全部通过，**只有 emoji 样本暴露了它**。

> 同一轮里还发现自检本身写错过一次：样本里的 CJK 我写成了 `'\\u4E2D'`，
> 结果字符串里是**字面反斜杠加 u**，那几个"CJK"样本其实是纯 ASCII，什么也没验证。
> 改成 `String.fromCharCode(0x4E2D, ...)` 后源码保持 ASCII、运行时是真多字节。


### 2.5 P1 编辑 UI 的设备验证

**内核侧**（`aegisub_cli`，与 NAPI 模块走同一套 C API）：新增 92 项检查，
**92 / 92 通过**，覆盖：

```
-- multi-line selection --
  按 id 删除多行（忽略失效 id）、按 id 移动、越界目标钳制、删除空行
-- clipboard --
  复制块（文本/样式/时间/注释标记全保留）、粘贴、未知样式回退到 Default
-- find and replace --
  dry run 不改文档、大小写敏感/不敏感、普通与正则（含捕获组反向引用）、
  无效正则不失败、空 needle 无操作、inComment 过滤、caret advance 统计
-- style management --
  新建（复制现有样式）、重名/空名拒绝、改名并同步重指向引用行、
  改字段往返、越界索引拒绝、重排序、删除并回退、最后一个样式受保护
```

**UI 侧**（HarmonyOS 应用进程，截图见 `docs/screenshots/`）：

| 面板 / 功能 | 证据 |
|---|---|
| 工具栏（Paste/Find/Styles/Timing/Select all/Details） | [p1-editor.jpeg](screenshots/p1-editor.jpeg) |
| 样式面板 + 样式编辑器（Name/Font/Size/Margins/Bold/Italic） | [p1-styles.jpeg](screenshots/p1-styles.jpeg) |
| 时间轴工具 + 选择栏（`1 selected`、勾选框、行高亮） | [p1-timing.jpeg](screenshots/p1-timing.jpeg) |
| 查找替换面板（Regex/Match case/Comments 开关 + "0 match(es) in 0 line(s)" 报告） | [p1-find.jpeg](screenshots/p1-find.jpeg) |

> 这些截图由 `aa start --ps panel <名称>` 驱动：`EntryAbility` 接收可选启动参数，
> 页面首次出现时应用它们（见 `entry/src/main/ets/core/DebugLaunch.ets`）。
> 这不是为了好看——**一个首次渲染就崩溃的面板照样能编译通过**，所以"构建成功"
> 不构成证据。事实上正是这条通道抓到了下面两个 NAPI 崩溃。

### 2.6 P1 抓到的两个 NAPI 崩溃（都是真 bug，非测试问题）

两个都是 SIGSEGV（`reason=Cpp Crash`），且**只在实际渲染面板时才触发**：

**① `napi_get_value_int32()` 对 `undefined` 段错误**

```
#01 libace_napi.z.so(napi_get_value_int32+61)
#02 libaegisub_ohos.so
Reason: Signal:SIGSEGV
```

ArkTS 在**省略可选参数时传的是 `undefined`**，而 `undefined` 不是 null，
原来的 `if (!value)` 守卫拦不住它。影响面是整个模块的**每一个可选参数**，
不只是触发它的那个调用点。修法：所有取值 helper 先用 `napi_typeof` 判类型。

**② `napi_get_cb_info` 的 `argc` 声明小于 argv 数组**

```
#00 libark_jsruntime.so(panda::JSValueRef::IsNumber())
#01 libace_napi.z.so(napi_typeof+93)
```

`napi_get_cb_info(env, info, &argc, argv, ...)` 里 **`argc` 是 argv 数组的大小**，
不是"我关心的参数个数"。`js_find` 里写了 `argc = 2` 却开了 `argv[6]`，
于是 `argv[2..5]` 是**未初始化的垃圾句柄**，`napi_typeof` 读它就崩。
修法：`argc` 必须覆盖整个数组。

这两个都属于"静态审查看不出来、只有真机跑 UI 才会暴露"的类型。

### 2.7 已知的环境限制（不是缺陷）

- **无法从 `hdc shell` 往应用沙箱放文件**：`/data/app/el2/100/base/<bundle>/...` 由
  `hdc` 写入会被拒（permission denied），而沙箱在应用外的映射路径
  `/data/storage/el2/base/...` 只在该应用的用户上下文中存在。
  因此 `--ps script <路径>` 只能加载应用自己有权读的位置；
  用 `/data/local/tmp/...` 会被 SELinux 拒绝。
  真实文件加载走应用自己的文件选择器（`openScript` → `copyInto` → `openFile`），
  这条路径是正常可用的。


### 2.2 设备上的探针结果（ICU / iconv / zlib / 字素切分）

在 HarmonyOS 2in1 模拟器（`MateBook Pro`，x86_64，HarmonyOS 7.0.0，API 26）上：

```
ICU 72.1, zlib 1.3.1
__OHOS__=1  __MUSL__=1  x86_64=1

[ ok ] wx compat: 9 项（拼接 / 比较 / UTF-8 原样 / wxArrayString）
[ ok ] ICU: u_charType, u_strFoldCase, u_strToLower 全部可用
[ ok ] ICU: ubrk_open 以 U_MISSING_RESOURCE_ERROR 失败 —— 平台未提供断字数据（见 §3.1）
[ ok ] port segmentation: 组合符号 / 中文 / ZWJ emoji / CRLF / 空串 / ASCII
[ ok ] port segmentation: 分段可无损重组、词模式识别
[ ok ] iconv: GB18030 / Shift_JIS / BIG5 / CP1252 / UTF-16LE → UTF-8
[ ok ] zlib: compress + decompress 往返
PROBE PASSED (0 failures)
```

### 2.3 设备上的完整内核结果

`aegisub_cli`（用与 NAPI 模块相同的 C API 驱动真实 Aegisub 代码）在设备上：

```
[ ok ] 解析内存中的 ASS、5 行、2 样式、PlayRes 1280x720、ScriptType v4.00+
[ ok ] 行字段（时间/样式/注释标记/保留 override 标签）
[ ok ] 字符统计（ASCII 13、CJK 4，走端口的字素切分）
[ ok ] 编辑：改文本/时间/样式、拒绝倒置时间、拒绝未知样式
[ ok ] 增删行、平移时间、缩放时间、拒绝负缩放
[ ok ] 去标签、排序、合并重复、拆分重叠
[ ok ] 序列化并重新解析（往返保持行数与样式）
[ ok ] 文件读写 + 重新加载
[ ok ] 导出 SRT（非 ASS 写出路径）
CORE CHECK PASSED: 53 checks, 0 failures
```

### 2.4 HAP 打包、签名、安装与启动

| 步骤 | 结果 |
|---|---|
| `hvigorw assembleHap` | 成功；原生 CMake 任务被自动调用，两个 ABI 的 `libaegisub_ohos.so` 都打进包 |
| 本地调试签名（`scripts/sign-hap.ps1`） | 成功。用 SDK 自带的 `OpenHarmony.p12`（口令 `123456`）+ `UnsgnedDebugProfileTemplate.json` + `hap-sign-tool.jar` 完成 profile 与应用签名 |
| `hdc install` | 成功安装 `org.aegisub.ohos` |
| `aa start -a EntryAbility -b org.aegisub.ohos` | 成功启动，进程存活 |
| **ArkTS 加载 NAPI 模块** | **成功**。hilog 中来自应用进程： |

```
A0a361/Aegisub: [agi/options] New Options object
A0a361/Aegisub: [agi/io/open/file] "/data/storage/el2/base/haps/entry/files/aegisub/config.json"
A0a361/Aegisub: Aegisub core 3.5.0-ohos.1 ready
A0a361/Aegisub: content loaded
```

其中 `Aegisub core 3.5.0-ohos.1 ready` 由 ArkTS 的 `AegisubCore.instance().version` 打印，
即 `import nativeAegisub from 'libaegisub_ohos.so'` 成功、跨 NAPI 边界调用成功；
`[agi/options]` 那行还证明 `OptionsBootstrap` 的加载期初始化在 HAP 沙箱里也正常工作。

界面截图见 [docs/screenshots/app-running.jpeg](screenshots/app-running.jpeg)：
HarmonyOS 2in1 桌面上的 Aegisub 窗口，底部状态栏显示 `Aegisub 3.5.0-ohos.1 -- subtitle core loaded`，
工具栏 New/Open/Save/Undo/Redo/Details，字幕列表显示默认文档（1 行、`Default`、`0:00:00.00–0:00:05.00`）。

> 只需一个命令即可完整复现设备端的全流程：
> ```powershell
> powershell -ExecutionPolicy Bypass -File scripts/device-verify.ps1
> ```
> 它会依次构建、签名、安装、启动应用、抓取 hilog 并给出结论。

### 产物验证（`llvm-readelf` / `llvm-nm` 实测）

```
ELF64 / AArch64 / DYN (Shared object file)

NEEDED  libace_napi.z.so     <- OHOS NAPI 运行时
NEEDED  libhilog_ndk.z.so    <- OHOS 日志
NEEDED  libz.so              <- sysroot zlib
NEEDED  libicu.so            <- sysroot ICU
NEEDED  libc++_shared.so     <- OHOS C++ 运行时
NEEDED  libc.so              <- musl
```

**48 个 `agi_*` C API 符号全部导出**（`agi_doc_load`、`agi_doc_line_set_text`、
`agi_doc_shift_times`、`agi_doc_serialize`、`agi_version`…），NAPI 注册符号
`RegisterAegisubModule` 存在；运行期由系统解析的符号包含 `napi_*`、`OH_LOG_Print`、
`ubrk_*`、`ucol_*`、`ucnv_*`、`iconv*` —— 证明 OHOS 侧确实只用到了系统已有的 ICU/iconv。

---

## 2. 复现命令

```powershell
powershell -ExecutionPolicy Bypass -File scripts/fetch-boost-headers.ps1   # 获取 Boost 头文件
powershell -ExecutionPolicy Bypass -File scripts/sync-upstream.ps1        # 同步上游源码
powershell -ExecutionPolicy Bypass -File scripts/gen-forks.ps1            # 生成最小改动副本
powershell -ExecutionPolicy Bypass -File scripts/probe-native.ps1         # 工具链冒烟测试
powershell -ExecutionPolicy Bypass -File scripts/check-port.ps1           # 端口文件语法检查
powershell -ExecutionPolicy Bypass -File scripts/build-native.ps1         # 完整核心构建
```

---

## 3. 为什么 Boost 要逐模块抓取（重要经验）

**结论：不要试图下载 `boost-1.83.0.tar.xz`（89.5 MB）。**

本机网络环境下这条路走不通，且失败方式很隐蔽：

| 尝试 | 结果 |
|---|---|
| 直连 `archives.boost.io` / `boost.org` | 404 或不可达 |
| 直连 `raw.githubusercontent.com` | 不可达 |
| 直连 GitHub Release | 不可达 |
| GitHub 代理（`gh-proxy.com` 可用）单连接 | 约 40–70 KB/s，89.5 MB 需 40 分钟以上 |
| `curl --continue-at -` 断点续传 | **在该代理下完全无效**，文件不增长 |
| 自己按已下载字节数发 `Range` 请求再追加 | 得到 89.5 MB、xz magic 正确、长度正确的文件，**但解压时报 "Truncated input file"** |

最后一条的根因：代理**有时会忽略 `Range` 头并返回整个文件（HTTP 200）**，把它追加到已有数据后面会整体错位。即使加了 xz magic 校验也不够——magic 只占开头 6 字节，错位发生在中间时无法发现。

**改用逐模块抓取后解决**：Boost 的每个库在 GitHub 上是独立仓库（`boostorg/config`、`boostorg/interprocess`…），头文件在 `include/boost/` 下，每个归档只有几百 KB。脚本 `fetch-boost-headers.ps1`：

1. 先 `HEAD` 取 `Content-Length`；
2. 下载后要求**长度精确匹配**（挡住截断）；
3. 校验 gzip magic（挡住 HTML 错误页）；
4. `tar -tzf` 能完整列出（挡住长度对但尾部损坏的情况）；
5. 任何一项不过就重试，最多 12 次、镜像轮换。

代价是模块清单需要人工维护（见脚本内的注释：`call_traits` / `blank` / `cstdint` 在 boostorg 下不存在仓库，其头文件由其他模块提供，删掉即可）。

另外两个 Windows 平台坑：

- Windows 的 `tar.exe`（bsdtar）**不支持 `--wildcards`**，所以脚本整包解压后再只合并 `include/boost/`；
- `powershell -File script.ps1 -Only a,b` 会把 `"a,b"` 当成**一个字符串**（不像 `pwsh -Command` 会拆成数组），脚本内需自行按逗号切分。

---

## 4. 完整核心构建的问题（已全部解决）

首次完整构建暴露的问题、根因与处理方式，全部已修复并通过：

| # | 报错 | 根因 | 处理 |
|---|---|---|---|
| 1 | `unknown type name 'LogSink'`（`common/log.cpp`） | 端口用同步 hilog sink 替换了异步日志层，`port/libaegisub/log.h` 不再声明 `LogSink` | 排除 `common/log.cpp`、`unix/log.cpp`（后者同时需要 `EmitSTDOUT`） |
| 2 | `unknown type name 'UTextPtr'`（`ass/dialogue_parser.cpp`） | 上游用 ICU C++ API 的**词**边界 `icu::BreakIterator` + `UTextPtr`；sysroot 既无 `<unicode/brkiter.h>`，`<unicode/utext.h>` 也被裁剪 | 生成端口副本：`ubrk_open(UBRK_WORD)` + `u_strFromUTF8` + `ubrk_setText` + `ubrk_getRuleStatusVec` |
| 3 | `use of undeclared identifier 'P_DATA'`（`unix/path.cpp`） | 上游 Meson 生成的 `acconf.h` 里定义数据目录 | CMake 传入 `P_DATA` / `P_LOCALE`（默认指向应用沙箱），可用 `-DAGI_DATA_DIR=` 覆盖 |
| 4 | `no matching constructor for 'header_colorspace'`（`common/ycbcr.cpp`） | 上游该结构体是聚合体，代码却用两参数构造 | 生成 `port/libaegisub/ycbcr.h`，补上构造函数（成员与顺序完全一致） |
| 5 | `use of undeclared identifier 'float_to_string'`（`core/ass_override.cpp`） | 声明在 `src/utils.h`，端口版未提供 | `port/utils.h` 补实现，含上游的 `precision = 3` 默认参数（这一点最初漏了，导致 "no matching function"） |
| 6 | `'subtitle_format_mkv.h' file not found`（`core/subtitle_format.cpp`） | Matroska/TTXT/EBU3264 处理器已按计划排除 | 生成端口副本，去掉这三个 include 与对应的注册项 |
| 7 | `use of undeclared identifier 'pthread_setcancelstate'`（Boost `sp_thread_sleep.hpp`） | musl **不提供线程取消**：`<pthread.h>` 只有 `PTHREAD_CANCEL_*` 常量，没有该函数；Boost 的守卫只排除 `__ANDROID__` | `agi_ohos_port.h` 提供同签名空实现（musl 无取消点，语义等价） |
| 8 | `use of undeclared identifier 'from_wx'`（`subtitle_format.cpp`） | 上游靠传递包含获得声明 | 端口副本显式 `#include "utils.h"` |
| 9 | `fatal error: 'wx/choicdlg.h' file not found` | 兼容层缺该头 | 新增 `compat/incl/wx/choicdlg.h`（提供 `wxIsBusy`/`wxBeginBusyCursor`/`wxGetSingleChoiceIndex`） |
| 10 | `undefined symbol: agi::fs::HasExtension` | `common/fs.cpp` 因 fontconfig 被整体排除 | 新增 `port/fs_ohos.cpp`（用 `std::filesystem` 复刻全部包装函数）+ `port/font_paths_ohos.cpp`（字体目录枚举） |
| 11 | `undefined symbol: config::opt`、`agi::Options::Get`、`OptionValue::TypeError` | 核心的导入/导出路径会读 `OPT_GET`，偏好系统不能只是桩 | 同步上游 `common/option.cpp` + `option_value.cpp`，新增 `port/options_ohos.cpp` 提供全局变量与**仅含核心用到键**的默认配置（取值全部来自上游 `default_resources/default_config.json`） |
| 12 | `undefined symbol: agi::writer<>::write` | `libaegisub/common/format.cpp` 未同步 | 加入同步清单 |
| 13 | `undefined symbol: agi::read_file_mapping::*` | `libaegisub/common/file_mapping.cpp` 未同步 | 加入同步清单 |
| 14 | `unable to find library -llibace_napi.z` | sysroot 文件名就是 `libace_napi.z.so`，`.z` 属于文件名 | CMake 里写 `ace_napi.z`（而非 `libace_napi.z`），让 CMake 生成正确的 `-l` |
| 15 | `redefinition of 'MRUError'/'MRUManager'` | 上游 `mru.h` **没有 include guard**，端口文件重复包含 | `port/options_ohos.cpp` 不重复包含 `mru.h`（`src/options.h` 已包含） |

### 4.1 关于偏好系统的取舍

上游把默认配置在编译期从 `src/libresrc/default_config.json` 嵌进去（Meson 的 `configure_file`）。OHOS 没有这一步，端口让 `port/options_ohos.cpp` 只携带**核心实际读取的 12 个键**，取值全部是 Aegisub 自己的默认值。这样：

- 默认配置下的行为与桌面版一致；
- 其余上千个 GUI 相关键（颜色、快捷键、工具栏布局）不需要也不应该存在；
- 未来接入设置界面时，只需扩充这个 JSON 并让 ArkTS 写入沙箱里的 `config.json`（`agi::Options` 会在此之上叠加用户配置）。

`config::opt` 通过一个**加载期静态初始化器**建立（`OptionsBootstrap`），并由 C API 入口显式调用 `ensure_options()` 强制链接——后者是必需的，因为静态库的成员只有在被引用时才会被拉入链接。

---

## 5. 已解决的关键问题（备忘，避免重复踩坑）

### 5.1 OHOS sysroot 是裁剪过的 ICU

`libicu.so` 导出 561 个符号（含 `ucnv_*`、`ucol_*`、`ubrk_*`、`u_strFoldCase`、`u_strToLower`、`u_charType`），**但头文件不全**：

| 头文件 | 状态 |
|---|---|
| `<unicode/utypes.h>` `<unicode/uchar.h>` `<unicode/utf8.h>` `<unicode/ustring.h>` `<unicode/ubrk.h>` `<unicode/ucol.h>` | ✅ 有 |
| `<unicode/utext.h>` | ⚠️ **裁剪**：只有 `struct UText` 前向声明，无定义、无 `UTEXT_INITIALIZER` |
| `<unicode/brkiter.h>` `<unicode/coll.h>` `<unicode/casemap.h>` | ❌ 无 |
| `ucasemap_*` 符号 | ❌ 未导出 |

因此端口的策略是：**保留公共类形状，用 ICU C API 重新实现**。

| 上游 | 端口实现 | 使用的 C API |
|---|---|---|
| `agi::BreakIterator`（`unicode.cpp`） | `port/unicode_ohos.cpp` | `ubrk_open(UBRK_CHARACTER)` + `ubrk_setText`（UTF-16 缓冲，因为 UText 不可用） |
| `agi::unicode::is_whitespace` | 同上 | `U8_NEXT` + `u_isUWhiteSpace` |
| `icu::Collator`（`karaoke_matcher.cpp`） | `port/karaoke_matcher_ohos.cpp`（生成） | `ucol_open` / `ucol_setAttribute` / `ucol_strcollUTF8` |
| `icu::CaseMap` + Boost.Locale（`util.cpp`） | `port/util_ohos.cpp` | `u_strFoldCase` / `u_strToLower` / `u_strToUpper` |

### 5.2 `iconv` 的 `AGI_ICONV_CONST` 宏在 musl 下**不能**定义

上游 `Iconv::operator()` 的签名是 `const char **`，内部靠 `ICONV_CONST_CAST()` 适配：

```cpp
#ifdef AGI_ICONV_CONST
#define ICONV_CONST_CAST(a) a                      // 给「输入即 const」的 libiconv
#else
#define ICONV_CONST_CAST(a) const_cast<char **>(a)
#endif
```

musl 的 `iconv` 原型是 `iconv(iconv_t, char **restrict, ...)`——**要可写指针**。所以必须**不定义** `AGI_ICONV_CONST`，让 `const_cast` 生效。定义它反而会得到
`no matching function for call to 'iconv'`。这是本次实际踩到并验证过的。

### 5.3 上游 `charset_6937.h` 没有 include guard

`charset_conv.cpp` 与 `charset_6937.cpp` 都用**相对包含** `#include "charset_6937.h"`，而这个头文件没有卫兵，于是 `Converter6937` 会在同一个翻译单元里被定义两次。相对包含会优先在「包含者所在目录」查找，所以改 include 路径无效。

解法：`gen-forks.ps1` 生成

- `native/port/charset_6937.h`：上游头文件 + 真正的卫兵；
- `native/port/charset_conv_fork.cpp` / `charset_6937_fork.cpp`：上游实现，其中 `charset_6937.h` 的包含被包在 `#ifndef AGI_OHOS_CHARSET_6937_H` 里；
- `native/port/charset_conv.cpp`：手写薄包装，定义特性宏后把上面两个 `*_fork.cpp` 纳入同一翻译单元。

CMake 里用 `list(FILTER ... EXCLUDE REGEX "_fork\\.cpp$")` 保证 `*_fork.cpp` 只被包含、不被单独编译。

### 5.4 上游 `src/utils.h` 里有一个**全局命名空间**的 `mid`

它与 `agi::util::mid`（`libaegisub/util.h`）**是两个不同的实现**，`ass_style.cpp` / `ass_dialogue.cpp` 调用的是全局那个。端口 `utils.h` 必须同时提供。

### 5.5 `std::setlocale` 不存在

musl 的 `<locale.h>` 只在全局命名空间声明 `setlocale`。`port/util_ohos.cpp` 里写 `std::setlocale` 会编译失败。

### 5.6 相邻 `constexpr char *` 不能拼接

`"a" kSuffix` 只在**字面量**之间成立。`port/version_ohos.cpp` 因此改用宏拼接。

---

## 6. 下一步

**P0 与 P1 已经端到端完成并在设备上验证通过**（设备端合计 220 项检查），
现在进入 P2。

### P1 收尾状态（有意暂停，不是遗漏）

已完成并验证：

| 项 | 状态 |
|---|---|
| 多行选择（按 id 增删移动、越界钳制、失效 id 忽略） | ✅ 内核 92 项 |
| 剪贴板（结构化块 + 系统剪贴板文本，字段保真，未知样式回退） | ✅ 内核 92 项 |
| 查找替换（普通/正则/大小写/注释过滤/dry-run/caret advance） | ✅ 内核 92 项 |
| 样式管理（增删改排序、改名同步重指向、最后一个样式保护） | ✅ 内核 92 项 + UI |
| 时间轴工具（平移/缩放/排序/去标签/合并） | ✅ UI 截图 |
| **标签高亮编辑器**（复用上游词法，非重写） | ✅ 内核 75 项 + 换算自检 8/8 |

**P1 尚未做的部分**（明确的待办，不是遗漏）：

1. **虚拟列表性能**——目前 `refresh()` 会重建整个 `LineRow[]`，万行脚本会卡。
   需要按需渲染 + 增量刷新。
2. **脚本信息编辑器**——`[Script Info]` 的键值目前只读展示，不能改。
   内核侧已有 `agi_info` 读取，缺写入 API。
3. **附件管理器**——`AssAttachment` 已在核心里，缺 C API 与 UI。
4. **撤销栈对接原生 `Commit()` 信号**——目前撤销是**每次操作克隆整个文档**
   （`native.clone`），大脚本上内存与延迟都会成问题。内核已有
   `AssFile::AnnounceCommit` 与 `COMMIT_*` 位掩码，可以改成增量快照。
5. **带样式的文本编辑器**——见 §2.8：ArkUI 的 `TextArea` 不能内嵌 Span，
   所以目前是左右分栏而非单控件内高亮。若将来需要单控件，
   得走自绘文本（`Canvas` + 自实现光标/选择），成本高。

### P2 计划（音频与视频）

平台能力已确认（SDK sysroot 实测）：

| 库 | 头文件 | 用途 |
|---|---|---|
| `libnative_media_avsource.so` | `multimedia/player_framework/native_avsource.h` | 容器解复用 |
| `libnative_media_avdemuxer.so` | `.../native_avdemuxer.h` | 取音轨样本 |
| `libnative_media_acodec.so` | `.../native_avcodec_audiocodec.h` | 解码为 PCM |
| `libnative_media_codecbase.so` | `.../native_avcodec_base.h` | `OH_MD_KEY_*` 等导出符号 |
| `libnative_media_core.so` | `.../native_avbuffer.h` | `OH_AVBuffer_*` / `OH_AVFormat_*` |
| `libohaudio.so` | （播放） | 低延迟播放 |
| `libnative_media_vdec.so` | `.../native_avcodec_videodecoder.h` | 视频解码 |

因此 P2 走**平台原生解码**，不自带解码器。

#### P2-A 已完成：解码与波形（47 项 CLI 检查 + 应用内自检通过）

**复用的上游代码**（全部零 wx 依赖，原样编译）：
`audio/provider.cpp`（接口 + 音量）、`provider_pcm.cpp`（RIFF/WAVE 读取器）、
`provider_convert.cpp`（位深/声道/SR 归一化）、`provider_dummy.cpp`、
`provider_lock.cpp`。**没有重写任何容器解析或位深转换。**

新增四部分：

1. `agi_audio_c_api.cpp`——C API（打开/关闭/属性/取样/波形）与归一化层。
2. `provider_convert_ohos.cpp`——生成式 fork，唯一改动见下。
3. `provider_avcodec_ohos.cpp`——平台解码器（解复用 + 解码）。
4. `agi_audio_selftest.cpp`——应用内自检（见 §2.11）。

**WAV 路径**（CLI `AUDIO CHECK`，47 项，0 失败）：

```
-- audio: metadata and normalisation --
  8/16/24 位、单/双声道、12345 样本的奇长度文件：采样率与样本数全部正确
  WAV 一律走 Aegisub 自己的读卡器（不是平台解码器）
  truncated.wav 报告 4800 样本而不是头部声明的 48000
-- audio: sample values --
  16-bit 0.5 幅度正弦峰值 16384
  8-bit unsigned 峰值 24576 且正负极性都在（没有被半波整流）
  24-bit 峰值 24576
  volume 1.0 与不传音量逐样本相同；volume 0.5 精确减半
  立体声下混 = 单声道 / 2（上游是取平均，不是求和）
-- audio: waveform summary --
  全正方波区域 min=0、max=+1；全负区域 min=-1、max=0（极性未混在一起）
  数字静音输出精确 0
  0.5 幅度正弦的 peak_max=0.500、avg_max=0.161（均值低于峰值）
  amplitude 0.5 使输出减半；非法参数被拒绝
AUDIO CHECK PASSED: 47 checks, 0 failures, 2 skipped
```

2 项跳过是 32-bit float WAV：上游读卡器只接受 `compression == 1`（整数 PCM）。
浮点数据要等 AVCodec 路径（它能解出浮点），属已知限制而非失败。

**压缩格式路径**：`provider_avcodec_ohos.cpp` 实现 `OH_AVSource` → `OH_AVDemuxer`
→ `OH_AudioCodec` 的解复用与解码，在应用内自检（§2.11）中端到端验证通过：
AAC 编码 → 解码 → 采样率/样本数/峰值/波形全部正确。

四组 CLI 检查合计：**53 + 92 + 75 + 47 = 267 项，0 失败**。

测试夹具由 `scripts/make-test-audio.ps1` 生成（本机无 ffmpeg/sox，所以直接手写
RIFF 头），共 9 个文件覆盖各位深、声道、奇长度、全静音、满幅方波与截断数据块。

#### 为什么压缩格式的验证在应用内而不是 CLI 里

OHOS 的媒体库依赖 `libace_napi.z.so`，后者需要 `libark_jsruntime.so`——**只在
ArkTS 应用进程里存在的符号**。所以任何链接媒体栈的 shell 程序**根本无法启动**
（一屏 "Error relocating ... symbol not found"），会把整个设备测试工具一起拖下水。

产品是 HAP，那里 NAPI 运行时天然存在，所以修法不是让产品变复杂，而是**让测试
工具保持不含媒体栈**：`provider_avcodec.h` 与实现由 `AGI_HAVE_MEDIA_STACK` 控制，
只有共享库定义它。CLI 里 `agi_audio_open()` 仍能解 WAV，压缩格式则如实报告为
不可解码，并打印一句说明。

#### §2.11 应用内自检：为什么它要自己编码夹具

本机没有 ffmpeg，设备镜像上也没有任何音频文件可复制，所以外部夹具得由一个不存在
的工具生成。改用**平台自己的编码器**：合成一个已知正弦 → 编码成 ADTS AAC →
交给待测解码器解回来 → 断言。这既解决了夹具问题，又顺带测到了更多栈
（解复用、解码、以及两者的格式协商）。

结果（`aa start --ps panel audiotest`，报告写入 hilog）：

```
platform codecs: AAC decode=yes AAC encode=yes MP3 decode=yes FLAC decode=yes
[ ok ] encoded a 2 s 440 Hz tone to ADTS AAC
       decoded via 'ohos-avcodec': rate=44100 samples=91136 duration=2066ms
[ ok ] the file was decoded by the platform decoder, not the WAV reader
[ ok ] sample rate survives the round trip
       sample count / input = 1.033288
[ ok ] the decoded length matches the encoded length within 10%
       decoded peak = 16574 (expected about 16383)
[ ok ] the decoded audio is not silent
[ ok ] the decoded peak is near half scale, so the samples are correctly framed
       waveform max peak = 0.602509
[ ok ] the waveform summary is not uniformly zero
[ ok ] the waveform peak is in the range a half-scale tone can produce
[ ok ] a file that is not audio is refused
AUDIO PLATFORM SELFTEST PASSED
```

样本数比输入多 3.3% 是编码器的 priming/padding 帧，属正常。波形峰值断言刻意留宽
（0.3–0.8）：16 列覆盖 2 秒 440 Hz 时每列只有几个周期，列内峰值依赖列边界落在哪里，
编码器填充会移动边界——一次测量到 0.505、另一次 0.603。只接受其中一个值等于断言
编解码器并不保证的东西。

#### §2.12 AVCodec 解码踩坑记录（都已在代码注释里）

这一节值得留着，因为**五个假设里有四个是错的**，而错误码完全没有区分
"调用顺序不对"和"参数无效"：

1. **`OH_MD_KEY_AUDIO_SAMPLE_FORMAT` 是编码器参数**。传给解码器的 Configure
   会得到 `AV_ERR_INVALID_VAL`（3）。解码器的输出格式由码流决定，只能从
   `GetOutputDescription` 读。这个坑尤其隐蔽，因为**编码器接受同一个键**，
   所以自检能顺利编出夹具，只有解码那一半失败。
2. **Configure 前必须设 `OH_MD_KEY_CODEC_MIME`**，尽管 MIME 已经传给了
   `CreateByMime`。不设同样返回 3。
3. **失败的 Configure 会毁掉 codec 句柄**。之后任何调用都返回 3，看起来像另一个
   独立故障。早期版本用同一 codec 试多种配置并 `Reset()`，于是
   `RegisterCallback` 被误报成坏掉的调用——**真正造成破坏的是探测本身**。
   修法：每次尝试用一个全新的 codec。
4. **`RegisterCallback` 拒绝任何为空的回调指针**。这是最后一个、也是拖了最久的坑：

   ```
   decoder, all-null callbacks                    -> 3
   decoder, onError + onStreamChanged + in + out  -> 0
   ```

   文档只写"必须在 Prepare 之前调用"，完全没提非空要求。我因此用一个
   `onStreamChanged = nullptr` 的结构试了四轮，把"解码器不支持同步模式"当成了
   结论——**而实际上同步模式一直是可用的**。
5. 结论：**同步模式可用**（完整回调下 Configure 成功）。现在两条路径都在代码里，
   由探测结果决定走哪条，优先选同步——它的直线循环更短，也不会像回调握手那样死锁。

**教训**：这类 API 的错误码不足以支撑推断。当同一个返回值能对应四五种原因时，
**枚举组合**比逐个假设更快，而且探针本身就是可留下的文档。


#### §2.13 一个"探测本身是错的"的收尾：预配置不能证明可解码性

目标里写的是"让 MP3/AAC/FLAC 等可解码"。AAC 有端到端证据（自检自己编码），
但 MP3/FLAC 没有——本机和设备上都没有这两种格式的真实样本，而平台的编码器
只提供 AAC，没法像 AAC 那样自举。

于是我加了一个"预配置探测"：对每种格式，用**与真实解码器完全相同的流程**
（新建 codec + 完整回调 + 只设 MIME）试着 `Configure`，以为这能证明"可解码"。

**结果 0/6，全部返回 3。** 看上去像六种格式全坏。实际上是**探测错了**：

```
config AAC: 3   config MP3: 3   config FLAC: 3
config Vorbis: 3   config Opus: 3   config ALAC: 3
```

而**真实解码器对 AAC 是成功的**（同一份代码、同一台设备）。
差别在于：真实解码器把**轨道格式里的采样率和声道数**也写进了 Configure，
我的探测只设了 MIME。这个差别当时就摆在我自己的探测循环里——
`probe_configuration` 的候选列表里有一档就叫 `"mime + rate + channels"`。

**更根本的问题**：配置解码器需要采样率和声道数，而这两个值
**只能从码流里读出来**。对 AAC 我知道（自己编的），对 FLAC/MP3 我不知道。
所以"在给码流之前先探测能否配置"**在原理上就做不到**——
对一个还没见过的码流，正确参数是未知的，参数写得多对都没用。

**改正方式**：探测只断言它真正能知道的事——

  * `OH_AVCodec_CreateByMime` 成功（设备确实有该解码器）
  * 完整回调结构下 `RegisterCallback` 成功（这正是三个配置 bug 的共同条件）

并把**没有验证的部分说出来**：其余格式需要真实样本。AAC 照旧走完整往返，
同时把 `OH_AVCodec_GetCapability` 的权威结论打出来（平台的"本设备能解 X"）。

**教训**：写断言时要问"这个观测能不能区分'功能坏了'和'测试方法错了'"。
"0 of 6 全坏"和"6 of 6 全好"**都值得怀疑**——
真实平台的失败通常是参差的，整齐划一往往说明测的是测试自己。
而且**同一个错误答案（3）我已经遇到过一次**（§2.12 的假设四），
这次它换了件外衣重现：上次是空回调，这次是缺参数。
**错误码区分不了的失败，第二次遇到就应该怀疑测量工具本身。**


#### P2-B 已完成：播放、计时控制器与触控交互

| 部分 | 处理方式 | 状态 |
|---|---|---|
| `audio_rendering_style.h`、`time_range.h`、`audio_timing.h` | 生成器产出的 fork（含 include guard） | 编译链接通过 |
| `audio_marker.h` 基类 + `SecondsMarkerProvider` | fork，剔除视频 marker | 编译链接通过 |
| `pen.h` / `pen.cpp` + `wxPen`/`wxColour` 兼容层 | 原样移植 | 编译链接通过 |
| `selection_controller` | 原样移植（去掉一处未用 include） | 编译链接通过 |
| 最小 `agi::Context` + `cmd::call` | 自写 | 编译链接通过 |
| `audio_timing_dialogue.cpp`（781 行） | 移植，剔除视频 marker | 编译链接通过 |
| `audio_timing_karaoke.cpp`（350 行） | 移植，剔除视频 marker | 编译链接通过 |
| **OHAudio 播放器** `audio_player_ohos` | 新写 | 应用内 7 项 + CLI 全通过 |
| **计时控制器 C API** `agi_timing_c_api.cpp` | 新写（触控交互模型） | **设备端 65 项全通过** |
| **音频 NAPI 绑定**（11 个函数） | 新写，`napi_wrap` 管理句柄 | 编译链接通过 |
| **ArkUI 播放条** | 新写 | **设备端自动播放验证通过** |

**播放条的设备端验证**（`--ps panel timing --ps audio <fixture>`，走完整 UI 路径）：

```
audioplay probe 1: playing=true position=835 ms
audioplay probe 2: playing=true position=1021 ms
audioplay probe 3: playing=true position=1207 ms
audioplay probe 4: playing=true position=1578 ms
audioplay probe 5: playing=true position=1764 ms
audioplay probe 6: playing=true position=2043 ms
```

位置以约 190 ms / 250 ms ≈ **1.0× 实时**推进，播完了 2.07 秒夹具。
这证明的是**渲染器真的在消费音频**，而不只是"创建成功"——
后者在构造时与成功完全一样。

界面：`ohos-avcodec 44100 Hz 2.07 s` + Pause / Play line / Stop / |←
+ 进度条（0:02.0）+ 音量滑块（100%），见 `docs/screenshots/p2b-playback.jpeg`。

#### 触控交互模型：为什么不能照搬上游的接口

上游 `audio_timing.h` 是**桌面鼠标语义**的：

```
OnLeftClick(ms, ctrl_down, alt_down, sensitivity, snap_range)
OnRightClick(ms, ctrl_down, sensitivity, snap_range)
IsNearbyMarker(ms, sensitivity, alt_down)
OnMarkerDrag(markers, new_position, snap_range)
```

三个修饰键、一个只对悬停光标有意义的毫秒级 sensitivity、一个右键。
触摸屏一样都没有：**没有悬停**，所以命中测试只能在手指落下时做；
也没有办法表达"按住 alt 拖拽"。

把这些参数原样暴露给 ArkTS 会把桌面交互模型硬塞进 UI，
而且错得看起来像是故意的。所以 C API 暴露的是**手势**：

| C API | 触屏含义 |
|---|---|
| `agi_timing_grab(ms, tolerance_ms, prefer_end)` | 命中测试并记住抓到了什么 |
| `agi_timing_drag_to(handle, ms, snap_ms)` | 移动抓到的标记 |

`tolerance_ms` 由 UI 从像素距离换算（只有显示层知道自己的缩放）。
上游的 `ctrl_down`（选中一串标记）和 `alt_down`（整行移动）在触屏上应当是
长按和拖拽行体——那是**UI 决策**，所以留给 UI 而不是在这里猜。

两种模式（对白计时与卡拉OK计时）**共用同一套 grab/drag**，因为两者都通过
`GetMarkers()` 交出可拖拽标记；卡拉OK的标记就是音节之间的边界。

#### §2.16 两个拖拽缺陷：同一个根因，是回退原语放错了位置

这两个缺陷先是被**实测出来并如实记录为"已知限制"**（当时的版本见下），
后来修好了。它们的根因是同一个，而且我最初的假设是**错的**——值得记下来。

**症状一：一次会话中的第二次拖拽不生效，且每个目标迟一拍。**

```
after dragging to 9500      : 9500..11000      <- 成功
dragged to 6000             : 报告成功
before committing 6000      : 9500             <- 没动
然后拖到 3050                : 6000             <- 上一次的目标
然后拖到 4050                : 3000
```

**症状二：反复 grab/revert/drag 后，`commit`/`next`/`prev` 开始失败。**

```
在干净控制器上            next: 0 -> 1, prev: 1 -> 0
在被反复拖拽过的控制器上   next: 0 -> 0，连 commit 都开始失败
```

**我最初的假设（错的）**：上游 `TimeableLine` 在
`left_marker`/`right_marker` 两个指针之间做交换，而我的抓取快照在交换前取的，
所以指向了错误的标记。这个假设听起来很有道理，**而且完全不对**——
它把一个状态管理问题误诊成了身份/别名问题。

**真正的根因**：`Revert()` 被放在了 `drag_to()` 里，也就是**手势中途**。
`Revert()` 会 `modified_lines.clear()`，而 `drag_to` 紧接着调用
`OnMarkerDrag` → `SetMarkers` → `modified_lines.insert(marker->GetLine())`。
问题在于 `Revert()` **还把标记位置重置回上一次 commit 的状态**，
于是后续的 `Apply()` 把**旧位置**写回文件——

`agi_timing_commit()` → `DoCommit(true)` → 对 `modified_lines` 里的每一行
调用 `Apply()`，而 `Apply()` 是 `line->Start = left_marker->GetPosition()`。
`Revert()` 刚刚把标记设回了 commit 时的位置，所以这次 commit 写回的是**旧值**，
手势的结果要到**下一次** commit 才落地。这正是"晚一拍"。

症状一和症状二都是这一个原因：一个是时间线上的错位，
一个是多次错位累积后控制器状态与文件不一致。

**修法：把回退移到手势的开始。**

```cpp
// agi_timing_grab()
controller->Revert();          // 每个手势都从已提交状态出发
...
// agi_timing_drag_to()        // 这里不再回退
controller->OnMarkerDrag(timing->grabbed, ms, snap_ms);
```

这样每次手势的基准一致，`Apply()` 读到的是本次手势写入的标记位置。

**为什么原本没有第二个选择**：`OnLeftClick` 会把起点标记移到点击位置
（上游行为，见触控交互那节），所以一次手势会留下位移；
而"点击还是拖拽"的区分原本靠比较
`handle.position_ms`（标记**当前**位置）与拖拽终点——
但紧邻的 `Revert()` 回退到的却是**上一次 commit**。
**一次比较里混了两个基准**，所以第一次拖拽之后的所有拖拽都看起来像"点击"。
把回退前移之后这个比较就不再需要了，整个 `kTapToleranceMs` 判据被删掉。

**代价（有意接受）**：一次 `grab` 会丢弃未提交的编辑。
对计时的**手势**来说这是对的——你正要重新定义这一行的时间，
而不是在修改一个待提交的改动——所以调用方应当在两次手势之间提交。
这一点写在 `agi_timing_grab` 的注释里。

**修复后的实测**：

```
grabbed the start at 9500 for a second gesture      [ ok ]
the grab reports the marker's position              [ ok ]
after the second drag, before committing: 6000      [ ok ] 自己的目标
after the second drag, committed: 6000              [ ok ]
after the third drag: 7500                          [ ok ] 第三次也对
after dragging to 3050 with 100 ms snap: 3000       [ ok ] 吸附仍正确
after dragging to 4050 with no snap: 4050           [ ok ]
commit still works after repeated drag gestures     [ ok ]
next: 0 -> 1 / prev: 1 -> 0                         [ ok ] 用过的控制器上
timing checks: 65 run, 0 failed
```

**两个测试上的改动，和修复本身一样重要**：

1. 之前记录限制的注释被换成了**强断言**（精确到毫秒的目标值）。
   "调用返回成功"曾经掩盖了缺陷，所以断言必须落在位置上。
2. 导航检查原本为了绕开缺陷二而**新建了一个控制器**——
   这等于把问题藏起来而不是修好它，也让那组断言不再测试出问题的地方。
   现在它跑在**第 4 节反复拖拽过的同一个控制器**上。


#### §2.17 波形显示：接上 GL 表面花了四轮，前三轮都是"看起来更官方"的路

波形**已经能在设备上画出来**（`docs/screenshots/wave4.jpeg`，视口 1084×120，
绿色波形 + 秒格线）。下面是把它接通的全过程，因为失败的三条路都比成功那条更像"标准做法"。

**第一条：`__NATIVE_XCOMPONENT_OBJ__`**

大量旧样例的做法：ArkTS 把 `XComponentController` 传给原生，原生取
`__NATIVE_XCOMPONENT_OBJ__` 属性拿到 `OH_NativeXComponent`。
实测：

```
waveAttach failed: could not reach the native XComponent
```

`XComponentController` 在这个 API 版本上**只暴露** `getXComponentSurfaceId`、
`getXComponentContext`、`setXComponentSurfaceSize/Rect`、`setXComponentSurfaceRotation`
——没有任何原生组件属性。

**第二条：`getXComponentContext()` → `OH_ArkUI_SurfaceHolder`**

这是头文件里写的意图（"Creates an OH_ArkUI_SurfaceHolder object for an XComponent"）。
`onLoad` 里取它，返回 **undefined**；加 11 次有界重试（每次 150 ms），**全部 undefined**：

```
waveform onLoad fired
waveform: retrying, the XComponent context is not available yet
waveform: giving up after 11 attempts
```

**第三条：`OH_ArkUI_GetNodeHandleFromNapiValue(controller)`**

把 controller 转成 `ArkUI_NodeHandle`，再 `OH_ArkUI_SurfaceHolder_Create(node)`。
实测返回 **401**：

```
waveAttach: neither route worked (node conversion returned 401, node=0)
```

401 在 `arkui/error_code.h` 里是 `ARKUI_ERROR_CODE_PARAM_INVALID`
——`XComponentController` 不是 `FrameNode`，所以转不出来。

**第四条（可用）：`getXComponentSurfaceId()` → `OH_NativeWindow_CreateNativeWindowFromSurfaceId`**

```
wave: surface 1084x120 (view 1084x120, buffer 228x2060)
waveform ready after 1 attempt(s), 1084x120
```

**代价（换来的，不是白得的）**：holder 路线会送来 created/changed/destroyed 三个回调；
从 id 建窗口**没有任何通知**。所以：id 每次重试都重读；尺寸变化要自己发现并重建 EGL 表面；
窗口要自己释放。反过来说，它也不需要原生 XComponent 指针，净复杂度是降低的。

#### §2.18 缓冲区几何是转置的：一个"用组件自己的数据"反而错的反例

拿到表面后要定视口大小。第一版的选择是"用窗口自己的缓冲区几何，
因为它就是表面的真实尺寸"——**错的**：

```
wave: surface 228x2060 from the buffer geometry (view had 228x2060, geometry ok=1)
waveform layout: 1084.21 x 120.00 vp
```

一个 **1084×120 vp 的横条**，缓冲区几何报 **228×2060**：它的"宽"等于这条的高度。
用它画出来的波形挤在左边一条竖缝里（`wave2.jpeg`）。

**正确的来源是布局回调**，而且还得选对回调：

| 来源 | 报的值 | 结论 |
|---|---|---|
| `onSizeChange` | 高 2060 px（120 vp 的条） | 错 |
| `onAreaChange` | 1084.21 × 120 vp | ✅ 与渲染盒子一致 |
| `GET_BUFFER_GEOMETRY` | 228 × 2060 | 错（转置） |

最终逻辑是**布局优先、几何兜底**：`view->width_px > 1` 就用视图的尺寸，
否则才用缓冲区几何（它再错也比 1×1 好）。

**第三个同源问题：表面会抢在布局之前就绪。** 第一版在 `onLoad` 里直接绑定，
渲染器拿到 1×1 视口画了一次（`waveform ready after 1 attempt(s), 1x1`），波形被压扁。
现在 `attachWaveform` **等布局尺寸就绪再绑**，`onLoad` 那次调用退化成一次重试。

这三件事的共同点：**都不报错**。表面建好了、着色器编译通过了、画面也画了——只是画错了。
所以只能靠打印真实数字发现，而这一步我一开始省掉了，代价是三轮盲改。

#### §2.19 脚本的 `Audio File` 不在 `[Script Info]` 里

打开脚本指向的音频，第一步是**读那个属性**。我按常规做法扫描了 `agi_doc_info_list`：

```ts
for (const entry of this.info()) {
  if (entry.key.toLowerCase() === 'audio file') { return entry.value; }
}
```

**在每一个脚本上都找不到。** 而且失败方式很安静：没有异常、没有日志，
只是"脚本没有 Audio File 属性"。

真正的原因是上游的 `AssParser::ParseScriptInfoLine` 并不把所有头信息都留在 info 列表里：

```cpp
if (!property_handler->ProcessProperty(target, key, value))
    target->Info.push_back(*new AssInfo(std::move(key), std::move(value)));
```

`HeaderToProperty` 会把少数几个键**路由进类型化的 `ProjectProperties` 成员**：
`Audio File`、`Audio URI`、`Video File`、`Timecodes File`、`Keyframes File`、
`Video Zoom Percent`、`Scroll Position`、`Active Line`、`Video Position`、
`Video AR Mode`、`Video AR Value`。这些**从不出现在 info 列表里**。
所以正确的位置是 `AssFile::Properties.audio_file`。

**为什么会踩进来**：`agi_doc_info_get(doc, "Audio File")` **返回非空**——
因为上游的 `GetScriptInfo` 找不到时的返回值是 `""`（一个有效的 `string_view`），
所以"找不到"和"找到了但是空值"都表现为空字符串。我一开始把这个非空指针
当成了"键存在但值为空"的证据，于是往解析器方向查了一轮。

**修法**：改成先读 `Properties.audio_file`，再回退到 info 列表
（后者覆盖"别的工具写的、带大小写变体因而没被识别为特殊键"的情况）。

同一轮里还暴露了四个**声明了但从未实现**的函数：
`agi_timing_add_lead_in` / `add_lead_out` / `modify_start` / `modify_length`。
它们的头文件签名带一个 `int64_t ms` 参数，而上游的控制器方法
（`AddLeadIn()`、`ModifyStart(int)`）**不接受这个参数**——
它们从显示比例内部推导幅度。也就是说那些签名从一开始就不可能被实现。
直到 NAPI 层尝试链接它们，这个空洞才显形。现在签名改成无参数，
并按上游语义实现（`ModifyStart(0)` / `ModifyLength(0, shift)`）。

**教训**：一个"声明了但没人调用"的函数不会报错，它会一直看起来像已经完成。
链接是唯一会把它揭出来的步骤。

#### §2.22 视频取帧：`fed 0` 把怀疑范围缩到了一处

`VideoProvider` 写完之后，设备端的 14 项检查里 **13 项通过、只有取帧失败**：

```
size 320x176 fps 25.000000 frames 251 duration 10026 ms dar 1.818182
[ ok ] 帧数与时长/帧率一致（期望 250.65）
[ ok ] 关键帧列表有序、在范围内
[ ok ] 关键帧查找不越过目标
[FAIL] frame 0 decodes
error: the decode produced nothing: wanted 1, produced 0, fed 0, refused 0, eos no
```

**`fed 0` 是关键数字**——它把"解码失败"这一整类怀疑排除掉了：

| 如果是 | 会看到 |
|---|---|
| 解码失败（码流/像素格式问题） | `fed > 0, produced = 0` |
| 配置被拒 | 更早的 `Configure`/`Prepare`/`Start` 带错误码失败 |
| 流结束 | `eos yes` |
| **实际发生** | **`fed 0`：一个输入缓冲都没拿到** |

也就是说 `OH_VideoDecoder_QueryInputBuffer()` 在这条路径上不返回缓冲。
下一步要查的是**回调**路径：音频解码器用的是 `RegisterCallback`，
所以同步推送在视频这边是第一次用，而视频解码器可能需要先注册回调才进入可推流状态。

**为了让这个数字露出来，捕获助手改成了同时收 stdout 和 stderr。**
在此之前，检查里的诊断（故意写 stderr，因为不属于断言输出）在应用里**直接消失**，
失败只报 "it failed" 而没有任何数字——而那正是最需要数字的情况。
这条改动对所有套件都有效，不只是视频。

#### §3.7 字幕层接进 GL（部分完成：渲染与合成已验证，ArkTS 尚未调用）

**已完成并设备端验证**：

`libaegisub_ohos.so` 里新增了 GL 字幕层，走**已有的 EGL/GLES 上下文**
（与视频帧同一个 `WaveRender`、同一个 VAO/VBO、同一个 `u_rect` 顶点着色器）：

- **着色器**：`kVideoVertexShader` 复用，片元换成 `kSubtitleFragmentShader`——
  纹理的 **A 通道是覆盖率**，乘以 `u_color`，于是画出来是**有颜色的文字**而不是彩色矩形。
- **绘制顺序**：视频 → 字幕 → 波形/标记。字幕要在画面**之上**（它是读画面的），
  但要在波形**之下**（波形是用户正在操作的东西，盖住它等于盖住工具）。
- **上传优化**：`subtitle_dirty` 标志，只在内容变化时重传——
  手势和播放每帧都会重绘，每帧传一张全屏 RGBA 会吃掉唯一需要保持流畅的预算。

**关键设计：多层图像在 C++ 里先合成成一层。**

libass 返回的是一条**会互相重叠**的图像链：一个字的填充、描边、阴影是三个独立条目，
覆盖同一片区域。所以合成**不能相加**——两个半覆盖的条目相加会到全不透明，
描边就会透出填充，这是字幕渲染器里真实存在的缺陷。

采用**逐像素取最大值**：一个像素的覆盖率是任一条目对它最强的声明。
这让结果**与链表顺序无关**、不会溢出，也不需要钳位。

**这条路径的验证**（不是看截图，是断言）：

```
[ ok ] the display's image layout: w is first
[ ok ] stride is third
[ ok ] the bitmap pointer is fourth
[ ok ] dst_x is sixth, after the colour
[ ok ] both images are composited into the layer
[ ok ] the layer is the size of the frame
[ ok ] an overlap resolves to the stronger coverage, not their sum
[ ok ] a pixel only the red image covers is red
[ ok ] and a pixel only the white image covers is white
[ ok ] passing no images clears the layer
[ ok ] and leaves nothing behind, so no stale line is drawn
```

前四条检查的是**显示侧重新声明的 `ASS_Image` 布局**与库的真实布局一致。
这是一条**关于内存布局的承诺**，而承诺错了不会崩溃——只会画出一张看着合理的图。
所以偏移量**打印出来核对**，而不是按字段顺序推算。

**这里犯了两个错，都是"没查定义就按直觉用"**：

| 错误 | 症状 | 真相 |
|---|---|---|
| `dst_x` 写成 24 | 断言失败 | 是 **28**：`bitmap` 是 8 字节指针，其后有 4 字节填充，偏移不是"字段序号 × 4" |
| 把 `color` 的低三字节当成**反色** | 白色被断言成黄色 | `ass.h:71` 写得很清楚：`uint32_t color; // Bitmap color and alpha, **RGBA**`——**最高字节是 alpha，颜色不取反** |

第二个错很典型：我先按"低字节是 alpha"（得到 0，像素全没），
再按"低字节是反 alpha、颜色也反"（把白变成黄）。
**两次都是推理自洽而前提没验证**，而前提就在 SDK 的头文件里，一行就能读到。

**一处测试自身的缺陷也值得记**：最初两个测试图像**起点相同、尺寸相同**，
于是**完全重合**，根本没有"只有红色覆盖"的像素——
那条断言失败的原因和颜色处理毫无关系。
**一个检查必须被给予一个能区分它声称要区分的东西的用例**，
否则它失败时会指向错误的地方。

#### §3.8 字幕层：已定位到"上传之后、绘制之中"，尚差最后一步

上一轮（现在的 §3.9）说"帧缓冲里也没有文字"，那是在**错误的时刻**读的，这一节记更正后的事实。
（§3.9 的其余内容仍然有效，两节请连起来看。）

日志的时间戳给出了答案：

```
09:42:44.334  framebuffer after subtitle: bright=0     ← 这一批在层提交之前
09:42:44.486  libass: 4 images, ... covered 18608     ← 层到这里才渲染
09:42:44.494  subtitle layer uploaded: 640 x 480      ← 然后才上传
09:42:44.494  subtitle draw: program 3 rect_loc 1 color_loc 0 tex_loc 2
09:42:44.502  framebuffer after subtitle: bright(>200)=21, in-rectangle=14, max=255
```

**在层已提交的那一帧上，帧缓冲里确实有文字**：21 个亮像素、`max=255`。
所以 §3.8 的"帧缓冲里也没有文字"**是错的**——我读的是一个还没有字幕的帧，
那个 0 是真实的、但它回答的不是我要问的问题。

**这是一个反复出现的错误模式**（心得第 81 条）：
我到第四次才把观测点放在正确的位置。前三次都不是"探针坏了"，
而是**探针测的不是我关心的那一刻**。

##### 同时纠正：`glGetError` 检查根本没编进去

我在 §3.8 写"已加 `glGetError` 检查，没有错误"，但那次编辑**匹配到两处、失败了**，
只有纹理尺寸那一处生效。所以当时并没有任何 GL 错误检查。
现在确认了：`glGetError=0x0`，**GL 确实没有报错**——但这句话当时是没有依据的。

##### uniform 位置全部有效

```
subtitle draw: program 3 rect_loc 1 color_loc 0 tex_loc 2, rect -0.885609 -1.000000 1.771218 2.000000
```

三个 uniform 位置都不是 -1，所以"uniform 没设置上导致 `u_color` 是黑的"这一假设**被排除**。

##### 当前精确状态

| 环节 | 证据 |
|---|---|
| libass 渲染 | `covered 7073, box 411,89..871,137`（1280x160，字号 72） |
| 层内容 | dump 出白色文字、正确换行（§3.8 的图） |
| 层上传到 GL | `subtitle layer uploaded: 1280 x 160` |
| 绘制时机 | `subtitle draw` 在提交之后打印，几何正确 |
| uniform 位置 | `rect_loc 1 color_loc 0 tex_loc 2`，全部有效 |
| GL 错误 | `glGetError=0x0` |
| 帧缓冲 | 帧末读到 `bright(>200)=0, max=27`——**但那一帧仍在提交之前** |

##### 下一轮：把观测点钉死在"层已上传之后的那一帧"

日志乱序让"哪一帧"难以判断。要做的不是再加一个探针，而是**让探针只在一帧上报告**
并且那一帧必须满足"层已上传 **且** 本帧确实执行了 `draw_subtitle_layer`"：
给 `draw_subtitle_layer` 加一个返回值，把"执行了"和"画出了东西"分开记，
并用一个每次绘制自增的序号让日志能对齐。

另有一条更省事的二分法（如果时间紧）：**把片元着色器临时改成不采样纹理、
直接输出 `u_color`**。画出来就是绘制路径的问题，没画出来就是上传的问题——
一次构建即可把范围再砍一半。

#### §3.9 又一层被揭开：纹理从未上传过（已修），但帧缓冲仍无像素

§3.8 说"绘制确实在跑"，那也是错的。真正发生的是：

##### 一、"绘制在跑"是假象——函数每次都从守卫返回

我在调用点自增 `subtitle_draws`，那只证明**函数被调用了**，不证明它越过了两个 early return。
把守卫自己变成证据之后：

```
subtitle draw skipped: renderer holds no layer (0 x 0) although uploaded=yes
```

**每一次"绘制在执行"的说法，说的都是一个立刻返回的函数。** 这支撑了我六轮的推理。

##### 二、纹理从未被 `glTexImage2D` 上传过——真 bug，已修

把**同一帧的 view 与 render 两侧**一起打印之后：

```
frame 7 subtitle: view 1280 x 160 (dirty no) -> renderer 1280 x 160
```

尺寸对了，但 `dirty = no`。而 `sync_subtitle_layer` 的提前返回是：

```c
if (!dirty && render.subtitle_width == width && render.subtitle_height == height)
    return false;      // 跳过 glTexImage2D
```

尺寸字段**在没有上传的情况下也被赋值**，于是"尺寸未变"这条快路径
**从此永久跳过真正的上传**，纹理一直是空的，片元着色器乘出全零。
**一个完美的层画不出任何东西，原因在这里。**

根因是**把两件事当成了同一件**：`dirty` 描述的是**调用方的缓冲区**，
而这条判断需要的是**纹理当前装的是什么**。修法是加一个只由上传清除的标志
`subtitle_needs_upload`，让判断回到它真正该问的问题上。

##### 三、修好之后：上传发生了，但仍然没有像素

```
subtitle layer uploaded: 1280 x 160
frame 7: framebuffer (subtitle 1280 x 160, drawn 7 times): bright(>200)=0, max=27, glGetError=0x0
frame 8 subtitle: view 1280 x 160 (dirty no) -> renderer 1280 x 160
frame 8: framebuffer (subtitle 1280 x 160, drawn 8 times): bright(>200)=0, max=27, glGetError=0x0
```

帧 8 走过了守卫、执行了 `glBindVertexArray` + `glDrawArrays`，`glGetError=0x0`，
但帧缓冲的 RGB 最大值仍是 **27**。

**已逐项排除**（都有运行时证据）：

| 环节 | 证据 |
|---|---|
| 层内容为空/黑 | ❌ dump 出白色文字、7073 覆盖像素 |
| 尺寸为 0 导致跳过 | ❌ `view 1280 x 160 -> renderer 1280 x 160` |
| uniform 位置无效 | ❌ `rect_loc 1 color_loc 0 tex_loc 2` |
| 纹理未上传 | ❌ 已修，`subtitle layer uploaded: 1280 x 160` |
| 深度测试/剔除 | ❌ 已显式 `glDisable` |
| 顶点属性未启用 | ❌ VAO 里 location 0 = vec2、location 1 = vec4 |
| GL 报错 | ❌ `glGetError=0x0` |

##### 下一轮：只剩两个未验证的环节

1. **纹理里到底有没有数据**：用 `glGetTexImage`（或 FBO + `glReadPixels`）读回纹理本身。
   层有数据、上传代码执行了、纹理可能是空的——这三者可以同时成立，
   而我没验证过第三个；
2. **片元着色器确实被调用**：把 `kSubtitleFragmentShaderSolid` 真正选上
   （上一轮我选的开关落在应用读不到的 `/data/local/tmp/`，所以"using textured"）。
   开关应该放进**应用自己的 cache 目录**，那个路径探针已经证明可读可写
   （层 dump 就写在那里）。

**一条元教训**：这一项我连续三轮把"某段代码存在""某个函数被调用"
当成了"那是有效的"。真正的有效证据是**那个函数内部、在它做完该做的事之后**的读数——
守卫、上传标志、帧序号，都是我把观测点推进函数内部之后才拿到的。



#### §3.10 缩到唯一一环：纹理采样返回零

§3.9 把范围压到"上传或绘制"。这一节用**变体着色器**把它压到了**唯一一环**。

##### 变体，各自排除一层

用 `--ps subtitledraw N` 选择片元阶段（`--ps` 是唯一被证明能到达应用的通道；
shell 环境变量和 `/data/local/tmp` 下的标记文件都不行，两者都试过）：

| N | 片元输出 | 结果 | 排除掉什么 |
|---|---|---|---|
| 2 | `v_tex` 当作颜色 | **`bright(>200)=49200, max=255`** | 矩形光栅化、`v_tex` 范围、uniform 传递、顶点属性 |
| 0 | `texture(...).a` | **`bright=0, max=27`** | — |

变体 2 的屏幕效果是字幕矩形处一片**红→黄渐变**（红 = x，绿 = y），
说明矩形**正好画在该在的位置**、且 `v_tex` 跨满 0..1。

**所以只剩下纹理采样这一环**：层在 CPU 侧正确（dump 出白色文字、18608 覆盖像素）、
上传调用执行（`1280 x 160, 819200 bytes, glGetError=0x0`）、矩形正确，
但 `texture(u_texture, v_tex).a` 返回 0。

##### 上传路径也加固了，并修掉一个真 bug

`sync_subtitle_layer` 改成显式 `glActiveTexture(GL_TEXTURE0)` + `glBindTexture`。
更重要的是一处**真 bug**：原先的提前返回条件是"`dirty` 为假且尺寸未变"，
而尺寸字段**在上传之外也被赋值**，于是这条快路径**永久跳过了 `glTexImage2D`**，
纹理一直是空的。修法是加 `subtitle_needs_upload`，只由上传清除——
因为它要跳过的是"写进纹理"，条件就必须**关于纹理**，而不是关于调用方参数。

修好之后上传确实发生了（日志可见），但采样仍为零。

##### 一个自己造成的干扰，记下来

变体 3（读红色通道，以区分"纹理空"和"alpha 丢失"）**从未真正运行**：
我把它映射成 `setSubtitleVariant(0, 2)`，而那个函数里
`g_subtitle_show_uv = (show_uv != 0)` 于是也为真，选择顺序又让 uv 优先。
日志说得很清楚：`luma=yes uv=yes` → `using uv`。
**变体 2 和 3 其实是同一个 program，所以"3 的结果"是 2 的。**

##### 下一轮：只剩一件事

**读回纹理本身**，确认它是否真的装进了数据：

- 用 FBO 把纹理附到颜色附件上，再用 `glReadPixels` 读回（GLES3 没有 `glGetTexImage`）；
- 若纹理为空 → 问题在 `glTexImage2D` 的参数或驱动对 `GL_RGBA` 上传的处理；
- 若纹理有数据而采样为零 → 问题在采样器或纹理单元绑定，是另一个方向。

同时**修掉变体 3 的映射**（`show_uv` 应当是 0/1，不该把"亮度"编码成 2）。

**这一项的教训**：三个变体里只有两个真正跑过，而我一度把其中一个的结果当成另一个的。
**变体选择本身也要有证据**——日志里的 `using uv` 就是那个证据，
只是我当时没有把它与我想要的 luma 对照。

#### §3.11 纹理、矩形、uniform 全部正确；剩下在采样，而我的变体选择本身不可信

##### 已测到的硬事实

**纹理里确实有数据**——把纹理附到 FBO 上读回：

```
subtitle texture uploaded: 1280 x 160, 819200 bytes, glGetError=0x0
subtitle texture readback: 1280 x 160, non-zero alpha 7073, max alpha 255, max red 255
```

**矩形确实光栅化**——UV 变体给出 `bright(>200)=49200, max=255`，
屏幕上是字幕矩形处一片红→黄渐变。

**默认帧缓冲确实是黑的**——`frame 7/8: bright=0, max=27`。

三条同时成立，所以问题**只在采样或混合这一步**。

##### 一处自伤：诊断改变了它测量的东西

`report_texture_contents` 会绑定一个 FBO 来挂载纹理。我最初把它放在
`sync_subtitle_layer` 里——**那是绘制之前**——于是从那一刻起，
该帧后续的 `glClear`、字幕、波形、标记**全部渲染进了那个离屏 FBO**，
而不是屏幕。

**结果是一份对"坏掉的状态"的完美测量**：纹理读回 7073 个覆盖像素、
矩形被证明能光栅化、`glGetError` 为零，而屏幕是空的——因为什么都没画上去。

修法是把读回移到帧末（绘制之后、`eglSwapBuffers` 之前）。
**一个会改变被测对象的诊断比没有诊断更糟，因为它会被相信。**

##### 第二处自伤：变体选择不可信，而我用它下了结论

这行日志从第一次变体测试起就一直在输出：

```
subtitle programs: textured 4, solid 3, uv 4, using uv
```

**`textured` 和 `uv` 是同一个 program ID（4）。** 而我请求变体 4 时，
日志显示 `solid=no uv=yes luma=no`——`show_uv=3` 确实生效了，
但选择仍落到 `using uv`，读数仍是 49200。

**所以"变体 3/4 的结果"都不是它们自己的结果。**
§3.10 已经记过这条教训（"变体选择本身也要有证据"），
而这一轮它以另一种形式又出现：**同一个 program ID 被打印两次，
这本身就是选择逻辑坏掉的证据，而我看着它继续用那些读数下结论。**

##### 下一轮：先把变体机制修对，再回答采样问题

顺序很重要——**在一个不可信的开关上继续问问题是浪费**：

1. 让 `link_program` 的返回值**逐个打印**，确认四个 program 是四个不同的 ID；
   若相同，说明链接失败时返回了同一个值；
2. 修好之后重跑变体，直到日志能自证"请求的 = 使用的"；
3. 再用变体 4（把采样到的覆盖率当作不透明颜色直接输出，**绕开混合**）
   区分"采样为零"和"混合把它变成零"。

##### 诚实状态

**未完成。** 已确证：libass 渲染正确、层扁平化正确、纹理上传正确（读回验证）、
几何与 uniform 正确、默认帧缓冲为黑。
**未确证**：采样为什么返回零——上一轮的结论（"只剩纹理采样这一环"）
方向对，**但支撑它的变体读数不可信，需要重做**。

#### §3.12 开关已修好（读数现在可信）：纹理查找本身返回零

##### 先修开关——这一轮最重要的进展是"测量可信了"

§3.11 留下的异常是 `textured 4, solid 3, uv 4`：两个不同的片元着色器共用一个 program id。
`glCreateProgram` 在两者都存活时**不可能**返回同一个 id，所以问题在那条日志本身：
它把**派生值**（`render.subtitle_program`）印在"textured"标签下，
而那个值只在没有选变体时才等于纹理程序。此外三个诊断变体里还有两个**从未被链接**，
因为前几次替换没落地。

改成**每个变体各自链接、各自打印句柄**之后：

```
subtitle programs linked: textured 3, solid 4, uv 5, luma 6, raw 7
subtitle program selected: textured -> 3 (requested solid=no uv=no luma=no raw=no)
```

四个不同的 id，选择自证。**从此这一项的读数才可信**——
§3.10/§3.11 里建立在旧读数上的"变体结果"应当作废。

##### 现在的干净测试

| 请求 | 选择 | 读数 |
|---|---|---|
| 无（纹理程序 3） | `textured -> 3` | `bright=0, max=27` |
| `subtitledraw 4`（raw 程序 7，**不混合**） | `raw -> 7` | `bright=0, max=27` |
| `subtitledraw 2`（uv 程序 5） | `uv -> 5` | `bright=49200, max=255`，屏幕上是红→黄渐变 |

**变体 4 绕开了混合**，直接输出 `texture(u_texture, v_tex).a` 作为不透明颜色。
它仍是零，所以：

> **纹理查找本身返回零。** 不是混合把它丢掉，也不是矩形没画。

而同时：**纹理里有数据**（FBO 读回 7073 个非零 alpha、max 255）、
**`v_tex` 正确**（uv 变体把同一组坐标画成了正确的渐变）、
**上传无错**（`glGetError=0x0`）。

##### 下一轮的方向

剩下的解释都在"纹理对象在采样时是否可用"这一层，而不是它的内容：

1. **`report_texture_contents` 用的是同一个句柄**，所以"读回有数据"证明的是
   *那个 id* 指向的纹理有数据——这一点可靠；
2. 但**采样时的纹理单元**可能与上传时不同。上传与绘制都加了
   `glActiveTexture(GL_TEXTURE0)`，而 `draw_video_frame` 也会动
   `GL_TEXTURE0`。下一轮应当把三条路径（视频上传 / 字幕上传 / 字幕绘制）
   各自的 `GL_TEXTURE_BINDING_2D` 与 `GL_ACTIVE_TEXTURE` **打印出来**，
   而不是假设它们互不干扰；
3. 另一种可能是纹理**在上传后被重新分配**：若 `create_gl` 被调用不止一次
   （表面重建），旧句柄会失效而日志仍打印新句柄。

##### 诚实状态

**未完成。** 已确证：libass 渲染、层扁平化、纹理上传（FBO 读回）、几何、uniform、开关机制。
**未确证**：为什么采样返回零。可信边界是**这一轮**——
§3.10/§3.11 的变体结论建立在坏掉的开关上。

教训见心得第 86 条：我在同一个"不信的开关"上摔了两次，
而修好开关本身只花了很小的工作量。

#### §3.13 三份读数全部一致，只有着色器采样不一致

##### 三份并排读数（同一份数据、同一纹理）

| 读数 | 结果 |
|---|---|
| **CPU 字节**（上传之前，在 `sync_subtitle_layer` 内） | `204800 px, non-zero alpha 7073, max alpha 255, first pixel rgba 0,0,0,0` |
| **FBO 读回**（纹理本身） | `1280 x 160, non-zero alpha 7073, max alpha 255, max red 255` |
| **着色器采样** | 处处不透明 |
| 采样句柄 vs 测量句柄 | 一致（无 mismatch 报错） |

前两份**逐项吻合**，包括"第一个像素完全透明"这个细节。所以数据从 CPU 到纹理
这一段可信；**唯独采样不同**。

范围因此压到最后一种可能：**采样语句读到的不是这张纹理**，
或者**该驱动的 `texture()` 在这个上下文里不按纹理内容返回**。

##### 本轮我重新犯了第 85 条记过的错

第一次做句柄对比时，我把它放在 `draw_subtitle_layer` **中间**——而
`report_texture_contents` 会绑定 FBO 且不还原。**这与我在同一文件里、
同一个函数上刚记录过的错误完全一样**，只是换了一个调用者。
那一轮的 `bright=0` 因此不可信；现在已移到帧末。

**教训没生效的原因很具体**：我把那条教训写在了 `sync_subtitle_layer` 旁边，
而新代码在另一个函数里。**写在现场的经验，只对现场有效。**
要真正生效，应把它变成**接口约束**（例如让读回函数本身就要求"帧末"），
而不是一条注释。

##### 诚实状态

**未完成。** 这一项已从"字幕画不出来"缩到
"**同一张有数据的纹理，FBO 读得到、采样读不到，且句柄一致**"。

##### 下一步（两条，都不再是加变体）

1. **把采样值原样输出，不经过任何分支**：一个只做
   `o_color = texture(u_texture, v_tex);` 的片元着色器。
   若输出仍是常量，就排除了着色器里所有其它逻辑；
2. **写一个独立的最小 GL 程序**（不接应用、不接 libass）：
   上传一张 8×8 棋盘、画一个全屏四边形、读回。
   在变量最少的环境里复现——**要么复现出该驱动的行为，
   要么证明应用里还有别的东西在动状态**。

第 2 条尤其值得做：它把"应用"这个变量整个移除，
而这一项已经在应用内部查了十几轮。

#### §3.14 帧二分：第 1–6 帧、视频之后、字幕之前，配方都正常

上一轮把范围缩到"帧历史中的哪一步"。这一轮把探针**移进帧循环**做二分。

##### 探针的位置就是结论

`agi_gl_probe_here()` 现在在 `agi_wave_render_draw` 里被调用，位置是
**视频绘制之后、字幕绘制之前**——正好是最后一个可疑的边界。
帧号由 `--ps probeframe N` 指定，所以**同一个二进制可以逐帧跑**，不必每次重编。

```
frame 1: frame-probe (after video, before subtitle): in-context bright=1024, dark=3072
frame 2: 同上
frame 4: 同上
frame 6: 同上
```

**第 1、2、4、6 帧、在视频路径跑完之后，配方依然完全正常**——
1024 亮 / 3072 暗，与探针独立那一组的数字一致。

（`probeframe 20` 无输出——渲染是按需的，根本没有第 20 帧。
这也说明帧号不是"每次都跑到"，二分要按实际出现的帧取。）

##### 这一步排除了什么

**视频路径**（`sync_video_frame` + `draw_video_frame`）**不是原因**：
它在探针之前执行，而探针之后仍然正常。

**所以剩下的差异只有一处**：探针用自己的 program、自己的 VBO、自己的纹理、
自己的 uniform、自己的矩形；渲染器用**自己那一套**画同一张纹理。
两者在**同一帧、同一位置、同一上下文**里，一个成功、一个失败。

##### 诚实状态

**未完成。** 已排除：驱动、配方、渲染器上下文、视频路径、混合历史、
EGL 配置、纹理数据（CPU 与 FBO 双向）、几何（数值已核对）、
uniform 位置与值、程序句柄、VAO 属性、深度/剔除、GL 错误。

**未确证**：渲染器那次绘制与探针这次绘制之间，还有哪一个状态不同。

##### 下一步：把探针改成"用渲染器的方式画"

二分已把环境排干，所以下一步不是再排除环境，而是**把两者的差异逐项抹平**。
在探针里依次改用：

1. 渲染器的 `subtitle_program`（而不是探针自己的 program）；
2. 渲染器的 `subtitle_texture`（而不是新传的一张）；
3. 渲染器的 `vao`/`vbo` 与那六个顶点；
4. 渲染器的 `subtitle_rect` 数值。

每换一项就重跑同一次探针。**哪一项一换就坏，哪一项就是答案**——
而且探针位置已经在正确的地方，这个对比不需要再动帧号。

#### §3.15 位置假设被证伪（对照面积未对齐，作废）

上一轮几乎写下"位置是变量"，但因两张对照**面积不同**而暂缓。
这一轮用**等面积**的对照把它证实或证伪。

##### 等面积、只差位置

两张对照都是 40% × 40% = **16%** 面积，只有位置不同：

```
shape-pair [centred 40x40 (16%)]   texture 4: bright=650   正常
shape-pair [text band 40x40 (16%)] texture 5: bright=338   正常
```

**两张都正常 ⇒ 位置不是变量。** 上一轮"文字带形状采样不到"
（`bright=0`，面积仅 10.8%）**是我自己的对照面积不同造成的假象**，
该假设**作废**。这与心得 103 那条自问正好对上：当时若直接写成结论，
后面会沿着一个不存在的位置效应走很远。

##### 再加一组：细粒度覆盖（复刻真实图层的形状）

真实图层不是实心方块，而是**许多细小笔画 + 笔画间透明**。
用同一段代码生成一个**细网格**（3 像素开、5 像素关 × 2 方向）
放在同一文字带上，覆盖 4608 像素：

```
shape-pair: grid covers 4608 pixels
shape-pair [fine grid, same band] texture 6: bright=24   正常
```

**仍然正常。所以粒度也不是变量。**

##### 收敛到一句话

至今**所有由本文件构造并上传的纹理都能被采样**：

| 内容 | 覆盖 | 采样 |
|---|---|---|
| 实心方块，居中 | 25% | `bright=1024` |
| 实心方块，居中 | 16% | `bright=650` |
| 实心方块，文字带 | 16% | `bright=338` |
| **细网格，文字带** | **4608 px** | **`bright=24`** |
| **真实图层** | **7073 px** | **`bright=0`** |
| **真实图层读回的字节，上传到新纹理** | **7073 px** | **`bright=0`** |

**形状、位置、面积、粒度全部排除。**

##### 诚实状态

**未完成。** 已排除（每条都有运行时对照）：驱动、配方、渲染器上下文、
视频路径、混合历史、EGL 配置、几何、矩形、尺寸、格式、program、VAO、
时序、形状、位置、面积、粒度。

**唯一剩下的可能**：那 7073 个像素的**具体数值**里有某种东西，
使整张纹理在采样时读到 0 —— 而它必须与"FBO 读回能看到它们"
同时成立。所以下一步要解释的是**这两件事为什么能同时为真**，
而不是继续加对照。

##### 下一步（不再加对照）

把读回的字节做**逐通道统计**并落盘（最小/最大/直方图），
再用它们**逐字节重建**一张只含 alpha 的纹理（`GL_R8`，
着色器改读 `.r`）。若那样的纹理能被采样 ⇒ 问题在 **RGBA 打包**；
若不能 ⇒ 问题在**数值本身**。

**这一步把"颜色通道"与"Alpha 通道"分开**，是当前唯一还没分开的一对维度。

#### §3.20 ✅ 字幕显示出来了——根因是**读回在绘制之前执行**

**这一项完成了。** 设备端截图可见 **"Hello from libass"**，方向正确，画在波形面板上
（`docs/_sub3_zoom.png`）。逐像素读数：

```
frame 7: framebuffer: bright(>200)=2638, max=255, mean=31, dark(<10)=772
frame 8: 同上
```

（对照：修复前是 `bright=0, max=27, mean=27`。）

##### 根因：帧末读回**在几何绘制之前**执行

帧内的调用顺序是：

```
字幕上传 → draw_subtitle_layer → ①帧末读回  → …波形… → ②几何绘制 → swap
                                   ↑ 测量在这里          ↑ 绘制在这里
```

**①在②之前。** 所以此前所有"字幕画不出、`mean=27` 完全不变"的读数，
**测的是几何绘制之前的那一帧**——它们从来没有观测过字幕。

把几何绘制移到读回之前，数字立刻从 0 变成 2638。

**这与本项里反复出现的主题完全一致**：不是被怀疑的对象有问题，
而是**观测点放错了位置**。同一形状的错误在整项里出现过多次，
这是最后一次——也是唯一一次它恰好掩盖了正确答案。

##### 走的是哪条路

**几何路径，不是纹理路径**：

- `build_subtitle_geometry` 把覆盖率掩膜按行展开成横条，
  每行把连续的覆盖像素合并成一个轴对齐矩形（1101 个四边形、6606 个顶点）；
- 经 `flush()` 走**实心 program + 已证的 VAO/VBO**——
  与波形完全同一条管线，几百项设备检查在它后面；
- 颜色取图层自身的 RGB，alpha 取该段的覆盖率。

**纹理路径至今未被理解**，但它已**不再是阻塞点**：
`--ps subgeom 1` 走几何，默认走纹理，两者可用同一构建对比。

##### 顺带修掉的一个真 bug

`draw_subtitle_layer` 里曾有一段"绘制前强制重传"的调试代码，
它上传的是 `render.subtitle_source`——而那份副本是在
`sync_subtitle_layer` 的**上传判定之后**才赋值的，所以在图层已是最新的那些帧上，
它属于**更旧的一层**。于是它**每帧都用陈旧数据覆盖一张本来正确的纹理**。
已删除：**会污染被测对象的调试路径比没有调试路径更糟。**

##### 上下翻转的修正

第一版几何把图层第 0 行映射到 NDC `y = -1`，文字上下颠倒
（"ssɐqıl woɹɟ olloH"）；图层自上而下、NDC 自下而上，所以行序要镜像。
**这是截图发现的**——像素断言能说"有 2638 个亮点"，
但它说不出那些点是不是倒着的。

##### 剩余（不阻塞本项）

- 纹理路径仍未解释（FBO 读得到、采样读不到）；
- 几何路径按行取整，字形边缘量化到行高（当前 2 行一步）；
  改成 1 行会更细，代价是顶点数翻倍；
- 探针 `agi_gl_probe_texture` 在大覆盖面积下 `bright` 仍会饱和，
  那些读数**不可用于定量比较**。

#### §3.16 读数不可靠：四组面积差 4 倍结果逐字相同，且同步修复未落地

##### 必须先说清楚的一件事

本轮我按计划给 `agi_gl_probe_texture` 加了 `glFinish()`，
**但那次编辑因为 `old_string` 匹配到三处而没有生效**，
而我**仍然运行了构建并读出了下面的数字**。所以：

> 下面这张表来自一个**没有同步**的构建。
> "读数不可靠"这个判断成立（它只依赖那四个数相等），
> 但"`glFinish()` 能否修好它"**本轮没有测到**——
> 这是一个**未测**状态，不是"修了没用"。

这正是本目标约束要求区分的情形，而我在最后一轮自己制造了一个。
写在这里而不是略过，因为**把未测写成未测**比让记录好看更重要。

##### 事实

四个对照的覆盖面积是 **32768 / 24576 / 16384 / 8192** 像素（相差四倍），
而读数**逐字相同**：

```
[band h=64 rows] bright=338, dark=3758, mean=43
[band h=48 rows] bright=338, dark=3758, mean=43
[band h=32 rows] bright=338, dark=3758, mean=43
[band h=16 rows] bright=338, dark=3758, mean=43
```

**这在算术上不可能**，所以这四个数不是四张不同纹理各自的测量值。

##### 连带影响，必须标注

- **仍然可信**（定性，差得够远，不可能同源）：
  `renderer texture → bright=0`、`copied bytes → bright=0`、
  `same size known content → bright=1024`、`fine grid → bright=24`。
  即"**渲染器上传的那份数据采样读不到，而本文件构造的纹理能读到**"。
- **不可信**（定量比较）：位置、面积、高度对采样的影响，
  以及 §3.15–§3.16 中任何**依赖多个读数互相比较**的推论。

##### 第五次"仪器问题冒充被测问题"

| 次 | 仪器问题 | 差点写下的结论 |
|---|---|---|
| 1 | FBO 读回绑定改变了被测状态 | "绘制没有发生" |
| 2 | 借来的 VBO 是空的 | "渲染器的对象画不出" |
| 3 | 采样了未初始化的纹理 0 | "查找返回处处不透明" |
| 4 | 两张对照面积不同 | "位置是变量" |
| 5 | **四个不同面积给出同一个值** | **"高度是变量"** |

**五次的共同点：被怀疑的一方都不是原因，且都不是代码写错，
而是观测方法引入了偏差。**

##### 下一步（唯一一条，且是前提）

1. **把 `glFinish()` 真正插进 `agi_gl_probe_texture`**——
   用只匹配该函数内 `glReadPixels` 的上下文，不要用会匹配多处的短串；
2. **先用一组必然给出不同数值的对照验证仪器**：
   8 / 16 / 32 行的白块必须给出三个不同的 `bright`；
3. **只有第 2 步通过之后**，才重新比较"渲染器纹理"与"本文件构造的纹理"，
   并把 §3.15–§3.16 中所有定量结论重做一遍。

**在仪器被证明能动之前，任何进一步的实验都没有意义。**
这是整份文档里最值得先读的一条操作建议。


上一轮定下的下一步是"把颜色通道与 Alpha 通道分开"。
在那之前加了一组**高度对照**（宽度、起点、位置都不变，只变覆盖高度），
想确认"能采样的对照高度都是 64 行"这个观察是否成立。

```
[centred 40x40 (16%)]   bright=650, dark=3420, mean=62
[text band 40x40 (16%)] bright=338, dark=3758, mean=43
[band h=64 rows]        bright=338, dark=3758, mean=43   ← 与上一行逐字相同
[band h=48 rows]        bright=338, dark=3758, mean=43   ← 逐字相同
[band h=32 rows]        bright=338, dark=3758, mean=43   ← 逐字相同
[band h=16 rows]        bright=338, dark=3758, mean=43   ← 逐字相同
[band h=8 rows]         bright=156, dark=3914, mean=34
```

**h=64/48/32/16 四组的覆盖面积是 32768 / 24576 / 16384 / 8192 像素，
相差四倍，而 `bright` 完全相同。** 这在算术上不可能。

**唯一的解释：读回拿到的是上一次的帧缓冲内容，不是刚画的那一次。**

##### 这意味着什么

**本轮从该函数得到的数值不能用于比较。** `agi_gl_probe_texture`
的"画 → 立刻 `glReadPixels`"序列，在连续调用时并不保证读回的是
它自己的那次绘制。

回头影响必须一并标注：

- §3.16 "纯搬运：读回 819200 字节，采样为 0" ——
  **`bright=0` 与 `bright=1024` 这类定性结论仍可信**
  （0 与 1024 差别太大，不可能是陈旧帧），
  但同一轮内多个读数之间的**定量比较**不可信；
- §3.15 "等面积对照两张都正常（650 / 338）" —— 两个数差得够远，
  且与各自面积方向一致，**结论仍成立**；
- **h=48/32/16 这三组是本轮新增的，作废。**

##### 这是第五次"仪器问题冒充被测问题"

| 次 | 仪器问题 | 差点得出的结论 |
|---|---|---|
| 1 | FBO 读回绑定改变了被测状态 | "绘制没有发生" |
| 2 | 借来的 VBO 是空的 | "渲染器的对象画不出" |
| 3 | 采样了未初始化的纹理 0 | "查找返回处处不透明" |
| 4 | 两张对照面积不同 | "位置是变量" |
| 5 | **读回是陈旧帧** | **"高度是变量"** |

**五次里被怀疑的一方都不是原因**，而且都不是"代码写错了"，
而是**观测方法本身引入了偏差**——它们都长得像结论。

##### 诚实状态

**未完成。** §3.15 的排除清单不变，但它们**建立在"读数之间可比"
这个前提上**，而该前提在本轮被推翻。更准确的说法是：

> 已确证：**渲染器的纹理采样读不到内容**，而**由本文件构造的
> 纹理大部分能读到**——定性差别，不受陈旧帧影响。
> 未确证：任何**量**之间的比较，包括"位置/面积/高度是否影响采样"。

##### 下一步（只剩一条，且必须先做）

**给探针加同步，然后重测。** 在 `glReadPixels` 之前插入 `glFinish()`，
并**用一组已知会给出不同数值的对照验证同步确实生效**
（8 / 16 / 32 行的白块必须给出三个不同的 `bright`）。

**在同步被验证之前，不再从这个函数得出任何量化结论。**
这比继续追查纹理更快，而且它是所有后续测量的前提——
**在不可信的仪器上做多少次实验都没有意义。**


上一轮把范围收缩到"纹理是那个不同的对象；尺寸与格式已排除"。
这一轮做**纯搬运**，把"对象"与"数据"也分开。

##### 纯搬运：读回 → 上传到新纹理 → 采样

新增 `read_texture_contents()`（把纹理内容读进内存，失败时给出原因）
与 `sample_copied_bytes()`（把读回的字节上传到**全新纹理**再采样）。
没有引入任何新变量，只是搬运。

```
copy-test: read 819200 bytes from texture 2, non-zero alpha 7073
copy-test: at (640,112) the readback holds 255,255,0,255
copy-test: probe-texture [copied bytes, new texture] texture 3 (1280 x 160): bright=0
```

**内存里有 7073 个非零 alpha，正中间 (640,112) 是 `255,255,0,255`（libass 的黄字），
上传到全新纹理后采样仍然是 0。**

##### 形状对照复现了故障

为排除"数据内容"的影响，又做了一组**由本文件自己生成**的对照：

```
swap-texture [same size, known content] texture 4 (1280 x 160): bright=1024   ← 居中大方块
swap-texture [text-band shape, known content] texture 5 (1280 x 160): bright=0 ← 白块在文字带
```

**同一段代码生成的两张纹理，只因白块的形状与位置不同，
一张采样正常、一张读不到。**

##### 矛盾精确到像素

| 读数 | 结果 |
|---|---|
| FBO 读回纹理在 (640,112) 的像素 | `255,255,0,255` |
| 同一批字节上传到新纹理后**采样**该处 | `0` |
| 由同一函数生成、白块**居中**时采样 | `bright=1024`（正常） |
| 由同一函数生成、白块在**文字带**时采样 | `bright=0`（复现故障） |

**同一个像素，读回说有、采样说没有**；**居中**的覆盖能让采样工作，
**偏下**的不能。

##### 一个必须承认的可能

四组读数里唯一稳定的是"居中成功、偏移失败"。而这个模式**也可以由
我的对照本身有问题**解释：两张对照纹理的白块**面积不同**
（居中那张占 25%，文字带那张约占 11%），11% 分散到 64×64 的输出上
可能恰好被抗锯齿与采样落点稀释。

**在做下一步之前必须先排除这一条**，否则又会得到一个"看起来像结论"的形状效应。

##### 诚实状态

**未完成。** 已排除：驱动、配方、渲染器上下文、视频路径、混合历史、
EGL 配置、几何、矩形、尺寸、格式、program、VAO、时序、纹理数据的存在性。

##### 下一步：先把"形状效应"证伪或证实

用**面积相同**的两组对照再测：一张白块居中（16% 面积），
一张白块在文字带位置（16% 面积）。

- 居中成功、文字带失败 ⇒ **位置**是真的变量，接着查纹理坐标、
  采样落点、以及 `PlayRes` 与视口之间的映射；
- 两张都成功 ⇒ 上一轮的形状对照是**我的对照面积不同**造成的假象，
  该结论作废，回到纯搬运那一步另找解释。

**先证伪自己的对照，再解释它。** 这一项里我已三次把仪器的问题
当成了被测对象的问题（§3.11 的 FBO、§3.16 的空 VBO、未初始化纹理）。

#### §3.17 单项交换：纹理是那个不同的对象；尺寸与格式已排除

上一轮把范围收缩到 program / 纹理 / VAO 三者之一。这一轮做**单项交换**。

##### 交换一：探针的 program + 探针的 VAO + **渲染器的纹理**

新增 `agi_gl_probe_texture()`：用探针**自己的** program 与 VAO
（两者都已被证明能正确绘制）去采样**任意给定**的纹理。

```
swap-texture: probe-texture [renderer texture] texture 2 (1280 x 160):
              bright=0, dark=4096, mean=25
swap-texture VERDICT: the probe's own shader and VAO also read nothing from THIS texture
```

**同一个 program、同一个 VAO**，探针自建的纹理读得到（`bright=1024`），
渲染器的纹理读不到（`bright=0`）。**⇒ 纹理是那个不同的对象。**

##### 交换二（对照）：**同尺寸、已知内容**的新纹理

"纹理是那个不同的对象"还留有两种解释：**这个纹理对象**不能被采样，
还是**这个尺寸**不能被采样。用完全相同尺寸（1280×160）、相同格式、
但内容由本函数自己生成（中间白块、其余透明）的纹理区分：

```
swap-texture: probe-texture [same size, known content] texture 3 (1280 x 160):
              bright=1024, dark=3072, mean=82
swap-texture VERDICT: the probe samples THIS texture correctly
```

**⇒ 尺寸与格式都排除了。**

##### 现在的矛盾，精确到一句话

在**同一帧、同一上下文、同一段代码**里：

| 对同一个对象做的两件事 | 读数 |
|---|---|
| **FBO 读回**它的内容 | 7073 个非零 alpha、max alpha 255 |
| **用探针的 program/VAO 采样**它 | 处处读到 0 |

**同一个对象，两份读数直接矛盾。** 这不再是"哪个环节坏了"，
而是"**哪一份读数在说谎**"——正是本目标约束要求区分的那种情形。

##### 唯一还没试、且能一举定案的一件事

**把渲染器的纹理内容复制到一张新纹理，再采样那张新的。**

- 若新纹理采样正常 ⇒ 渲染器的**纹理对象**本身有问题
  （参数、层级，或它在某时刻被重新分配过），而 FBO 读回是诚实的；
- 若新纹理也读不到 ⇒ 渲染器**上传的那些字节**在某些位置上是
  sampler 读不到的东西，而 FBO 读回看到的"7073 个覆盖像素"是另一回事。

`report_texture_contents` 已经把该纹理内容读回 CPU
（§3.11 起就有这个函数），只需把读回的像素再上传到一张新纹理。
**这是纯粹的搬运，不引入新变量**，而它把"对象"与"数据"彻底分开——
这正是当前唯一还没分开的一对。

##### 诚实状态

**未完成。** 已排除（每条都有运行时对照）：驱动、配方、渲染器上下文、
视频路径、混合历史、EGL 配置、**几何**、**矩形**、**尺寸**、**格式**、
**program**、**VAO**、时序。
**未确证**：渲染器的纹理对象与"FBO 读回看到的内容"之间差了哪一步。

#### §3.18 第一次在三项都就绪的条件下测出"画不出"——差异收缩到 program/纹理/VAO

##### 触发问题已彻底解决，且解决它的方法本身值得记

上一轮的"按条件触发"仍没有输出。原因有两层，都用**无条件打印谓词**一次查明：

```
probe-watch: frame 7, armed=-1, texture 2 at 1280 x 160, done=no
```

**谓词在 frame 7 完全满足**（纹理 2、尺寸 1280×160），唯一为假的是
`armed=-1`——`setProbeFrame` 从未被调用，因为它被放在
`if (DebugLaunch.glProbeRequest)` 里面，而那个开关会破坏渲染（§3.16），
于是我恰恰在**需要它的那次运行里没有武装它**。

两处已修：

1. **武装不再依赖 `glprobe` 开关**。帧内探针只用渲染器的对象、
   不碰全局状态，是安全的；它与那个会自建 EGL 上下文的探针完全独立；
2. **谓词无条件打印**。第一次修的时候我把 `probe-watch` 写在
   `if (g_probe_frame >= 0)` **里面**，于是"没武装"时它同样不打印——
   **同一个缺陷上移了一层**。改成每帧一行之后，它一次回答了所有问题：
   有没有武装、纹理什么状态、是否已跑过。

**代价是每帧一行日志；收益是"空输出"这种歧义从此不存在。**
这与本目标的约束是同一条：**要能区分坏了和没测**。

##### 干净条件下的对照结果

```
probe-watch: frame 7, armed=1, texture 2 at 1280 x 160
renderer-objects: texture 2 is 1280 x 160                 ← 未就绪守卫通过
subtitle texture readback: 1280 x 160, non-zero alpha 7073, max alpha 255
renderer-objects [full-viewport]: (program 3, texture 2, vao 1): bright=0, dark=4096, mean=25
renderer-objects [full-viewport]: VERDICT: THE RENDERER'S OWN OBJECTS DREW NOTHING
```

四条条件同时成立：

| 条件 | 状态 |
|---|---|
| 纹理句柄与尺寸 | `texture 2 is 1280 x 160`（守卫通过，不是未就绪） |
| 纹理内容 | 7073 个覆盖像素、max alpha 255（同帧读回） |
| 矩形 | **满视口** `-1,-1,2,2` |
| 几何 | **由探针自己 `glBufferData` 填入**（排除空 VBO） |

而探针用**自己的** program + 纹理 + VAO 在**同一位置、同一帧、
同一上下文**里画得出来（§3.15：`bright=1024, dark=3072`）。

**所以差异收缩到 program / 纹理 / VAO 三者之一。**
几何、矩形、时序、上下文、驱动、纹理内容全部排除。

##### 下一步：三项各做一次交换，一次一个

把探针的三项资源逐个换成渲染器的，其余保持探针自己的：

1. 探针的 program + **渲染器的纹理** + 探针的 VAO；
2. **渲染器的 program** + 探针的纹理 + 探针的 VAO；
3. **渲染器的 VAO** + 探针的 program + 探针的纹理。

每项单独都能给出"是/否"，最坏三次运行就能定位。

最可疑的是 **VAO**：探针的顶点布局是 `vec2 位置 + vec4 (u,v,0,1)`，
而渲染器的 `Vertex` 是 `vec2 位置 + vec4 颜色`，它的纹理坐标由
**顶点着色器从位置算出**（`v_tex = vec2((a_pos.x+1)/2, 1-(a_pos.y+1)/2)`）。
若渲染器 VAO 里属性 1 的数据与它的着色器期望不符，`v_tex` 可能退化成常量——
**常量纹理坐标会让整个四边形取到同一个纹素**，
与"画了但看起来什么都没有"完全吻合。

##### 诚实状态

**未完成。** 这一项已收缩到"**同一帧、同一上下文、纹理有数据、满视口、
几何已填的条件下，渲染器的 program/纹理/VAO 三者之一使绘制不产生片元**"。
这是目前最窄的边界，且三项各自可单独验证。

#### §3.19 未就绪守卫已加；但帧内的上下文探针会让渲染停在第 6 帧

##### 已修：探针现在有自己的"未就绪"

`agi_gl_probe_with_renderer` 加了前置守卫：program / vao / vbo 为 0，
或纹理句柄为 0、尺寸为 0 时，**直接返回 `NOT READY` 并说明原因**，
不绘制、不读回。

这正是本次目标约束（"要能区分坏了和没测"）在诊断自己身上的落实——
上一轮它缺了这一条，于是把"采样未初始化纹理得到白色"写成了
"纹理查找返回处处不透明"。

守卫里顺带纠正了一处：**GLES3 没有 `glGetTexLevelParameteriv`**，
所以尺寸只能由调用方传入。这个事实我**在渲染器的上传代码旁边记过**（§3.9），
写守卫时又忘了一次——**同一条知识，写在别处的注释保护不了新代码**
（与心得 90 同源）。

##### 已确证：帧循环里创建第二个 EGL 上下文会让渲染停住

把 `agi_gl_probe_here()`（它自己建 EGL 上下文）放进
`agi_wave_render_draw` 的帧探针块之后，**渲染停在第 6 帧**，
字幕图层再也到不了。同一段代码放在 `attachWaveSurface` 里
（那时还没有窗口上下文）则完全正常。

两次独立运行都复现，所以不是偶发：

```
frame 5 subtitle: view 0 x 0 ...
frame 6 subtitle: view 0 x 0 ...
waveform ready after 1 attempt(s), 1084x120
（之后没有任何帧，也没有 layer submitted）
```

现在帧探针块里**只保留不碰任何全局状态的 `with_renderer`**，
`agi_gl_probe_here` 回到它自己的位置（`attachWaveSurface`，任何表面之前）。

##### 未完成：帧 7 仍然没跑到

去掉帧内上下文探针后，渲染**仍停在第 6 帧**——说明"第 7 帧"本身
依赖图层先到达，而图层到达又依赖之后的一次渲染。两者互为前提，
`probeframe 7` 因此不可能等到。

**这是时序问题，不是 GL 问题。** 帧是**按需**产生的：
第 1–6 帧来自启动早期，图层约一分钟后由 libass 探针触发，
而它触发的是"下一次渲染"。

##### 下一步：把"等第 N 帧"换成"等条件成立"

`probeframe N` 建立在一个错误假设上："帧号会连续增长到 N"。实际不会。

正确做法是**按条件触发**：在 `agi_wave_render_draw` 里判断
`subtitle_tex_width > 0 && !probe_done` 就运行一次探针并置位 `probe_done`。
这样不必猜帧号，且只在纹理真正就绪的那一帧运行一次；守卫仍作为第二道防线。

**这是纯机械改动，且不确定性已经去掉**：探针在 §3.15 已证明
同一位置、同一上下文、用自己的资源绘制是好的，所以下一次运行要么给出
"渲染器资源也能画"（差异在别处），要么给出"渲染器资源画不出"
（差异就在 program / 纹理 / VAO / rect 之中）。两种情况都可推进。


上一轮把探针改造成"用渲染器的 program / 纹理 / VAO / VBO / 矩形来画"，
以便把最后的差异逐项钉死。这一步**没有得出结论**，但暴露了两个
我原本会误读成结论的东西。

##### 坑一：渲染器的 VBO 只在 `draw_subtitle_layer` 内部被填充

第一次跑"用渲染器资源绘制"，**连满视口矩形都画不出任何东西**
（`bright=0, dark=4096, mean=25`），而同一次的控制组（不绘制）给出同样的
`mean=25`——**控制组证明读回本身是对的**，所以当时看上去像是
"渲染器的 program/纹理真的坏了"。

实际原因是：渲染器的顶点数据由 `glBufferData` 在
`draw_subtitle_layer` **内部**上传。探针在**它之前**执行，
读到的是一个**空缓冲**，于是 `glDrawArrays` 什么都不产生。

**这不是被测对象的性质，是我的调用位置的性质。**
让探针自己填入同样的顶点之后，同样的 program/纹理/VAO
**立刻画出了东西**：

```
renderer-objects [full-viewport]: bright=4096, mean=255, centre rgba 255,255,255,255
```

**教训**：一个"借用别人资源"的探针，必须把对方的**准备步骤**一并复现，
否则测到的是"我调用得太早"，而这个结果长得和"对方坏了"一模一样。

##### 坑二：`subtitle_texture` 在第 1–6 帧是 **0**

上面那次 `bright=4096 / centre 255,255,255,255` 看起来像
"纹理查找返回处处不透明"——与读回的 7073 个覆盖像素直接矛盾，
差一点又被当成核心线索。

查帧序列后原因很清楚：

```
frame 1..6 subtitle: view 0 x 0 (dirty no) -> renderer 0 x 0
subtitle texture uploaded: 1280 x 160, 819200 bytes, glGetError=0x0
subtitle layer uploaded: 1280 x 160
frame 7 subtitle: view 1280 x 160 (dirty no) -> renderer 1280 x 160
subtitle texture readback: 1280 x 160, non-zero alpha 7073, max alpha 255
```

**第 1–6 帧根本没有图层，`subtitle_texture` 还没被 `glGenTextures` 创建。**
那次绘制采样的编号 0 的纹理，读出的 `255,255,255,255` 是
"未定义行为恰好是白色"，不是任何真实纹理的内容。

**教训**：探针报告了 `texture 2` 这样的句柄，但**句柄非零不等于对象有效**。
需要一个显式守卫：纹理尺寸为 0 就**拒绝运行并报告"未就绪"**，
而不是画出一个看起来像结论的东西。这正是本目标约束里
"要能区分坏了和没测"在探针自己身上的要求——**我这次没做到**。

##### 诚实状态

**未完成。** §3.15 的帧二分结论不变（第 1–6 帧、视频之后，
用探针自己的资源绘制正常）。这一轮**没有推进主问题**，
但堵掉了两条会把调查带偏很远的假线索。

##### 下一步（已明确，且要带守卫）

1. 给 `agi_gl_probe_with_renderer` 加**前置守卫**：
   `texture == 0 || tex_width == 0` 时直接返回
   `NOT READY: no subtitle texture on this frame`，不绘制、不读回；
2. `probeframe` 要定在**图层上传之后**的帧。图层上传来得晚
   （实测第 7 帧，且要等约一分钟），所以先跑一次不设 `probeframe`
   的正常运行，记下 `subtitle layer uploaded` 的帧号，再用那个帧号；
3. 位置仍放在**视频之后、字幕之前**——那里既能拿到已上传的纹理，
   又还没执行渲染器自己的字幕绘制，正是两者可直接对比的地方。

**在拿到"纹理已就绪"的守卫之前，不再从这一组读数里得出结论。**

#### §3.21 回归已修复；配方在渲染器自己的上下文里也正常

##### 先修回归：一个诊断把应用弄坏了

上一轮留下两处问题，都已定位并修好：

**（1）应用在 `content loaded` 之后退出。** 根因是重构
`agi_gl_probe.cpp` 时，把 `agi_gl_probe_report()` **成功路径上的 EGL 清理删掉了**：

```c
eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
eglDestroyContext(display, context);
eglDestroySurface(display, surface);
eglTerminate(display);
```

探针在应用**同一个 display** 上建了自己的上下文并设为 current，返回时却
**没有把 display 还回去**——渲染器随后的 `eglSwapBuffers` 因此失败，应用退出。

**只有成功路径漏了，失败路径都还在**（它们早退）。这类 bug 的形状值得记住：
**一个改变全局状态的函数，必须在每一条退出路径上恢复它，
而最容易漏的正是那条最普通的、成功的路径。**

**（2）探针不再打印。** 同一处重构的后果：函数在中途就结束了，
后面的重做与被测代码掉到了函数外。修复后两组报告都恢复：

```
glprobe VERDICT: the driver samples a texture correctly here
glprobe recipe: bright=1792, dark=2304, mean=125 of 4096
glprobe recipe VERDICT: the application's recipe works in this context
```

##### 在渲染器自己的窗口上下文里跑同一份配方

新增 `agi_gl_probe_here()`：**不建上下文、不建表面、不碰 EGL display**，
直接用调用方已 current 的上下文跑同一份配方。由 `--ps glprobe 1` 在
`aboutToAppear` 里**武装**，在 `attachWaveSurface`（上下文刚建好）里**执行**。

```
in-context probe: in-context GL_VERSION:  OpenGL ES 3.2
in-context probe: in-context bright=1024, dark=3072 of 4096
in-context probe: in-context centre rgba 25,25,25,255; corner rgba 255,255,255,255
in-context probe: in-context VERDICT: the recipe works in the renderer's own context too
```

**中心是白块、角落是背景色、1024/3072 分布正确。**

**所以上下文也不是变量。** 唯一剩下的差异是**帧历史**：
探针在上下文刚建好、`glClear` 之前运行；渲染器在第 7 帧失败，
此时视频路径与若干次混合绘制都已发生过。

##### 一个被排除的假设

曾怀疑 `GL_ONE_MINUS_SRC_ALPHA` 用**目标 alpha** 乘目标颜色，
若清屏 alpha 为 0 则画什么都变黑。实测 `kBackground.a = 1.0f`，**该假设不成立**。

##### 诚实状态

**未完成。** 已排除（每条都有运行时证据）：驱动、应用配方、
**渲染器自己的上下文**、混合历史（32 次）、EGL 配置 alpha、
纹理数据、几何、uniform、程序、开关。
**未确证**：帧历史中的哪一步。

##### 下一步

差异已具体到"**第 1 帧到第 7 帧之间发生了什么**"。最快的做法是
**把 `agi_gl_probe_here()` 从 `attachWaveSurface` 移到
`agi_wave_render_draw` 的第 N 帧开头**，二分 N：若第 1 帧通过、第 7 帧失败，
就取中间帧，直到找到第一次失败的那一帧，再在那一帧内二分它前面的操作
（`sync_video_frame`、`draw_video_frame`、`build_spans`、`flush`）。

**这比继续猜便宜得多**：探针已证明它在同一上下文里是对的，
所以任何一次失败都精确指向它前面刚执行的操作。


##### 已确证：把配方搬到干净环境里，它是好的

§3.14 的探针加了第二组：**应用的确切配方**——
1280×160 图层（中间白块、其余透明）、应用的片元着色器原文、
同样的混合、过滤与 level 参数。在探针自己的 pbuffer 上下文里：

```
glprobe recipe: bright=1024, dark=3072, mean=82 of 4096
glprobe recipe VERDICT: the application's recipe works in this context
```

随后又加了**渲染器的"前缀"**（在字幕绘制之前先做 32 次启用混合的绘制，
模拟帧内已有的混合历史）：

```
glprobe recipe: bright=1792, dark=2304, mean=125 of 4096
glprobe recipe VERDICT: the application's recipe works in this context
```

**仍然工作**（透明区被染浅一点，文字区照样出现）。

**所以"配方 + 混合历史"都是好的。** 唯一从未被固定的变量是**上下文本身**：
探针用 pbuffer，渲染器用窗口表面。

##### 本轮引入的回归（已把应用救回，探针调用路径仍半坏）

为了在渲染器的窗口上下文里跑同一份配方，我加了 `agi_gl_probe_here()`，
在 `attachWaveSurface`（上下文已 current 处）调用它，入口由 `--ps glprobe 1`
经 NAPI 武装。

结果：**应用在 `content loaded` 之后不再出现，且 `aboutToAppear`
的日志一行都没有**——说明它在更早处中止，外层 try/catch 可能吞掉了异常。

把它从启动路径移除之后，**应用恢复存活**（`pidof` 有值），
但探针的独立那一组现在也不打印了。也就是说：
**启动路径已恢复，探针的调用路径仍在半坏状态。**

**没有继续猜下去的原因**：这一项已消耗约 20 轮，而
"让应用能启动"比"在应用里再挂一个诊断"更重要；诊断的价值已经提取出来了
（§3.14 的两条 VERDICT），剩下的半可以单独、安静地做。

##### 诚实状态

**未完成。** 已确证（都有运行时 VERDICT）：驱动正常、应用的配方正常、
配方在有混合历史的条件下正常、纹理数据正确、EGL 配置正确。
**未确证**：窗口上下文与 pbuffer 上下文之间差在哪一步。

##### 下一轮的顺序（先修回归，再继续）

1. **修 `aboutToAppear` 的中止**：把 `glProbe()` 调用挪到
   `applyDebugLaunch` 之后，或另用一个 `--ps` 开关，并**逐行打印**
   以确定停在哪一句——现在连异常信息都没出来；
2. 用 `--ps glprobe 1` 确认独立探针恢复打印（它此前工作，
   当前状态需一次干净构建以排除陈旧产物）；
3. 之后才是**在窗口上下文里跑配方**——唯一剩下的差异，
   也是这一项能否收口的关键。

**心得第 94 条**：我在一个已经很长的调查里又加了一个诊断，
而它把应用本身弄坏了。**接近尾声时加新代码，应先确认"失败了能退回去"**——
这次差点没有退路。


§3.14 的探针证明"驱动能采样纹理"。这一节让探针**执行应用的确切配方**，
从而把"配方"也排除掉。

##### 探针里的第二组：应用的确切配方

在第一组（8×8 棋盘、最简单的片元着色器）之后，探针增加一组，
加入应用相对它多做的三件事：

- 纹理尺寸 **1280×160**（而非 8×8），内容是**中间白块、其余全透明**；
- 应用的**片元着色器原文**（`texture(...).a` 乘进 `u_color`）；
- **启用 alpha 混合**（`SRC_ALPHA, ONE_MINUS_SRC_ALPHA`），以及
  `GL_TEXTURE_BASE_LEVEL`/`MAX_LEVEL`、线性过滤等同款参数。

```
glprobe recipe upload glGetError=0x0
glprobe recipe: bright=1024, dark=3072, mean=82 of 4096
glprobe recipe VERDICT: the application's recipe works in this context
```

**1024 个亮像素**——白块占图层 1/4 面积、图层铺满视口，正是应得的数；
**3072 个暗像素**说明其余部分正确地保持为背景色。
这个双计数是关键：常量结果会让其中一个为 0（正是渲染器那边
`bright=0` 无法区分的情形）。

**所以配方本身是对的。** 同一份着色器、同样的尺寸、同样的混合、
同样的纹理参数，在探针的上下文里画得完全正确。

##### EGL 配置也排除了

探针与渲染器最后一个显著差异是表面类型（pbuffer 对 window surface），
而其中最可疑的是**目标 alpha 位宽**：若目标没有 alpha，
源 alpha 为 0 时 `GL_ONE_MINUS_SRC_ALPHA` 会把目标乘成零——
**画了却什么都不改**，与主题的 `mean=27` 完全一致。

实测渲染器拿到的配置：

```
wave: EGL config 3: alpha 8 bits, red 8 bits, surface alpha -1 bits
```

**alpha 8 位**，与探针一致。所以这一条也排除了。

##### 收窄后的边界

现在可以确定地排除：

| 已排除 | 依据 |
|---|---|
| 驱动 / 采样器 | 探针第一组：棋盘格精确读出 |
| **应用的确切配方** | **探针第二组：`bright=1024, dark=3072`** |
| 纹理数据 | CPU 7073 非零 alpha + FBO 读回一致 |
| EGL 配置 alpha | `alpha 8 bits` |
| 几何 / uniform / 程序 / 开关 | 见 §3.10–§3.12 |

**剩下的唯一一类原因**：`WaveRender` 在**它自己的帧里、在绘制字幕之前**
设置了某个状态，而探针没有设。渲染器与探针在字幕绘制之前做的事完全不同
（`eglMakeCurrent` 到 window surface、`glClear`、视频路径的
`sync_video_frame`/`draw_video_frame`），而探针在 pbuffer 上直接画。

##### 下一步：差异是"绘制之前做了什么"，所以要二分那个前缀

最有效的实验是**在探针里复现渲染器的前缀**，逐项加入直到它坏掉：

1. 先加 `glClear` 与视频路径的 `glBindTexture`/`glActiveTexture` 组合
   （即使没有视频，`sync_video_frame` 也会走一遍纹理绑定逻辑）；
2. 再加 EGL 窗口表面（需要 XComponent 已就绪，届时可直接用应用自己的上下文）；
3. 每一项之后都重跑探针，出现 `dark=0` 的那一项就是原因。

**这一项真正的产出是探针本身**：它把"应用里某个东西坏了"
变成了"两个上下文之间有一个可枚举的差异"，而前者是无法收敛的。



（"三份读数"那一节记录在 §3.13，与本节是同一项工作的连续两步。）

##### 独立 GL 探针：驱动完全正常

新增 `native/api/agi_gl_probe.cpp`——**不接 libass、不接波形渲染器**，
自己建 EGL 上下文（pbuffer，不碰窗口表面），上传一张 8×8 棋盘，
用一个只有 `o_color = texture(u_texture, v_tex);` 的着色器采样，再读回。
`--ps glprobe 1` 在设备上运行：

```
glprobe GL_VERSION:  OpenGL ES 3.2 (4.6.0 NVIDIA 616.92)
glprobe GL_RENDERER: Mali-G77
glprobe upload glGetError=0x0
glprobe fbo complete: yes
glprobe texture readback: non-zero alpha 32 of 64, max alpha 255
glprobe sample: red>200 = 2048, else = 2048 of 4096
glprobe sample: first 16 pixels (r,g,b,a): 255,0,0,255 ... 0,0,0,0 ...
glprobe VERDICT: the driver samples a texture correctly here
```

**棋盘格被精确读出**：2048 红、2048 透明、交替正确。
所以**驱动、纹理上传、FBO、采样器、着色器语法在这一设备上都正常**，
问题在**应用自己的 GL 状态**。

##### 均值给出了这一轮最有用的读数

帧末读回加了 `mean` 与 `dark` 两个统计量，因为"亮像素数"无法区分
"矩形没画"和"画了但值是零"——**而我一直把后者当成结论**。

```
frame 7: framebuffer: bright(>200)=0, max=27, mean=27, dark(<10)=0
```

**均值恰好等于背景值 27，且没有任何一个像素低于 10。**

对比之下，只用 `v_tex` 的 uv 变体在同一块矩形上给出 `bright=49200`。
**所以普通路径的矩形没有产生任何可见片元**——帧缓冲连一个像素都没被改动。

**这一条推翻了我此前多次说的"绘制在跑"**：那些结论的依据
（调用点自增的计数器、函数内的日志）只证明**代码走到了 `glDrawArrays`**，
不证明它**改变了任何像素**。

##### 与其它读数一致

结合 §3.13 的三份读数（CPU 字节 7073 非零 alpha、FBO 读回同样 7073、
句柄一致），现在的图像是自洽的：

- 纹理**有**数据；
- 采样返回 0（否则会画出文字）；
- 于是 `o_color` 的 alpha 为 0，混合把整个片元丢弃；
- 帧缓冲**逐像素不变**，均值停在背景值。

**两个 EGL 上下文在同一条路径上一个成功一个失败**，所以下一步应当
**逐项枚举两者的 GL 状态差异**，而不是继续在应用里猜。
独立探针已经写好了，它正是做这个比对的参照物。

##### 诚实状态

**未完成。** 已确证：libass 渲染、层扁平化、纹理上传（CPU 与 FBO 双向验证）、
几何、uniform、程序、开关、**驱动本身**。**未确证**：应用上下文里
为什么采样返回 0。

##### 下一步

1. **用探针作为参照物逐项比对两个上下文**：纹理单元、`glPixelStorei` 全族、
   是否启用 `GL_TEXTURE_2D`、EGL 配置位（尤其 alpha 与 color buffer）、
   以及帧缓冲绑定。差异项即嫌疑；
2. 若比对无果，**在探针里加一张 1280×160 的图层**（尺寸与真实图层一致），
   逐级逼近——探针每加一样东西仍然工作，就说明该样不是原因。

第 2 条把"找不同"变成"逐项加入已知可用的环境"，比在应用里删减更可靠，
因为应用里删掉的东西可能连带影响别的状态。



§3.13 之后做了三组对称实验，把范围收窄到**纹理查找**这一件事上。

##### 同一函数、三种输入，只有字节不同

| 上传内容 | 尺寸 | 帧缓冲亮像素 |
|---|---|---|
| 2×2 纯白 | 2×2 | 全白 |
| 真实图层 | 1280×160 | 全白 |
| **本函数合成的图层**（中间白块 `320,40..960,120`，其余透明） | 1280×160 | 全白 |
| 不测试（普通路径） | — | `0` |

第三行是关键对照：那份数据**完全由这段代码生成**，其中 **75% 的像素 alpha = 0**。
如果查找真的在读纹理，至少大部分视口应当是黑的。

**它全白 ⇒ 查找返回的是一个常量，而不是纹理内容。**
这同时排除了"数据错"和"尺寸错"——两者都被这个对照否掉了。

##### 已逐项排除（全部有运行时证据）

| 环节 | 依据 |
|---|---|
| 层内容 | dump 出白色文字、18608 覆盖像素 |
| 层扁平化 | 11 项断言（重叠取 max、颜色解包） |
| 纹理上传 | FBO 读回 7073 非零 alpha、max alpha 255 |
| 纹理绑定 | `unit0 holds 2, subtitle texture 2` |
| sampler uniform | `sampler uniform 0` |
| 程序选择 | `textured -> 3`（四个 program id 互不相同） |
| geometry / `v_tex` | uv 变体 49200 亮像素，屏幕上是正确渐变 |
| 顶点属性 | VAO location 0 = vec2 |
| internal format | 换成 `GL_RGBA8` 无变化 |
| base / max level | 显式设为 0 无变化 |
| 混合 | raw 变体绕开混合仍为 0 |
| 深度 / 剔除 | 显式关闭 |
| GL 错误 | `glGetError=0x0` |

##### 下一个该查的（不是再换变体）

有一对读数**互相矛盾**，而那正是线索：

- `report_texture_contents`（FBO 挂纹理 + `glReadPixels`）说纹理里**有 7073 个非零 alpha**；
- 着色器采样说**处处不透明**。

两者不可能同时为真。下一轮应当**在同一帧内、同一纹理上并排做这两件事**：
先 FBO 读回内容，紧接着用着色器采样，把两个结果一起打印。
哪一个是错的，就直接指向"上传还是采样"。

另一条独立怀疑：**绘制时实际生效的纹理单元与参数**。
日志显示 `GL_TEXTURE0` 与绑定都正确，但那是**查询值**；
EGL 表面重建时 `create_gl` 可能被再次调用、生成新的纹理对象，
而旧句柄仍留在 `render.subtitle_texture` 里被打印。
下一轮应打印 `create_gl` 的**调用次数**与每次生成的纹理句柄。

##### 诚实状态

**未完成。** 这一项从"字幕画不出来"缩到了
"**`texture()` 对一个我自己构造的、75% 透明的纹理返回常量**"。
边界比以往任何一轮都窄，但仍未解决，**不写成通过**。

诊断工具留在代码里（`--ps subtitledraw N`，六个模式）——
它们是这一项最重要的产出：下一次不必从头再来。


§3.13 之后又修掉了**同一类 bug 的第三、第四次出现**，然后拿到了关键结论。

##### 先修开关（第三次）

模式 5（白色纹理测试）报出 `bright=55560`，看起来像成功。而日志里那一帧是
`subtitle draw: program 5 ... tex_loc -1`——**program 5 是 uv 着色器，`u_texture` 在它里面不存在**。

原因：ArkTS 传 `setSubtitleVariant(0, 4)`，而那个函数里
`g_subtitle_show_uv = (show_uv != 0)` 于是为真，选择顺序让 uv 优先。
**这是"开关的输入能表示多种含义"这个 bug 第三次出现**，
而每次形态都不同（先是程序未链接、再是派生值印错标签、这次是参数重载）。

修法不是再补注释，而是**取消这个形状**：换成一个 `SubtitleMode` 枚举整数，
ArkTS 直接透传。三个变体现在能自证：`subtitle mode: 5` → `textured -> 3`。

##### 关键结论

用**同一条函数、同一段代码**跑两次，只有上传的字节不同：

| 上传内容 | 帧缓冲亮像素 |
|---|---|
| 2×2 纯白 | `130080 of 130080` |
| **真实 1280×160 图层**（`source holds 819200 bytes`，尺寸已核对） | `130080 of 130080` |
| 不测试（普通路径） | `0` |

**两者都是全白。** 纯白那一格证明"代码路径可用"，真实图层那一格因此说明：

> **上传的字节被当作"处处不透明"来读**，而不是当作覆盖率。

层在 CPU 侧是"文字不透明、其余全透明"（dump 已验证：18608 个覆盖像素、其余 alpha=0）。
若采样处处返回 coverage=1.0，整块矩形就会以 `u_color` 的白色画出——正是观测到的全白。

**所以问题不在采样器**（纯白那格已证明），
而在 **`glTexImage2D` 对我这份数据、这个格式的解释**。

##### 顺带修掉一个测试自身的缺陷

"真实图层"那一格最初两轮都报全白：`subtitle_source` 在
`sync_subtitle_layer` 的 early return **之后**才赋值，所以在"层已上传"的帧上是**空的**。
`glTexImage2D` 拿到空指针会分配一张**未初始化**的纹理，而该驱动读回是白色——
那个本该证明"真实字节失败"的测试，实际测的是"未初始化纹理是白的"。

现在它会先核对尺寸并**在尺寸不符时拒绝运行**，并打印
`source holds 819200 bytes (expected 819200)`。
**一个悄悄退回另一种输入的测试，比不运行的测试更糟。**

##### 下一轮：唯一的候选原因

`glTexImage2D` 的 **internal format 与 format 组合**。当前是
`glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data)`。

要验证的是：**这个驱动是否把 alpha 通道当成 1**。两条路都很短：

1. 用 `GL_RGBA8` 作为 internal format（尺寸化格式，GLES3 支持），看采样是否开始反映真实 alpha；
2. 或读回**纹理本身**（§3.11 已有函数）与**同一份 CPU 数据**逐字节比对，
   直接指出是哪个通道、哪个像素开始不一致。
   **§3.11 那次读回报的是 `non-zero alpha 7073, max alpha 255`，
   这与"处处不透明"矛盾**，所以第 2 条尤其值得做：两份读数必有一份是错的。

##### 诚实状态

**未完成。** 但边界已具体到"`glTexImage2D` 如何解释这份 RGBA 数据"：
采样器、程序、几何、uniform、绑定、混合、深度、剔除、GL 错误全部有运行时证据排除。

在 §3.13 修好开关之后，把采样时刻的 **GL 状态逐项打印**，全部正确：

```
subtitle sampler: active unit 0x84c0 (=GL_TEXTURE0), bound here 2, unit0 holds 2,
                  subtitle texture 2, sampler uniform 0, glGetError=0x0
subtitle program selected: textured -> 3   (请求 solid=no uv=no luma=no raw=no)
frame 7: framebuffer: bright(>200)=0, max=27
```

同一帧里：**纹理 2 绑在单元 0、sampler 指向单元 0、纹理 2 里有数据**（FBO 读回 7073 个
非零 alpha、max alpha 255、max red 255）、**矩形画得出来**（uv 变体 49200 个亮像素，
屏幕上是正确的红→黄渐变）、**`glGetError=0x0`**。

而 `texture(u_texture, v_tex).a` 返回 0——**包括绕开混合的那个变体**
（raw 程序 7，把采样值直接当不透明颜色输出，读数同样是 0）。

**逐项排查表**（全部有运行时证据）：

| 环节 | 判定 | 依据 |
|---|---|---|
| libass 渲染 | ✅ | dump 出白色文字，18608 覆盖像素 |
| 层扁平化 | ✅ | 重叠取 max、颜色解包，11 项断言 |
| 纹理上传 | ✅ | FBO 读回 7073 非零 alpha、max 255 |
| 纹理绑定 | ✅ | `unit0 holds 2, subtitle texture 2` |
| sampler uniform | ✅ | `sampler uniform 0` |
| 顶点/矩形 | ✅ | uv 变体 49200 亮像素，渐变得正确 |
| uniform 位置 | ✅ | `rect_loc 1 color_loc 0 tex_loc 2` |
| 深度测试/剔除 | ✅ 已显式关闭 | — |
| 混合 | ✅ 已排除 | raw 变体绕开混合后仍为 0 |
| GL 错误 | ✅ | `glGetError=0x0` |
| **纹理查找的返回值** | ❌ **零** | 三个变体一致 |

##### 诚实结论

**这一项未完成。** 所有可观测的输入都正确，而查找返回零，
我**没有解释**它——本轮不再继续猜，因为剩下的选项需要新的手段而不是新的变体。

##### 下一轮具体该做的（不是再加变体）

1. **在同一帧、同一程序内，把纹理内容用一个已知常量纹理替换**
   （`glTexImage2D` 一张 2x2 纯白图到同一个纹理对象）。
   若那样能画出白块，说明问题在**上传的数据或格式**，而不在采样；
   这是把"纹理对象可用"和"纹理数据可读"分开的最短路径。
2. **检查 `glPixelStorei(GL_UNPACK_ALIGNMENT, 4)` 是否在别的路径被改回**
   （视频路径也设它），以及 **`glPixelStorei` 的族**（`ROW_LENGTH`/`SKIP_*`）
   是否被别处设成非 0——那会让上传**偏移**，纹理有数据但位置错，
   而 FBO 读回恰好也会看到"有数据"。
3. 若仍不成立，**换一个最小 GL 程序复现**：不在应用里，而是写一个只做
   "上传一张已知 RGBA、采样它、读回"的独立检查。把变量减到最少之后，
   要么复现出该驱动的行为，要么证明应用里还有别的东西在动状态。

##### 本轮的价值

- **开关修好了**：四个变体各自链接、各自打印句柄，读数从此可信
  （§3.13）；
- **排除了混合**：raw 变体绕开混合仍为零，把范围从"采样或混合"缩到"采样"；
- **移除了一个会改变被测状态的诊断**（§3.11 的 FBO 绑定）；
- 清理了绘制路径里临时的 `AGI_SUBTITLE_RED` 与 `probe_red` 死代码。

**未完成，不写成通过。** 但边界比本轮开始时清楚得多：
从"字幕画不出来"缩到了"`texture()` 在这个驱动上对这个纹理返回零"。



§3.7 的结论**被推翻两次**，两次都是查得太早或改动没生效。这里记重新查清之后的事实。
（§3.8 是更晚的一次更正，请以它为准。）

##### 一、"XComponent 没起来"是错的

那条结论来自**已经被轮转掉的旧日志**。抓全量日志之后，XComponent 一直正常：

```
waveform onLoad fired
waveform layout: 1084.2105399208385 x 120.00000150580158 vp
wave: surface 1084x120 (view 1084x120, buffer 228x2060)
waveform ready after 1 attempt(s), 1084x120
```

没跑的是**提交那一步**，原因与图形无关。

##### 二、真正的 bug：`DebugLaunch` 的请求被"消费"掉了

`DebugLaunch` 的 getter 在 `markApplied()` 之后一律返回 false，用来防止请求每次可见时重放。
而我的探针被拆成两半：

- **渲染与度量**在 `applyDebugLaunch` 里、**在 `markApplied()` 之前**，所以能跑；
- **提交到显示**在 `attachWaveSurface` 里、**在 `markApplied()` 之后**，于是
  `DebugLaunch.libassRequest` 永远是 false，那段代码**一次都没执行**。

**这个失败是完全静默的**："没有请求"和"请求已处理"是同一个值。
症状看起来像"XComponent 没起来"，于是我在图形上花了时间。

修法：在 `applyDebugLaunch` 里把它**复制到实例字段** `libassProbePending`——
只有实例字段能跨越 `markApplied()` 活到表面就绪。

##### 三、层本身已被证实完全正确

修好之后整条链路跑通，并且我把**层 dump 出来直接看**（关键的一步）：

```
libass: 4 images, rendered 640x480 for viewport 1084x120, covered 18608, box 83,235..558,436
libass: layer dumped to cache: true
subtitle layer uploaded: 640 x 480
libass: layer submitted to the display: true
```

dump 出的 640x480 覆盖率图**完美**：白色 "Hello from libass"、正确换行两行、水平居中、
位于画面下部，18608 个非零像素、峰值 255。

**所以 libass、扁平化、字体选择、位置布局全部正确。**

##### 四、仍未解决：层没有出现在屏幕上

`subtitle draw` 每次都打印，几何算得对：

```
subtitle draw: layer 640 x 480 into view 1084 x 120 -> scale 0.250000, drawn 0.147601 x 1.000000
```

按此几何文字应占视口约 **258 x 50 设备像素**，明显可见。但量过截图：
**整个条带区域 `bright(>200)=56`**，那 56 个像素是波形自己的竖线，没有文字。

**已排除的**：

| 假设 | 依据 |
|---|---|
| XComponent 没创建 | ❌ 日志显示 surface 1084x120 已创建 |
| 层是空的/黑的 | ❌ dump 出来是白色文字、18608 像素 |
| 几何算错 | ❌ `drawn 0.147601 x 1.000000` 与手算一致 |
| GL 报错 | ❌ 已加 `glGetError` 检查，**没有错误** |
| 被绘制顺序盖住 | ❌ 字幕在视频之后、波形之前 |

**下一轮该做的**（先取证再改）：

1. **用 `glReadPixels` 在 `draw_subtitle_layer` 之后读回帧缓冲**并统计亮度。
   这样"层里有文字"与"帧缓冲里有文字"之间就有了**可断言的差**，
   不再靠数截图亮像素——**截图有损，而且我给不出精确的条带坐标**；
2. 帧缓冲里也没有 → 问题在**上传或绘制**；把纹理换成已知纯色（绕过层）
   即可二分出是上传还是绘制；
3. 帧缓冲里有 → 是 EGL 交换或合成的问题。

**本轮最大的教训**（心得第 80 条）：我把"改完再跑"和"改动真的生效了"当成了同一件事。
有两次我改了代码、跑了验证、看到 `ALL DEVICE CHECKS PASSED`，
但**设备上跑的仍是旧产物**。`check-port` 的 43→44 是正面例子（数字变了 = 新文件被纳入），
而这里我**没有任何等价信号**确认新代码进了 HAP。

**未就绪的部分（§3.7 的结论保留但已过时）**：ArkTS 侧的应用内驱动**没有跑通**。

已经做完并验证的：

| 环节 | 状态 |
|---|---|
| libass 渲染一行 ASS 成像素 | ✅ 设备端断言（§3.6） |
| 图像链扁平化成单层（重叠取 max） | ✅ 设备端断言（本节） |
| 显示侧 `ASS_Image` 布局与库一致 | ✅ 设备端断言（本节） |
| GL 字幕层（着色器、绘制顺序、上传优化） | ✅ 两个 ABI 一致 |
| `renderSubtitleLine` / `waveSetSubtitleLayer` 导出到 NAPI | ✅ HAP 构建通过、模块加载确认 |
| **应用进程内渲染并度量字幕行** | ✅ **`SUBTITLE LINE PROBE PASSED`** |
| 应用界面里显示这一层 | ❌ **未跑通**（XComponent 表面未起来） |

**应用进程内的验证结果**（`--ps libass 1`，设备端 hilog）：

```
libass: images=2 layer=640x480 family=HarmonyOS Sans
libass: "Hello" covered=1134 box=92x33 at 275,418
libass: longer line covered=4956
libass: empty covered=0, out-of-range covered=0
libass: SUBTITLE LINE PROBE PASSED
```

这几行是**关于像素内容的断言**，不是"调用成功"：覆盖率、包围盒、位置、
长行覆盖更多、空行为零、超时区间为零。
它证明的是**应用进程内经过 NAPI 绑定的那条路**——
CLI 的 53 项检查走的是另一条路（静态链接、直接调用），从没验证过这条。

**这一项上一轮被我判错了。** 我当时认为"应用内驱动"必须等 XComponent 表面，
于是把它整个挂起。而 `renderSubtitleLine` 是我自己设计的**纯计算**——
它的签名里根本没有窗口。把探针拆成"渲染与度量"和"提交到显示"两半之后，
前一半在一个 XComponent 起不来的环境里也能跑。

**教训**：一个功能被我自己的分层设计成了"不需要某样东西"，而我却按
"通常需要"去判断它的可验证性。**分层的目的就是让下层能独立被验证**，
判断该不该验证时应该看**实际的依赖**，而不是看它最终服务于什么。

**一处收尾时发现的回归**：`check-port` 从 `failed=0` 变成 `failed=1`——
新文件 `agi_subtitle_render.cpp` 需要 libass 的头路径，而那个检查会**逐个**语法检查
native 下的源文件。修法是把三个头路径加进检查而不是豁免该文件，
修完 `ok=44`（原 43）——**通过数变化正好证明新文件确实被覆盖，而不是被跳过**。
详见心得第 79 条。

**唯一未就绪的**：把这一层画到界面上。
应用启动正常，但日志里**没有任何波形/XComponent/surface 记录**，
说明这个环境里 XComponent 表面根本没起来，`attachWaveSurface` 从未被调用。
这同时是波形、视频、字幕三者共同的显示前提，也是 §2.29 那个"帧没画出来"的同一根源。
探针已接在正确位置（表面就绪之后、首帧之后），表面一起来就能验证。

#### §3.6 libass：三段互相掩盖的错误，以及端到端渲染的通过

**最终结果——设备端，断言像素**：

```
'Hello' covers 1134 pixels, box 92x33 at 275,418
[ ok ] 'Hello' renders to visible pixels
[ ok ] the rendered width is plausible for five characters at size 48
[ ok ] the line sits in the lower half, as the style asks
the longer line covers 4956 pixels, box 470x42
[ ok ] a longer line covers more pixels than a shorter one
[ ok ] a different string renders to a different image
[ ok ] an empty line renders no pixels
[ ok ] a time outside the line's range renders no pixels
libass checks: 0 failed
CORE CHECK PASSED: 53 checks, 0 failures
```

**最后三项是排除假阳性的对照**：一个"每次都返回同一张非空位图"的桩实现能满足
"渲染出像素""尺寸合理""位置对"，而会在这三项上失败。

##### 三个错误，每一个都掩盖了下一个

这一项花的时间远超预期，原因是有**三层互相掩盖的错误**，
每修好一层才露出下一层，而**每层的症状都指向错误的地方**。

**第一层：setup 顺序（段错误）**

`ass_create_font_provider` 是**一行**：

```c
return ass_font_provider_new(priv->fontselect, funcs, data);
```

而 `priv->fontselect` **在 `ass_set_fonts` 之前是 NULL**——那个调用才是创建它的地方
（`ass_render_api.c:165`）。我先创建 provider，于是对 NULL 解引用。`si_addr == 0` 就是它。

**症状的误导性**：崩溃发生在 `ass_font_provider_add_font` **调用之前**，
所以 `get_data` 从未被调用——而我把"回调从未被调用"当成了关于字体读取代码的证据，
实际上它只说明**根本还没走到那里**。

**第二层：provider 根本没有注册机制（静默失败）**

修好顺序后不崩了，字体也"被接受"了，但渲染出 0 像素：

```
[ass] fontselect: failed to find any fallback with glyph 0x0 for font: (HarmonyOS Sans Condensed, 400, 0)
```

原因在 `ass_font_provider_new` 的**全部实现**里：

```c
provider->parent = selector;
provider->funcs  = *funcs;
provider->priv   = data;
return provider;
```

**它从来不给任何列表追加东西。** selector 只查两个 provider
（`priv->default_provider`、`priv->embedded_provider`），而 `ass_font_provider_new`
一个都不赋值。**libass 0.17.5 没有公开 API 能装上调用方的 provider**——
所以字体加成功了、却永远不会被查询，`check_glyph` 一次都没被调用。

**症状的误导性**：`ass_font_provider_add_font` 返回 `true`，
"被接受"这个断言**通过了**。一个通过的断言掩盖了功能完全没接上。

**第三层：颜色解包（我自己的合成代码错）**

改用 `ass_set_fonts(renderer, path, family, ...)`（它把路径和 family 存进
`priv->path_default`/`priv->family_default`，这才是无系统字体库时的正路）之后，
字体选中了：

```
[ass] fontselect: Using default font: (HarmonyOS Sans Condensed, 400, 0) -> /system/fonts/HarmonyOS_Sans.ttf
```

**仍然是 0 像素。** 而这次图像链表明明是好的：

```
[frame] image 0: 473x58 at 87,418 colour 0xFFFFFF00 bitmap yes
```

尺寸对、位置对（`y=418` 正是底部对齐：480−58−4）。问题是**我取错了 alpha**：
写 `image->color & 0xFF` 得到 `0x00`，乘出全 0。

**libass 的 `color` 是最高字节放 alpha、低三字节放反色**——
因为 ASS 的 alpha 是反的（`00` = 不透明），libass 在解包时把它翻了过来。
所以 `&H00FFFFFF` 到这里是 `0xFFFFFF00`：**正确解包要取最高字节**（`>> 24`）。

我在这里错了**两次**：先按"低字节是 alpha"，再按"低字节是反 alpha"，
而两次都在**改一个正确的东西**——真正要看的是那四个字节的顺序。

##### 这一项最终是怎么破的

**读函数体，不读头文件。** 前几轮我全在调用侧改（结构体布局、入口函数、
NULL 元数据、字体选择、函数指针类型），**全部基于头文件**。
真正把范围缩小的两次，都是第一次去读实现：

- 读 `ass_font_provider_add_font` → 看到 `if (!path)` 的两条分支，
  解释了"回调从未被调用"；
- 读 `ass_font_provider_new` → 看到它**只有三行赋值**，解释了"字体加了却选不到"。

**让崩溃自己报告地址。** 装 `sigaction` 打印 `si_addr` 和加载基址，
`FAULT_ADDR 0` 一句话就说明了"空指针解引用"——而在那之前我手里只有"Signal 11"。

##### 一处工具教训

这个段错误**终止了整个 CLI**，后面的检查全部跑不到。
所以那一段时间里我把它改成默认跳过、`--libass` 显式启用；
**现在它修好了，已经改回默认运行**。
（心得第 70 条记的就是这件事。）

#### §3.5 一个正确的表，被三个不同的错误读错了

FriBidi 接上之后，**8 项检查失败，最后收敛到 0**。失败的原因分布在三个完全不同的层次，
而这个分布本身就是这一节要记的东西——**它们全都表现为"表错了"，而表从来没错过**。

##### 第一层：生成器的索引方案（真的错了）

`FRIBIDI_GET_BIDI_TYPE` 返回的必须是 `linear_enum_to_char_type[]` 的索引。
我原来读头文件时**收集了全部 29 个 `_FRIBIDI_ADD_TYPE`**，但编译期枚举只有 **23** 个：

```
_FRIBIDI_NUM_TYPES = 23
```

多出的 6 个来自被 `#if` 排除的块（`SENTINEL` 需要 `_FRIBIDI_SENTINEL_TYPE`，
段落类型块需要 `_FRIBIDI_PAR_TYPES`/`_FRIBIDI_ALL_TYPES`，而 `fribidi-bidi-types.c` 两个都没定义），
以及 `_FRIBIDI_ADD_ALIAS` 那几行（`L, LTR` 形式，**名字在前**，
被我的宽松正则当成了类型项）。

后果是**三个索引被覆盖**：`L`→24、`R`→25、`ON`→26，全部越过 23 元素的数组。
于是 `U+0041`、`U+05D0`、`U+0028` 读出数组外的内存，
而 `0x09090909` 正是"四个重复字节、等于任何 `FRIBIDI_TYPE_*`"的样子。

**实测：1,109,939 个码点越界。** 而 AL / NSM / AN / WS / BS 侥幸正确——
因为它们的索引没被覆盖。**这正是"部分正确"最危险的地方**：
如果全部错，一眼就知道；错三个，看起来像是"某些字符有问题"。

##### 第二层：joining-type 存了索引，而 API 要枚举值（真的错了）

`fribidi_get_joining_type` 是直接返回宏值，中间**没有映射数组**：

```c
return FRIBIDI_GET_JOINING_TYPE (ch);
```

所以表里必须放 `FRIBIDI_JOINING_TYPE_R` 这类**枚举值**，而不是索引。
我放的是索引，`T` 的索引是 4 而枚举值是 **12**——
前几个类恰好索引与值相同，所以只有 `T` 露了馅。

值的读取也不能偷懒：头文件里这几个是**多行表达式**：

```c
#define FRIBIDI_JOINING_TYPE_T_VAL      \
  ( FRIBIDI_MASK_TRANSPARENT | FRIBIDI_MASK_JOINS | FRIBIDI_MASK_IGNORED )
```

单行正则只能匹配到什么就是什么的 `U` 和 `G`，其余全部"缺失"——
而我第一次的报错正是 `no FRIBIDI_JOINING_TYPE_U value`，因为真正的名字带 `_VAL` 后缀。

##### 第三层：我的检查错了三处（表全对）

这一层最重要，因为**三次我都先怀疑表**：

| 检查 | 我的写法 | 实际 |
|---|---|---|
| 括号配对 | 比较 `fribidi_get_bracket('(') == fribidi_get_bracket(')')` | 库在开启括号上 OR 了 `FRIBIDI_BRACKET_OPEN_MASK`（`0x80000000`），**原始值本来就不相等**；要比的是 `& FRIBIDI_BRACKET_ID_MASK` |
| 重排 | 把空的 `types[]`/`brackets[]` 传给 `fribidi_get_par_embedding_levels_ex` | 这两个是**输入**，必须先调 `fribidi_get_bidi_types`；传空数组等于告诉算法"这串全是未知字符"，它回答基线 LTR、各级为 0 |
| 视觉顺序 | 传空的 `visual[]` 给 `fribidi_reorder_line` | 它也是**输入**——头文件写的是 "visual string **to reorder**"，函数只重排它 |

三处的共同点：**API 的参数是输入还是输出，我没有查就按直觉用了**。
而它们全部表现为"结果不对"，与"表不对"无法区分。

##### 这一节的结论

**"表错了"是最容易被怀疑、也最应该被验证的假设**，因为它最容易修。
但这三次里，**表一次都没错**——

- 第一次是真的表错（索引方案）；
- 第二次是真的表错（值的类型），但**报错信息指向了缺失的头文件宏**，把我引向了别处；
- 第三次、第四次、第五次（括号、重排输入、重排输出）**全是检查自己的问题**。

修的顺序也说明问题：我是在**把表直接打印出来核对之后**，
才确认第三次以后不是表的问题。**在那之前，我一直在改一个正确的东西。**

**可复用的做法**：当一个"值不对"的症状出现时，
**先把值本身打印出来**——不是打印下游的结果，而是打印那个被怀疑的中间产物。
这次是把 `bidi-type.tab.i` 读出来看 `values[65]`，
以及把 `joining-type.tab.i` 读出来看 `values[0x064E]`。
两次都在几秒内把"表"从嫌疑名单里划掉了，而在此之前我已经在它身上花了几轮。

#### §3.4 两个"常量说谎"的问题，以及一个改错地方的教训

FriBidi 接上去之后，设备端报出的版本行是：

```
library 1.0.17, Unicode unknown
```

两个问题都出在**常量与实际不符**，而且都不是编译错误。

##### 1. Unicode 版本号是编的

`lib/fribidi-unicode-version.h` 我写成了 **15.0.0**——**因为头文件需要它，我就填了一个看着合理的数**。
实际数据是 `gen.tab/unidata/ReadMe.txt` 里明写的：

```
This directory contains final data files for version 18.0.0 of the
Unicode Character Database.
```

**这是"填一个看起来合理的值"的典型代价**：能编译、能跑、没人会怀疑，
而所有查表都是从 18.0.0 的数据生成的，版本号却说 15.0.0。
探针会把它打印出来，所以它表现为一种"行为差异"，而不是一个过期常量。

**教训**：写一个自己不知道的常量时，**先去读它的来源**。
这个数据的来源就在同一个仓库里，读一行文件就能确定，而我没读。

##### 2. `unknown` 的真正原因：定义在 `config.h` 里的一句旧规避

更早的时候 `fribidi-unicode-version.h` 还不存在，我在 `config.h` 里加了
`DONT_HAVE_FRIBIDI_UNICODE_VERSION_H` 来让库直接报 "unknown" 而不是缺头文件。
后来头文件生成了，**这句规避没人删**，于是版本仍然显示 unknown。

**而且我第一次修错了地方。** 我直接改了 `lib/config.h`，重编之后仍然是 `unknown`。
因为 **`CMakeLists.ohos.txt` 在每次 configure 时都会重写这个文件**：

```cmake
file(WRITE "${FRIBIDI_SOURCE_DIR}/lib/config.h" "...")
```

**改生成物而不改模板，等于没改**——而且更糟：它看起来像改过了
（手工编辑确实生效过一次，只是下一次配置就被覆盖）。

`config.h` 现在只剩 `HAVE_STRINGIZE`，那句规避从**模板**里删掉了，
并且模板里留了注释说明为什么不能再加回来。

##### 核对

```
-- fribidi --
library 1.0.17, Unicode 18.0.0
```

#### §3.3 FriBidi：上游的生成表，在一台没有宿主编译器的机器上怎么出来

FriBidi 的发布包里**不含它的查找表**。上游在构建时用 `gen.tab/` 下的小 C 程序生成它们，
而那些程序是**宿主程序**——需要宿主编译器。

**这台机器没有宿主编译器。** SDK 里的 clang 只能产 OHOS 目标码：

```
$ clang.exe hosttest.c        # 一个只有 #include <stdio.h> 的程序
fatal error: 'stdio.h' file not found
```

因为没有宿主 sysroot。这条限制和最初"没有宿主 C++ 编译器"的发现是同一个，
但它在这里第一次**真正挡住了路**——之前所有第三方库都能纯交叉编译，FriBidi 不能。

##### 做法：用 Python 生成等价的表

上游的生成器产出的是 `FRIBIDI_GET_*` 宏。**打包压缩是尺寸优化，不是语义**——
一张朴素的静态数组回答同样的问题、给出同样的值。所以数据源（全在源码树里）加上
Python，就能得到正确而非"看起来合理"的表。

`scripts/gen-fribidi-bidi-table.py` 生成 `bidi-type.tab.i`：

- 类顺序**从 `fribidi-bidi-types-list.h` 读**，不硬编码——
  换个 FriBidi 版本时顺序若变，表会跟着变，而不是悄悄错位；
- 每 16 个值一行，便于 diff。

##### 途中三个真实的坑，都记下来

| 坑 | 现象 | 原因 |
|---|---|---|
| 读错字段 | `unknown bidi class 'Lo'` | UnicodeData.txt 的 **field[2] 是 General Category**，bidi 类是 **field[4]** |
| 取错参数 | `KeyError: 'L'` | `_FRIBIDI_ADD_TYPE(NAME, 'sym')` 里数据文件用的是**符号** `L`，我抓的是**名字** `LTR` |
| 映射缺一半 | `unknown bidi class 'BN'` | 数据文件用**名字** `BN`，一个字符的符号 `b` 是另一套；**两者都得进映射** |

三个都**响亮地失败**了，这是好的方向——一个"全是默认值"的表会看起来完全正常，
而它会让阿拉伯文按从左到右排，正好破坏这个库存在的理由。

##### 核对结果（不是"能编过"）

拿已知 bidi 类的字符对照表值：

| 码点 | Unicode 类 | 表中 | |
|---|---|---|---|
| U+0041 `A` | L | LTR | ✓ |
| U+05D0 `א` | R | RTL | ✓ |
| U+0627 `ا` | AL | AL | ✓ |
| U+0660 `٠` | AN | AN | ✓ |
| U+0300 | NSM | NSM | ✓ |
| U+000A `LF` | B | BS | ✓ 同类异名 |

**U+0660 = AN 是关键的正面证据**：该字符落在 UnicodeData 的区间记录里，
所以它通过说明 `First`/`Last` 区段的解析没有丢东西——
而朴素解析器最容易在那里丢掉整个区段。

##### 还有 4 张表

`joining-type` / `mirroring` / `brackets` / `brackets-type`，
数据源同样都在（`ArabicShaping.txt` / `BidiMirroring.txt` / `BidiBrackets.txt` / `UnicodeData.txt`），
生成工作已按同一模式分派出去。`arabic-shaping.tab.i` 由本文件同一次工作产出。

#### §3.2 字体发现：我上一轮的结论是错的，探针把它推翻了


§3.1 里我写过：`/system/fonts/` 对应用不可读，所以字体必须打包或按数据传递。
**那是错的**，而这个错误值得完整记下来，因为它的形态很典型。

##### 错在哪

我当时的证据是：

```
$ hdc file recv /system/fonts/HarmonyOS_Sans.ttf
[Fail]Error opening file: permission denied
```

**我把"hdc 读不到"当成了"应用读不到"。** 这两件事没有关系——
`hdc` 是主机侧的工具，它有自己的限制。而我没有在**应用身份下**验证过。

一个跑在应用里的探针给出了完全相反的结果：

```
system font directory: /system/fonts/HarmonyOS_Sans.ttf -> opened, first bytes 00 01 00 00
[ ok ] the file at /system/fonts/HarmonyOS_Sans.ttf is a real font
```

##### 更正后的结论

```
[ ok ] the application can open the system font directory
font files in /system/fonts: 197 listed, 194 open as fonts
CONCLUSION: enumerating the font directory works.  A name-to-file map can be built from the
            font files themselves, so a path-based font provider is viable and no bundled font
            is required.
```

**应用能打开系统字体目录，197 个文件里 194 个能读出真实字体头。**
所以字体接入方式是**路 1（文件路径）**，不需要打包字体、也不需要数据回调。
这比 §3.1 预估的方案简单得多。

##### 途中确认的两条平台事实

| 事实 | 证据 |
|---|---|
| `native_drawing` 能枚举系统字体**名** | `system fonts listed: 142` |
| 但"名字 → 完整描述符"这条路**在本设备上是死的** | `descriptor calls: 142, produced a descriptor: 0`（符号存在，对全部 142 个名字都返回 null） |

第二条意味着**不能用 API 做名字到文件的映射**，但第一条加上目录扫描就足够了：
读每个字体自己的 `name` 表建映射，而**不靠文件名猜**——
因为文件名会骗人（`HMSymbolVF.ttf` 是可变符号字体，`HMOSColorEmojiCompat.ttf` 是彩色 emoji）。

##### 还有一处我自己的缺陷，也值得记

探针第一版用的是"一次 `dlopen` 全部符号，缺一个就整体失败"。设备上
`OH_Drawing_GetFontFullDescriptorByFullName` 缺失（SDK 头文件是 API 24，设备更旧），
于是**整个 API 都被报成不可用**，把"枚举可用、路径属性可用"这两个已经成立的事实一起盖住了。

改成**逐符号解析、逐个报告**之后，真实情况立刻显出来。
**"整体失败"这种报告方式会掩盖部分成功的部分**，而部分成功往往正是需要的信息。

#### §3.1 字幕渲染预览（P3）：依赖链，以及一条比预期更重的平台事实

**上游怎么做**：Aegisub 不自己渲染字幕，它把渲染**外包给 libass**
（`src/subtitles_provider_libass.cpp` 是适配层，`src/video_out_gl.cpp` 负责输出）。
唯一备选 `subtitles_provider_csri.cpp` 只有 Windows。**所以鸿蒙上只有 libass 这一条路。**

libass 在 Linux 上依赖一条 5 库链，而**上游只有指向 git 的 Meson wrap，源码要自取**：

| 库 | 版本 | 状态 |
|---|---|---|
| FreeType | 2.14.3 | ✅ 已交叉编译 + 设备端 18 项验证 |
| HarfBuzz | 14.5.1 | ❌ |
| FriBidi | 1.0.17 | ❌ |
| libass | 0.17.5 | ❌ |
| 字体发现（替 fontconfig） | — | 🟡 已勘明 |

##### FreeType：先证死最底下那一层

顺序是刻意的。交叉编译五个 C 库是工作量，但**能让这一切白做的事只有一件**：
FreeType 在这平台上栅格化不出像素。所以先把它证死——过了，上面就只是工作量。

编译配置里**关掉了全部可选依赖**（HarfBuzz / Brotli / bzip2 / PNG / zlib），
其中 HarfBuzz 关掉的理由值得写下来：**libass 自己做整形**并把单个字形索引交给 FreeType，
所以 FreeType 内建的 auto-shaping 会是一个**从未被使用的第二套机制**。
留着一个不用的机制，日后调试时没人知道该怀疑哪一个。

##### 检查刻意包含两个"反假"断言

"栅格化成功"这个断言本身很弱。所以除了它，还断言：

- **"有部分覆盖的像素"**——排除"返回一个实心方块"的假实现；
- **"'A' 和 'B' 不是同一张位图"**——排除"对所有字形返回同一个缓存缓冲"的假实现。

这两类假实现能通过"有面积""覆盖了像素"，却过不了这两条。
**只写前一类断言，等于给一个假的实现发了通行证。**

##### 字体发现：`/system/fonts/` 对应用不可读

这是本轮最重要的一条，而且它比"要写一个发现层"更重：

```
$ hdc file recv /system/fonts/HarmonyOS_Sans.ttf
[Fail]Error opening file: permission denied

$ hdc shell "ls -la /system/fonts/HarmonyOS_Sans.ttf"
-rw-r--r-- 1 root root 342076  /system/fonts/HarmonyOS_Sans.ttf

$ hdc shell "cat /system/fonts/HarmonyOS_Sans.ttf | head -c 4 | od -A n -t x1"
 00 01 00 00        ← TrueType 魔数
```

**系统字体存在、内容正确，但只有 `shell` 用户读得到。**
这与之前发现的"`/dev/null` 在应用沙箱里打不开"是同一类限制：**路径存在 ≠ 应用可访问。**

我是用 `shell` 的 `cp` 把字体复制出来，才完成 FreeType 验证的。

**为什么这条对 libass 接入方式是决定性的**：libass 的 API 是"按字体名取字体文件"，
而鸿蒙恰好不让应用读那个目录。可选的路只剩三条，**都还没验证**：

1. **随应用打包字体**——可控、度量与桌面一致，代价是包体与授权；
2. **用 `native_drawing` 的字体 API 枚举系统字体**（`drawing_font_mgr.h` 等），
   再通过 libass 的自定义字体提供回调交出**数据**而不是路径。
   这可能是唯一能真正用上系统字体的路；
3. 让用户自己选字体文件。

**这三条是 P3-2 的第一件事**，不是最后一件——因为选错了接入方式，
后面写好的渲染管线可能要重接。

#### §2.30 频谱：为什么这一项的验证方式和其他项都不同

P2 的每一项都是"在模拟器上看一眼"就能大致判断的：波形画出来了没有、手势灵不灵、
画面出没出、时间码对不对。**频谱是唯一一项不能这样验证的。**

**一个细微错误的 FFT 仍然会画出像频谱的东西**：峰值在看似合理的位置、整体形状正常、
没有明显破损。所以：

- **画面不能作为证据。** 一张看起来对的频谱，既可能是对的，也可能差了一个 twiddle 因子；
- **"能跑通"也不是证据。** 它证明不了数值正确，只证明了没有崩溃。

于是这一项的证据换成了**已知输入、已知答案**：

```
derivation size 8 -> 256 bins
[ ok ] a sine on a known bin peaks on that bin and dominates the rest
largest magnitude for a full-scale sine: 1.863323
expected from upstream's formula:       1.863323
```

正弦放在**正好落在某个 bin 上**的频率——只有这种频率的频谱是单个非零 bin，
所以期望答案是一个**数字**而不是一个**形状**。位反转错了、twiddle 因子错了、
补偿漏了，都仍然会产生一个峰值，但**不在正确的位置**，而那是可检查的。

**期望值是从上游公式算出来的，不是猜的区间。** 这直接推翻了本项检查的上一版：
它按上游注释断言"结果应在 0..1"，而**那是错的**——
注释 `log10(x*9+1)` 描述的是**输入** x 的范围，那个 `9` 是经验增益，
所以满量程正弦合理地达到 1.863。一个被悄悄改动的缩放会**通过那个错误断言**，
却会在这个算出来的期望值上失败。

**同时记下未就绪的部分，而且不写成失败也不写成通过：**

```
spectrum over real audio: NOT WORKING -- the window contains uninitialised data
(probe saw -2.26e38 and a non-finite value), and GetChannels() reports 1 for a
stereo fixture.
```

探针（临时加、已移除）给出两个事实：窗口里是**未初始化的内存**而不是音频，
以及 `GetChannels()` 在立体声 WAV 上报告 **1** 个声道。原因未定。

**为什么不把它写成断言失败**：一个原因不明的失败会让整个套件的 "0 failures"
对**其余每一项检查**都失去意义——读者无法分辨"这一项坏了"和"整个套件坏了"。
**而写成一个跳过的通过更糟**：它会声称真实音频路径已验证。
所以它被写成一条明确的 `NOT WORKING` 说明，带上了观测到的两个数字。

#### §2.29 一次目测得出的"缺陷"，一行日志就推翻了

帧呈现成功之后，我看着模拟器截图，判断**画面被横向拉伸了**——
并把这个结论写进了两份文档，语气是"这是真实缺陷，不是显示误差"。

**它是错的。** 我是在一个 3120×2080 截图里的 1084×120 区域上目测的，
而且那个区域**低对比度、尺寸小、还被每秒的网格线横穿**。
我的估算是 520×64（宽高比 8.1），而真相是 414×238（1.74）。

推翻它只需要一行日志：

```
video rect: view 1084 x 120 frame 320 x 176 -> draw 218 x 120 at 433,0
           aspect 1.818182 vs 9.033333
```

218×120 正是 `frame_aspect(1.818) < view_aspect(9.03)` 时正确的 letterbox 结果，
画面高铺满条带高、左右留黑。换算到截图的比例也吻合。
**宽高比从头到尾都是对的。**

**这里有两层教训，第二层更重要：**

1. **不要在有覆盖物、低对比度、小尺寸的区域里目测像素。**
   网格线横穿画面，我把线的跨度当成了画面的跨度。

2. **我把一个目测结果用"真实缺陷"的语气写进了文档。**
   这比目测错了更糟——文档是下一个人的起点，
   一句"这是真实缺陷"会让他**跳过验证直接去修一个不存在的问题**。
   这和心得第 49 条（"排除一个可能"不等于"找到原因"）是同一类错误：
   **把证据强度不足的结论，用确定性语气表达出来**。

   正确的做法在这次很清楚：**先要数字，再决定它是不是缺陷**。
   渲染器本来就该有这行日志——因为"画面看起来不对"时，
   只有数字能区分是**矩形算错了**还是**矩形画错了**，而图片本身分不出来。

#### §2.28 共享一个 source 会让第二个 demuxer 读不到样本

这一节记的是一次**我自己引入又修掉的回归**，因为它的成因很值得记住。

为了让 provider 不再依赖调用方的 fd，我让它**持有一个 source 并共享给所有 decode pass**
（每帧解码不再重新打开容器，看起来是明显的节省）。结果 `VideoProvider` 立刻
从 **64 项全过**退化为取帧失败：

```
first wait: input=4 output=0 failed=no
callback onNewOutputBuffer index=0
ended: produced=0 fed=0 eos=yes
```

**根因**：在一个**已经被用过**的 source 上再建一个 demuxer 时，
`OH_AVDemuxer_ReadSampleBuffer` **从第一次调用起就返回 0 字节且不报错**。
返回码是 `AV_ERR_UNKNOWN`——而它是**正常流结束时也会返回的值**，
所以两边看起来完全一样，解码器随即见到"流结束"。

**改回「每个 pass 打开自己的 source」立即恢复 64 项全过。**

**这里真正值得记的是：两件事本来不需要一起做。**

- 要解决的问题是**"调用方的 fd 会先关掉"** → 解法是 provider `dup()` 一份自己的描述符；
- 我顺手做的额外优化是**"不要每帧重开容器"** → 解法是共享 source。

第二件事**不是第一件的前提**，甚至有自己的代价（正确性）。
把它们捆在一起做，代价是排查了一轮的回归，而如果单独做第一件，
它是一次干净的成功。

**附带排除掉的假设**（都试过，都无效）：

| 假设 | 结论 |
|---|---|
| 回调没触发 | ❌ 回调正常（输入与输出回调都来了） |
| 输入缓冲取不到 | ❌ 已改用回调直接给的 buffer 指针 |
| 输出模式是 surface | ❌ 已显式配 `OH_MD_KEY_PIXEL_FORMAT` 选缓冲区模式 |
| 回调式数据源不工作 | ❌ 换回 FD 形式后**症状完全相同**，所以不是数据源的问题 |
| 未 seek 到 0 导致无读取位置 | ❌ `SeekToTime(0) -> 0` 成功，样本仍为 0 字节 |
| `read != OK` 被误判为 EOS | ❌ 已修，`attr.size` 本身就是 0 |

#### §2.27 一次浅拷贝造成的双重释放，崩溃栈里没有任何线索

`decode_range` 里有一行看起来无害的快照：

```cpp
agi_video layout = provider;      // 取当前布局
read_output_layout(pass->decoder, layout);
```

而 `agi_video` **拥有**一个 `OH_AVSource*` 和一个文件描述符。
这一行是**浅拷贝**：两个副本都持有同一个 source，
于是两个析构函数都去 `OH_AVSource_Destroy` 同一个指针。

设备上表现为：

```
Reason: Signal:SIGSEGV(SI_KERNEL)@000000000000000000
#02 OH_AVSource_Destroy
#03 agi_video::~agi_video
#04 agi_video_close
```

**难的地方不在修，在于读**：栈里到 `OH_AVSource_Destroy` 就断了，
下面是 musl 的内存管理，**没有任何一帧指向那行拷贝**。
它是通过"给 `agi_video` 加一个 `unique_ptr` 成员"才暴露出来的——
编译器立刻报 `call to implicitly-deleted copy constructor of 'agi_video'`，
**把真正的那一行直接指了出来**。

修法：抽出 `VideoLayout`，只放解码需要的布局字段（宽高、coded 尺寸、stride、
slice 高度、色度布局）。它不拥有任何东西，所以拷贝是安全的——
而且**"这个结构不拥有资源"这件事现在写在类型里**，
下一个加字段的人不会再把一个句柄放进去。

#### §2.26 帧呈现：一处生命周期错误，fd 在 provider 用它之前就关了

帧呈现的**渲染路径全部完成**：RGBA 着色器（替掉了原来的 OES 形式）、纹理上传
（含 RGB24 → RGBA 的补齐，避开 `GL_UNPACK_ALIGNMENT` 那个坑）、
保持宽高比的 letterbox 几何、以及 UI 接线与"显示/隐藏画面"开关。

设备端也确实走到了上传那一步，然后给出：

```
video frame failed: videoFrameRgb: agi_video_frame_rgb:
    the source could not be opened for the decode pass
```

**原因**：`VideoProvider` 的每帧解码都调用
`OH_AVSource_CreateWithFD(fd, offset, size)` **重新打开**媒体源，
而 ArkTS 在 `openVideo()` 返回后**立刻** `closeRawFd()` —— 到真正解码时 fd 已经关了。

**这不是"忘记关"，而是接口设计的一个真实张力**：`getRawFd` 的 fd 是 ArkTS 借来的资源，
而 provider 需要它比一次调用活得更久。两种正当做法：

1. **provider 持有自己的源**（`OH_AVSource_CreateWithDataSource` + 读/定位回调），
   调用方的 fd 什么时候关都不影响它；
2. provider 内部 `dup()` 一份 fd，代调用方管理生命周期。

**第 1 种更好，而且理由不只是"更干净"**：`getRawFd` 给出的 `offset` 是
**HAP 归档内**的位置，所以单独一个 fd 并不足够——偏移量必须一起保留。
回调式数据源把"从哪里读"收进 provider 自己手里，同时解决了这两个问题。

**同一轮里另外两个已修的真问题**（都值得记，因为都属于"静默失效"）：

- **`waveView` 只在加载音频时创建**，于是"只开视频不开音频"时帧被静默丢弃
  （`showVideoFrameOnWaveform` 里 `waveView === null` 直接返回）。
  现在视图在**启动时**创建——它要显示的不只是音频，所以不该依赖音频。
- **surface 就绪之前提交的帧被丢掉且不重试**：视频比 XComponent 早在设备上打开，
  第一帧提交时 `waveReady` 还是 false，之后没人再提交一次。
  现在 surface 就绪后会**补提交一次**。

两条的共同点：**都在 `if (!ready) return;` 里安静地消失了**。
这类"提前返回"在启动竞态里很容易吞掉唯一一次调用机会，
所以凡是"调用方只会在状态变化时提交一次"的东西，都值得在就绪回调里补一次。

#### §2.25 视频位置：一个模型里区分不开的状态，要在接口上说清楚

`VideoController` 与视频位置的实现比较直接，但有一处平台事实值得记下来。

**`Video Position` 和 `Audio File` 一样，被解析器路由出 `[Script Info]`**
（§2.19 已记录同一类键）。所以读的位置是
`AssFile::Properties::video_position`，而不是扫描 info 列表。

**但与 `Audio File` 不同的是它的类型**：`Audio File` 是 `std::string`，
所以"没有该属性"表现为**空字符串**；而 `video_position` 是 **`int`，默认值 0**。

于是模型里**区分不开**这两件事：

- 脚本没有记录过视频位置
- 脚本记录的位置就是第 0 帧

这是一个**真实的信息缺失**，不是我的实现问题。处理方式是：
把 API 文档写成"`-1` 表示属性缺失或不可读"是**不准确的**——
`Properties.video_position` 永远不会返回 -1，因为它默认是 0。

所以实现里写的是**原样报告**，并在注释里说明这个局限：

> Reported as-is rather than second-guessed -- a caller that wants to distinguish
> "no position recorded" from "frame 0" cannot, and inventing a sentinel here would be
> worse than saying so.

**为什么值得记**：这里有一个很自然的诱惑——发明一个哨兵值（比如 -1）来
"让接口看起来能表达缺失"。但那会让一个**文件格式的局限**变成
一个**本实现特有的谎言**：写回脚本时你无法写 -1，于是读取和写入不再对称，
而下一个人会花时间去找那个根本不存在的"缺失状态"。

**承认区分不了，比假装能区分要好。**

#### §2.24 视频解码的根因：回调**直接给缓冲**，而 `GetInputBuffer` 返回 null

三轮排查的终点是一个 API 使用错误，而它一直被 `fed 0` 这个数字**误导**着。

**trace 一跑就看见**（`agi_video_last_trace()`）：

```
Configure -> 0 (pixel format set for buffer mode)
RegisterCallback -> 0
Prepare -> 0
callback onNeedInputBuffer index=0
callback onNeedInputBuffer index=1
callback onNeedInputBuffer index=2
callback onNeedInputBuffer index=3      ← 回调一直是正常的
Start -> 0
layout: 320x176 stride=320 slice=176 chroma=1
first wait: input=4 output=0 failed=no  ← 队列里有 4 个输入
round 0: in_index=3 in=no sample=no     ← 但取不到缓冲
round 1: in_index=2 in=no sample=no
round 2: in_index=1 in=no sample=no
round 3: in_index=0 in=no sample=no
ended: produced=0 fed=0 eos=no
```

**根因**：`onNeedInputBuffer(OH_AVCodec*, uint32_t index, OH_AVBuffer *buffer, void *userData)`
**已经把 `OH_AVBuffer*` 直接交给调用方**。而在缓冲区模式下
`OH_VideoDecoder_GetInputBuffer()` **返回 null**——我最初只记了索引，
每一轮都去 `GetInputBuffer` 重取，于是永远拿不到缓冲。

修法：队列里同时存索引和回调给的 buffer 指针，直接用后者。

**`fed 0` 为什么误导了我**：它看起来像"没有任何东西到达解码器"，
所以我先去怀疑**回调没触发**（试了注册顺序、四个回调全给），
再去怀疑**输出模式**（试了显式配像素格式）。这两件事**都是必要的**，
但都不是原因——真正的原因是"回调触发了，数据也来了，但我没用它给的那个指针"。

教训：**`fed 0` 只说明"我没有喂进去"，不说明"没有东西可喂"。**
这两者的区别，只有在能同时观测到"队列里有 4 个"和"取不到 buffer"时才显现——
而那需要把粒度降到**每一步**，而不是只看最终计数。

**同一轮发现的另一个真实退化（已处理并写明）**：一次从关键帧起解码 126 帧会被解码器拒绝
（`error 6` = `AV_ERR_UNSUPPORT`）。现在远处取帧失败会回退到最近的、能解出的更早帧
（最多回退 32 帧），并且**缓存以实际解出的帧号为键**。
这是**真实的降级**：画面是解码器愿意给出的最近一帧，不保证是请求的那一帧。
比空白好，但不是等价——所以写在文档里，而不是悄悄返回。

#### §2.23 视频解码：`fed 0` 排除了三种可能，但还没找到真正的原因

接着 §2.22，本轮又试了两条路，**都没有让回调或缓冲出现**。

**尝试一：改用回调路径。**

依据是音频解码器走的就是回调（`RegisterCallback`），而同步推送
（`QueryInputBuffer`）在视频这边是第一次用。改动要点：

- 四个回调**全部**提供。音频那边实测过 `RegisterCallback` 拒绝任何空指针（返回 3），
  所以 `onStreamChanged` 和 `onError` 即使几乎没事做也必须给。
- 回调**在 `Prepare` 之前**注册，因为解码器在 `Start` 期间就开始要输入缓冲，
  注册晚了会错过第一批。
- 回调本身**不做任何工作**：只把缓冲索引推进队列，由调用线程读取、拷贝、转换。
  在回调里做这些会让解码器等待自己的缓冲被还回来，把流水线卡住。

结果：**回调一次都没触发**（`fed 0` 不变）。

**尝试二：显式配置输出像素格式。**

依据是头文件里的配置表：

```
| OH_MD_KEY_PIXEL_FORMAT | AV_ERR_OK | AV_ERR_UNSUPPORT | AV_ERR_OK |
                                                          ↑ 不配置也返回成功
```

"No Value Configured" 是 `AV_ERR_OK`，也就是说**不配就走 surface 模式**。
而 `native_avcodec_videodecoder.h` 里明确写着某些函数
"can be called only in the surface mode"，即两种模式确实存在：
surface 模式渲染进 `OHNativeWindow`，**不通过回调交付缓冲**。

这条推理是对的——surface 模式确实不会回调。所以配置了
`AV_PIXEL_FORMAT_YUVI420` 以选缓冲区模式。

结果：**仍然 `fed 0`。**

**所以现在知道的是**：表面原因（模式）已排除，但还有别的东西挡着。
下一步要把粒度再降一级：把 `Configure` / `RegisterCallback` / `Prepare` / `Start`
各自的返回码，以及 `ReadSampleBuffer` 是否真的读到样本，全部记下来。
现在只观测到"没有缓冲到手"，**不知道卡在哪一步**——
这正是心得第 48 条（让失败带数字）的下一次应用。

#### §2.21 视频容器：两条与直觉相反的平台事实

给 P2-D 打地基时，先问容器而不是先写解码器——一个 `VideoProvider` 要回答的问题
（哪条轨是视频、多少帧、帧率、时长、哪些帧是关键帧）**都是容器的**，
弄错会得到一个"解码正常但定位到错地方"的 provider。

样本打进 HAP 的 `resources/rawfile/sample-video.mp4`。**关键点**：
`resources/rawfile/` 在 HAP 归档里**没有可读路径**，所以
`resourceManager.getRawFd()` 给出的 `{fd, offset, length}` 才是通向它的路，
而这三个值正好是 `OH_AVSource_CreateWithFD` 需要的。

设备端结果（`--ps container 1`，11 项 0 失败）：

```
source duration: 10026 ms
track 0: type="" codec="video/avc" 320x176 fps=25.000000
track 1: type="" codec="audio/mp4a-latm" 0x0
track 2: type="" codec="audio/mp4a-latm" 0x0
track 3: type="" codec="invalid" 0x0
first sample: 14858 bytes, pts 0 ms, flags 10
```

**事实一：轨道类型 `type` 返回空字符串。**

我第一版用 `format_string(track, OH_MD_KEY_TRACK_TYPE) == "video"` 来判别视频轨，
并打算按头文件里的轨道类型常量比较。实际拿到的是空串——这个键在这个平台上是空的。
所以判别只能靠 **codec mime**（`video/*` 前缀），而用前缀而不是精确匹配，
是因为本构建的常量表比平台的编解码器集合短。

**事实二：时长在源级，不在轨道级。**

`OH_MD_KEY_DURATION` 在**源格式**上给出 10026 ms；
在**轨道格式**上查询同一个键返回 **0**。第一版探针正是因此挂了一条断言
（"the video track reports a duration"），而那是**探针的问题**，不是平台的问题。

**这两个坑的共同点**：都可以靠"把容器说的话原样打印出来"发现，
而不是靠先写一个 provider 再调试它。所以这一步是独立的一轮，不是浪费。

`flags 10` 是 `AVCODEC_BUFFER_FLAGS_SYNC_FRAME`，即第一个样本是关键帧——
关键帧列表要用的就是这个标志位。

#### §2.20 视频：模拟器有解码器、没有任何编码器

给 P2-D 探路时，在应用内问了平台一遍（`--ps panel videotest`）：

```
H.264 decoder: capability=yes create=yes
H.264 encoder: capability=no  create=no
HEVC decoder:  capability=no  create=no
HEVC encoder:  capability=no  create=no
MPEG-4 decoder: capability=yes create=yes
MPEG-4 encoder: capability=no  create=no
```

**这张表决定了 P2-D 的验证策略**。

音频那条路能走通，靠的是"设备**有** AAC 编码器"——所以自检能自己编一个夹具，
再解回来做**完整往返**，从而证明的不只是"编解码器能创建"，而是"数据真的对"。
视频这边**没有编码器**，那条路直接断掉。

于是只剩两个选择，而它们**证据强度不同**：

1. **准备一个真实视频文件**（下载极小样本打进 HAP 的 `rawfile/`，或别处准备好）。
   这样断言仍然可以落在"解出来的帧内容对不对"上——与音频同级。
2. **降级为"编解码器可创建"**。这是**更弱的证据**，
   而且音频那边已经吃过这个亏（§2.13：预配置不能证明可解码性）。
   只在没有其它办法时接受，并且必须在文档里写明它是弱证据。

**同一轮里还实测到一条约束**：视频解码器**不能链接进 CLI**。
加进 `aegisub_cli` 的链接行之后，二进制启动即失败：

```
Error relocating /system/lib64/platformsdk/libace_napi.z.so: _ZN5panda6JSNApi... symbol not found
Error relocating /system/lib64/platformsdk/libjs_environment.z.so: ...
（一整屏同样的错误）
```

`libnative_media_venc.so` / `vdec.so` 会**传递性地**带进 `libace_napi.z.so` 与 ArkTS 运行时。
所以媒体栈保持在 CLI 的链接行之外，视频往返只在应用内跑——与音频解码器同样的处置。

**这一条我犯了一次错**：加视频库之前我判断"CLI 本来就已经链接媒体栈，
所以视频那一半不增加成本"。**这个判断是错的**——CLI 从来没有链接过媒体栈
（音频 47 项检查跑在**应用内**，不是 CLI；音频的 `audio_checks.cpp` 用的是
WAV 读卡器与上游 PCM 层，不需要平台解码器）。
代价是一轮构建。

#### §2.14 模拟器的第二个平台限制：裸进程拿不到音频服务

`aegisub_cli`（跑在 `/data/local/tmp`）创建渲染器失败：

```
[OHAudioStreamBuilder] OHAudioStreamBuilder created, type is 1
[OHAudioRenderer] OHAudioRenderer created!
[GetAudioPolicyProxyFromSamgr] samgr init failed.
[GetAudioPolicyManagerProxy] gsp is null
[CreateRenderer] sa not start        ← 真正的失败点
```

注意前两行：**所有参数都被接受了**，builder 和 renderer 对象都创建成功。
失败发生在 `AudioRenderer::CreateRenderer` 向 samgr 取 AudioPolicyManager 代理时。
`hidumper -ls` 显示 `AudioPolicyService` **已注册**，所以这是**进程侧**的限制
——裸 shell 程序拿不到系统能力，与"hdc 无法写入应用沙箱"同源。

**同一个二进制在应用进程里成功。** 这既是结论也是验证：限制在进程，不在代码。
所以 `playback_checks.cpp` 把这种情况报告为
`SKIP the platform would not provide a renderer` 而不是失败——
把环境限制记成失败会让整个套件在缺少音频的主机上变红，从而掩盖真正的回归。

#### §2.15 生成器漏掉 include guard：同一类问题的第二次出现

把 `agi::Context` 接进 `agi_core_c_api.cpp` 后，编译立刻报
`redefinition of 'AssFile'`——同一份头被直接包含一次、又通过 `context.h` 间接包含一次。

`ass_file.h` **上游就没有 include guard**。这在那边能活，是因为每个文件都从同一条
路径到达它；在移植版里多一条包含路径就炸。而它和另外四个头
（`audio_rendering_style.h`、`audio_timing.h`、`pen.h`、`selection_controller.h`）
都是**手动 `Copy-Item`** 过来的，不在生成器里，所以也没有 guard 注入。

关键的处理方式不是补上那一个 guard，而是**把它做成生成器的一部分**：

```
$headerForks = @(
    @{ Name = 'audio_rendering_style.h'; Upstream = 'src\audio_rendering_style.h' ... }
    ...
)
```

生成器现在读上游原文、断言它确实没有 guard、再包一层 `AGI_OHOS_<FILE>_H`。
`ass_file.h` 那段也改成从生成处注入。

**为什么值得这么做**：这是**同一类问题的第二次出现**——
`time_range.h` 早就因为同样原因炸过一次，当时我在文件里手工加了 guard 并
在注释里写"要改在生成器里"。结果因为没有把 `time_range.h` 加进生成器，
下一次重新生成时它仍然是那个特例。所以这次把它一起加进 `headerForks`，
并把"改在生成器里"从一句注释变成了代码。

护栏的判据也一并收紧了：从 `#ifndef [A-Z]` 改成 `#ifndef AGI_OHOS`，
因为前者会被上游头里任何一个 `#ifndef SOMETHING` 误判成"已有 guard"而跳过注入。

#### P2-B 之后仍然开着的项

- **波形显示已可用**（`wave4.jpeg`），但只对**纯音夹具**验证过显示正确。
  更长、更安静的素材上，静音列与波形缩放（`kWaveScaleY`）是否合适还没看过——
  这是一个**未验证的假设**，不是已知缺陷。
- **计时控制器的 C API 还没有接进 UI**。设备端 **65 项**检查证明了它能工作
  （包括多手势与吸附），波形的 `waveSetDecorations` 也已经能画 span 与 marker，
  但两者还没连起来：播放条用的是行选择（`core.lines()`）而不是计时控制器的活动行。
- **视频 marker 提供者**（keyframes / 视频位置）归入 P2-D。
- **音频文件打开入口**。目前只能打开自检留下的夹具（`Load test audio`）
  或通过 `--ps audio <path>` 启动。真正需要的是从脚本的
  `Audio File` 属性读取路径，或者一个文件选择器。


### P1 之前列的后续阶段（保留）

1. **P2 音频与视频**（见上）。
2. **P3 字幕渲染预览**：先用 OHOS `native_drawing` 自绘（快），
   再评估是否需要移植 libass 做到像素级一致（完整）。
3. **P4 自动化脚本**：交叉编译 LuaJIT + 移植 `libaegisub/lua/*`。
4. **P5 设置与本地化**：`config::opt` 已就位，只需打开持久化并做设置界面。

### 开发/验证命令速查

| 目的 | 命令 |
|---|---|
| 一键设备验证（构建→探针→内核→HAP→安装→启动→日志→截图） | `scripts/device-verify.ps1` |
| 只验证平台能力（ICU/iconv/zlib/字素切分） | `scripts/probe-native.ps1 -Arch x86_64` 后推送到设备 |
| 只构建原生内核 | `scripts/build-native.ps1 -Arch arm64-v8a` |
| 端口自有文件语法检查（22 个文件） | `scripts/check-port.ps1` |
| 打包（不签名） | `hvigorw --mode module -p product=default -p module=entry@default assembleHap --no-daemon` |
| 本地调试签名 + 安装 | `scripts/sign-hap.ps1 -Install` |
| 获取 Boost 头文件 | `scripts/fetch-boost-headers.ps1` |
| 同步上游 / 生成最小改动副本 | `scripts/sync-upstream.ps1` / `scripts/gen-forks.ps1` |

### 环境要求（本机实测）

- DevEco Studio 26.0.0.851（OHOS SDK API 26，clang 15.0.4，含 CMake 3.28 + Ninja）
- 2in1 模拟器镜像 `HarmonyOS-7.0.0/pc_all_x86`，实例名 `MateBook Pro`
- 构建 HAP 前需设置 `DEVECO_SDK_HOME=<...>\sdk`（**不是** `<...>\sdk\default`，否则报 00303312）
- 模拟器启动：`Emulator.exe -start "MateBook Pro" -noWindow`（带窗口时在非交互环境下会被停机）

### 已知的、有意保留的缺口（非缺陷）

| 缺口 | 原因 | 计划 |
|---|---|---|
| 无视频/音频后端 | `ffms2`/`AVCodec` 与 `OHAudio` 未接 | P2 |
| 无字幕渲染预览 | 需要 libass 或自绘 override 解析 | P3 |
| 无自动化脚本（LuaJIT） | 未交叉编译 LuaJIT | P4 |
| 无 gettext 翻译 | `po/` 未接入 | P5 |
| 无设置界面 | `config::opt` 只有核心用到的默认值 | P5 |
| EBU STL 导出 / MKV 提取 / TTXT | 分别依赖 wxWidgets 对话框、MatroskaParser、wxXmlDocument | 按需 |
| 字体列表只有 `/system/fonts` | fontconfig/GDI/CoreText 均不存在 | 走系统字体管理（P2） |
