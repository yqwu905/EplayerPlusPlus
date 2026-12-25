# ImageCompare

[English](README.md) | 简体中文

跨平台桌面工具，**并排浏览、逐像素对比多个图片文件夹**。基于 Qt 6 与 C++17。

[![Build & Release](https://github.com/yqwu905/EplayerPlusPlus/actions/workflows/release.yml/badge.svg)](https://github.com/yqwu905/EplayerPlusPlus/actions/workflows/release.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![Latest release](https://img.shields.io/github/v/release/yqwu905/EplayerPlusPlus)](https://github.com/yqwu905/EplayerPlusPlus/releases/latest)

## 功能

- **SSH 看图** — 快速滚动时暂停请求缩略图，停下后加载可见区域。翻页时后台准备下一组原图。默认最多在本地缓存 10 GiB 未加密的远程原图。在「设置 → 缓存」将上限设为 0 并点击「应用上限」可关闭，已有文件请点「清理 SSH 原图」删除。
- **本地视频对比** —— 切到「视频对比」，从左侧添加文件夹后并排列出，单击 MP4 或 M4V 缩略图选片，Ctrl+单击同行选片，Alt+单击按文件名匹配。顶部栏控制播放、倍速和进度，拖动进度条时同步预览。↑ / ↓ 切换上一个或下一个，F11 全屏对比。选中一路画面后，点顶部栏的「单路全屏」单独播放。
- **任意多个文件夹并排浏览** —— 每个文件夹显示为一列可上下滚动的缩略图，跨列对齐方便对比；超过可视宽度后横向滚动，不再限制为 6 个。
- **按列搜索文件名** —— 点击搜索框旁的「全部列」，按列号和文件夹名勾选一列或多列。再次点击「全部列」恢复全列搜索。分类筛选仍作用于所有列。
- **四种选图方式**
  - **单击** —— 仅选中当前列的一张图。
  - **Ctrl + 单击** —— 选中当前图，以及其他列中相同**索引**位置的图。
  - **Alt + 单击** —— 选中当前图，以及其他列中相同**文件名**的图。
  - **Shift + 单击** —— 以当前图为基准，在其他每列选中**内容最相似**的一张图。也可右键单击缩略图，选择「按图片内容匹配其他列」。按 ↑ / ↓ 切换基准图并重新匹配。
- **逐像素容差差异图** —— 在任意两张选中图之间生成可视化差异：差值超过阈值的像素涂红、低于阈值涂蓝、完全相同则灰度化。阈值通过工具栏滑动条实时调节。
- **醒目的名称标注** —— 打开工具栏的“名称标注”后，每张对比图片顶部会用红色大字显示其文件夹名或自定义名称，开关状态会自动记忆。
- **A / B / C / D / E / F 标记** —— 标记数据持久化在源文件夹**之外**，因此只读或共享文件夹也能正常打标；后台异步写入"日志 + 快照"，崩溃也不丢标记。
- **文件夹列表持久化** —— 关闭后再启动自动恢复，基于 `QSettings`。
- **Fluent 2 风格** —— 自定义样式表全局应用，三平台外观一致。

## 按图片内容匹配

按住 Shift 单击基准图，其他每列会选中最相似的一张。按 ↑ / ↓ 切换基准图。普通单击可恢复独立选图。

在「设置 → 图片匹配」中选择策略。保存后会用同一张基准图重新匹配，底部会显示当前策略。

- **颜色与结构**（默认）比较对应位置的颜色、透明度和明暗结构，适合同一画面的不同版本。
- **颜色直方图**比较整张图的颜色和透明度分布，忽略位置。它计算量更小，也容易把配色相同、布局不同的图片匹配到一起。

每列只在当前搜索和分类筛选结果中匹配，包括滚动区域外的图片。文件名搜索仅作用于勾选的列。修改搜索条件后，只要基准图仍在结果中，就会重新匹配。相似度相同时选排在最前的一张，整列没有可读图片时留空。

首次匹配会在后台读取候选图，底部显示进度。两种策略共用图片特征。浏览 SSH 目录时，程序会在翻页间隙利用已有特征预测下一组匹配，并沿翻页方向预读一组原图。

## 用链接打开图片对比

选好图片后，点击工具栏的 **复制对比链接**。窗口较窄时可在更多菜单中找到它。点击链接会启动或唤起 ImageCompare，切换到图片对比页，按链接顺序打开各列并滚动到指定图片。也可以在左侧路径栏粘贴链接后按 Enter。

Windows 安装版会自动注册协议。macOS 请把应用移到“应用程序”文件夹并运行一次。Linux 和 Windows 便携版请在 **设置 → 对比链接** 中点击 **注册对比链接**。移动程序后可重新注册。

在两个目录中对比同名图片可以共用一个 `image` 参数。

```text
imagecompare://compare?dir=/data/reference&dir=ssh://gpu/~/results&image=001.png
```

不同图片按 `dir` 和 `image` 各自的出现顺序一一对应。相同目录也可以打开多列。

```text
imagecompare://compare?dir=C:/images&image=before.png&dir=C:/images&image=after.png
```

- `dir` 使用本地绝对路径或 `ssh://服务器/目录`。请在接收端预先添加 SSH 服务器。可用服务器名称、SSH Config 别名、主机名或配置 ID 唯一匹配，认证沿用本机设置。
- `image` 使用目录内的完整文件名，区分大小写。省略时只打开目录。逐列指定时，`image=` 可留空一列。缺图时该列会显示提示。
- 手写链接时对参数值按 UTF-8 做百分号编码。空格用 `%20`，`&` 用 `%26`，`#` 用 `%23`。链接包含目录和文件名，接收端需要有对应的访问权限。

## 下载

Windows / macOS / Linux 三平台的安装包与便携包发布在 [Releases 页面](https://github.com/yqwu905/EplayerPlusPlus/releases/latest)：

| 平台 | 文件 |
|---|---|
| Windows 10 / 11 (x64) | `ImageCompare-windows-x64-installer.exe`（Inno Setup 安装版）或 `ImageCompare-windows-x64.zip`（绿色版） |
| macOS 12+ (x64) | `ImageCompare-macos-x64.dmg` |
| Linux (x64) | `ImageCompare-linux-x64.AppImage` 或 `ImageCompare-linux-x64.tar.gz`（解压后运行 `run-imagecompare`） |

## 从源码构建

依赖：**Qt 6.7+**（含 `qtimageformats` 和 `qtmultimedia` 模块）、**CMake 3.20+**、C++17 编译器（MSVC 2019+ / AppleClang 14+ / GCC 11+ / Clang 14+）。

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

运行：

```bash
./build/src/ImageCompare              # Linux
open ./build/src/ImageCompare.app     # macOS
./build/src/Release/ImageCompare.exe  # Windows (MSVC)
```

运行单元测试（CTest，headless 通过 `QT_QPA_PLATFORM=offscreen`）：

```bash
ctest --test-dir build --output-on-failure --timeout 120
```

## 架构

代码分层 `utils → services/models → widgets → app`。四个跨组件服务（`SettingsManager`、`CompareSession`、`ImageLoader`、`ImageMarkManager`）由 `MainWindow` 持有，通过构造函数/setter 注入到各面板——没有全局变量，没有单例。详细架构见面向贡献者的 [CLAUDE.md](CLAUDE.md)。

UI 自左向右三栏：`FolderPanel`（文件夹树） → `BrowsePanel`（每个对比文件夹一列缩略图，必要时横向滚动） → `ComparePanel`（选中图片的网格视图 + 用于交换/容差对比的箭头覆盖层）。

## 贡献

欢迎在 [GitHub](https://github.com/yqwu905/EplayerPlusPlus) 提交 issue 或 PR。新增组件需配套提交 `tests/tst_*.cpp` 单元测试，开发工作流详见 [CLAUDE.md](CLAUDE.md)。

## License

本项目采用 **MIT License**，全文见 [LICENSE](LICENSE)。
