# Aegisub on OHOS —— 路线图与进度

本文档是**进度的事实来源**：每个阶段完成了什么、还差什么、证据在哪。

它和另外三份文档的分工：

| 文档 | 回答什么问题 |
|---|---|
| `ROADMAP.md`（本文） | 现在到哪一步了？下一步做什么？ |
| `STATUS.md` | 每一项的**证据**是什么？踩过哪些坑？ |
| `PORTING.md` | 分阶段方案与依赖分析（设计文档，写于开工前） |
| `ARCHITECTURE.md` | 代码怎么分层、数据怎么流 |
| `移植过程与心得.txt` | 方法论与教训 |

> **关于工期估算**：下面每个人月数字都来自开工前写的 `PORTING.md`，
> **是估算不是实测**。实际做下来 P0/P1/P2 音频部分的耗时低于估算
> （平台原生解码省掉了自带解码器这一大块），但这不改变 P3/P4 的规模判断。

---

## 总览

| 阶段 | 估算 | 状态 | 一句话 |
|---|---|---|---|
| **P0** 字幕内核 | — | ✅ **完成** | 内核在设备上跑通，267 项检查 |
| **P1** 完整编辑 UI | 2 人月 | ✅ **完成** | 五项全部了结：三项完成、一项评估后不做 |
| **P2** 音频与视频 | 3 人月 | 🟡 **视频完成；两处已知缺陷** | 频谱取样本 `NOT WORKING`；**从视频容器抽音频会崩** |
| **P3** 字幕渲染预览 | 2 人月 | ✅ **完成** | 字幕已在设备上显示，见 P3-5 |
| **P3+** 实时字幕预览 | — | ✅ **完成** | 按播放位置渲染真实字幕行 |
| **P4** 自动化脚本（Lua） | 1.5 人月 | ❌ **未开始** | |
| **P5** 设置与本地化 | 1 人月 | 🟡 **偏好与语言已可用；界面文案仍大量硬编码** | 见下 |
| **P6** 工程化 | 1.5 人月 | ❌ **未开始** | |
| **规模** 列表与撤销 | — | ✅ **完成** | 整份刷新 251→122 ms；撤销 1136→0 KB/步 |

**一句话**：核心工作流（打开、编辑、对时间轴、看波形与视频、看字幕预览）已可用；
缺 Lua 自动化、设置与本地化、工程化，以及 P1 的三项待办。

---

## ✅ 整份刷新（目标第 2 项）

**目标文档写的"`lines()` 整份搬运是主要成本"——测量证明这句话错了。**

把整份重建切成三段分别计时：

```
8000 行: fetch 21–27 ms, build rows 80–230 ms, apply 0–30 ms
```

**`lines()` 只占 21–27 ms，80% 以上在「构建行对象」**——而 `makeRow` 里最贵的是
`Index.stripTags()`，且它是**二次复杂度**（逐字符 `out += c` 拼接 + 三次 `replace` 扫描）。
改为数组累积 + 单次扫描。

| 指标 | 之前 | 之后 |
|---|---|---|
| 整份文档刷新（8000 行） | **251 ms** | **122–133 ms** |
| `stripTags` 本体（2000 行，最小 5 次） | 14–16 ms | **7 ms** |

**正确性**：保留旧实现逐字符比对 **42 个用例**（含覆盖块外/内的转义、不配对花括号、
行尾反斜杠、文档自己的行）——`stripTags CHECK PASSED`。

**方法教训**：首轮 `build rows` 变成 280–426 ms，看似更慢，**实为设备负载假象**。
没有回退，改为**同一次运行内配对对比**才得到可信结论。

## ✅ 视频打开：真机上 20 秒卡死已修（**真机验证**）

**真机反馈**：文件选择器能弹出，选中文件后"打不开"。
**真因不是打不开，是主线程被卡死 20.9 秒被系统判 ANR**
（`THREAD_BLOCK_3S`，`appFreeze happend, durationTime: 20932`），
而探针实测**视频其实打开成功了**。

**根因**：`agi_video_open_fd` 打开时**解复用整份文件**建关键帧索引。
原注释的理由是"一遍采样头比解码便宜得多"——
**对 770 KB 的示例视频成立，对 94 MB / 19779 帧是约四万次 `ReadSampleBuffer`**。

**而那份索引不在取帧路径上**：取帧用
`OH_AVDemuxer_SeekToTime(..., SEEK_MODE_PREVIOUS_SYNC)`，平台自己找前一个关键帧；
`keyframes` 只被 `keyframe*` 四个 API 读。
所以修法是**移到按需**，不是优化——**一个字没优化，20 秒就没了**。

| 指标 | 之前 | 现在 |
|---|---|---|
| 打开 94 MB MP4 | **>20 000 ms**（判 ANR） | **62 ms** |
| 打开 195 MB MKV | — | **29 ms** |
| 关键帧列表 | 打开时构建 | 按需 **1393–1449 ms** |
| `THREAD_BLOCK_3S` / `appFreeze` | 有 | **无** |

**顺带修掉**：`adoptVideo` 拿到 null 后继续在空句柄上调用（失败原因从不到界面）、
`agi_last_error()` 没有 NAPI 绑定、`videoFrameCount` 没有绑定。

真机 QXS-W00（API 26，`192.168.1.4:38247`）；复现命令见 `docs/下次继续.md`。

---

## ✅ timing 界面重构（**真机截图确认**）

音频导入按钮（`Load audio` / `Pick audio` / `Test tone`）**默认隐藏**，
改为显示 `open a video to load its audio`；视频一组按钮保留并突出。
**未删除任何代码**，`--ps audioimport 1` 可显示那三个按钮——
`Load audio` 是"脚本的 `Audio File` 指向视频里没有的文件"的唯一入口，
`Test tone` 是音频检查一直验证的固定音频。

---

## ❌ 从视频容器抽音频：机制通了，但**会崩**（默认关闭）

`agi_audio_open` **确实能**打开视频容器取音频轨（`find_audio_track` 遍历容器取第一条音频轨）。
真机实测：MP4 → 44100 Hz / 659307 ms（5429 ms）；MKV → 48000 Hz / 685302 ms（8509 ms）。

**然后进程在约 20 秒后死于 SIGSEGV。**

**六条假设全部实测排除**（详见 `docs/下次继续.md` 的表格）：
不是文件、不是容器、不是释放、不是视频侧、
**不是视频与音频的交互**（`--ps novideo 1` 照样崩）、
**不是波形读采样越界**（`--ps nowave 1` 照样崩）。

**剩下的范围只有一个**：`agi_audio_open` → `provider_avcodec_ohos` 处理含音频轨的视频容器
这条路径内部（`esr:0x92000005`，数据中止）。

**处置**：`loadAudioBesideVideo` 保留为**有名字的方法**（探针驱动产品同一条路径），
由 `--ps videoaudio 1` 门控，**默认关闭**。打开视频不会崩。

---

## ✅ 适配器读不到页面访问器（根因已确定）

拆出探针后，适配器读 `Index` 的访问器得到 `undefined`。**根因：ArkTS 里跨类把 getter
当属性读返回 `undefined`**；改成普通方法即正常。

**三个假设，前两个被实验排除**：名字冲突（改名无效）、接口把成员当数据字段
（全改成方法也无效）、**getter 当属性跨类读**（改成方法 → 修好）。
把范围缩到唯一形式的那条观测是：同一适配器上**属性行、方法行、getter 不行**。

断言现在有**两个独立读数**（路径标志 + 行数与文档一致），互相矛盾本身即发现。

---

## ✅ 再上一轮规模优化（`summary()` 的 32 ms 已消除）

**先拆分测量，再动手**——把 `refreshChrome()` 的六项各自计时：

```
styles 0 ms, info 0 ms, summary(8000 行) 32 ms, undo flags 0 ms
```

**五项是 0 ms，`summary()` 一项 32 ms，等于整个增量路径。**
所以目标不是"让 chrome 变懒"，而是 `summary()` 里的 O(n) 遍历：
`agi_doc_character_count()` 遍历每个非注释行的每个字符，每次刷新都算。

**做法**：内核按需计算 + 缓存（`character_count` / `character_count_valid`，保守失效）。

| 指标 | 优化前 | 优化后 |
|---|---|---|
| `summary()` 单项 | **32 ms** | **0 ms** |
| 无编辑时刷新 | 29 ms | **2–3 ms** |
| 编辑后刷新 | 30 ms | 25 ms |

缓存正确性单独验证（**43 项检查 0 失败**），用**不变量**而非期望值表：
文档总数的变化必须等于该行字数的变化；并测"连续二十次编辑后仍等于逐行新算"。

**仍未解决**：编辑后剩下的 **24 ms 不在内核**。读 0 ms、赋值 0 ms、函数整体 24 ms——
差额是 **ArkUI 的响应式重算**（编辑让 `modified` 变化，`@State` 真的变了）。
已定位，未解决，且"让 chrome 变懒"对它无效。

---

## ✅ 规模性问题（两项均已完成）

**基线（设备端）**：`refresh` 1000 行 17 ms → 10000 行 **147 ms**（线性）；
撤销快照 **1136 KB/步**，栈上限 64 步 ⇒ 约 70 MB。
**时间只有 1–2 ms 而内存是真的**——只看时间会得出"撤销不用改"的错误结论。

**已完成并验证**：

- **内核变更记录 + 行旧值**（`agi_doc_changes_*` / `agi_doc_change_prior`）。
  旧值由内核在提交时捕获（8 个 setter 在赋值前 `capture_line()`）。
  设备端检查 **36 项 0 失败**。
- **撤销栈已改增量**：**1136 KB/步 → 0 KB/步**，`stack 64`（满栈）而占用更低；
  `undo CHECK PASSED`（编辑 / 单行移除 / 插入 / 八行批量移除全部精确还原）。
- **列表增量刷新**：索引缓存 + 内容比对，只重建真正变化的行。
  同一次运行内 **整份文档 339 ms vs 增量 42 ms（约 8×）**；一次编辑+刷新 66 ms → 40 ms。

**诚实说明**：两条路径的绝对值不能跨运行比较（模拟器速度会变），
收益用同一次运行内的对比陈述。

**遗留技术债**（不阻塞）：`refreshChrome()` 在每条路径上都执行，是增量路径 42 ms 的主要构成。
---

## ✅ 显示验证已纳入自动化回归

`device-verify.ps1` 新增 `display probes on device` 步骤，四个判定全过：

```
[ ok ] subtitle preview follows the timeline
[ ok ] subtitle preview follows a seek
[ ok ] the video frame reaches the screen
[ ok ] the subtitle layer reaches the framebuffer
DISPLAY PROBES PASSED
```

并带**负向断言**：探针必须真的运行过（`subtitle preview:` / `video probe:` 必须出现），
`NOT READY` 与 `CHECK FAILED` 出现即失败。

**它第一次运行就抓到两个手工从未发现的缺陷**：视频探针与字幕探针
**共用一个门控**（导致视频根本没测），以及它**仍需要 `--ps probeframe`**——
而那个要求是从字幕探针继承来的，不是视频的需要。视频探针现已**无条件运行**。

---

## ✅ 视频显示（P2-D）：已完成

### P2-D ✅ 视频显示（视频帧画在波形面板上）

视频帧经 `OH_VideoDecoder` 解码成 RGB24 → 纹理 → **画在字幕之下、波形之上**，
等比缩放并居中。

```
videopos: frame 0 -> 1 -> 2 -> prev -> 1; keyframe -> frame 95; stored in the script: 95
video rect: view 1084 x 120 frame 320 x 176 -> draw 218 x 120 at 433,0
video probe: 26160 pixels sampled, 321 distinct colours -> a picture is on screen
```

截图 `docs/_vid_zoom.png` 可见真实画面。

**度量选择**：字幕用"覆盖像素计数"（内容是稀疏文字），视频用**"不同颜色数"**——
视频填满矩形，亮点计数会饱和且说不出画的是哪一帧；平色说明纹理没读到内容，
颜色很多说明画面到了。

**这一项的结构与本项其他工作相反**：整条链路（NAPI、视图、渲染器、ArkTS、内置样片）
**早就写好了，只是从未验证过**，而 ROADMAP 一直标着"未开始"。
**"接线完整但从未验证"和"以为接线了其实没有"是两种不同的错**，都会让人误判状态。

**用法**：`--ps panel timing --ps videopos 1`。

---

## P3+ —— 实时字幕预览 ✅（P3 之后接上的第一项）

**预览不再渲染内置示例文本**，而是读当前文档、按播放位置选对白行、用 libass 渲染、上屏。

设备端证据：

```
script fixture: opened with 2 lines
subtitle preview: chose 1000..3000, rendering at 2000 ms, text "first line of the preview"
subtitle preview: 2 images, 1280 x 160, covered 9221
frame 7: framebuffer: bright(>200)=3208
preview timeline: 2000ms covered=9221 | 5000ms covered=10627 | 3500ms covered=0
preview timeline CHECK PASSED: two lines differ, the gap between them is empty
```

截图 `docs/_liveok_zoom.png` 可见 "first line of the preview"。

**像素断言是关键**：截图说不出"屏幕上这一行是不是该时刻的那一行"——
停在某一行的预览与正确的预览在看图时一模一样。所以两行各自渲染并比较测量值，
另加一条"行间空隙必须为 0"。

**过程中发现三个真问题**：`--ps script` 从未被应用消费（只被 shell 程序用）；
应用沙箱读不到 `/data/local/tmp` 而 hdc 写不进沙箱（所以夹具由应用自己写）；
新文档的空白默认行会被选中（渲染出 0 像素却看起来像找到了行）。

**用法**：`--ps panel timing --ps subgeom 1 --ps scriptfixture 1`。

---

## P3 —— 字幕渲染预览 ✅

**上游的做法**：Aegisub 把渲染**外包给 libass**
（`src/subtitles_provider_libass.cpp` 7.5 KB 适配 + `src/video_out_gl.cpp` 11.6 KB 输出）。
备选是 `subtitles_provider_csri.cpp`，只有 Windows。**所以在鸿蒙上只能走 libass。**

**libass 的依赖链**（上游只有指向 git 的 Meson wrap，源码需自取）：

| 库 | 版本 | 作用 | 状态 |
|---|---|---|---|
| FreeType | 2.14.3 | 字形栅格化 | ✅ **已交叉编译并设备端验证** |
| HarfBuzz | 14.5.1 | 文本整形 | ✅ **已交叉编译 + 设备端验证** |
| FriBidi | 1.0.17 | 双向文本 | ✅ **已交叉编译 + 设备端验证** |
| libass | 0.17.5 | ASS 渲染引擎本体 | ✅ **已交叉编译 + 端到端像素断言通过** |
| 字体发现 | — | 替换 fontconfig | ✅ **已定方案：目录扫描 + 文件路径** |

### P3-1 ✅ FreeType：最底下那一层已证死

`native/spectrum/` 旁边的 `native/third_party/freetype-VER-2-14-3/`，
构建脚本 `scripts/build-freetype.ps1`，检查 `native/probe/freetype_checks.cpp`。

**为什么先做这一层**：交叉编译五个 C 库是工作量，但**能让这一切白做的事只有一件**——
FreeType 在这平台上栅格化不出像素。先把它证死，上面就只是工作量而不是风险。

设备端结果（**18 项，0 失败**）：

```
FreeType 2.14.3
family "HarmonyOS Sans", 1061 glyphs, 1 face(s)
[ ok ] a letter rasterises
[ ok ] the glyph has partially covered pixels, so it is a shape and not a box
[ ok ] 'A' and 'B' are different pictures, not one cached bitmap
[ ok ] a larger size produces a larger bitmap
[ ok ] a missing character does not silently render as the previous one
```

**断言落在像素上，而且刻意包含两个"反假"检查**：
"有部分覆盖的像素"排除"返回一个实心方块"，
"'A' 和 'B' 不是同一张位图"排除"对所有字形返回同一个缓存缓冲"。
只断言"栅格化成功"的话，这两类假实现都会通过。

### 字体发现 ✅ 已定方案：走文件路径

> **更正**：本节先前写的是"`/system/fonts/` 对应用不可读，所以必须打包字体或传数据"。
> **那是错的**，依据是 `hdc file recv` 的 `permission denied`——而 hdc 是主机侧工具，
> 它的限制与应用无关。一个跑在**应用里**的探针给出了相反的结果（STATUS §3.2）。

**设备端实测结论**：

```
[ ok ] the application can open the system font directory
font files in /system/fonts: 197 listed, 194 open as fonts
CONCLUSION: enumerating the font directory works. ... a path-based font provider is viable
            and no bundled font is required.
```

**所以接入方式是路 1：libass 按字体名要文件，我们从目录扫描给出路径。**
不需要打包字体，也不需要自定义数据回调。

**名字到文件的映射怎么建**：读每个字体自己的 `name` 表，**不靠文件名猜**——
文件名会骗人（`HMSymbolVF.ttf` 是可变符号字体，`HMOSColorEmojiCompat.ttf` 是彩色 emoji），
猜错会静默替换成错误的字体。

**两条途中确认的平台事实**：

| 事实 | 证据 |
|---|---|
| `native_drawing` 能枚举系统字体**名** | `system fonts listed: 142` |
| "名字 → 完整描述符"在**本设备上是死的** | `descriptor calls: 142, produced a descriptor: 0` |

第二条说明不能靠那个 API 做映射，但目录扫描已经足够。
### P3-2 ✅ HarfBuzz（已设备端验证）

`scripts/build-harfbuzz.ps1`，检查 `native/probe/harfbuzz_checks.cpp`。

**设备端结果**：

```
version: 14.5.1
[ ok ] HarfBuzz can be driven from a FreeType face
[ ok ] each glyph is the one the font has for that character
[ ok ] Arabic is reordered into visual order (first glyph is the last character)
harfbuzz checks: 0 failed
```

**验证方式与 FreeType 不同，值得说明**：字形栅格化可以对像素断言，
但**整形没有这种锚点**——`hb_shape` 对任何输入都返回**看起来合理**的字形序列和步进，
错的答案和对的一模一样。所以断言换成了**只有正确整形才成立的性质**：

- **字形身份**：返回的必须是字体里那个字符对应的字形（对 `Hello` 逐个比对）；
- **复杂文种重排**：阿拉伯文必须**按视觉顺序**返回，而这不是输入顺序。
  这条抓的是"整形器没接上复杂文种路径"，而它在字形计数上完全看不出来；
- **簇映射**：每个字形带着它来自的输入位置，否则行内样式切分后无法定位光标。

**两处如实标注为"不可观测"而不是"通过"**：
`HarmonyOS_Sans.ttf` **没有阿拉伯字形**，所以上下文形式（连写变形）无法比较；
`AV` 的 kerning 在这字体里没有 kern pair，开关 kern 特性步进不变。
两者都打印了原因，而不是假装验证过。

### P3-3 ✅ FriBidi（已设备端验证）

`scripts/build-fribidi.ps1`，检查 `native/probe/fribidi_checks.cpp`。
**上游的 6 张查找表由 Python 生成**，原因见 STATUS §3.3（这台机器没有宿主编译器）。

```
library 1.0.17, Unicode 18.0.0
[ ok ] an uppercase Latin letter is left-to-right
[ ok ] a Hebrew letter is right-to-left
[ ok ] an Arabic-Indic digit is an Arabic number
[ ok ] a CJK ideograph is left-to-right despite its category
[ ok ] the right-to-left run is reversed in the visual output
[ ok ] an opening bracket and its closing pair share a bracket id
[ ok ] a combining mark is Transparent, so it does not break a join
fribidi checks: 0 failed
```

**U+0660 = AN 那一项是关键的正面证据**：该码点落在 UnicodeData 的
`First`/`Last` 区间记录里，所以它通过说明区段解析没有丢东西——
而朴素解析器最容易在那里整段丢掉（1,109,939 个码点会全错）。

**独立复现**：另写一个检查器（不复用生成器）逐值比对
**全部 1,114,112 个码点，0 处不符、0 处越界**；
与 CPython 的 unicodedata 15.0.0 相比有 9 处差异，逐条 grep 确认
**都是真实的 Unicode 15→18 数据变更**。

**一处已知且刻意的差异**：上游的生成器在读取 UnicodeData **之前**会预填
RTL/AL/BN 区段（因为 UnicodeData 不列未分配码点）。本实现把未列码点默认为 L，
所以那 124 个未分配码点的值与上游不同。**没有检查覆盖它们**，
正确的值需要 `DerivedBidiClass.txt`（未随源码提供），所以行为保持原样并在此写明。

### P3-4 ✅ libass 端到端渲染（设备端像素断言通过）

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
```

**最后三项是排除假阳性的对照**：一个"每次返回同一张非空位图"的桩实现
能满足"渲染出像素""尺寸合理""位置对"，而会在这三项上失败。

**字体供给方式**：用 `ass_set_fonts(renderer, 字体路径, family, 0, NULL, 1)`——
它把路径和 family 存进 `priv->path_default`/`priv->family_default`。
**这是无系统字体库时的正路**：libass 0.17.5 **没有公开 API 能安装调用方的
provider**（`ass_font_provider_new` 只做三行赋值，从不注册到 selector），
所以自定义 provider 那条路在这版走不通。字体发现仍是本移植自己的目录扫描 +
从字体自己的 name 表读 family（见 §3.2）。

**编译**：`scripts/build-libass.ps1`，387,710 字节（x86_64）/ 346,614（arm64）。
关掉 fontconfig、libunibreak、libpng、DirectWrite、CoreText 与汇编。
**汇编是加速项而非正确性前提**，且编码了平台调用约定，开启需要单独验证；
先关，这样渲染失败不可能是汇编失败。

详细的三层错误经过见 [STATUS.md](STATUS.md) §3.6。
### P3-5 ✅ 字幕层接进 GL（**已完成——字幕出现在屏幕上**）

**设备端截图（`docs/_sub3_zoom.png`）可见 "Hello from libass"，方向正确，画在波形面板上。**

逐像素读数（`--ps panel timing --ps libass 1 --ps subgeom 1`）：

```
frame 7: framebuffer: bright(>200)=2638, max=255, mean=31, dark(<10)=772
frame 8: 同上
```

对照：修复前同一读数是 `bright=0, max=27, mean=27`。

#### 根因：**读回在绘制之前执行**

```
字幕上传 → draw_subtitle_layer → ①帧末读回 → …波形… → ②几何绘制 → swap
                                   ↑ 测量          ↑ 绘制
```

**①在②之前**，所以此前所有"字幕画不出、`mean=27` 完全不变"的读数
**从未观测过字幕**。把几何绘制移到读回之前，数字立刻从 0 变成 2638。

这不是渲染代码的问题，而是**观测点放错了位置**——整项里同一形状的错误
出现过多次，最后这一次恰好掩盖了正确答案。详见 STATUS.md §3.20。

#### 走的是几何路径，不是纹理路径

- `build_subtitle_geometry` 把覆盖率掩膜按行展开成横条，
  每行把连续覆盖像素合并成轴对齐矩形（1101 个四边形 / 6606 顶点）；
- 经 `flush()` 走**实心 program + 与波形相同的 VAO/VBO**；
- 颜色取图层 RGB，alpha 取该段覆盖率。

**纹理路径仍未解释**（FBO 读得到 7073 个覆盖像素、采样读不到），
已排除驱动、配方、上下文、几何、矩形、尺寸、格式、program、VAO，
但**不再阻塞**：`--ps subgeom 1` 走几何路径，默认仍走纹理，同一构建可对比。

#### 已知的次要点

- 几何按行取整，字形边缘量化到行高（当前 2 行一步）；改 1 行更细、顶点翻倍；
- 第一版上下颠倒（"ssɐqıl woɹɟ olloH"），已修正行序——**这是截图发现的，
  像素断言说不出"点是不是倒着的"**；
- 探针 `agi_gl_probe_texture` 在大覆盖面积下 `bright` 会饱和，那些读数不可定量比较。

### P3-5 之前的历史记录（保留：这段调查的方法论价值高于结论）


> **接手的人请先读这一节，再看 [STATUS.md](STATUS.md) §3.15–§3.16。**
>
> **最重要的一件事：先证明测量仪器能动，再做实验。**
> 目前探针 `agi_gl_probe_texture` 的读数**不可用于比较**——
> 四个覆盖面积相差四倍的对照给出了**逐字相同**的
> `bright=338, dark=3758, mean=43`，这在算术上不可能。
> 而"给它加 `glFinish()` 能否修好"**尚未测到**（一次编辑未落地，
> 见 §3.16 开头）。**在做任何新实验之前，先完成这三步**：
> 1. 把 `glFinish()` 插进 `agi_gl_probe_texture` 的 `glReadPixels` 前后
>    （**用只匹配该函数内的足够长的上下文**，短串会匹配到三处而不生效）；
> 2. 用 **8 / 16 / 32 行的白块**验证仪器——三者必须给出**三个不同的** `bright`；
> 3. 只有第 2 步通过后，才重新比较下面两个对象。


**已完成并设备端验证**：`libaegisub_ohos.so` 里新增 GL 字幕层，走**已有的 EGL/GLES 上下文**
（同一个 `WaveRender`、同一个 VAO/VBO、复用 `u_rect` 顶点着色器）。
绘制顺序：视频 → 字幕 → 波形/标记。带 `subtitle_dirty` 上传优化。

**关键设计**：libass 的图像链**会互相重叠**（填充/描边/阴影是三个条目），
所以合成**不能相加**——相加会让描边透出填充。采用**逐像素取最大值**，
结果与链表顺序无关、不会溢出。

验证（断言，非截图）—— 布局、重叠、颜色、清除共 11 项全过：
详见 [STATUS.md](STATUS.md) §3.7。

**应用进程内已验证**（`--ps libass 1`，设备端 hilog）：

```
libass: images=2 layer=640x480 family=HarmonyOS Sans
libass: "Hello" covered=1134 box=92x33 at 275,418
libass: longer line covered=4956
libass: empty covered=0, out-of-range covered=0
libass: SUBTITLE LINE PROBE PASSED
```

这是**关于像素内容的断言**：覆盖率、包围盒、位置、长行覆盖更多、空行为零、超时区间为零。
它验证的是**经过 NAPI 绑定的应用内路径**——CLI 的 53 项检查走的是另一条路。

**唯一未就绪**：把这一层画到界面上。**这一项已收敛到非常具体的一个现象**：

```
渲染器上传的纹理            bright=0     ← 采样读不到
同一批字节 → 全新纹理        bright=0     ← 也不是对象的问题
本文件构造的同尺寸纹理        bright=1024  ← 能读到
本文件构造的细网格(4608px)    bright=24    ← 能读到
```

**定性结论（不受仪器问题影响）**：渲染器上传的那份数据采样读不到，
而本文件构造的纹理能读到。**而 FBO 读回同一张纹理时，
在 (640,112) 读到 `255,255,0,255`**（libass 的黄字）。

**尚未分开的一对维度**：颜色通道与 Alpha 通道。
建议的下一步是把读回的字节**逐字节重建一张只含 alpha 的纹理**（`GL_R8`，
着色器改读 `.r`）——若那样能被采样，问题在 RGBA 打包；若不能，在数值本身。

**已排除（都做过运行时对照）**：驱动、配方、渲染器上下文、视频路径、
混合历史、EGL 配置、几何、矩形、尺寸、格式、program、VAO、形状、位置、面积、粒度。
**注意**：其中"形状/位置/面积/粒度"这四项依赖**读数之间的比较**，
而仪器问题正好影响这一类，所以它们**需要重测**。
### P3-6 起的待办

**只剩一项**：把已验证的字幕层画到应用界面上。

前置依赖**全部完成**：FreeType、HarfBuzz、FriBidi、libass 四个库都已交叉编译并在设备端验证；
字体发现走文件路径（不需要重接）；GL 字幕层已写好并编译进两个 ABI；
`renderSubtitleLine` / `waveSetSubtitleLayer` 已导出到 NAPI，
**应用进程内渲染并度量字幕行的探针已 PASSED**（见 P3-5）。

**卡点已变更**（本节先前写的"XComponent 表面没起来"**已作废**）：
设备端实测表面是起来的，波形也在画——

```
wave: EGL config 3: alpha 8 bits, red 8 bits
wave: surface 1084x120 (view 1084x120, buffer 228x2060)
waveform ready after 1 attempt(s), 1084x120
libass: layer submitted to the display: true
```

所以**波形面板、视频面板、字幕的共同前提已经具备**。
真正剩下的卡点见上面 P3-5 开头那段：
**渲染器上传的纹理，FBO 读得到内容、着色器采样读不到**，
且**当前探针读数不可用于比较**（四组面积差四倍却给出同一组数）。
**接手时请从 P3-5 首段的"修仪器"三步开始。**


**代码规模实测**（`Get-Content | Measure-Object -Line`，含注释）：

| 部分 | 行数 |
|---|---|
| 上游 `src/`（GUI，**未移植**） | 63,945 |
| 上游 `libaegisub/`（**原样复用**） | 12,019 |
| 本次手写/移植的原生代码 | 16,123 |
| ↳ `native/api`（C API、NAPI、解码器、计时） | 5,824 |
| ↳ `native/port`（平台替换实现、fork） | 7,361 |
| ↳ `native/probe`（设备端检查） | 2,435 |
| ↳ `native/compat`（wx 兼容层） | 503 |
| ArkTS（`entry/src/main/ets`） | 3,212 |
| PowerShell 脚本 | 2,488 |

即：**上游 12,019 行的内核原样复用，63,945 行的 GUI 全部重写为 3,212 行 ArkTS。**

---

## P0 —— 字幕内核 ✅

| 项 | 状态 | 证据 |
|---|---|---|
| OHOS 交叉编译工程（arm64-v8a / x86_64） | ✅ | 两个 ABI 干净构建 |
| wxWidgets 兼容层，非 GUI 的 `src/` 原样编译 | ✅ | `native/compat/incl/` |
| ASS 解析 / 序列化 / 样式 / 覆盖标签 / 卡拉OK | ✅ | 设备端 53 + 92 项 |
| 编码识别（iconv）、字符计数、UAX#29 字素切分 | ✅ | 探针 0 失败 |
| NAPI 桥 + ArkTS 门面 | ✅ | HAP 内模块加载确认 |

**平台发现**：OHOS 的 ICU **没有断字数据**（`ubrk_open` 对所有 locale 与
break 类型都返回 `U_MISSING_RESOURCE_ERROR`），所以字素切分是**自己实现的
UAX#29**（`native/port/unicode_ohos.cpp`）。详见 STATUS §5.1。

---

## 🟡 P5 —— 设置与本地化（进行中）

### ✅ 已完成并设备端验证

**偏好可写、可持久化，并写在核心本来就会读的位置。**

`config.json` 的路径不是这里选的：原生构建把 `AGI_DATA_DIR` 设为
`/data/storage/el2/base/haps/entry/files/aegisub`，内核在那里构造 `agi::Options` 并调用
`ConfigUser()`。**写同一个文件，C++ 侧下次启动就自动读到，不需要新管道。**
另起一套 ArkTS 专用的设置存储会让"默认撤销上限是多少"有两个答案。

保存是**合并**而不是覆盖——文件里还有全部颜色与音频显示设置，从默认值整份写出会静默丢掉它们。

| 检查 | 结果 |
|---|---|
| 设置往返（写后读回） | `the settings round trip is exact` |
| 外来键在保存后存活 | `a key outside the page survived a save` |
| 中文资源解析 | 标题解析为 **"设置"** |
| 英文资源解析 | 标题解析为 **"Settings"** |
| 启动时应用存储的偏好 | `applying the stored language preference: zh` |

**语言资源**：`resources/base`（英文）+ `resources/zh_CN`（简体中文）。
`zh_CN` 这个目录名是**实测确认**的——构建接受它，且字符串**真的解析**成了中文，
而不是"调用没报错"。探针用 `--ps settingsprobe 1` 驱动，跑完会把配置文件**恢复默认值**。

**启动时应用**：在 `EntryAbility.onCreate` 里、**首屏构建之前**。资源在页面构造时解析，
放到页面里设置会让第一屏保持旧语言。`--ps lang zh` 可强制语言以验证这一支
（沙箱是应用私有的，shell 写不进去）。

### ❌ 未完成

1. **界面文案本地化**——`Settings.ets` 已全部走资源，但 **`Index.ets` 仍有约 120 处硬编码**
   （`'New'`、`'Open'`、`'Styles'`、`'Shift (ms)'`…）。这是 P5 剩余的主要工作。
   做法：先数清楚（`Text('`、`placeholder:`、`Button('`），分批换成 `$r('app.string.…')`
   并在两个语言文件里补齐。
2. **设置按钮的导航未验证**——`router.pushUrl({ url: 'pages/Settings' })` 已接好、
   页面已登记进 `main_pages.json`，但**没有实际点进去确认**。
   这正是本项目反复出过的"接了线却没验证"，所以**写成未验证**。

---

## P1 —— 完整编辑 UI 🟡

### 已完成并验证

| 项 | 证据 |
|---|---|
| 多行选择（按 id 增删移动、越界钳制、失效 id 忽略） | 内核 92 项 |
| 剪贴板（结构化块 + 系统剪贴板文本，字段保真） | 内核 92 项 |
| 查找替换（普通/正则/大小写/注释过滤/dry-run/caret） | 内核 92 项 |
| 样式管理（增删改排序、改名同步重指向、末样式保护） | 内核 92 项 + UI |
| 时间轴工具（平移/缩放/排序/去标签/合并） | UI 截图 |
| 标签高亮编辑器（**复用上游词法**，非重写） | 内核 75 项 + 换算自检 8/8 |

### 待办（明确的缺口，不是遗漏）

1. ~~**虚拟列表性能**~~ ✅ **已完成**——索引缓存 + 内容比对，只重建真正变化的行；
   整份刷新 251 ms → 122 ms（8000 行）；增量刷新 2–3 ms。
   详见文件开头"整份刷新"一节。
2. ~~**脚本信息编辑器**~~ ✅ **已完成**——`agi_doc_info_set` **本来就存在**（ROADMAP 原先写
   "缺写入 API"，是错的）；补的是 `info_remove`、NAPI 绑定与可编辑 UI。
   内核检查 **78 项 0 失败**（含 12 项脚本信息、9 项附件、4 项克隆语义）。
   设备端 `infoprobe CHECK PASSED`：写入、覆盖、删除、撤销、空操作不留历史全部通过。
3. ~~**附件管理器**~~ ✅ **已完成**（内核 + NAPI + 界面）——新增
   `agi_doc_attachment_count/list/data/insert/remove/extract`，加上 NAPI 绑定与
   `details` 面板里的列表（字体/图形分类、名称、大小、提取到缓存目录、删除、
   通过文件选择器添加）。设备端 `attachmentprobe` 五项全过：
   新脚本无附件、附加后出现在列表、提取字节与原文件一致、**删除可撤销、撤销可重做**。
   内核检查另有 9 项覆盖它，其中一项是**悬空指针**——`attachment_list` 最初返回
   **局部** `std::string` 的 `c_str()`，**是检查当场抓到的**。
4. ~~**单控件内高亮编辑**~~ ❌ **评估后决定不做**——理由与实测证据见
   **`docs/P1-3-single-control-editor.md`**。摘要：
   - **原假设（"需要自绘文本，成本高"）是错的**：ArkUI 从 API 10 起就有
     `RichEditor` + `RichEditorTextStyle(fontColor/fontWeight/decoration)`，
     本项目 API 26 可用。所以这本来是**控件选型**问题，不是写文本编辑器。
   - **但实测发现样式不生效**：组件能构造、能渲染、不崩溃（已设备端确认），
     **但 RichEditor 里的文字是单色**，而紧挨着的只读视图用**同一份 spans** 着色正确。
     代码已写好并接入探针（`--ps panel editor --ps editprobe 1`，新旧同屏对比），
     未继续的原因是**未知长度的调查**，不是已知成本的工作。
   - **另有一处真实风险**：`onCut`/`onCopy` 可 `preventDefault`，**`onPaste` 不行**。
     粘贴会绕过 `editBuffer`，而 `commitEdit` 写回的正是 `editBuffer` ——
     粘贴后按 Apply 会**静默提交粘贴前的文本**。
   - **收益有限**：左右分栏已可用，缺的只是"眼睛少移动一次"。

### 这一轮修掉的两个通用缺陷（都不是脚本信息功能本身）

**两者都由新写的探针发现，而且都影响所有"非增量"编辑的撤销。**

1. **快照在编辑之后才拍，所以撤销什么都不做。**
   `recordStep` 在发现记录不可用时才 `native.clone()`——**那已是编辑之后**，克隆到的正是当前状态。
   于是撤销"成功"、历史深度减一、值纹丝不动。
   第一次修补用编辑前的 `lastChangesComplete()` 判断，**仍然错**，因为**变更记录描述的是尚未发生的
   编辑**，编辑前 `changesAll` 还是 `false`。最终改为**由调用方声明**。
2. **空操作也占一步历史。** 删除不存在的 `[Script Info]` 键在内核里成功且不提交任何东西，
   而前端 `mutate` 无条件 `pushStep`，于是撤销栈多了一步什么都不做的记录。
   现在按内核的变更记录判断，并用内核检查**双向**验证（空操作不记录、真操作记录）。

### 一条方法论教训：**悬空指针式的检查给了我错误结论**

`agi_doc_info_get` 返回**共享的 `thread_local` 缓冲区**。我的检查同时持有两次调用的返回值
再比较——两者指向同一缓冲区，**必然相等**。据此我一度断定"克隆里存的是编辑后的值"，
还去查了 `AssFile` 的拷贝语义（它其实是正确的深拷贝）。
**修正为"调用后立刻拷成 `std::string`"后，4 项克隆检查全过。**

同类的第二个坑：`agi_doc_attachment_list` 我最初返回**局部** `std::string` 的 `c_str()`。
**这次是内核检查当场抓到的**——这正是为什么每加一个 API 就先写检查。

### 另外三项未在 ROADMAP 里、但值得知道

- **打字场景下的 `summary` 条件赋值**：已实现，"打字时 `modified` 只翻转一次因而跳过赋值"
  这一点**未构造出验证场景**，如实标为未验证。
- **增量刷新剩余的 24 ms**：已定位为 **ArkUI 响应式成本**（读 0 ms、赋值 0 ms、
  而函数整体 24 ms），**不在内核**。动手前应先确认它是否真的体现在掉帧上。
- **`Index.ets` 仍有 3857 行**：探针已拆出（`ScaleProbe.ets`，516 行），
  列表与面板部分仍待拆。**拆分前不要在该文件上做字符串手术式编辑**（有过一次误删事故）。

---

## P2 —— 音频与视频 🟡

**平台能力已确认**：OHOS 原生提供解复用（`OH_AVSource`）、解码（`OH_AudioCodec`）、
播放（OHAudio）、视频解码（`OH_VideoDecoder`），所以**不自带解码器**。

### P2-A 解码与波形 ✅

| 项 | 状态 | 证据 |
|---|---|---|
| WAV（复用上游 RIFF 读卡器） | ✅ | 47 项音频检查 |
| MP3/AAC/FLAC 等（平台解码器） | ✅ | 6/6 解码器可创建并接受完整回调 |
| AAC **端到端往返**（自编码 → 解码 → 断言） | ✅ | 峰值/长度/波形全对 |
| 波形**数据**（复用上游算法） | ✅ | 47 项 |
| 位深/声道/采样率归一化 | ✅ | 8/16/24 位、单双声道全测 |

**端到端证据只有 AAC**：本机与设备镜像都没有 MP3/FLAC 样本，平台编码器
也只提供 AAC。其余格式的"可解码"依据是 `OH_AVCodec_GetCapability` 的权威回答
加上"解码器可创建且回调可注册"——**这不等同于解码验证**，见 STATUS §2.13。

### P2-B 播放与计时 🟡

| 项 | 状态 | 证据 |
|---|---|---|
| OHAudio 播放器（区间播放/停止/音量） | ✅ | 应用内 7 项 + 位置按 1.0× 实时推进 |
| 计时控制器移植（对白 781 行 + 卡拉OK 350 行） | ✅ | 设备端 65 项 |
| 触控交互模型（grab/drag 取代鼠标语义） | ✅ | 设备端 65 项 |
| ArkUI 播放条（播放/暂停/定位/音量） | ✅ | 截图 + `--ps audio` 自动验证 |
| 波形视口算术与手势（`agi_wave_view.cpp`） | ✅ | 设备端 **63 项** |
| 波形 GLES 渲染器（`agi_wave_render_ohos.cpp`） | ✅ | 编译链接 + 设备端截图 |
| 波形 NAPI 绑定（16 个函数） | ✅ | 编译链接通过 |
| **波形在设备上真的画出来了** | ✅ | `wave4.jpeg`；视口 1084×120 |
| **计时控制器接进 UI** | ✅ | `timing1.jpeg`；控制器创建 + span/marker 上屏 |
| **音频打开入口** | ✅ | 设备端 `audio file checks: 27 run, 0 failed` |
| **计时控制器 NAPI 绑定**（18 个函数） | ✅ | 编译链接通过 |

**波形的架构**（这是 P2 里唯一"非显然"的设计决定）：

波形**不用 ArkUI 控件画**，用 OpenGL。原因不是偏好：波形是几千条竖线，
几何形状随视口变化——做成 ArkUI 节点意味着每次缩放重建几千个节点，
做成 Canvas 意味着同样的顶点在 CPU 上重传。用 GL 则几何留在 GPU 上，缩放只是
改一个 uniform。

**更关键的是**：解码后的**视频帧**通过 `OH_NativeImage` 以 OES 纹理形式进来，
所以波形和视频共用同一个 GL 上下文——这正是上游的做法
（`src/audio_renderer*.cpp` 画进一个 GL surface，视频帧合成在上面）。

所以这个决定同时也是 **P2-D 视频呈现的地基**，不是为波形单独引入的复杂度。

**分工与可测性**：

| 文件 | 负责 | 能否在 CLI 里测 |
|---|---|---|
| `agi_wave_view.cpp` | 视口、坐标变换、手势判别 | ✅ 63 项（不需要 GL） |
| `agi_wave_render_ohos.cpp` | EGL、着色器、表面生命周期 | ❌（需要 surface，且链接 ArkUI） |
| `agi_wave_render_stub.cpp` | CLI 版的空实现 | — |

这个切分不是形式主义：波形**看起来合理但在几像素上错**的失败模式
（标记随平移漂移、捏合往侧面跑、点击落在手指没碰的地方）在截图里看不出来，
而它们全都在 `agi_wave_view.cpp` 里，所以能在没有窗口的情况下断言。

### 把一个 GL 表面接到 ArkUI 上：三条路，只有一条通

这一段是 P2 里**最耗时**的部分，值得完整记录，因为失败的三条路看起来都比成功的那条更"官方"。

| 路线 | 结果 |
|---|---|
| `__NATIVE_XCOMPONENT_OBJ__` 属性 | ❌ 这个 API 版本上不存在；`XComponentController` 不暴露任何原生组件 |
| `getXComponentContext()` → `OH_ArkUI_SurfaceHolder` | ❌ **文档说它返回 surface holder，实测 11 次有界重试全部 undefined** |
| `OH_ArkUI_GetNodeHandleFromNapiValue(controller)` → `SurfaceHolder_Create` | ❌ 返回 **401 = `ARKUI_ERROR_CODE_PARAM_INVALID`**：controller 不是 FrameNode |
| **`getXComponentSurfaceId()` → `OH_NativeWindow_CreateNativeWindowFromSurfaceId`** | ✅ **可用** |

最后这条的代价与收益：

- **收益**：不需要原生 XComponent 指针，也不需要 surface holder 回调。
- **代价**：**生命周期要自己管**。holder 路线会送来
  created/changed/destroyed 三个回调，而"从 id 建窗口"没有任何通知，
  所以 id 每次重试都重新读，并且在尺寸变化时自己重建 EGL 表面。

### 一个反直觉的坑：窗口缓冲区几何是**转置**的

第一版用 `OH_NativeWindow_NativeWindowHandleOpt(window, GET_BUFFER_GEOMETRY, ...)`
取尺寸，理由是"表面自己的答案最可信"。**错了**：

```
wave: surface 228x2060 from the buffer geometry (view had 228x2060, geometry ok=1)
waveform layout: 1084.21 x 120.00 vp
```

1084×120 vp 的横条，缓冲区几何报的是 **228×2060**——它的"宽"等于这条的高度。
用它画出来的波形挤在左边一条竖缝里（见 `wave2.jpeg`）。

所以**布局回调的尺寸优先**，缓冲区几何只作为布局尚未发生时的兜底。
这与"用表面自己的数据"这一直觉相反，但实测如此。

顺带两个同源的问题：

- `onSizeChange` 报的高度是 2060 px（一个 120 vp 的条），也是错的；
  改用 **`onAreaChange`**，它报的 1084.21×120 vp 与渲染出来的盒子一致。
- **表面会抢在布局之前就绪**。第一版在 `onLoad` 里直接 attach，
  于是渲染器拿到 1×1 视口画了一次（`waveform ready after 1 attempt(s), 1x1`）。
  现在 `attachWaveform` 会等布局尺寸就绪再附，`onLoad` 的调用变成一次重试而不是立即绑定。

### P2-C 频谱 🟡 推导已完成并验证；取样本未就绪

**已完成并设备端验证的部分**：

- `src/fft.h` / `src/fft.cpp` **已移植**进 `native/spectrum/`（逐字移植，未重写）。
  拒绝重写的理由：**一个细微错误的 FFT 仍然会画出像频谱的东西**，
  所以错误能通过review，最后只表现为"显示好像有点不对"。
- `native/spectrum/spectrum.cpp` 复现了上游 `FillBlock` 的 derivation
  （`log10(sqrt(re²+im²) * scale_factor + 1)`，`scale_factor = scale_fix * 9 / sqrt(2N)`）。
- `native/probe/spectrum_checks.cpp`：**17 项检查，设备端 0 失败**。

**验证方式是这一项的关键**：断言落在**已知频率的合成正弦**上，而不是画面上。

```
derivation size 8 -> 256 bins
[ ok ] a sine on a known bin peaks on that bin and dominates the rest
largest magnitude for a full-scale sine: 1.863323
expected from upstream's formula:       1.863323
[ ok ] a full-scale sine scales exactly as the desktop's formula says
[ ok ] no magnitude is negative, so a renderer's heights are valid
[ ok ] silence produces magnitudes of essentially zero
```

期望值是**从上游公式算出来的**，不是猜的区间——这推翻了本项检查的上一版
（它按上游注释断言结果在 0..1，而那是错的：注释描述的是**输入**范围，
`9` 是经验增益，所以满量程正弦合理地超过 1）。

**未就绪的部分：从真实解码文件里取样本。**

```
spectrum over real audio: NOT WORKING -- the window contains uninitialised data
(probe saw -2.26e38 and a non-finite value), and GetChannels() reports 1 for a
stereo fixture.
```

探针（临时加的，已移除）给出的两个事实：

| 观测 | 含义 |
|---|---|
| 窗口里有 `-2.26e38` 和一个非有限值 | **未初始化的内存**，不是音频 |
| 立体声 WAV 上 `GetChannels()` 返回 **1** | 报告的声道数与文件不符 |

**这一项被刻意写成"NOT WORKING"而不是断言失败**：
一个原因不明的失败断言会让整个套件的"0 failures"对**其余每一项**都失去意义；
而一个跳过的"通过"更糟——它会声称真实音频路径已验证。
**未就绪就要说未就绪。**

**尚未开始的部分**：把频谱画出来。目标画布已经存在
（`agi_wave_render_ohos.cpp` 的 EGL/GLES 上下文与着色器）。

### P2-D 视频 ✅ 已完成（本节保留调查过程；**结论见文件开头"P2-D 已完成"**）

> **更正**：本行原先写的是"能力已勘明，实现未开始"，而那一行下方几节
> 已经记录了实现完成（见本文件后面的"P2-D 全部完成"）。
> 现在显示也已设备端验证：`video probe: 321 distinct colours -> a picture is on screen`。
> **一行过时的状态摘要会盖过它下面所有正确的内容**，所以这里改成一致的。

`video_provider_ohos.cpp` 不存在。范围：`OH_VideoDecoder` 解码 → RGB `VideoFrame`、
帧呈现（走已就绪的 GL 上下文 + `OH_NativeImage`）、`VideoController`、
时间码/关键帧、视频位置 marker 提供者。

**平台能力已实测**（应用内，`--ps panel videotest`）：

| 编解码器 | `GetCapability` | `CreateByMime` |
|---|---|---|
| H.264 解码 | yes | ✅ yes |
| **H.264 编码** | **no** | **❌ no** |
| HEVC 解码/编码 | no | ❌ no |
| MPEG-4 解码 | yes | ✅ yes |
| **MPEG-4 编码** | **no** | **❌ no** |

**这张表是 P2-D 的关键约束**：模拟器**有视频解码器、没有任何视频编码器**。
所以音频那套"自己编码一个夹具再做往返验证"的做法**对视频不成立**。

**这意味着 P2-D 的验证策略必须不同**，而这一轮解决了它：

**夹具问题已解决。** 一个 788 KB 的 H.264 样本打进 HAP 的
`entry/src/main/resources/rawfile/sample-video.mp4`。关键点是
**`resources/rawfile/` 在 HAP 里没有可读路径**，所以走
`resourceManager.getRawFd()` 拿到 `{fd, offset, length}`，再交给
`OH_AVSource_CreateWithFD` —— 这三个值正好是它需要的。
（样本来自 <https://www.w3schools.com/html/mov_bbb.mp4>。）

**容器已勘明**（`--ps container 1`，设备端 11 项 0 失败）：

```
source duration: 10026 ms
track 0: type="" codec="video/avc" 320x176 fps=25.000000
track 1: type="" codec="audio/mp4a-latm" 0x0
track 2: type="" codec="audio/mp4a-latm" 0x0
track 3: type="" codec="invalid" 0x0
first sample: 14858 bytes, pts 0 ms, flags 10
```

**两条对未来实现很关键的平台事实**：

1. **轨道类型 `type` 返回空字符串**——所以不能用它判别哪条是视频轨，
   必须用 codec mime（`video/*` 前缀）。
2. **时长在源级（`OH_MD_KEY_DURATION`），不在轨道级**——轨道级查询返回 0。
   这与直觉相反，而且第一版探针正是因此挂了一条断言。

`flags 10` = `AVCODEC_BUFFER_FLAGS_SYNC_FRAME`，即第一个样本是关键帧——
这正是关键帧列表要靠的标志位。

**另一条已实测的约束**：视频解码器的库**不能链接进 CLI**。
把它加进 `aegisub_cli` 的链接行会**传递性地**拉进 `libace_napi.z.so` 和 ArkTS 运行时，
二进制随即无法启动（一整屏 `Error relocating ... symbol not found`）。
所以视频往返只能在应用内跑，与音频解码器相同。

*已实现*：`probe/video_checks.cpp`（能力清单）、`probe/video_container.cpp`（容器探查）、
`api/agi_video_selftest.cpp`（应用内入口，捕获 stdout+stderr 到报告）、
`resources/rawfile/sample-video.mp4`（验证夹具）、
**`api/agi_video_c_api.cpp`（`VideoProvider`：按帧号取 RGB + 关键帧 + 缓存 + 钳制）**、
`probe/video_provider_checks.cpp`（14 项检查）。

### P2-D 视频：解码已通，帧内容已验证 ✅

**`video provider checks: 34 run, 0 failed`** —— 视频解码在设备上跑通了，
而且断言落在**像素内容**上，不只是"有帧"：

```
size 320x176 fps 25.000000 frames 251 duration 10026 ms dar 1.818182
[ ok ] frame 0 decodes
frame 0 channel means: R=103.4 G=115.5 B=104.7
[ ok ] the decoded frame is not a flat mid-grey（转换失败会给这个）
mean channel difference between frame 0 and frame 125: 82.97
[ ok ] two different frame numbers decode to different pictures
[ ok ] asking for the same frame twice gives identical bytes
```

**根因（花了三轮才找到）**：`onNeedInputBuffer` 回调**直接把 `OH_AVBuffer*` 交给调用方**，
而在缓冲区模式下 `OH_VideoDecoder_GetInputBuffer()` **返回 null**。
我最初只记了索引、然后去 `GetInputBuffer` 重取，于是每一轮都在
"没有输入缓冲"上打转，而回调其实一直是好的。

**怎么找到的**：加了一个 trace（`agi_video_last_trace()`），把解码路径每一步的
返回码和队列状态记下来。一跑就看见了：

```
callback onNeedInputBuffer index=0..3     ← 回调一直正常
first wait: input=4 output=0 failed=no    ← 队列里有 4 个
round 0: in_index=3 in=no sample=no       ← 但 buffer 取不到
```

**顺带发现的一个真实退化**：一次从关键帧起解码 126 帧会被解码器拒绝
（`error 6` = `AV_ERR_UNSUPPORT`）。现在远处取帧失败时会回退到最近的、能解出来的更早帧，
并且**缓存以实际解出的那一帧为键**，不会对调用方谎报拿到的是哪一帧。
这是**真实的降级**，文档里如实写明：画面是解码器愿意给出的最近一帧，
不保证是请求的那一帧——比空白好，但不是等价。

**试过但没有解决问题的两条路**（记录下来，避免以后重复）：
改用回调路径（必要但不够）、显式配置 `OH_MD_KEY_PIXEL_FORMAT` 选缓冲区模式
（也必要但不够）。

*未实现*：帧呈现到 GL 上下文（`OH_NativeImage` + 已有的波形 GL 上下文）。

### P2-D 视频：解码、位置与定位（下方回归说明优先阅读）

> **重要**：下表中 `VideoProvider` 的 ✅ 是**当时**的状态。
> 在后续轮次中它**退化**为取帧失败——原因与本轮的两个修复见
> 「⚠️ P2-D 回归」一节。`VideoController` 及其后的各项**未受影响**，仍然全绿。

| 部分 | 状态 | 证据 |
|---|---|---|
| `VideoProvider`（按帧号取 RGB24） | ✅（后回归，见下） | 设备端 **64 项**检查 |
| `VideoController`（帧号/时间码/步进/关键帧） | ✅ | 同上 |
| 时间码格式 | ✅ | 与 Aegisub 写出的格式逐值比对 |
| 显示尺寸（保持宽高比） | ✅ | 1920×1080 盒 → 1920×1056，比例 1.818182 精确 |
| 视频位置存进脚本（`Video Position`） | ✅ | 随脚本保存，见下 |
| UI 位置面板与定位 | ✅ | `--ps videopos 1`，见下 |
| **帧呈现到屏幕** | ✅ | 截图见下，宽高比已核对 |

### P2-D 全部完成 ✅

**`video provider checks: 64 run, 0 failed` — `VIDEO PROVIDER PASSED`**

**帧呈现已在设备上可见**：波形条里画出了视频画面（第 95 帧 = 3.80s，
内容与预期一致），半透明、位于波形与计时标记**之下**。

**关于宽高比，更正一条我先前的错误结论。**

上一轮我在文档里写了「画面被横向拉伸，实测约占 520×64」。**那是错的**，
原因是我在一个低对比度、小尺寸、且被秒网格线横穿的区域里**目测**。

渲染器实际算出的几何（已加日志）：

```
video rect: view 1084 x 120 frame 320 x 176 -> draw 218 x 120 at 433,0
           aspect 1.818182 vs 9.033333
```

换算到截图核对：

| 量 | GL | 截图实测 | 比值 |
|---|---|---|---|
| 条带宽 | 1084 | ≈ 2056 px | 1.897 |
| 条带高 | 120 | ≈ 238 px | 1.983 |
| 画面宽 | 218 | ≈ 414 px | 1.899 |
| 画面高 | 120 | ≈ 238 px | — |

可见宽高比 414/238 = **1.74**，与 1.818 的差异在测量误差内；
画面高**正好铺满条带高**，符合 `frame_aspect < view_aspect` 时应有的 letterbox 行为。
**宽高比正确，无需修正。**

**教训已记进心得第 57 条**：在低对比度、有覆盖物、尺寸又小的区域里目测像素，
得到的结论可能完全相反——而我把那个目测结果当成了"真实缺陷"写进文档。
更好的做法是先要数字（这次一行日志就够了），再决定它是不是缺陷。

### 本轮修掉的两个真缺陷

1. **`agi_video layout = provider` 是一次浅拷贝 → 双重释放。**
   崩溃栈是 `agi_video::~agi_video → OH_AVSource_Destroy → 堆损坏`，
   而栈里**没有任何线索**说明原因。`agi_video` 拥有 source 和 fd，
   两个副本都被销毁，第二个走的是悬空指针。
   现在改成 `VideoLayout` 结构体，只拷贝布局字段。
   **这是本轮最有价值的修复**——一颗定时炸弹，只是恰好在这里炸了。

2. **fd 所有权。** provider 现在 `dup()` 一份自己的描述符，
   于是 ArkTS 在 `openVideo` 返回后立刻 `closeRawFd()` 不再影响它。

### 本轮引入并已修复的一处回归（值得单独记）

为了修第 2 点，我顺手让 provider **共享一个 source** 给所有 decode pass。
`VideoProvider` 随即从 **64 项全过**退化为取帧失败：

```
first wait: input=4 output=0 failed=no
callback onNewOutputBuffer index=0
ended: produced=0 fed=0 eos=yes
```

**根因**：在一个已被用过的 source 上**再建一个 demuxer**，
`OH_AVDemuxer_ReadSampleBuffer` 会**从第一次调用起就返回 0 字节且不报错**
（`AV_ERR_UNKNOWN`），于是解码器立刻见到流结束。

改回「每个 pass 打开自己的 source」即恢复 64 项全过——
而 fd 生命周期问题由第 2 点（provider 自己拥有描述符）单独解决，
**两件事本来就不需要一起做**。

**排除掉的假设**（避免重复）：回调未触发、输入缓冲取不到、输出模式是 surface、
数据源 API 不工作（换 FD 后症状完全相同）、未 seek 到 0（`SeekToTime(0) -> 0` 后仍为 0 字节）。


*其余 A/B/C 与 D 的控制器/时间码/关键帧/位置/定位均已完成并设备端验证。*
