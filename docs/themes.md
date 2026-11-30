# Dashboard themes

The dashboard has a theme engine: one theme holds every visual value the
dashboard uses (background, colours, selection style, corners, font,
icons, clock and the app-artwork wallpaper). You can pick a built-in
preset, change any value with the controller, save the result as a theme
folder, and load theme folders that you or others made on a PC. Nothing
needs recompiling.

The native File Browser, HDD Manager, Text Editor and dialogs follow the
same active theme.

## Built-in theme presets

Launchstation includes **18 selectable theme presets** in the executable.
Find them at **Settings > Appearance > Theme preset**; **Crystal** is
the default. The count comes from the 18 entries in `presets[]` in
`src/dash_themes.c` (`P_COUNT`), which is also what the Settings picker
uses. These are complete, preconfigured dashboard looks, **not 18
separate installed `theme.cfg` folders**. Some presets share background
types but use different colours or menu styling. You can still edit one,
export it, or load additional user-created themes from `THEMES/`.

The 18 preset previews are in the [interface gallery](https://nathanneurotic.github.io/Launchstation/ui-captures.html#themes).
A matching user-facing guide is on the [documentation site](https://nathanneurotic.github.io/Launchstation/themes.html).

| Theme | Background | Look |
|-------|------------|------|
| OSD Classic | System tunnel | Indigo tunnel like the PS2 system menu backdrop with the main menu's clock orbs, OSDSYS highlight blue, accent-bar selection |
| Classic Black | Solid colour | Plain black; the lightest background. Change its colour to get any solid colour |
| PS2 Towers | PS2 towers | Faster drifting/rotating tower field seen from above, blue fog pool, three moving lights |
| PS2 Blue Mist | Blue mist | Midnight blue-to-black gradient with moving translucent blue mist |
| OSD Minimal | Orbit lights | The main menu's seven clock orbs on near black; no panels, selection by text colour only |
| System Clock | Clock ring | System Configuration's twelve-rod clock: the ring turns with the seconds, the current hour's rod is lit and fills with the minutes, the orbs fly inside |
| Memory Card Grid | Memory card grid | Sparse block grid in thin lines |
| Boot Lines | Boot lines | Soft light traces |
| Wireframe Cubes | Wireframe cubes | A few blue wireframe cubes drifting in depth |
| Data Stream | Data stream | Abstract device activity in thin columns |
| Memory Card Blue | Memory card tiles | Muted blue-grey with a tiled memory card motif |
| Brushed Console | Brushed console | Charcoal with a fine matte finish |
| BIOS Blue | Gradient | Clean blue system screen, white text, cyan focus |
| Monochrome | Solid colour | Black, white and grey; only the selection has colour |
| CRT | Gradient + scanlines | Understated scanlines over the background only |
| PSX | Ribbons | Charcoal with silver ribbons |
| **Crystal** (default) | Crystal | The previous dashboard look (crystal towers, stars, glow) with floating tiles, text-colour selection, the Emotion Engine font at 115% and device icons |
| Disc Error Red | Disc error red | Dark red clouds streaming past, a pulsing flare and rotating glass cubes |

### The OSD orbs

OSD Classic, OSD Minimal and System Clock draw the PS2 main menu's orbs as
the clock they are (Sony's patent US 6,693,606 calls them light spots moving
around a sphere). Seven orbs, one per weekday, ride one circle whose plane
slowly tumbles; their light trails show where the circle has been, so the
sphere appears. They follow the console clock: all seven meet in one bright
orb at :00, split into two groups at :30, three at :20 and :40, four at :15
and :45, five at :12, :24, :36 and :48, and six at :10 and :50. The sphere is
small at the top of the hour and grows as the hour goes by. At 0% background
motion the orbs hold still. Low background detail shortens the trails; motion speed does not change their length.

Every background is drawn procedurally from a few GS primitives. None of
them uses or needs Sony BIOS data. The PS2-inspired scenes were designed
from the behaviour documented by the osdbits OSDSYS reverse-engineering
notes: the menu backdrop tunnel, the tower heightfield and its look-down
camera, the illegal-disc clouds, the System Configuration clock ring, and
the colour-swap selection.

## Settings

![Appearance controls and theme preset selection](../docs-site/static/assets/ui/appearance.png)

**Settings > Appearance**

* **Theme preset**: Left/Right switches presets immediately. Press the confirm
  button to open the list: each preset is previewed as you move the
  cursor; confirm keeps it, cancel restores your previous theme (even an
  edited one).
* **Customize theme** opens the theme's customization groups.
* **Screen calibration** contains video mode, X/Y position and screen reset.
* **Background motion**: 0-200% in 10% steps (default 100%). 0% freezes the
  scene, 100% is the normal speed, and 200% doubles it. Old files that stored
  0/1/2 load as 0/50/100%.
* **Background detail**: Low reduces geometry where supported; High (default)
  requests the full scene even with motion frozen at 0%. After six slow frames a temporary performance fallback reduces scene elements (fewer Crystal stars and no full-detail towers) until performance recovers. The motion speed setting remains independent.
* **Menu animation**: 0-200% in 10% steps (default 100%). 0% makes
  transitions instant; larger values keep transitions moving for longer.
* **Panel transparency**: 0-100% transparency of the Panels colour: 0% is
  fully opaque and 100% removes menu panels. Theme files continue to store
  the same opacity byte; existing themes keep their appearance.
* **Control icon backings** (default Off): theme-derived badges behind
  face-button and D-pad symbols and quick-action chips.
* **Theme files & resets** contains import, export, theme name, reset to the
  current preset and restore Crystal.
* **Reset appearance** restores screen calibration, motion, animation and
  Crystal together.

**Theme editor.** Choose a group to open its page; Back returns to the group
list with its previous selection. Every change previews immediately and
participates in the Settings Save/Discard session. Each group ends with *Reset ...*, which
puts that group back to the values of the preset the theme started from.

| Group | Options |
|-------|---------|
| Background | Background type (19, see `background` below), Colour, Second colour, Brightness (10-200 %), CRT scanlines, Wallpaper image... (choosing one switches the type to Wallpaper image) |
| Interface colours | Text, Secondary text, Muted text, Selected text, Accent, Selection (with opacity), Panels (with opacity), Borders (with opacity), Warnings |
| Tiles & menus | Tile style (memory card, rounded, chamfered, floating object, crystal slab), Selection style (solid bar, accent bar, outline, text colour), Corners (square, soft, round), Glow, Section tabs (shown, hidden), Console info on HOME (on, off) |
| Text | Font (Roboto, System), external System font file, Text size (90-115 %), Bold, Text shadow |
| Icons | Icon colour (text colours, accent, monochrome), Default app icon (application, device, initials), Custom app icon image... (up to 128x128) |
| Clock | Clock (off, standard, system), Position (header, footer), Hours (system, 24-hour, 12-hour), Seconds, Date (system, YYYY/MM/DD, MM/DD/YYYY, DD/MM/YYYY, off) |
| Artwork background | App artwork background (off, focused app), Artwork dimming (0-90 %, default 65 %). Enable artwork loading under Settings > Home & applications. |

Motion and animation belong to Appearance. Panel opacity is edited with the
Panels colour under Interface colours (or Appearance > Panel transparency). Group resets only reset that group's
controls; resetting Tiles & menus does not change panel opacity. Clock
format controls are unavailable while the clock is off; artwork-background
controls explain their artwork-loading dependency when unavailable.

### Colour editor

![Colour editor with RGB sliders and palette](../docs-site/static/assets/ui/colour-editor.png)

Any colour row opens the colour editor, drawn next to the live dashboard:

| Button | Action |
|--------|--------|
| Up / Down | Red, Green, Blue, (Opacity), quick picks |
| Left / Right | -1 / +1 (on the quick-pick row: previous / next colour) |
| L1 / R1 (or L2 / R2) | -16 / +16 |
| Confirm | Keep the colour |
| Cancel | Restore the previous colour |

The quick picks are PS2 system-menu colours (OSDSYS highlight blue, its
cyan, the menu indigo, clock-rod blue, disc-error red, the configuration
title yellow...) and neutral greys. Opacity is offered for Selection,
Panels and Borders; a checker board behind the preview shows it.

When you confirm, the theme is checked: a text colour too close to its
background is replaced so the menus stay readable, and a message tells you
when this happened.

## Background, wallpaper and artwork

* **Solid colour / gradient**: *Colour* is the solid colour or the
  gradient top, *Second colour* the gradient bottom.
* **Scenes**: *Colour* tints the scene (tower walls, clouds, lights, grid
  lines...), *Second colour* is its base.
* **Wallpaper image**: pick a PNG with the file picker. It is
  cover-fitted (aspect ratio kept, excess cropped) to the 4:3 screen. When
  the file is missing or cannot be read, the gradient is shown instead.
* **App artwork background**: while an application with artwork is
  focused on HOME or APPS, its artwork is laid over the background,
  cross-faded on focus changes and dimmed by *Artwork dimming*. Artwork
  comes from the existing artwork cache, so nothing extra is loaded and
  applications without artwork just show the theme's background.

### Wallpaper canvas size and starter example

**Use a 4:3 canvas.** Use a **640 × 480 PNG** for detailed wallpaper;
a **320 × 240 PNG** remains a smaller, lower-memory option and is used by the
starter example. Launchstation preserves aspect ratio and center-crops wider
or taller inputs before filling the screen. The decoder now keeps wallpapers
inside a **640 × 512** box, so a 4:3 source can retain **640 × 480** pixels.
It never enlarges a smaller source during decoding. The 640 × 448 logical UI
grid is not the required artwork ratio; the displayed wallpaper targets the
console's 4:3 screen.

![Bundled 320 × 240 wallpaper example](theme-example/background.png)

[View/download the real 320 × 240 PNG](theme-example/background.png) ·
[Matching ready-to-load theme.cfg](theme-example/theme.cfg) ·
[Example folder instructions](theme-example/README.md)

* Keep the central area clear enough for menus, clock text and application
  tiles. Avoid placing important lettering at the extreme edges: CRT overscan
  and screen calibration vary by console and display.
* Use a dark or lower-contrast backdrop for legible text; adjust theme
  *Brightness*, *Panels*, *Text* and *Artwork dimming* separately as needed.
* **Format:** PNG; up to **1.5 MB** and **2048 × 2048** source pixels.
  Decode/texture limits are lower than source-file limits. A non-interlaced
  RGB or indexed PNG at 320 × 240 is a simple reliable choice.
* A 320 × 256 image has a **5:4** aspect ratio, and 320 × 224 is **10:7**:
  both can load but **will be cropped** by the 4:3 cover-fit. A 16:9 image
  also crops at the sides. Avoid those ratios when designing from scratch.

**Use the example:** Copy both files from `docs/theme-example/` to a single
folder under `THEMES/` alongside the Launchstation ELF, such as
`mass:/APPS/Launchstation/THEMES/WallpaperExample/`. Then choose
**Settings > Appearance > Theme files & resets > Load theme from folder...**
and select that folder. Save the Settings changes to keep the theme. Or
choose **Settings > Appearance > Customize theme > Background > Wallpaper
image...** to select your own PNG without importing an entire theme.

**Important configuration distinction:** `background = image` plus
`image = background.png` selects the static theme wallpaper;
`wallpaper = focused` instead overlays focused application cover artwork.
The sample uses `wallpaper = off` so its static background stays visible.

## Fonts

* **Roboto** (default): the bundled smooth proportional font, in three
  pre-rasterised sizes (see [dashboard.md](dashboard.md#typography)).
* **System**: Launchstation's own 8x16 font, smoothed. It follows a custom
  `.fnt` chosen under Appearance > Customize theme > Text and draws the Latin-1
  characters used by the language files, and at the dashboard's body size
  it maps almost 1:1 to screen pixels, which is crisp on a CRT.

Arbitrary TTF files are not loaded on the console: a font engine and its
glyph cache would cost too much memory and time. To use another typeface
for *Roboto*, regenerate the atlas on a PC with `scripts/gen_dash_font.py`.
See [font-generation.md](font-generation.md) for source versions, coverage
checks, Emotion Engine commands and license notices.

## Application tile styles

Choose **Settings > Appearance > Customize theme > Tiles & menus > Tile style**.
Memory card is the default for every built-in preset, including OSD Classic.
Old configurations and theme folders without `tile_style` also use Memory card.

* **Memory card**: a narrow PS2 card silhouette with a cut corner, grip ridges
  and a recessed device label strip. Artwork fits inside the card face.
* **Rounded**: the rounded rectangular tile, independent of panel corners.
* **Chamfered**: an eight-sided tile with clipped corners.
* **Floating object**: artwork or the fallback icon floats above a pool of
  light, with a solid focus marker. The selected icon rises and gently bobs;
  bobbing stops with reduced/off animations. This is a 2D treatment, not a
  rotating 3D save icon.
* **Crystal slab**: a faceted block with lit top and shaded side faces.

Tile style applies to Home and Apps artwork, including fallback icons and
initials. Panels, dialogs and list rows keep their separate Corners setting.
As with other theme edits, changes preview immediately. They participate in
the normal Settings Save / Discard / Keep editing flow, so Discard restores
the theme snapshot from when Settings was opened.
Reset style restores Memory card. Exported themes include `tile_style` and
customized dashboard configurations store it as `Theme_tile_style`.

## Icons

Applications that have artwork keep using it. The artwork lookup order is
unchanged (see [dashboard.md](dashboard.md#artwork-optional)). Applications
without artwork get:

* **Application** (default): a PS2-style program icon (a window with a
  disc emblem) on a tile in the theme's colours, with the device as a
  small badge.
* **Device**: the icon of the device the application is on.
* **Initials**: the previous coloured tile with the application's initials.

A theme can provide its own default application icon PNG (*Custom app icon
image...* or `app_icon =` in theme.cfg). Up to 128x128 is kept; alpha is
supported. If the file is missing or broken, the built-in icon is used.

## Clock

*System* follows the PS2 system menus: light grey, even weight, seconds,
date in the console's format. *Standard* is a larger time over a small
date. In the footer, the clock sits at the left end of the button hints
and hides itself on screens that need that space for hints. With *Hours*
and *Date* on *System*, the console's own clock settings (12/24-hour, date
order) are used.

## Theme folders (user-created themes)

```
<dashboard folder>/THEMES/
  MyTheme/
    theme.cfg          required
    background.png     optional (name it anything; see image =)
    app.png            optional default application icon (app_icon =)
```

`<dashboard folder>` is where DASHBOARD.CNF lives: next to LAUNCHELF.CNF
when it was loaded from a writable device, otherwise `mc0:/SYS-CONF/`.
The easiest start is *Export theme to folder...*, which writes a complete
`theme.cfg` for the current theme; copy that folder to a PC, edit it, copy
it back.

Theme folders are looked up in two places, in this order:

1. `THEMES/` in the ELF's own folder (the folder Launchstation was launched
   from), so themes on a USB stick, memory card or HDD partition work
   wherever the ELF goes, with no device handling.
2. `THEMES/` in the dashboard folder described above.

Both are only read from devices whose driver is already running. *Export
theme to folder...* writes to the first of these that is writable and
available, immediately, without saving the Settings session. A `theme.cfg`
larger than 16 KB is not read.

Theme folders are only read when you choose *Load theme from folder...*,
never at startup, and their device must already be available (loading a
theme never starts a device driver). The loaded theme is copied into
DASHBOARD.CNF, so it keeps working if the folder is removed later, except
for its images, which are read from the folder.

### theme.cfg

Plain `key = value` lines, like the dashboard's other files. `#` starts a
comment. Every key is optional: missing keys keep the value of the
default theme (or of `preset =`), unknown keys are ignored, and invalid
values are ignored or clamped.

```
# My theme
name = Night Blue
author = me
preset = mist                # start from a built-in preset (put it first)
background = towers
background_color = #9694BE
background_color2 = #284CAA
brightness = 80
text = #ECEEF4
text_selected = #76D6FF
accent = #54C4FA
selection = #1E6E9C96        # #RRGGBBAA: the last pair is the opacity
panel = #06061096
highlight = bar
corners = soft
font = roboto
clock = system
clock_position = header
```

| Key | Values |
|-----|--------|
| `name`, `author` | text (up to 31 characters) |
| `preset` | a built-in preset id (see below); applied where it appears, so put it first |
| `background` | `solid`, `gradient`, `tunnel`, `mist`, `towers`, `disc`, `orbit`, `clockring`, `grid`, `lines`, `cubes`, `stream`, `tiles`, `brushed`, `wave`, `crystal`, `streaks`, `clouds`, `image` |
| `image` | wallpaper PNG for `background = image` |
| `background_color`, `background_color2` | colour |
| `brightness` | 10-200 (%) |
| `scanlines` | 0 / 1 |
| `text`, `text_secondary`, `text_muted`, `text_selected` | colour |
| `accent`, `accent2`, `warning`, `error`, `success` | colour |
| `selection`, `panel`, `border` | colour with opacity (`#RRGGBBAA`) |
| `highlight` | `fill`, `bar`, `outline`, `text` |
| `tile_style` | `memory_card` (default), `rounded`, `chamfered`, `floating`, `crystal` |
| `corners` | `square`, `soft`, `round` |
| `glow`, `bold`, `text_shadow` | 0 / 1 |
| `font` | `roboto`, `system`, `emotion_engine` |
| `font_scale` | 90-115 (%) |
| `icon_tint` | `text`, `accent`, `mono` |
| `app_icon_style` | `system`, `device`, `monogram` |
| `app_icon` | default application icon PNG |
| `clock` | `off`, `standard`, `system` |
| `clock_position` | `header`, `footer` |
| `clock_hours` | `system`, `24`, `12` |
| `clock_seconds` | 0 / 1 |
| `clock_date` | `system`, `ymd`, `mdy`, `dmy`, `off` |
| `tabs` | `shown`, `hidden` (hides the top bar; L1/R1 still switch sections) |
| `console_info` | 0 / 1 (console model, ROM and region line at the top of HOME; default 1) |
| `wallpaper` | `off`, `focused` (app artwork background) |
| `wallpaper_dim` | 0-90 (%) |

Colours: `#RRGGBB`, `#RRGGBBAA`, `RRGGBB` or `r, g, b[, a]` in decimal.
Yes/no values also accept `on/off`, `yes/no`, `true/false`. Enumerations
also accept their number.

Image paths without a device (`background.png`, `img/app.png`) are relative
to the theme folder. Full paths (`mass:/THEMES/pic.png`) work too.

Preset ids: `osd`, `black`, `towers`, `mist`, `minimal`, `clockring`,
`mcgrid`, `bootlines`, `cubes`, `stream`, `mcblue`, `brushed`, `biosblue`,
`mono`, `crt`, `psx`, `crystal`, `discred`. Older saved `midnight`
selections resolve to Blue Mist; older `lightshow` selections resolve to OSD Classic.
Light Streaks and Drift Clouds remain available as custom background types.

A complete example is in [theme-example/theme.cfg](theme-example/theme.cfg).

## Images

| | Wallpaper | Default app icon |
|--|--|--|
| Format | PNG (grey, palette, RGB; 8 or 16 bits; with or without alpha or tRNS) | same |
| File size | up to 1.5 MB | up to 1.5 MB |
| Source size | up to 2048x2048 | up to 2048x2048 |
| Kept in memory | box-filtered to fit 640x512 (at most 1.25 MiB) | fit 128x128 (at most 64 KB) |
| Recommended | **640x480 (4:3)**; 320x240 uses less memory | 128x128 with alpha |
| Alpha | used | used |

Images are decoded once and kept (8 theme image slots). Interlaced PNGs are
accepted only up to 256x256. Missing, too large or broken files are
remembered and skipped, and the built-in fallback is drawn instead.
A 640x480 texture uses four times the decoded memory of 320x240
(about 1.17 MiB versus 300 KiB). This preserves detail at the existing
output resolutions; it does not change the selected video mode. Larger
source images are downsampled once and do not add display detail.

## Where settings are stored

The active theme is stored in **DASHBOARD.CNF** as `Theme_*` keys:

* `Theme_preset = <id>` and `Theme_custom = 0`: an unmodified preset. It
  follows improvements to that preset in later versions.
* `Theme_custom = 1` plus one `Theme_<key>` per value (the theme.cfg keys
  above): an edited theme, stored completely.

Edits are written about a second after the last button press (and always
before an application starts or a classic screen opens), so adjusting a
colour does not write the memory card on every step. Older dashboard
versions ignore these keys; a DASHBOARD.CNF without them loads Crystal.
LAUNCHELF.CNF is never touched.

The optional PSBBN layers in `<dashboard folder>/THEME/` (`background.png`,
`stars1.png`, `stars2.png`) are still used by the *Crystal* background.

## Restoring defaults

* *Square* in the theme editor resets only the highlighted setting.
* *Reset ...* at the end of each editor group resets only that group.
* *Appearance > Theme files & resets > Reset entire theme*: back to the preset the
  current theme started from.
* *Appearance > Theme files & resets > Restore default theme*: back to Crystal.
* *Appearance > Reset appearance*: restores screen calibration and theme together.
* Deleting the `Theme_*` lines from DASHBOARD.CNF (or the file) also
  restores the default.

## Performance

Every background is budgeted for full frame rate on a real PS2 while the
dashboard stays responsive; they are all a few hundred flat or gouraud
primitives at most (PS2 Towers is the heaviest, about 500 quads).

* *Background motion: 0%* freezes the scene; nonzero values keep real-time
  clock motion fluid. 100% is normal speed and 200% doubles scene motion.
* *Background detail: Low* reduces scene geometry where supported. Motion
  percentage only controls speed, not detail.
* *Solid colour* costs nothing and is the safe fallback.
* The app artwork background reuses the artwork cache; it never loads a
  file itself.
* Theme images are loaded once, on first use, from devices whose driver is
  already running.

Real hardware is the reference for performance and compatibility. Please
report any background that hitches on your console together with your
video mode (NTSC/PAL/480p).

## Developer aid

Defining `DASH_THEME_TOUR` (add it to the `wLaunchELF` target's `defines`
in ps2.yaml) shows every preset for five seconds, which makes checking
them in an emulator easy. Never ship such a build.

### Optional Emotion Engine family

Font offers Roboto (default), System and Emotion Engine. Style selects Regular/Bold. Emotion Engine uses original regular/bold outlines. See [source, memory and regeneration notes](font-generation.md) and the [license](licenses/Emotion-Engine-LICENSE.txt). Existing Roboto/System theme IDs and defaults are retained.
