<p align="center">
  <img src="docs/readme/overview.jpg" alt="AmiPixelShop running at 1920x1080 on a PiStorm Amiga 500" width="800">
</p>

<h1 align="center">AmiPixelShop</h1>

<p align="center">
  <b>A modern, layer-based image editor for the Amiga.</b><br>
  Native AmigaOS 3.2 &middot; RTG &middot; written in C and 68k assembler<br><br>
  <img src="https://img.shields.io/badge/status-early%20beta-orange" alt="Early beta">
  <img src="https://img.shields.io/badge/AmigaOS-3.2-blue" alt="AmigaOS 3.2">
  <img src="https://img.shields.io/badge/CPU-PiStorm%20%2F%2068040%20JIT-informational" alt="PiStorm">
  <img src="https://img.shields.io/badge/license-MIT-green" alt="MIT License">
</p>

---

Everyone is talking about **PhotoCraft**-style image editing - full-featured layer editors are available
on just about every platform today. Now the Amiga gets one too.

AmiPixelShop is **not a port and nothing was reverse-engineered**. It is written from scratch,
natively for the Amiga: plain **C and 68k assembler** - no Rust, no emulation layers, no runtime.
It opens its own RTG screen and draws everything itself, tuned for speed up to 2560&times;1600.

I am a professional art designer, and my goal is to rebuild the tools I use every day as faithfully
as the Amiga allows. Development is done with the help of **Claude** (Anthropic).

> **Early beta - testers wanted!**
> There are certainly still plenty of bugs. Please report anything you find through
> [GitHub Issues](https://github.com/radi7777/AmiPixelShop/issues) - every report helps.

## Features

| | |
|---|---|
| **AI** | Generative Fill with a text prompt, Remove (button or brush), Extend / outpainting, Select Subject, Remove Background - variants and Generate again, via OpenRouter directly from the Amiga (AmiSSL) |
| **Layers** | Up to 64 layers, 25 blend modes, opacity & fill, locks, groups (pass through / isolated), multi-selection, drag &amp; drop (also onto the trash), Align/Distribute, Hide/Lock several layers, Smart Objects from PSD (transform without quality loss) |
| **Masks** | Layer and group masks (linked masks follow move and transform), clipping masks (also with a group as base) |
| **Adjustments** | Levels with histogram, draggable sliders, Auto and per-channel R/G/B; Curves with histogram; Brightness/Contrast, Exposure, Vibrance, Hue/Saturation, Color Balance, Black & White, Photo Filter, Channel Mixer, Selective Color, Gradient Map, Shadows/Highlights, Threshold, Posterize, Equalize, Auto Tone/Contrast/Color, Fade |
| **Non-destructive** | Fill layers (solid color, gradient), adjustment layers (Levels, Curves, Hue/Saturation, ...), layer styles (Drop Shadow, Outer Glow, Stroke, Inner Shadow, Inner Glow, Bevel & Emboss, Satin, Color and Gradient Overlay; copy/paste, hide all), live Properties panel |
| **Painting** | Brush, Pencil and Color Replacement, Eraser (brush, pencil, Magic Eraser, Background Eraser), Clone Stamp, Pattern Stamp (Edit > Define Pattern), History Brush, Spot Healing, Healing Brush, Patch, Red Eye, Blur/Sharpen/Smudge, Dodge/Burn/Sponge, Gradient, Paint Bucket, Shapes (rectangle, rounded rectangle, ellipse, polygon, line) |
| **Selections** | Marquee, Single Row/Column Marquee, Selection Brush, Type Mask, Lasso, Polygonal Lasso, Magnetic Lasso, Quick Selection, Magic Wand, Color Range, Grow, Similar, Feather, Expand/Contract, Border, Smooth, Save/Load Selection (kept in .aps), Paste in Place, Paste Into, Quick Mask (Q: paint the selection, red overlay), Transform Selection (scale, rotate, distort, perspective, warp) |
| **Type** | TrueType/OpenType text that stays editable - also when rotated, flipped or transformed - alignment, tracking, leading, anti-aliasing |
| **Paths** | Pen tool with Bezier curves, Paths panel - make selection, fill, stroke; undoable and saved |
| **Transform** | Free Transform, Distort, Perspective, Warp, Crop, Image/Canvas Size, Image Rotation, Trim, Reveal All, Ruler Tool (measure, Straighten), Color Sampler (4 points) |
| **Filters** | Liquify, Gaussian, Box, Motion & Radial Blur, Blur/Blur More, Average, Unsharp Mask, Sharpen, Median, Despeckle, Dust & Scratches, Add Noise, Twirl, Pinch, Spherize, Ripple, Wave, Polar Coordinates, Clouds, Difference Clouds, Emboss, Find Edges, Oil Paint, Wind, Diffuse, Solarize, High Pass, Minimum, Maximum, Offset, Mosaic, Crystallize |
| **ARexx** | Port `AMIPIXELSHOP`: OPEN, SAVE, NEW, CLOSE, QUIT, MENU "Filter/Blur/Gaussian Blur" (any menu item), UNDO, REDO, SELECT x y w h, SELECTALL, DESELECT, FGCOLOR, BGCOLOR, INFO, DOCUMENT, VERSION, TOFRONT, TOBACK, HELP |
| **Workflow** | Undo/Redo with History panel and History Brush, multiple documents, Open Recent, own RTG screen or window on the Workbench, native Amiga menus, Auto-Select move tool, rulers and guides with snapping, customizable toolbar, tooltips, built-in update from GitHub |
| **Amiga colors** | Reduce Colors with live preview: optimized palettes (24 bit, OCS 12 bit, MagicWB, grayscale), 2-256 colors, EHB, HAM6, HAM8, Floyd-Steinberg / Atkinson / ordered dithering; New Document presets for all classic Amiga screen modes |
| **Files** | Native `.aps` (keeps everything), layered `.psd` import (layer styles, adjustment and fill layers, Smart Objects), IFF ILBM import and export (EHB, HAM, 24 bit, palette and mode kept), PNG, JPEG, plus all formats your datatypes can read |

## Requirements

- **PiStorm** with Emu68 (JIT-emulated 68040 + FPU) - this is the target platform
- *Maybe:* a real 68060 with FPU and RTG (untested, will be slow at high resolutions)
- **AmigaOS 3.2**
- **RTG** (Picasso96 / P96) with a 24 or 32 bit screen mode, 1024&times;600 up to 2560&times;1600.
  Without Picasso96 it falls back to CyberGraphX (`cybergraphics.library`), e.g. on MorphOS - untested there
- 128 MB Fast RAM or more
- *For the AI features:* Roadshow, AmiSSL v5 and an OpenRouter API key

**Tested on:** Amiga 500 + PiStorm (Raspberry Pi 3A+, Emu68), AmigaOS 3.2.3, P96.

Classic 68000-68030 machines and AGA/ECS screens are **not** supported.

## Getting started

1. Download the latest archive from [Releases](https://github.com/radi7777/AmiPixelShop/releases) (also on Aminet).
2. Unpack it, e.g. to `Work:`, and start `AmiPixelShop`.
3. Choose a screen mode on the first start.

**Instructions:** the AmigaGuide [`docs/AmiPixelShop.guide`](docs/AmiPixelShop.guide) (English) and
[`docs/AmiPixelShop_DE.guide`](docs/AmiPixelShop_DE.guide) (German) are included in the archive.
In the program: **Help > User Guide** or the Help key (opens MultiView; German when the Workbench
language is German).

## Building from source

Cross-compiled on macOS/Linux with [bebbo's amiga-gcc](https://github.com/bebbo/amiga-gcc) and vasm:

```sh
make            # produces build/AmiPixelShop
```

Notes: compile with `-m68040 -m68881` and link with `-mcpu=68020 -m68881` (see `Makefile`) -
otherwise the math library goes through the Amiga math libraries and clobbers the FPU registers.

## Reporting bugs

Please open an [issue](https://github.com/radi7777/AmiPixelShop/issues) and include:

- what you did and what happened
- your setup: PiStorm model, Emu68 version, AmigaOS version, screen mode, RAM
- a screenshot or the image, if possible

## License

AmiPixelShop is released under the [MIT License](LICENSE).

Third-party code: [stb](https://github.com/nothings/stb) (stb_image, stb_image_write, stb_truetype -
Public Domain / MIT), [zlib](https://zlib.net) (zlib License) and [TweetNaCl](https://tweetnacl.cr.yp.to) (Public Domain, update signatures). Interface font: Open Sans (Apache License 2.0).
Tool icons: from [PhotoCraft](https://github.com/storytold/photocraft) - [Lucide](https://lucide.dev) (ISC) and
drawings by the PhotoCraft / Craft contributors (MIT); details in [assets/icons/ATTRIBUTION.md](assets/icons/ATTRIBUTION.md).

AmiPixelShop is an independent project and is not affiliated with any other software or vendor.
All trademarks belong to their respective owners.
