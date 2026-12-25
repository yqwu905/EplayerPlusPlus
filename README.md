# ImageCompare

[简体中文](README.zh-CN.md)

Cross-platform desktop application for browsing and **visually diffing image folders side-by-side**. Built with Qt 6 and C++17.

[![Build & Release](https://github.com/yqwu905/EplayerPlusPlus/actions/workflows/release.yml/badge.svg)](https://github.com/yqwu905/EplayerPlusPlus/actions/workflows/release.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![Latest release](https://img.shields.io/github/v/release/yqwu905/EplayerPlusPlus)](https://github.com/yqwu905/EplayerPlusPlus/releases/latest)

## Features

- **SSH image browsing** — Fast scrolling pauses thumbnail requests. After a selection, the app preloads one group in the direction of travel. Up to 10 GiB of unencrypted originals are cached locally by default. Under Settings → Cache, apply a limit of 0 to disable storage. Clear SSH originals separately to delete existing files.
- **Local video comparison** — switch to the video tab, add folders from the shared sidebar, then select MP4 or M4V thumbnails with the same click, Ctrl+click, and Alt+click gestures as images. Use the top toolbar for playback and live scrubbing, Up or Down to switch clips, or F11 for full-screen comparison. Select a video pane to play that clip alone with the top toolbar’s solo fullscreen command.
- **Side-by-side browse of any number of folders** — each folder becomes a scrollable column of thumbnails, all aligned for visual comparison. Additional folders scroll horizontally instead of being capped.
- **Search filenames by column** — open **全部列** (All columns) next to the search field and check one or more folders by column number. Choose **全部列** again to search every column. The category filter still applies across columns.
- **Four selection modes** for picking what to compare
  - **Click** — select a single image in one column.
  - **Ctrl + click** — select the image and the same-index image in every other column.
  - **Alt + click** — select the image and the same-filename image in every other column.
  - **Shift + click** — select the closest visual match in each other column. You can also right-click a thumbnail and choose **按图片内容匹配其他列**. Use ↑ / ↓ to move through the reference column and match again.
- **Per-pixel tolerance diff overlay** — for any pair of selected images, replace one with a colorized diff: red where the channel delta exceeds the threshold, blue where it is below, desaturated where they match exactly. The threshold is adjustable from a slider in the toolbar.
- **Prominent source-name labels** — enable “名称标注” in the toolbar to show each folder or custom comparison name in large red text above its image. The toggle is remembered across launches.
- **A / B / C / D / E / F marks** persisted **outside** the source folders so read-only or shared folders work, with an automatic journal + snapshot so marks survive crashes.
- **Folder list persistence** — the folders you added are restored on next launch via `QSettings`.
- **Fluent 2 styling** — a custom stylesheet applied globally for a consistent look across Windows, macOS, and Linux.

## Match by image content

Shift + click a reference image to select the closest visual match in each other column. Use ↑ / ↓ to move through the reference column. Click without modifiers to return to independent selection.

Choose a strategy in **Settings → Image matching** (设置 → 图片匹配). Saving applies it to the current reference. The status bar shows the active strategy.

- **Colour and structure** (颜色与结构, default) compares colour, transparency and brightness patterns at corresponding positions. Use it for different versions of the same scene.
- **Colour histogram** (颜色直方图) compares the overall distribution of colour and transparency. It takes fewer operations and can match pictures with similar palettes but different layouts.

Each column searches only rows that pass its filename search and category filters, including off-screen rows. Changing the search repeats matching if the reference remains visible. The first row wins a tie. A column with no readable images stays blank.

The first search reads candidate images in the background and shows progress at the bottom of the window. Both strategies share cached features. When browsing SSH folders, ImageCompare uses these features to predict and prefetch one group of originals in the direction of navigation during pauses.

## Open a comparison link

Select your images and choose **复制对比链接** (Copy comparison link) on the toolbar or in its overflow menu. Opening the link launches or activates ImageCompare, switches to image comparison, and scrolls each column to its image. You can also paste the link into the left path field and press Enter.

The Windows installer registers the protocol. On macOS, move the app to Applications and open it once. On Linux and portable Windows, select **设置 → 对比链接 → 注册对比链接** (Settings → Comparison links → Register). Register again if you move the executable.

Use one `image` parameter to select the same filename in multiple directories.

```text
imagecompare://compare?dir=/data/reference&dir=ssh://gpu/~/results&image=001.png
```

For different images, pair the ordered `dir` and `image` lists. You can repeat a directory to compare two files within it.

```text
imagecompare://compare?dir=C:/images&image=before.png&dir=C:/images&image=after.png
```

- Use an absolute local path or `ssh://server/path` for each `dir`. Configure the SSH server on the receiving machine first. Use a unique saved name, SSH config alias, hostname or server ID. Authentication uses local settings.
- Supply exact, case-sensitive filenames including extensions. Omit `image` to open folders only, or leave an individual `image=` empty in a per-column list. A missing image is flagged in its column.
- Percent-encode UTF-8 query values when building links manually. Use `%20` for spaces, `%26` for `&` and `%23` for `#`. Links contain paths and filenames. Recipients need access to the referenced directories.

## Download

Pre-built installers and portable archives for Windows, macOS, and Linux are published on the [Releases page](https://github.com/yqwu905/EplayerPlusPlus/releases/latest):

| Platform | Artifact |
|---|---|
| Windows 10 / 11 (x64) | `ImageCompare-windows-x64-installer.exe` (Inno Setup) or `ImageCompare-windows-x64.zip` (portable) |
| macOS 12+ (x64) | `ImageCompare-macos-x64.dmg` |
| Linux (x64) | `ImageCompare-linux-x64.AppImage` or `ImageCompare-linux-x64.tar.gz` (extract and run `run-imagecompare`) |

## Build from source

Requirements: **Qt 6.7+** (with the `qtimageformats` and `qtmultimedia` modules) and **CMake 3.20+**. C++17 compiler — MSVC 2019+, AppleClang 14+, or GCC 11+ / Clang 14+.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

Run the app:

```bash
./build/src/ImageCompare              # Linux
open ./build/src/ImageCompare.app     # macOS .app bundle
./build/src/Release/ImageCompare.exe  # Windows MSVC
```

Run the test suite (CTest, headless via `QT_QPA_PLATFORM=offscreen`):

```bash
ctest --test-dir build --output-on-failure --timeout 120
```

## Architecture

The codebase is layered as `utils → services/models → widgets → app`. Cross-cutting services (`SettingsManager`, `CompareSession`, `ImageLoader`, `ImageMarkManager`) are owned by `MainWindow` and injected into panels — no globals, no singletons. See [CLAUDE.md](CLAUDE.md) for a fuller architectural tour intended for contributors.

The UI is three panels (left to right): `FolderPanel` (tree of added folders) → `BrowsePanel` (one scrollable column of thumbnails per folder, horizontally scrollable when needed) → `ComparePanel` (grid of selected images with arrow overlays for swap / tolerance diff).

## Contributing

Issues and pull requests are welcome on [GitHub](https://github.com/yqwu905/EplayerPlusPlus). Every new component is expected to ship with a `tst_*.cpp` under `tests/`; see [CLAUDE.md](CLAUDE.md) for the development workflow.

## License

This project is licensed under the **MIT License** — see [LICENSE](LICENSE) for the full text.
