# 把 Aegisub 移植到 HarmonyOS —— 可行性评估与实施方案

> 目标平台：HarmonyOS NEXT / OpenHarmony（本机 DevEco Studio 26.0.0.851，SDK API 26，OHOS NDK clang 15.0.4）
> 上游源码：Aegisub 3.5.0（Meson 构建，C++20）
> 本仓库：`aegisub-ohos/` —— 真实可编译的 OHOS 原生字幕内核 + DevEco 工程骨架

---

## 1. 结论摘要

**可以做，但不能"编译一下就跑"。** Aegisub 由两半组成，难度天差地别：

| 部分 | 规模 | 依赖 | 移植难度 |
|---|---|---|---|
| `libaegisub/` —— 字幕核心库 | 14,079 行 / 127 文件 | **零 wxWidgets**，只有 Boost / ICU / iconv / zlib | **低**，已基本完成 |
| `src/` —— 桌面 GUI 与应用层 | 66,784 行 / 322 文件 | wxWidgets 3.2（STC 编辑器、GLCanvas、DataView、sizers…） | **很高**，必须重写 |

关键判断：

1. **UI 无法"移植"，只能"重写"。** HarmonyOS 没有 wxWidgets 后端，也没有 X11/Wayland；ArkUI 是声明式 UI，与 wxWidgets 的命令式窗口/DC/sizer 模型不兼容。上游 `src/` 里出现 **578 个不同的 `wx*` 标识符**，逐一 shim 等价于重新实现一个 wxWidgets 移植层，不现实。**正确路线是：保留 C++ 字幕内核，用 ArkUI 重写界面。**
2. **字幕内核几乎可以直接复用。** `libaegisub` 完全不依赖 wxWidgets；`src/` 里的字幕模型与解析器（`ass_*.cpp`、`subtitle_format_*.cpp`）对 wx 的依赖只有 `wxString` 一个参数类型、一个翻译宏、以及两个 GUI 专用函数。本仓库已用 **约 700 行兼容层** 让它们原样编译到 OHOS。
3. **OHOS NDK 意外地友好。** sysroot 里已经有钱 musl libc、libc++、zlib、iconv、GLES/EGL、以及 **ICU 72.1 的链接桩**（导出 561 个符号，含 `ucnv_*`、`ucol_*`、`ubrk_*`、`u_strToUpper`、`u_charType`）。也就是说 libaegisub 最重的两个依赖（ICU、iconv）**不用移植**。
4. **真正的硬骨头只有 3 个**：wxWidgets（→ 改为 ArkUI）、FreeType/HarfBuzz/FriBidi 文本栈（→ 可用 OHOS 原生字体/绘制，或移植 libass）、LuaJIT 自动化（→ 交叉编译，需改 aarch64/OHOS 汇编）。

**工作量估算（1 名熟练 C++/鸿蒙工程师）：**

| 阶段 | 内容 | 人月 |
|---|---|---|
| P0 | 字幕内核 + NAPI + 工程骨架（**本仓库已交付**） | 1.0 |
| P1 | 完整字幕编辑 UI（ArkUI 重写，对齐桌面版交互） | 2.0 |
| P2 | 音频波形 + 视频预览（OHAudio / AVCodec / GLES） | 3.0 |
| P3 | 字幕渲染预览（libass 移植 或 自绘 override 解析） | 2.0 |
| P4 | 自动化脚本（LuaJIT 交叉编译 + auto4 绑定） | 1.5 |
| P5 | 设置/持久化、国际化、外部词典等 | 1.0 |
| P6 | 打包、签名、性能与稳定性 | 1.5 |
| | **合计** | **约 12 人月** |

如果只做"能编辑 ASS/SRT 的手机字幕工具"（P0+P1，不含音视频），**约 3 人月**即可交付可用产品。

---

## 2. 上游程序结构分析

```
Aegisub-3.5.0/
├── libaegisub/            核心库：ASS 模型辅助、编码、路径、JSON、日志、VFR、数学
│   ├── ass/               ASS 时间戳/对白解析/卡拉OK/uuencode/字符串编码
│   ├── audio/             纯数据音频 provider 抽象（无平台代码）
│   ├── common/            charset、color、fs、io、json、parser、unicode、util…
│   ├── lua/               Lua 模块绑定（需 LuaJIT）
│   ├── unix/  windows/    平台层（fs/path/log/util/access）
│   └── include/libaegisub 公共头
├── src/                   应用层
│   ├── ass_*.cpp          AssFile / AssDialogue / AssStyle / AssOverride（**无 wx 依赖**）
│   ├── subtitle_format_*  各字幕格式读写（大部分**无 wx 依赖**）
│   ├── auto4_lua*         自动化脚本引擎（需 wx + LuaJIT）
│   ├── audio_*/video_*    音频视频后端、波形/频谱渲染（wx + GL + ffms2）
│   ├── dialog_*           约 50 个 wxDialog
│   ├── subs_edit_ctrl*    wxStyledTextCtrl（Scintilla）编辑器
│   └── frame_main*        主窗口、菜单、工具栏
├── subprojects/           Meson wrap：wxWidgets / boost / libass / ffmpeg / ffms2 /
│                          freetype2 / harfbuzz / fribidi / luajit / luabins /
│                          hunspell / uchardet / icu / zlib / iconv / nasm / csri
└── meson.build            构建入口
```

规模统计（本机实测）：

| 指标 | 数值 |
|---|---|
| `src/` C++ 行数 | 66,784 |
| `libaegisub/` C++ 行数 | 14,079 |
| 源文件总数（.cpp/.h/.c） | 449 |
| `src/` 中出现的不同 `wx*` 标识符 | 578 |
| `libaegisub/` 中的 `wx/` include | **0** |

---

## 3. 平台差异与对策总览

| 维度 | 桌面（Linux/Windows/macOS） | HarmonyOS | 对策 |
|---|---|---|---|
| UI 工具包 | wxWidgets 3.2 | ArkUI（ArkTS，声明式） | **重写 UI**，保留 C++ 内核 |
| 文本编辑器 | wxStyledTextCtrl (Scintilla) | ArkUI `TextInput` / 自绘 | 分阶段：先单行编辑，后自绘带样式编辑器 |
| 2D/视频绘制 | OpenGL + GLCanvas | XComponent + GLES3 / NativeDrawing | 新增 OHOS 渲染后端 |
| 字体枚举 | fontconfig（Linux）/ GDI / CoreText | 系统字体管理（`@ohos.graphics.text`） | 平台层重写，丢弃 fontconfig 路径 |
| 字型排版 | FreeType + HarfBuzz + FriBidi（经 libass） | 无 | 移植 libass 栈，或走系统排版 |
| 音频播放 | PulseAudio / ALSA / DirectSound / OpenAL / PortAudio | OHAudio（`libohaudio.so`） | 新增 `audio_player_ohos` |
| 视频解码 | ffms2 (FFmpeg) / AviSynth | AVCodec / AVSource（`libnative_media_*`） | 新增 provider，替换 ffms2 |
| 配置文件 | 用户目录 JSON | 应用沙箱 + `@ohos.data.preferences` | 重写 `agi::Options` 存储后端 |
| 日志 | stdout / JSON 文件 | hilog | 已实现同步 hilog sink |
| 自动化脚本 | LuaJIT + Lua 5.2 兼容 | 无 | 交叉编译 LuaJIT（P4） |
| 拼写检查 | Hunspell | 无 | 系统拼写服务或延后 |
| 更新检查 | libcurl | `libnet_http` / 应用市场 | 移除（应用市场负责） |

---

## 4. 依赖矩阵

### 4.1 平台已自带，零成本

| 依赖 | OHOS 提供形式 | 说明 |
|---|---|---|
| musl libc | sysroot `libc.so` | POSIX 兼容良好 |
| libc++ | sysroot（`c++_shared`） | C++20 可用（clang 15，`<format>` 与 `<ranges>` 部分缺失，代码未用到） |
| zlib | `libz.so` + `zlib.h` | 直接 `-lz` |
| iconv | `iconv.h`（musl） | IconvWrapper 走 `ICONV_POSIX` 分支 |
| ICU | `libicu.so`（**链接桩**，561 导出符号）+ 38 个头 | 版本 72.1；链接可用，运行期由系统加载 |
| GLES / EGL | `libGLESv3.so`、`libEGL.so` | 视频与预览渲染 |
| 媒体 | `libnative_media_*`、`libavplayer.so` | 替代 FFmpeg |
| 音频 | `libohaudio.so`、`libOpenSLES.so` | 替代 PulseAudio/ALSA/OpenAL |
| NAPI / hilog | `libace_napi.z.so`、`libhilog_ndk.z.so` | 桥接与日志 |
| pthread / mmap / inotify | sysroot | Boost.Interprocess 可用 |

> **关键发现**：sysroot 的 `libicu.so` 是"链接桩"（所有符号地址相同，无 DT_NEEDED），设备上由系统 ICU 满足。因此 **ICU 不需要移植**，只需补头文件——sysroot 只给了 38 个头（缺 `coll.h`、`brkiter.h`、`casemap.h` 等），本工程把 **ICU 72.1 官方头文件** vendor 进 `third_party/icu` 即可解锁全部 Unicode 代码路径。

### 4.2 只用了头文件，Vendor 即可

| 依赖 | 用途（实测出现位置） | 方案 |
|---|---|---|
| Boost 1.83（headers-only） | `intrusive`（AssEntry 侵入式链表）、`interprocess::bufferstream/vectorstream`（format.h）、`flyweight`（对白字段）、`regex`、`range`、`algorithm`、`io`、`fusion`+`phoenix`+`spirit`（options 解析）、`lexical_cast`、`asio`（日志分发队列） | `scripts/fetch-boost.ps1` 下载并只解出 `boost/` 头目录（约 25 MB） |

所有用到的 Boost 组件在 1.83 都是 **header-only 或可 header-only 使用**，无需交叉编译 Boost 库。

### 4.3 需要真正移植

| 依赖 | 阶段 | 工作量 | 说明 |
|---|---|---|---|
| **LuaJIT 2.1** | P4 | 中 | 需为 `aarch64-linux-ohos` 补 `lj_arch.h`/汇编；musl 下可编译 |
| **luabins** | P4 | 小 | 纯 C，随 LuaJIT 一起编 |
| **libass** + FreeType + HarfBuzz + FriBidi | P3 | 大 | 全部是 C/C++、无 wx 依赖，可交叉编译；P3 的备选是**不移植**，改为在 ArkTS/自绘层实现 override 解析 + 系统字体排版。注意：这一栈存在**运行期**用到的字节码/解析器（FreeType 的 hinting、HarfBuzz 的 shaper），属"能编就能用"，无需 JIT |
| **libcurl** | — | 无 | 删除更新检查（应用市场负责） |
| **hunspell** | P5 | 小 | 或改用系统拼写服务 |
| **uchardet** | — | 无 | 用 BOM + 严格 UTF-8 校验 + iconv 兜底替代（**已实现**） |
| **ffms2 / FFmpeg** | P2 | 大 | **不移植**，改用 OHOS AVCodec；保留 `video_provider` 接口不变 |
| **AviSynth / CSRI / MatroskaParser** | — | 无 | 桌面/Windows 专有，永久排除 |

---

## 5. 本次交付：OHOS 字幕内核

```
aegisub-ohos/
├── native/
│   ├── CMakeLists.txt          交叉编译入口（aegisub_core + libaegisub_ohos）
│   ├── compat/incl/            ♥ wxWidgets 兼容层 + acconf.h + 可移植性垫片
│   │   ├── wx/string.h           wxString / wxArrayString / 翻译宏 / 日志
│   │   ├── wx/intl.h             wxLocale 枚举子集
│   │   ├── acconf.h              上游 Meson 生成的特性开关（人工固化）
│   │   └── agi_ohos_port.h       强制包含的工具链/平台垫片
│   ├── libaegisub/             ← 上游同步（93 文件，含 unix/ 平台层）
│   ├── core/                   ← 上游同步（42 文件：AssFile/AssParser/各格式）
│   ├── port/                   ♥ OHOS 侧替换与新增实现
│   │   ├── libaegisub/log.h      同步 hilog 日志（替换异步分发队列）
│   │   ├── log_ohos.cpp
│   │   ├── charset_ohos.cpp      BOM + UTF-8 校验（无 uchardet）
│   │   ├── text_file_reader.{h,cpp}  内存 + 文件双源读取
│   │   ├── format.h / compat.h / utils.h / dialogs.h   GUI 依赖头替换
│   │   ├── serialize_ass.{h,cpp}   ASS 序列化到内存
│   │   ├── version_ohos.cpp
│   │   ├── ass_file_ohos.cpp     ← 由 gen-forks.ps1 生成（最小改动副本）
│   │   ├── ass_file.h            ← 同上
│   │   └── ass_style_ohos.cpp    ← 同上
│   ├── api/
│   │   ├── agi_core_c_api.h      ♥ 扁平 C ABI（文档化所有权与错误码）
│   │   ├── agi_core_c_api.cpp    ♥ C++ ↔ C 翻译层
│   │   └── agi_napi_module.cpp   ♥ NAPI 模块（24 个导出函数）
│   └── probe/probe_main.cpp      工具链/兼容层冒烟测试
├── entry/                      DevEco 模块（ArkTS 前端 + 原生构建桥）
│   ├── src/main/cpp/CMakeLists.txt   桥接到 native/CMakeLists.txt
│   ├── src/main/ets/core/NativeTypes.ets   原生接口的 ArkTS 类型
│   ├── src/main/ets/core/AegisubCore.ets   ♥ 门面：类型化 API + 撤销/重做
│   ├── src/main/ets/pages/Index.ets        ♥ 字幕编辑器首屏
│   └── src/main/ets/entryability/EntryAbility.ets
├── scripts/
│   ├── sync-upstream.ps1       从上游 Aegisub 树同步源码（幂等）
│   ├── gen-forks.ps1           自动生成最小改动副本（可审计 diff）
│   ├── fetch-boost.ps1         Boost 头文件获取（分块并行 + 断点续传）
│   ├── build-native.ps1        命令行构建原生内核
│   └── probe-native.ps1        工具链 + 兼容层冒烟测试
└── docs/
    ├── PORTING.md              本文
    └── ARCHITECTURE.md         设计决策与 wxWidgets 替代方案
```

---

## 6. wxWidgets 依赖的精确处理

上游 `src/` 中与字幕内核相关的文件，对 wx 的全部依赖如下（实测）：

| 依赖 | 出现位置 | 处理 |
|---|---|---|
| `wxString` 作为 `AssFile::Commit()` 的参数类型、`AssFileCommit::message` 的引用类型 | `ass_file.h/.cpp` | `compat/incl/wx/string.h` 提供一个 UTF-8 `std::string` 包装；`AssFile::Commit` 从不调用其成员函数 |
| `wxArrayString` + `_()` 翻译宏 | `ass_style.cpp` 的 `GetEncodings()`（GUI 编码下拉框） | `#if !AGI_OHOS` 编译掉，ArkTS 侧自建列表 |
| `wxGetSingleChoiceIndex` / `wxIsBusy` / `wxBeginBusyCursor` | `subtitle_format.cpp` 的 `AskForFPS()`（模态对话框） | 兼容层提供这些符号；OHOS 侧永不走该路径（帧率由 ArkTS 询问） |
| `wxLogError` / `wxLogWarning` | 各格式处理器 | 转发到 hilog |
| `OPT_GET("App/Save Charset")` | `text_file_writer.cpp` | 序列化路径恒传 `"utf-8"`；**无需实现偏好系统** |
| `OPT_GET("Subtitle/Default Resolution/*")` | `ass_file.cpp::LoadDefault` | 上游默认值是 Auto（不写 PlayRes），故删除该分支后输出**逐字节一致** |
| `agi::Context*` + `AsyncVideoProvider` | `ass_file.cpp::GetEffectiveLayoutResolution` | 改为无视频版本（返回脚本分辨率） |
| `wxXmlDocument` | `subtitle_format_ttxt.cpp`（MP4 定时文本） | 排除；需要时用 OHOS XML 库重写 |
| `dialog_export_ebu3264.h`（wxWindow） | `subtitle_format_ebu3264.cpp`（STL 导出） | 排除（写格式，广播行业专用） |
| `MatroskaParser` + `mkv_wrap` | `subtitle_format_mkv.h` | 排除（MKV 内封字幕提取） |
| `wxColour` / `to_wx` / `from_wx` | `utils.h`、`compat.h` | `port/utils.h` 提供最小替身 |

**"最小改动副本"策略**：`ass_file.cpp`、`ass_style.cpp`、`ass_file.h` 三个文件无法通过兼容层直接复用（前者依赖视频/GUI 上下文与偏好系统，后者含 `wxArrayString` 函数与 `agi::Context*` 声明）。本工程不手工抄写，而是由 `scripts/gen-forks.ps1` 从上游原文**程序化生成**副本，每个改动点都带 `AGI_OHOS:` 注释——因此上游升级后可直接 diff 审计。

---

## 7. 分阶段路线图

### P0 —— 字幕内核（本次交付）✅

- [x] OHOS CMake 交叉编译工程，产出 `libaegisub_ohos.so`（arm64-v8a / x86_64）
- [x] wxWidgets 兼容层，让非 GUI 的 `src/` 字幕代码原样编译
- [x] 扁平 C ABI（`agi_core_c_api.h`）+ NAPI 模块（24 个函数）
- [x] ArkTS 门面 `AegisubCore`（含撤销/重做）与字幕编辑首屏
- [x] DevEco 工程结构（AppScope / entry / hvigor / 资源 / 混淆规则）
- [x] 工具链与兼容层冒烟测试 `scripts/probe-native.ps1`
- [x] 依赖获取与上游同步脚本

**已实现的能力**：解析（ASS/SSA/SRT/MicroDVD/Encore/TranStation/TXT，含 UTF-16/GB18030 等编码自动识别）、内存与文件双源载入、行级编辑（文本/时间/样式/演员/特效/图层/边距/注释）、增删行、批量操作（平移时间、缩放时间、排序、去标签、去注释、合并重复、拆分重叠）、字符统计、序列化（含 `.ass` 与经临时文件的其它格式导出）、信息与样式读取。

### P1 —— 完整编辑 UI（2 人月）

- 多行虚拟列表（万行脚本滚动性能）、多选、复制粘贴、查找替换
- 样式管理器、脚本信息编辑器、附件管理器
- 时间轴工具：平移/缩放/重采样对话框、SMPTE 时间码
- 自绘或 ArkUI 组合的**带样式文本编辑器**（替代 Scintilla），标签高亮
- 撤销栈与原生 `Commit()` 的 `AnnounceCommit` 信号对接

### P2 —— 音频与视频（3 人月）

- `audio_player_ohos`：用 `libohaudio.so` 实现 `AudioPlayer` 接口（播放/暂停/定位/速率）
- 波形与频谱：复用现成的 `audio_renderer_waveform/spectrum` 算法，改为输出到 GLES 纹理
- 视频：新增 `video_provider_ohos`（AVCodec `libnative_media_vdec`），保持 `VideoProvider` 接口
- 用 XComponent + GLES3 替换 `video_out_gl` 的 GLCanvas 部分

### P3 —— 字幕渲染预览（2 人月）

两条路线，建议先做 A 再评估是否需要 B：

- **A（快）**：用 OHOS `native_drawing` 自绘——复用 `AssDialogue::ParseTags()` 得到块与标签结构，在 ArkTS/原生绘制层实现位置、对齐、描边、阴影、`\clip` 等常用标签。
- **B（完整）**：移植 libass（+ FreeType/HarfBuzz/FriBidi），走 `subtitles_provider_libass.cpp` 同一接口，可做到与桌面版像素级一致。

### P4 —— 自动化脚本（1.5 人月）

- 交叉编译 LuaJIT 2.1（`aarch64-linux-ohos`，musl，禁用 JIT 时需评估性能；启用 JIT 需 mmap W^X 权限）
- 移植 `libaegisub/lua/*`（`lfs`、`re`、`unicode`、`lpeg` 已在上游 `lua/modules/` 中）
- `auto4_lua*` 依赖 wx 的部分（进度条、配置对话框）改为 ArkTS 回调

### P5 —— 设置与本地化（1 人月）

- `agi::Options` 存储后端改为应用沙箱 JSON（`option.cpp` / `option_value.cpp` 是纯逻辑，只需换文件 IO）
- gettext 目录：把 `po/` 编译为 ArkTS 资源或保留 C++ `libintl`（sysroot 有 `libintl.h`）
- 主题/字体/快捷键设置页

### P6 —— 工程化（1.5 人月）

- 签名与上架、HAP 体积优化（ICU 头文件不进包、Boost 只进用到的头）
- 崩溃上报（`libohhidebug` / `libhiappevent`）
- 大文件（10 万行）与低内存设备性能验证

---

## 8. 风险清单

| 风险 | 等级 | 说明与缓解 |
|---|---|---|
| wxWidgets 无法复用 | **确定** | 已在架构上规避：UI 全量 ArkUI 重写 |
| 自绘文本编辑器成本 | 高 | 先用 ArkUI 原生输入控件达成可用，再迭代；Scintilla 的等价物不存在 |
| libass 文本栈交叉编译 | 中 | 依赖清晰、无 wx；也可走备选路线 A 绕开 |
| LuaJIT 在 OHOS 的 JIT | 中 | 可先 `LUAJIT_DISABLE_JIT` 保证功能可用，性能后优化 |
| ICU 头/库版本漂移 | 中 | sysroot 头文件为 72.1；vendor 头必须同大版本，脚本中需校验 |
| NDK clang 15 的 C++20 覆盖 | 低 | 现有代码未使用 `<format>`/`<ranges>` 等缺失特性 |
| 音视频后端工作量被低估 | 中 | ffms2→AVCodec 是接口重写而非移植，预留在 P2 的 3 人月内 |
| 上游持续演进 | 低 | `sync-upstream.ps1` + `gen-forks.ps1` 保证可增量同步 |

---

## 9. 复现步骤

```powershell
# 1) 获取 Boost 头文件（约 25 MB；本机需走 GitHub 代理，脚本已内置分块并行下载）
powershell -ExecutionPolicy Bypass -File scripts/fetch-boost.ps1
#    下载很慢时可让看门狗在后台自动完成解包：
powershell -ExecutionPolicy Bypass -File scripts/finish-boost.ps1

# 2) 从上游 Aegisub 树同步源码（默认路径可用 -Source 覆盖）
powershell -ExecutionPolicy Bypass -File scripts/sync-upstream.ps1

# 3) 生成最小改动副本（ass_file / ass_style / ass_file.h / karaoke_matcher）
powershell -ExecutionPolicy Bypass -File scripts/gen-forks.ps1

# 4) 工具链与兼容层冒烟测试（不依赖 Boost，可先跑通）
powershell -ExecutionPolicy Bypass -File scripts/probe-native.ps1

# 5) 构建原生字幕内核
powershell -ExecutionPolicy Bypass -File scripts/build-native.ps1
#    -> native/build/arm64-v8a/libaegisub_ohos.so
#    -> native/build/arm64-v8a/libaegisub_core.a

# 6) 用 DevEco Studio 打开本目录，签名后运行到设备/模拟器
```

> 说明：本机没有 Python，也没有宿主 C++ 编译器，因此 **Meson 路线不可用**，本工程不依赖 Meson；原始 `meson.build` 仅作为"上游如何构建"的参考保留在源码树中。

---

## 9.1 本次交付的验证状态（实测记录）

为避免夸大，这里逐项说明**哪些结论是本机实测得到的、哪些还依赖后续步骤**。

### 已验证（本机实测）

| 项目 | 证据 |
|---|---|
| OHOS NDK 工具链可用 | OHOS clang 15.0.4 `-target aarch64-linux-ohos` 成功编译 C++20 源码 |
| **完整交叉编译 + 链接链路打通** | `probe-native.ps1` 产出的 `aegisub_probe` 经 `llvm-readelf` 确认为 **ELF64 / AArch64 / DYN**，`NEEDED` 为 `libz.so`、`libicu.so`、`libc++_shared.so`、`libc.so`——即真实链接到 OHOS 系统库 |
| **x86_64 ABI 同样可用** | `-Arch x86_64` 产出 ELF64 / x86-64，`NEEDED` 相同（供 x86 系统镜像模拟器使用） |
| wxWidgets 兼容层可用 | 探针内 10 项 `wxString`/`wxArrayString` 断言随二进制一起编译链接通过 |
| sysroot 自带 ICU / zlib / iconv | `libicu.so` 导出 561 个符号（含 `ucnv_*`、`ucol_*`、`ubrk_*`、`u_strFoldCase`、`u_strToLower`、`u_charType`）；`zlib.h`、`iconv.h` 均存在且可链接 |
| ICU 链接桩机制 | `llvm-readelf` 确认 `libicu.so` 无 `DT_NEEDED`、符号地址统一，属"链接期桩 + 运行期系统库" |
| **sysroot 头文件是裁剪版（重要）** | `<unicode/utext.h>` 只有 `struct UText` 前向声明、无定义、无 `UTEXT_INITIALIZER`；`<unicode/brkiter.h>`/`<unicode/coll.h>`/`<unicode/casemap.h>` 完全缺失。端口的 `BreakIterator` 因此改用 `ubrk_setText` + UTF-16 缓冲 |
| 上游 ICU 依赖面 | 逐一确认 `common/unicode.cpp`（`icu::BreakIterator`）、`common/util.cpp`（`icu::CaseMap` + Boost.Locale）、`common/karaoke_matcher.cpp`（`icu::Collator`）是仅有的 C++ API 使用者 |
| wxWidgets 依赖面 | 全量扫描 `src/` + `libaegisub/`，字幕内核相关文件仅依赖 `wxString`、`wxArrayString`、翻译宏、`wxLog*`（见 §6） |
| 源码规模 | `src/` 66,784 行、`libaegisub/` 14,079 行、449 个源文件、578 个不同 `wx*` 标识符 |
| 工程内文件同步 | `sync-upstream.ps1` 同步 92 个 libaegisub 文件 + 42 个 core 文件，并移除 3 个被端口替换的头文件 |
| 副本生成 | `gen-forks.ps1` 从上游原文生成 `ass_file_ohos.cpp` / `ass_style_ohos.cpp` / `ass_file.h` / `karaoke_matcher_ohos.cpp`，改动点均带 `AGI_OHOS:` 注释 |

### 待完成（本机环境限制）

| 项目 | 阻塞原因 | 解除方式 |
|---|---|---|
| 真机/模拟器运行 | 本机为 Windows 宿主，OHOS aarch64 可执行文件无法在本机运行 | `hdc file send native/build/probe-arm64-v8a/aegisub_probe /data/local/tmp/` 后运行；HAP 则在 DevEco 中签名后运行 |
| HAP 打包（`hvigorw assembleHap`） | 需要 DevEco 的签名配置（本机未配置签名） | 在 DevEco Studio 中配置自动签名后 Build → Build Hap(s) |

> 完整核心（`libaegisub_ohos.so` + `libaegisub_core.a`）的编译与链接**已经通过**，
> 逐项证据、15 个构建问题的根因与解法、以及踩坑记录见 [STATUS.md](STATUS.md)。

#### 下载 Boost 时踩到的坑（已修复，值得记录）

在这台机器上，**朴素的"按已下载字节数发 Range 请求再追加"会产生一个长度完全正确、内容完全错误**的文件：代理有时会**忽略 `Range` 头并返回整个文件（HTTP 200）**，把它追加到已有数据后面就会整体错位。第一次尝试的结果是 89.5 MB 高熵垃圾数据、连 xz magic 都没有——而且 `curl --continue-at -` 在这个代理下**完全不起作用**（文件不增长）。

因此 `scripts/fetch-boost.ps1` 现在是自校验的：

1. 每轮用 `curl -r from-to -w '%{http_code} %{size_download}'` 抓取；
2. **只接受 `206 Partial Content`**，否则丢弃该轮响应、不追加；
3. 追加后立刻检查 xz magic（`fd 37 7a 58 5a 00`），几秒内就能发现错位，而不是下完 89 MB 才发现；
4. 每轮都是有限的（`--max-time`），进程被杀也只损失一轮。

这套校验已经实测有效：`finish-boost.ps1` 看门狗正是靠第 3 条在第一轮尝试结束时拦住了损坏文件。

### 端口为绕开 Boost 而做的额外替换（可在无 Boost 时先行验证）

| 上游文件 | 端口实现 | 原因 |
|---|---|---|
| `libaegisub/ass/time.cpp` | `port/time_ohos.cpp` | 上游仅为两次 `printf` 格式化而引入 `<libaegisub/format.h>`（Boost.Interprocess）；`agi::Time` 是内核最先用到的类型，去掉这条依赖让核心可在无 Boost 时先行编译 |
| `libaegisub/include/libaegisub/util.h` | `port/libaegisub/util.h` | 上游结尾依赖 `boost::irange`；改为等价的最小整数区间视图 |
| `libaegisub/include/libaegisub/log.h` | `port/libaegisub/log.h` | 去掉异步 `dispatch::Queue` 依赖（见 §4） |
| `libaegisub/include/libaegisub/unicode.h` | `port/libaegisub/unicode.h` | 用 ICU C API 实现 `BreakIterator`（见 §4） |
| `libaegisub/common/util.cpp` | `port/util_ohos.cpp` | 去掉 Boost.Locale 与 `icu::CaseMap`，改用 `u_strFoldCase` / `u_strToLower` / `u_strToUpper` |
| `libaegisub/common/karaoke_matcher.cpp` | `port/karaoke_matcher_ohos.cpp`（生成） | `icu::Collator` → `ucol_strcollUTF8` |
| `libaegisub/unix/util.cpp` | `port/util_ohos.cpp`（同一文件） | 上游端口版 `util.cpp` 同时定义了 `SetThreadName`/`sleep_for`；因 `time_ohos.cpp` 与探针都不再包含上游 `util.cpp`，这两个函数并入端口实现，避免重复定义 |

其中前四项是**真实减少 Boost 依赖面**的改动：`time.cpp` + `util.h` + `log.h` + `unicode.h` 之后，
端口的核心文件与 `probe-native.ps1` 都不再需要 Boost，因此工具链验证可以在 Boost 到位前完成。

---

## 10. 合法性与署名

Aegisub 使用 **BSD-3-Clause** 许可，允许再分发与修改，条件是保留版权声明与免责声明。本工程：

- 未修改上游任何文件；所有 OHOS 适配都在 `native/compat/`、`native/port/` 中，生成副本带注释；
- 上游源码由 `scripts/sync-upstream.ps1` 从用户本地树同步（不入库，见 `.gitignore`）；
- 分发 HAP 时须随包附上 `LICENCE`，并在应用"关于"页声明基于 Aegisub 3.5.0。
