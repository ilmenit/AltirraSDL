# GTIA2RGB 1.2 in AltirraSDL

The local branch is `gtia2rgb`, based on AltirraSDL 4.50.32 commit
`868b95a860cd54bebf82953d75ffa3735595a1e2`. The installed Monterey
reference build is `/Applications/AltirraSDL-4.50.32.app`. Its executable
has SHA-256 `4270a49c9b8b6d2ebb9b255a6a44b61c964e75df96979f01bbd7c7d20bacc1d9`.
The signed experimental bundle is `build/gtia2rgb/AltirraSDL-GTIA2RGB.app`.

## Integration

The optional `gtia2rgb` device registers with the standard device manager
and exposes an `IATDeviceVideoOutput`. Its register layer observes writes
on the GTIA page and always passes them to GTIA. Reads of the ID and
firmware version are handled in that layer. Other reads and collision
registers follow the stock GTIA path. VBXE retains its own register space
and its separate renderer.

An ANTIC observer receives the already-fetched mode F bytes at the end of
each scanline. It preserves the emulated display-list DMA, address wraps
and LMS behavior. The COL80 model groups scanlines in sets of eight and
draws the previous group while capturing the next. Two planes carry the
character halves and the remaining planes carry the color attributes.
The low nibble selects foreground and the high nibble selects background.
Glyph bits are read most-significant bit first. The three playfield widths
use 32, 40 and 44 bytes for each displayed half. WIDE still fetches all of
its bytes in ANTIC.

| Register | Device behavior |
|---|---|
| `$D010` write | Select font character and clear the font row address |
| `$D011` write | Select font row 0–7 |
| `$D01C` read | Major version 1 |
| `$D01D` read | Minor version 2 |
| `$D01D` write | Bit 6 enables COL80. Bits 5 and 3 select the mode. Bit 4 supports separate foreground chroma in mode 1. |
| `$D01E` read | Device identifier `$0A` |
| `$D01E` write | Write one byte and increment the 11-bit font address while COL80 is enabled |

| COL80 mode | Color interpretation |
|---|---|
| 1 | Playfield colors, with optional independent foreground hue |
| 2 | CGA foreground and background |
| 3 | Atari foreground and background chroma with independent luminance |
| 4 | Independent RGB444 foreground and background, expanded by repeating each nibble |

The device emits one 912×240 RGB raster with a 752-pixel presentation
crop. The frontend handles display scaling and refresh. The hardware
15/31 kHz switch selects physical synchronization and line doubling. It
has no separate emulator setting. Potential differences in the COL80
sample phase between those physical outputs belong to the hardware
comparison. The fixed visible raster also represents the effect of
ANTIC FIX on a monitor that receives a stable signal.

GTIA supplies the underlying color indices and the sprite/playfield
merge data. GTIA still calculates game-visible collisions. COL80 applies
its display-side sprite rule after rendering the attribute pixels. The
RGB model uses the current luminance and signed chroma corrections.
AUTO enables the line history when the current or previous line has the
qualifying GTIA mode. FULL uses the history wherever the simulated
raster supplies valid samples. PAL corrections index the two chroma
samples by line phase. The filter uses the scanline's GTIA priority
value, with one history-valid decision per line. The hardware has
additional per-pixel qualifiers, especially around mode changes and
blanking. The emulator's line-level treatment should be checked there.

## Running a local build

1. Add **GTIA2RGB 1.2** in **System → Configure System → Devices**. The device
   options select the palette, blending and the HGATE, LUMA0 and HRBICOLOR
   policies.
2. Select the GTIA2RGB output from the video output controls, or let
   automatic output switching select it when the device becomes active.
3. Boot one of the original XEX programs supplied with GTIA2RGB. For
   `demo_testrgb.xex`, check the black background, two color cubes, grayscale
   ramp and separate RGB strips.
4. Hold START, SELECT and OPTION together to open the six-option OSD.
   Release them, use OPTION to move and SELECT to edit, then press START
   to apply. The model stores settings with the AltirraSDL device profile.

The device snapshot stores the font, latch and read address, the two
character groups, previous-line chroma, the OSD and its options, and the
completed and in-progress rasters. Cold reset clears volatile state and
the current device settings supply the configuration.

## Regression

Use the unmodified manufacturer programs from a local checkout of the
GTIA2RGB materials. Pillow is required for the image comparison.

```sh
python3 tests/integration/test_gtia2rgb.py \
  --emulator /path/to/AltirraSDL.app/Contents/MacOS/AltirraSDL \
  --baseline-emulator /Applications/AltirraSDL-4.50.32.app/Contents/MacOS/AltirraSDL \
  --demos /path/to/Gtia2RGB/Soft \
  --rgb444-reference /path/to/col80-lsr-final/evidence/rgb444-corrected.png \
  --out /path/to/test-output
```

The test covers the four COL80 demos and the three available viewer
programs. Use an empty output directory for each run. The optional image
reference is the full 640×224 RTL RGB444 render. The manufacturer photo
shows the same two cubes, grayscale ramp and RGB strip patterns.
The upper section of the right cube differs in hue ordering from the
delivered XEX. The photo's program revision and display calibration are
unknown. [Manufacturer demonstrations](https://lotharek.pl/productdetail.php?id=435)
· [RGB444 photograph](https://lotharek.pl/upimages/gtai2rgb1-3.jpg)

Verified on Intel macOS 12.7.6:

| Test | Result |
|---|---|
| `demo_matrix.xex`, `demo_nc.xex`, `demo_plasma.xex`, `demo_testrgb.xex` | All four modes run through the emulator's full raster |
| `demo_viewer.xex`, `demo_viewer1.xex`, `demo_viewer2.xex` | All three display distinct images |
| `demo_testrgb.xex` versus recovered RTL | All 143,360 pixels of the 640×224 COL80 area match, with 1,366 distinct RGB values |
| Synthetic mode F display lists | Exact 64-, 80- and 88-column extents, including WIDE tail discard |
| Font port and snapshot | Write gating and pixel-exact restore of the 88-column test |
| OSD | Three-button entry, palette selection and commit |
| Palette and blending | Alternating COLBK on successive CPU-driven lines agrees with the measured NTSC and PAL references for OFF and FULL. AUTO stays inactive in the tested non-GTIA-9 raster. |
| VBXE and stock GTIA | Device attach/detach and register coexistence pass. The stock test raster matches the installed Monterey reference build pixel for pixel. Upstream VBXE, video-output routing and RAM cartridge regressions also pass. |

The signed bundle also passed the full RGB444 comparison with SDL's
Cocoa window active.

## Hardware validation

- Compare the first character and the last character of a group, group
  boundaries, HSCROL transitions and midline register changes.
- Retest NARROW, NORMAL and WIDE on the actual device in both physical
  scan modes. Compare positions against the same display list and
  recorded firmware version.
- Verify sprite positioning and width, overlapping players, fifth
  player color and collision registers on the same board.
- Compare PAL AUTO and FULL on alternating hue and GTIA mode test
  patterns, including the first visible line and blanking. Compare the
  three USER options with COL80 both off and on.
- Compare OSD button timing, storage across a power cycle and buzzer
  behavior. The OSD label raster is an emulator drawing. Its enable
  setting is retained, and any separate buzzer waveform is a hardware
  comparison item.

## Provenance and review

The device code is a C++ implementation of the documented behavior.
Its references are the GTIA2RGB 1.2 manual, the recovered
`rtl-architectural/` modules, the LSR probes and the vendor-program RTL
regressions. The NTSC numerical offsets in `gtia2rgb_colors.inl` are
derived from `build/palette-recovery/blend-luma-matrix.txt` by fitting
clipped RGB samples. The PAL offsets come from the ordered phase sweep
in `docs/pal-blending-research/pal-phase-corrections.csv`. These data,
their applicable rights and any material included in a future public
change are subject to review. The C++ changes are prepared under the
repository's GPL-2.0-or-later terms. Firmware, vendor XEX files, fonts
uploaded by those programs and their screenshots are external test
inputs or build outputs.

### Draft pull request description

Add GTIA2RGB 1.2 as an optional Atari video device. Implement GTIA
register identification, font uploads and COL80 on top of existing
ANTIC DMA and GTIA, with native RGB output and device save states.
Include a regression driver for the original vendor demonstrations and
an RTL-generated RGB444 comparison. List the remaining hardware
comparisons separately from the emulator results.
