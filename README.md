# Aegisub on HarmonyOS

把 [Aegisub](https://aegisub.org/)（BSD-3-Clause）的字幕内核移植到 HarmonyOS NEXT / OpenHarmony，
并用 ArkTS + ArkUI 重写界面。

**核心判断**：Aegisub = `libaegisub`（14k 行，零 wxWidgets）+ `src/`（67k 行，深度绑定 wxWidgets 3.2）。
HarmonyOS 没有 wxWidgets 后端，因此 **UI 只能重写，内核可以直接复用**。本仓库就是这条路线的工作实现。

- 可行性评估、依赖矩阵、分阶段工作量 → [docs/PORTING.md](docs/PORTING.md)
- 设计决策与 wxWidgets 替代方案 → [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)

---

## 当前状态

**已在 HarmonyOS 2in1 模拟器上完整跑通**（`MateBook Pro`，x86_64，HarmonyOS 7.0.0 / API 26）：

- 原生内核产出 arm64-v8a 与 x86_64 两种 ABI 的 `libaegisub_ohos.so`
- 设备上运行 **220 项**字幕内核与 UI 行为检查，**全部通过**
- HAP 本地签名 → 安装 → 启动成功，**ArkTS 通过 NAPI 加载内核并读到版本号**

```
A0a361/Aegisub: [agi/options] New Options object
A0a361/Aegisub: [agi/io/open/file] "/data/storage/el2/base/haps/entry/files/aegisub/config.json"
A0a361/Aegisub: Aegisub core 3.5.0-ohos.1 ready     <- 由 ArkTS 的 core.version 打印
A0a361/Aegisub: content loaded
```

界面截图：[docs/screenshots/app-running.jpeg](docs/screenshots/app-running.jpeg)

| 能力 | 状态 |
|---|---|
| ASS / SSA / SRT / MicroDVD / Encore / TranStation / TXT 解析 | ✅ 复用上游解析器，设备上验证 |
| 编码自动识别（UTF-8/16/32 BOM、GB18030 等经 iconv） | ✅ 设备上验证 5 种编码 |
| AssFile / AssDialogue / AssStyle / AssOverride 内存模型 | ✅ 上游原样编译 |
| 行级编辑、增删行、平移/缩放时间、排序、去标签、合并/拆分 | ✅ 设备上验证 |
| 字符统计（自实现的字素簇切分，见下） | ✅ 设备上验证 |
| 序列化到内存 / 文件（含 SRT 导出） | ✅ 设备上验证 |
| NAPI 模块（24 个导出函数）+ ArkTS 门面（含撤销/重做） | ✅ HAP 中验证加载 |
| 多选、剪贴板、查找替换、样式管理器、时间轴工具 | ✅ 内核 92 项检查 + UI 截图 |
| **标签高亮编辑器**（复用上游词法，非重写） | ✅ 内核 75 项检查 + 换算自检 8/8 |
| 视频预览、音频波形、字幕渲染预览、自动化脚本 | ⏳ P2–P4 |

> **一条命令复现全部设备验证**：
> ```powershell
> powershell -ExecutionPolicy Bypass -File scripts/device-verify.ps1
> ```
> 它会构建 → 跑设备探针 → 跑内核端到端检查 → 打包 → 签名 → 安装 → 启动 → 读 hilog → 截图 → 给出结论。

### 一个必须知道的平台事实

**HarmonyOS 打包的 ICU 没有断字（break iteration）数据。** 设备实测：`ubrk_open()` 对
character/word/line/sentence 全部返回 `U_MISSING_RESOURCE_ERROR`，连 `root` locale 也是；
而 `u_charType`、大小写折叠、转换器都正常工作。

所以端口**自己实现了 UAX #29 的扩展字素簇切分**（`native/port/unicode_ohos.cpp`），
字符统计与卡拉OK匹配都基于它，设备上已验证：组合符号、中文、ZWJ emoji 序列、CRLF 均正确。

逐项证据与 15+ 个构建/运行期问题的根因见 [docs/STATUS.md](docs/STATUS.md)。

---

## 目录结构

```
aegisub-ohos/
├── native/
│   ├── CMakeLists.txt       交叉编译入口（aegisub_core → libaegisub_ohos.so）
│   ├── compat/incl/         wxWidgets 兼容层（约 700 行，只覆盖非 GUI 需求）
│   ├── port/                OHOS 替换实现（日志、编码检测、内存读取、序列化、生成副本）
│   ├── api/                 扁平 C ABI + NAPI 模块
│   ├── libaegisub/ core/    ← 由 scripts/sync-upstream.ps1 从上游同步
│   └── probe/               工具链与兼容层冒烟测试
├── entry/                   DevEco 模块：ArkTS 前端 + 原生构建桥
├── scripts/                 依赖获取、上游同步、副本生成、构建、冒烟测试
└── docs/                    移植评估与架构说明
```

---

## 快速开始

前置：DevEco Studio（自带 OHOS SDK、CMake 3.28、Ninja），以及一份 Aegisub 3.5.0 源码树。

```powershell
# 1) Boost 头文件
#    本机对 boost.org / raw.githubusercontent.com 不可达，只能走 GitHub 代理
#    （约 40-70 KB/s，89.5 MB 需 30-40 分钟）。脚本是"带响应校验的续传"：
#    只接受 HTTP 206，并在写入后立即校验 xz magic，可安全中断/重跑。
powershell -ExecutionPolicy Bypass -File scripts/fetch-boost.ps1
#    想让它无人值守跑完，另开一个窗口放看门狗：
#    powershell -ExecutionPolicy Bypass -File scripts/finish-boost.ps1

# 2) 同步上游源码（默认从 C:\Users\<你>\Downloads\Aegisub-3.5.0\Aegisub-3.5.0 读取）
powershell -ExecutionPolicy Bypass -File scripts/sync-upstream.ps1
#    自定义路径： -Source "D:\src\Aegisub-3.5.0"

# 3) 生成最小改动副本（ass_file.cpp / ass_style.cpp / ass_file.h）
powershell -ExecutionPolicy Bypass -File scripts/gen-forks.ps1

# 4) 工具链与兼容层冒烟测试（不依赖 Boost 的部分先跑通）
powershell -ExecutionPolicy Bypass -File scripts/probe-native.ps1

# 5) 构建原生内核
powershell -ExecutionPolicy Bypass -File scripts/build-native.ps1
#    -> native/build/arm64-v8a/libaegisub_ohos.so
#    -> native/build/arm64-v8a/libaegisub_core.a

# 6) DevEco Studio 打开本目录 → 签名 → 运行到设备/模拟器
```

---

## 原生接口速览

ArkTS 侧：

```typescript
import { AegisubCore } from './core/AegisubCore';

const core = AegisubCore.instance();
core.openFile('/data/.../subtitle.ass');   // 自动识别编码
core.setLineText(0, '{\\i1}Hello{\\i0}');
core.shiftTimes(500);
core.stripTags();
core.save();                               // 或 save('.../out.srt')
const s = core.summary();                  // 行数、样式数、字符数、分辨率
```

C 侧（`native/api/agi_core_c_api.h`）：`agi_doc_load` / `agi_doc_line_set_text` /
`agi_doc_shift_times` / `agi_doc_serialize` / … 全部为不透明句柄 + POD 结构体，
异常一律转成状态码，绝不跨边界抛出。

---

## 许可

Aegisub 采用 BSD-3-Clause。本仓库的适配层同样采用 BSD-3-Clause；上游源码由脚本从本地
源码树同步，不随本仓库分发。发布 HAP 时须随包附带 Aegisub 的 `LICENCE` 并在"关于"页署名。
