# P1-3 评估：单控件内高亮编辑

**结论：不做。但理由和我原先以为的不同——而且已经实测过。**

## 原先的假设（来自交接文档）

> ArkUI 的 `TextArea` 不能内嵌 `Span`，所以单控件内高亮需要**自绘文本**
> （`Canvas` + 自实现光标/选择），成本高。

现状确实是左右分栏：左边 `TextArea` 放**原始文本**（用户输入的地方），
右边 `HighlightedText` 放**着色后的同一文本**（`Text() { Span() ... }`，只读）。
两者是独立控件，共享光标、选区、滚动都做不到，只因为都从同一个字符串重建才保持一致。

## 核实结果：假设**不成立**

动手前先查了 SDK，而不是照着假设走：

| API | 版本 | 说明 |
|---|---|---|
| `RichEditor` | **@since 10** | 可编辑的富文本控件 |
| `RichEditorController.addTextSpan(content, { style })` | @since 10 | 逐段插入带样式的文本 |
| `RichEditorTextStyle` | @since 10 | 有 `fontColor` / `fontWeight` / `decoration` |
| `RichEditorStyledStringController` | @since 12 | `setStyledString` / `getStyledString` |
| `onDidChange` / `onCut` / `onCopy` | @since 10-11 | 内容变化与剪切复制拦截 |

**本项目是 API 26，以上全部可用。**
所以"必须自绘文本编辑器"是**错的**——ArkUI 本来就有可编辑的着色文本控件。

我据此写了 `entry/src/main/ets/components/RichHighlightEditor.ets`（复用内核 lexer 的 spans，
通过 `HighlightRuns.ets` 着色），并实例化后**在设备上跑起来**。

## 实测结果（截图：`docs/screenshots/p1-rich-editor-probe.jpeg`）

用 `--ps panel editor --ps editprobe 1` 启动，让新旧两种控件**同屏并列**：

```
+----------------------------+----------------------------+
| TextArea                   | RichEditor（新，单控件）    |
| 原始文本，可编辑            | 同一文本，本应着色          |
|                            |                            |
|                            +----------------------------+
|                            | HighlightedText（原，只读） |
|                            | 同一文本，**正确着色**      |
+----------------------------+----------------------------+
```

- ✅ **组件能构造、能渲染、进程不崩溃、无异常** —— "RichEditor 在鸿蒙上能用"**已证实**
- ❌ **颜色没有出现** —— RichEditor 里的文字是**单色**，
  而紧挨着的只读视图对**同样文本、同样 spans** 着色正确

**所以失败点精确定位在"`addTextSpan` 的样式没有生效"**，而不是控件不可用、
也不是 spans 不对（只读视图用同一份 spans 是对的）。

## 决定：不做，理由如下

1. **原假设的成本估算作废了**（不需要自绘），但**替代方案本身有一处没通**：
   样式不生效。要继续就得先查清 `RichEditorTextStyle` 为什么不生效
   （可能是该样式字段在此版本未接、可能是 `deleteSpans`+`addTextSpan` 的组合问题、
   也可能要改用 `RichEditorStyledStringController` 那条路）。
   **这是未知长度的调查，不是已知成本的工作。**

2. **即使样式通了，还有一个真实风险**：`onCut`/`onCopy` 有 `preventDefault`，
   **但 `onPaste` 没有**。粘贴会绕过 `editBuffer` 改变控件内容，
   而 `commitEdit` 写回的正是 `editBuffer` —— **粘贴后按 Apply 会静默提交粘贴前的文本**。
   要用它当编辑器，必须改成"每次变化都从控件读回文本"。

3. **收益有限**：左右分栏现在**已经可用**，用户能看到带颜色的文本，只是要往上看一眼。
   单控件解决的是"眼睛要在两个框之间移动"，不是功能缺失。

4. **本项目反复的教训是"未就绪要写成未就绪"**。现在它既没通（颜色），
   也不能安全接线（粘贴）。**把它留在原地、把已查明的事实写下来**，
   比接上去然后留下一个会静默丢改动的编辑器好。

## 如果以后要做，起点在这里

- 代码已写好并可运行：`components/RichHighlightEditor.ets`、`core/HighlightRuns.ets`
- 已接入探针：`--ps panel editor --ps editprobe 1`，与只读视图同屏对比
- **第一个要查的问题**：为什么 `addTextSpan` 的 `style.fontColor` 没有生效。
  建议先做一个最小页面：一个 `RichEditor`，两段文字，两种颜色，截图看。
- **接线前必须解决**：`onPaste` 不可拦截 → 改为 `onDidChange` 里从控件读回文本作为唯一真相

## 一条方法论

这一项我**没有**像前三项那样"先写代码再说"。我**先查了 SDK**，
发现原假设错了；**然后写了原型并跑到屏幕上**，发现新方案有一处没通。
两步都很便宜（查文档一次、跑一次探针），却把"需要自绘文本编辑器"这个
**看起来 2 人月的判断**改成了"有个现成控件，但它的样式不生效，且粘贴有坑"。

**如果我照着文档的假设直接开工自绘文本，我会花掉远超这一轮的成本，
去解决一个不存在的问题。**
