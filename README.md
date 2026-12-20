# bowsers_image_viewer

A simple image viewer built with **C++23** and **[Slint](https://slint.dev/)**

![Screenshot](screenshots/screenshot.png)

## Download

**<https://github.com/Bowserinator/bowsers-image-viewer/releases>** (Windows 64-bit zip/installer, Linux 64-bit)

## Features

- Opens images and videos (svg, webp, avif, jxl, psd, animated gif, etc...)
- Prev/Next + thumbstrip navigation across a folder **or an archive**
  (`.zip`/`.rar`/`.cbz`/`.cbr`)
- Respects Windows Explorer's folder sort order
- Tabs — open multiple images in one window, with browser-style shortcuts
- Touch screen support: pinch to zoom, drag to pan
- Zoom, thumbnails, sort, tree sidebar, rotate/flip, view metadata
- Black/white/'transparent' background color toggle
- Quick copy to clipboard
- Dark + light mode
- Saves last window size + position + monitor
- Localization in 16 languages! *AI (follows the system language, or set `BIV_LANGUAGE`, e.g. `BIV_LANGUAGE=ja`)
- Split tab view
- Hot reloading
- Recursive search
- Shuffle asnd slideshow
- Can read Clip Studio Paint (csp), Krita (kra) and OpenRaster (ora) files
- Non-destructive image editing (crop, brightness/contrast, HSV, curves, levels, color balance, vibrance, resize) with undo/redo and Save As format conversion

## Features (For Nerds)

- RGBK histogram & Vectorscope
- Async + multithreaded thumbnail and file loading
- Channel/analysis views: `RGB`, single `R`/`G`/`B` channel isolation,
  `Luminance`, `Saturation` (B&W), `Saturation+Hue` (HSV with value pinned to
  50%), and a luminance heatmap overlay (toggleable).
- View alpha channel, and various other image filters
- Pixel-perfect (nearest-neighbor) rendering automatically for any image
  under 64×64 in either dimension; smooth/interpolated otherwise.
    - Toggle between interpolated & pixel-perfect rendering (with optional pixel grid).
- GPU resampling: zoomed-out images are Catmull-Rom filtered on the GPU.
- Tile image: repeat the image endlessly in every direction (useful for tiling textures).
- Hover info: coordinates, RGBA, HCL and hex color of the pixel under the cursor.
- View panoramas (equirectangular, cylindrical or spherical) and globes (equirectangular or mercator)
- Map tiles in metadata view from OpenStreetMap

## Keyboard Shortcuts

- `Left` / `Right` or `PageUp` / `PageDown` — previous / next image
- `Home` / `End` — first / last image
- `Ctrl+O` — open
- `Ctrl+S` — save a copy as (converts format by extension, respects active edits and filters)
- `Ctrl+C` — copy image to clipboard
- `Ctrl+V` — paste an image from the clipboard into a new tab
- `Ctrl+P` — print
- `Esc` or `Ctrl+0` — fit to window
- `0` — zoom to 100%
- `+` / `-` (also `=`, `_`, `Ctrl+=`, `Ctrl+-`, numpad) — zoom in / out around the center of the view
- `F5` — reload the current image from disk (even with hot reloading off)
- `Up` / `Down`, `Shift+Left` / `Shift+Right` — pan when zoomed in
- `s` — start / stop slideshow
- `Ctrl+B` / `Ctrl+Shift+B` — toggle sidebar / thumbstrip
- `Ctrl+D` / `Ctrl+Shift+D` — favorite / filter favorites
- `Ctrl+Shift+C` — copy file path
- `Ctrl+Shift+R` — reveal in file manager
- `f` or `f11`  — fullscreen
- `1` — RGB channel view
- `2` — Luminance channel view
- `3` — Saturation channel view
- `4` — Saturation + Hue channel view
- `5` — Adaptive binaration
- `h` — toggle heatmap
- `d` — toggle hover info (pixel coordinates and color under the cursor)
- `Shift+1` … `Shift+5` — rate the current JPEG 1–5 stars
- `Ctrl+Z` — undo the last image edit or rating change
- `Ctrl+Shift+Z` / `Ctrl+Y` — redo the last undone image edit
- `Ctrl+,` / `Ctrl+.` — rotate left / rotate right
- `r` / `Shift+R` — rotate right / rotate left
- `Ctrl+F` — flip horizontal
- `Ctrl+Shift+F` — flip vertical
- `Space` — play/pause video
- `,` / `.` — previous / next video frame
- `Delete` — delete file (with confirmation by default, sends to trash/recycle bin)

**Tabs:**

- `Ctrl+T` — open a file in a new tab
- `Ctrl+W` / `Ctrl+F4` — close the current tab
- `Ctrl+Shift+T` — reopen the last closed tab
- `Ctrl+Tab` / `Ctrl+Shift+Tab` — next / previous tab (also `Ctrl+PageDown` / `Ctrl+PageUp`)
- `Ctrl+1` … `Ctrl+8` — go to that tab; `Ctrl+9` — go to the last tab
- `Ctrl+Shift+PageUp` / `Ctrl+Shift+PageDown` — move the current tab left / right
- `Ctrl+\` — Split tab
- `Ctrl+Alt+Left` / `Ctrl+Alt+Right` — focus left / right split

## Screenshots

| Screenshot | Description |
|---|---|
| <img src="screenshots/screenshot-metadata.png" width="480"> | Metadata panel with EXIF details and star ratings |
| <img src="screenshots/screenshot-saturation-heatmap.png" width="480"> | Saturation heatmap overlay |
| <img src="screenshots/screenshot-superpixels.png" width="480"> | Example of filter + controls |
| <img src="screenshots/screenshot-tiling.png" width="480"> | Texture tiling mode |
| <img src="screenshots/screenshot-transparent-bg.png" width="480"> | Transparent background checkerboard (options for white/black/checkerboard) |
| <img src="screenshots/screenshot-vectorscope.png" width="480"> | Vectorscope with current color marker |
| <img src="screenshots/screenshot-video.png" width="480"> | Video playback (also works for animated gifs/webp) |
| <img src="screenshots/screenshot-geometa.png" width="480"> | Geo-metadata with map |
| <img src="screenshots/screenshot-globe.png" width="480"> | Globe and panorama view |
| <img src="screenshots/screenshot-split-tabs.png" width="480"> | Split tabs like in vscode |

## Build

Requires: a C++23 compiler (GCC 14+ / Clang 18+ / MSVC 19.38+), CMake 3.25+, a
Rust toolchain (Slint's compiler runs through Cargo), `pkg-config`, and network
access at configure time (CMake FetchContent pulls Slint, stb, miniaudio and
lunasvg).

All features are ON by default, so these system libraries are needed unless you
turn the matching flag off with `-DBIV_ENABLE_<FEATURE>=OFF`:

| Library | Feature | Disable with |
|---|---|---|
| `exiv2` (built with XMP support) | metadata panel and star ratings (always required) | — |
| `libarchive` | ZIP/RAR/CBZ/CBR archives | `-DBIV_ENABLE_ARCHIVES=OFF` |
| `libavif` | AVIF decoding | `-DBIV_ENABLE_AVIF=OFF` |
| `libwebp` + `libwebpdemux` | WebP decoding | `-DBIV_ENABLE_WEBP=OFF` |
| `libjxl` | JPEG XL decoding | `-DBIV_ENABLE_JXL=OFF` |
| FFmpeg ≥ 6.0 (`libavformat` ≥ 60, `libavcodec` ≥ 60, `libavutil`, `libswscale`, `libswresample`) | video / animated GIF playback | `-DBIV_ENABLE_VIDEO=OFF` |

`libjpeg-turbo` and `libpng` are optional: they make JPEG/PNG thumbnails much
faster, and without them thumbnails fall back to a full-size stb_image decode.

```sh
# Debian/Ubuntu
sudo apt install cmake g++ rustc pkg-config libexiv2-dev libarchive-dev \
    libavif-dev libwebp-dev libjxl-dev libjpeg-dev libpng-dev \
    libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev

# Fedora
sudo dnf install cmake gcc-c++ rust pkgconf exiv2-devel libarchive-devel \
    libavif-devel libwebp-devel libjxl-devel libjpeg-turbo-devel libpng-devel ffmpeg-devel

# macOS
brew install cmake rust pkg-config exiv2 libarchive libavif libwebp \
    jpeg-xl ffmpeg libjpeg-turbo libpng
```

```sh
make            # configure + build (CMake FetchContent pulls Slint + stb)
make run ARGS="photo.png"
```

or directly with CMake:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
./build/bowsers_image_viewer path/to/image.png
```

## Packaging

The scripts write their output to `dist/`.

```sh
scripts/build_flatpak.sh     # Flatpak bundle; add --install to install it
scripts/build_packages.sh    # .deb and .rpm; pass `deb` or `rpm` for just one
```

## CLI

```
bowsers_image_viewer [paths...] [--channel MODE] [--fit] [--size WxH] [--jobs N]
```

Options take a separate value, not `=`: use `--channel luma`, not
`--channel=luma`.

- `paths...` — an image, a folder, an archive, or `archive.zip/entry.png` to
  jump straight to one entry inside it. Multiple paths open as tabs.
- `--channel MODE` — initial channel/analysis view: `rgb` (default), `r`, `g`,
  `b`, `luma`, `sathue`, `heatmap`
- `--fit` — start in fit-to-window mode
- `--size WxH` — force the window size (e.g. `--size 1920x1080`)
- `--jobs N` / `-j N` — threads for parallel image processing (default `8`)
- `--version` — print version and exit
- `--help` / `-h` — show usage

Environment variables:

- `BIV_LOG_LEVEL` — minimum log level: `debug`, `info` (default), `warn`,
  `error` or `critical`. `debug` is verbose and prints a warning at startup.
- `BIV_LANGUAGE` — UI language, e.g. `BIV_LANGUAGE=ja`

## Known Issues

- **No drag & drop onto the window.** Slint's default windowing backend (winit)
  never forwards OS drag-and-drop events — only Slint's Qt backend implements
  `DropArea` — so dropping a file on the window does nothing. Use Open
  (`Ctrl+O`), pass paths on the command line, or (on Windows) drop files onto
  the `.exe`/shortcut, which passes them as ordinary command-line arguments.
- **ZH font fallback may not work properly on windows.**: Known slint issue where ZH falls back onto a font that doesn't have the complete chinese character set.