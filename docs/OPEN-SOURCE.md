# 幕刻 1.3.0：对应源码与静态重链接

项目：[qiorz/aegisub-ohos](https://github.com/qiorz/aegisub-ohos)。版权清单见 [NOTICE](../NOTICE)，许可全文见 [应用内文本](../entry/src/main/resources/rawfile/licenses.txt)。代码许可不适用于示例视频。

## 发布要求

`libaegisub_ohos.so` 静态链接 GNU FriBidi 1.0.17。采用 LGPL 2.1 第 6(a) 条的**完整源码**方案，不依赖系统动态替换或只提供上游网址。允许为自用修改作品，并为调试这些修改进行逆向工程。分发时不得另加相冲突的限制。

- 每次发行须随二进制一并提供可机读的完整对应源码；下载分发按第 6(d) 条在同一指定地点提供同等访问。商店若无法满足，先核实其他合法履行方式再分发，不能把仓库首页视为已履行。
- 包括当前完整应用工程、资源、`native` 下本版内核与移植文件（含被忽略的 `core` 和整个 `libaegisub`）、`third_party/boost/boost`、下表四个源码包、`scripts`（含 `vendor`）、文档与全部版权许可。保留 Boost 头文件的原声明及 BSL 全文。不要仅用默认 Git 源码快照，不提供私钥、证书、个人配置或设备信息。
- 记录实际 SDK、构建工具、目标 ABI 和对应源码校验值；每种发布架构须从解包副本验证修改 FriBidi 后可重新链接。若缺少构建所需源码或脚本，应先补齐。修改库原文件须在文件中显著注明修改及日期并按 LGPL 提供。

## 原生依赖

以下 SHA-256 针对本版 `native/third_party/` 的本地归档，并非上游签名。四包内的常规文件与核对时的本地解压树逐项一致。解压保留顶层目录；勿混入旧版 1.0.10。

| 本地文件 / 上游 | SHA-256 |
| --- | --- |
| [freetype-2.14.3.tar.gz](https://github.com/freetype/freetype/archive/refs/tags/VER-2-14-3.tar.gz) | `DC49DE6B01A266EEF4876A4DD34D9842C475D3E28FF2EFF63BD2FB760AB56261` |
| [harfbuzz-14.5.1.tar.gz](https://github.com/harfbuzz/harfbuzz/archive/refs/tags/14.5.1.tar.gz) | `A058FF4C32DAD1E163CD62DCE4BCA81035F7FBC060BC52FC97F6079C4446EC44` |
| [fribidi-1.0.17.tar.gz](https://github.com/fribidi/fribidi/tree/v1.0.17) | `AB015BB040B2FF4BF815813C21948947DAD1E0186473359E99A8881C79878D5D` |
| [libass-0.17.5.tar.xz](https://github.com/libass/libass/releases/download/0.17.5/libass-0.17.5.tar.xz) | `2DCA25C0E0C837DDF00B52011B3F82CAC1E4DDD3AD018227806B0C2288864ACC` |

[Aegisub 3.5.0](https://github.com/TypesettingTools/Aegisub/tree/v3.5.0) 与 [Boost 1.83.0](https://archives.boost.io/release/1.83.0/source/) 是来源参考。使用对应源码包中的实际文件；不要用同步脚本覆盖已经适配的源码。

## 还原及重链接

Windows，PowerShell 7、Python 3.11+、tar 和工程匹配的 DevEco Studio / HarmonyOS SDK。以下在全新解包的工程根目录执行；`OHOS_SDK_ROOT` 设为包含 `native` 子目录的 `openharmony` 绝对路径。先核对上表散列。若已提供完整解压树，跳过解压。

```powershell
$ErrorActionPreference = 'Stop'
$d = 'native/third_party'
foreach ($a in 'freetype-2.14.3.tar.gz','harfbuzz-14.5.1.tar.gz','fribidi-1.0.17.tar.gz','libass-0.17.5.tar.xz') {
  # Windows 无需为 HarfBuzz 的文档别名启用符号链接；原始归档和目标文档均完整保留。
  tar -xf "$d/$a" --exclude="harfbuzz-14.5.1/CLAUDE.md" -C $d
  if ($LASTEXITCODE) { throw "解压失败：$a" }
}
Copy-Item 'scripts/vendor/*' -Destination $d -Recurse -Force
$f = "$d/fribidi-1.0.17"
python scripts/gen-fribidi-bidi-table.py $f "$f/lib/bidi-type.tab.i" "$f/gen.tab/unidata"
if ($LASTEXITCODE) { throw 'bidi table' }
python scripts/gen-fribidi-aux-tables.py $f "$f/lib"
if ($LASTEXITCODE) { throw 'aux tables' }
```

覆盖层提供两个 CMake 入口、两个 OHOS 工程、配置头和 `arabic-shaping.tab.i`。第一个生成器第二参数是**输出文件**，不是目录；第二个只输出另外四张表，不调用其 `arabic_shaping` 函数。表与版本头匹配所附 Unicode 18.0.0 数据。更换数据时应同步重制所有表和版本头。

现在可以修改 `$f/lib` 内的 FriBidi 源码（保持接口兼容）。如改构建配置，请同时修改会重写配置头的 CMake 定义。每个实际发布 ABI 分别执行下列步骤：

```powershell
$arch = 'arm64-v8a'  # 按实际目标选择，另可用 x86_64
$sdk = $env:OHOS_SDK_ROOT
if (!$sdk -or !(Test-Path "$sdk/native/build/cmake/ohos.toolchain.cmake")) { throw 'OHOS_SDK_ROOT' }
foreach ($lib in 'freetype','harfbuzz','fribidi','libass','native') {
  pwsh -NoProfile -File "scripts/build-$lib.ps1" -Arch $arch -SdkPath $sdk
  if ($LASTEXITCODE) { throw "构建失败：$lib" }
}
```

检查 `native/third_party/build/fribidi/<ABI>/libfribidi.a` 和 `native/build/<ABI>/libaegisub_ohos.so` 的重建记录。若要使用修改版应用，保留刚生成的静态库，在 DevEco Studio 中打开同一工程，选择匹配架构并重新构建 entry；其 CMake 桥会重新链接原生模块。用自己的开发签名测试，无需发行者密钥。不要复用旧的应用原生缓存。
