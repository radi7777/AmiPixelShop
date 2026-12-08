# Tool icons

The toolbar icons are taken unchanged from the icon sets PhotoCraft uses
(<https://github.com/storytold/photocraft>). `tools/mkicons.py` renders them
into `src/icon_data.h` and `src/icon_ids.h`. `map.txt` lists which file belongs
to which tool, `ui_map.txt` the interface icons (layers panel, menus, tabs) with
their pixel size. The choice follows PhotoCraft's source (tool commands, layers
panel locks and footer).

| Files | Source | License |
|---|---|---|
| `lucide-*.svg` | Lucide icons, <https://github.com/lucide-icons/lucide> (via storytold/craft-libs) | ISC, `LICENSE-lucide.txt` |
| `photocraft-pipette`, `-square-dashed`, `-rectangle-horizontal`, `-type`, `-x` | Lucide icons as shipped in PhotoCraft's `assets/icons` | ISC, `LICENSE-lucide.txt` |
| `photocraft-history-brush.svg` | PhotoCraft contributors, derived from Lucide `brush` | ISC, `LICENSE-lucide.txt` |
| `photocraft-gradient-tool.svg`, `photocraft-selection-brush.svg` | PhotoCraft contributors, original work | MIT, `LICENSE-photocraft-MIT.txt` |
| `phosphor-marquee-row`, `-marquee-column`, `-lasso-magnetic`, `-quick-selection`, `-type-mask`, `-fx`, `-layer-mask`, `-adjustment-layer`, `-clip-below` | Drawings made for the Craft suite in Phosphor's style (storytold/craft-libs `crates/ui-contract/icons/phosphor`) | MIT, `LICENSE-craft-libs-MIT.txt` |

Phosphor's own license is kept as `LICENSE-phosphor.txt`; the stroke-drawn
Phosphor-style files are rendered with stroke width 2 (as Lucide).
