## CLI usage

```sh
build/jxrconvert INPUT OUTPUT --target TARGET [OPTIONS]
```

- Use [preservation mode](#preservation-mode) (default) to keep the source encoding and compatible metadata.
- Use [process mode](#process-mode) to resize, adjust exposure, change the transfer function, or tone-map HDR to SDR.

```sh
# Keep the existing gain map when converting JPEG to AVIF.
build/jxrconvert input-hdr.jpg output.avif --target avif-gainmap --preset high

# Tone-map an HDR screenshot to SDR and limit the longest edge to 2048 pixels.
build/jxrconvert input.jxr output.jpg --mode process --target jpeg --sdr-tone-map --max-edge 2048
```

Run `build/jxrconvert --help` for all options. Use different files for input and output.
Add `--overwrite` to replace an existing file only after conversion succeeds.

### Format specification

| Output | `--target` values |
|---|---|
| Standard formats | `jpeg`, `jxl`, `avif`, `png`, `webp` |
| SDR base with an HDR gain map | `jpeg-gainmap`, `jxl-gainmap`, `avif-gainmap` |
| Linear HDR or scRGB | `jxl-linear`, `jxl-scrgb` |
| PQ HDR | `jxl-pq`, `avif-pq`, `png-hdr` (alias `png-pq`) |
| HLG HDR | `jxl-hlg`, `avif-hlg`, `png-hlg` |

Explicit PQ and HLG targets and still-image `jxl-gainmap` require `--mode process`.
See [gain-map encoding](#gain-map-encoding) for option overrides and preset defaults.
To keep an existing transfer function, use a compatible standard target in preservation mode.
For example, `--target png` can retain PQ or HLG.

- **WebP** supports 8-bit SDR, lossy and lossless presets, alpha, ICC profiles, and optional EXIF. Use process mode for HDR input.
- **PNG** keeps integer samples, source profiles, and straight alpha for preservation and unedited SDR exports. Pixel edits use float32. Use process mode to render gain maps or extended-range floating-point HDR.
- **PNG depth** defaults to 8 bits for 8-bit sources and 16 bits for deeper sources or processed PQ/HLG. To force a depth independently of the quality preset, use `--png-depth 8 --no-auto-bit-depth` or `--png-depth 16 --no-auto-bit-depth`.

<details>
<summary>How PNG, JXL, and AVIF encode HLG</summary>

The encoders take display-linear float32 RGB (1.0 = 203 nits) and apply the inverse BT.2100 OOTF followed by the HLG OETF.
They use the same 1,000-nit reference display and gamma 1.2 as the decoders and clip values outside the HLG range.
JXL records a 1,000-nit intensity target. PNG and AVIF carry HLG CICP tags.

</details>

### Animated images

```sh
build/jxrconvert input.gif output.avif --target avif --animated --preset high
build/jxrconvert input.avif output.png --target png --animated
build/jxrconvert input.webp output.jxl --target jxl --animated --mode process --max-edge 1024
```

`--animated` writes a single animated file from GIF, WebP, APNG, AVIF, JXL, or HEIF sequences (C++ API: `ConversionSession::convert_animation`).
Without `--animated`, animated inputs produce numbered files such as `output_frame_000001.avif`.

- **Supported targets**: `avif`, `jxl`, `png` (APNG), and `webp`, including applicable HDR variants.
- **Timing and looping**: Frame delays and playback count carry over automatically. Missing or zero delays use 100 ms; GIF files without a loop extension play once. AVIF and JXL use microsecond ticks, WebP uses milliseconds (and can merge identical frames), and APNG uses fractions with 16-bit fields.
- **Animated AVIF**: Defaults to full-range `4:4:4` and uses lossless alpha, including at odd dimensions. Use `--transparency-background white-remove-alpha` or `black-remove-alpha` to flatten transparency.
- **Restrictions**: Requires an animated input. Does not support JPEG, gain-map targets, `--jpeg-transcoding`, or `--keep-exif`. Use `--overwrite` to replace an existing file after successful encoding.

### Preservation mode

`--mode preserve` keeps the source transfer function, color profile, and transferable gain maps.
It skips linearization, tone mapping, and HDR reconstruction. Pixel edits and unsupported conversions fail.

```sh
# Transfer an existing AVIF gain map to JPEG.
build/jxrconvert input-hdr.avif output.jpg --target jpeg-gainmap --preset high

# Keep the source PQ transfer function.
build/jxrconvert input-pq.jxl output.avif --target avif --preset lossless

# Pass compressed SDR JPEG coefficients directly to libjxl and retain EXIF.
build/jxrconvert input.jpg output.jxl --target jxl --jpeg-transcoding --keep-exif
```

Codec quantization and changes in color space or bit depth can still alter sample values.
JPEG output remains lossy even with `--preset lossless`.
For `--jpeg-transcoding`, use an SDR JPEG without a gain map and omit exposure and resize options.

### Process mode

`--mode process` uses linear-light pixels for edits. The target selects SDR or HDR.
When converting SDR to PQ, reference white stays at 203 nits.

```sh
# Reconstruct HDR from an existing gain map and export linear JXL.
build/jxrconvert input-hdr.avif output.jxl --mode process --target jxl-linear \
  --gain-map-reconstruction full

# Lower exposure by half a stop before encoding PQ.
build/jxrconvert input.jxl output.avif --mode process --target avif-pq --exposure -0.5

# Keep Display P3 primaries while changing the transfer function to PQ.
build/jxrconvert p3.png output.avif --mode process --target avif-pq --export-color-space preserve
```

#### Size and color space

`--max-edge PIXELS` limits the longer side while preserving the aspect ratio. It never enlarges the image.
Full HDR reconstruction of a JPEG gain-map input uses the smallest of 1/8, 1/4, or 1/2 JPEG decoding scales that keeps the long edge at least 1.5 times the requested size and preserves the final dimensions. If none qualifies, decoding uses the original size.
Use `--export-color-space preserve` with `--mode process` to keep the source gamut while editing pixels.

| `--export-color-space` | Behavior in process mode |
|---|---|
| `auto` (default) | Use BT.2020 for PQ/HLG and HDR/scRGB linear JXL. Use Display P3 for wide, HDR or scRGB SDR and gain-map outputs; keep plain BT.709 SDR. Warn if a custom profile requires a fallback. |
| `preserve` | Keep the source gamut even when changing the transfer function. Fail if the gamut cannot be retained. |
| `srgb`, `display-p3`, `bt2020` | Convert linear RGB to the requested primaries. Keep the HDR transfer function and brightness range. |

`--srgb-clamp` is an alias for `--export-color-space srgb`.
See the [color and size examples](conversion-matrix.md#color-and-size-in-process-pixels-mode) for scRGB, gain maps, and option conflicts.

#### HDR to SDR tone mapping

SDR exports clip highlights above 203 nits by default. Add `--sdr-tone-map` to compress highlights.
The same mapping applies to the SDR base of new JPEG and AVIF gain maps.
Creating a gain map from SDR cannot recover missing highlight detail.

```sh
# Compress HDR highlights with MPCVR for an SDR WebP.
build/jxrconvert input.jxr output.webp --mode process --target webp \
  --sdr-tone-map --sdr-tone-mapper mpcvr
```

| `--sdr-tone-mapper` | Behavior |
|---|---|
| `skiv-piecewise` (default) | Apply SKIV’s ICtCp intensity and chroma curve using the selected shoulder and HDR range. Pixels below the shoulder stay unchanged. |
| `skiv` | Use SKIV’s original export settings with a 120-nit PQ target, 10,000-nit cap, 1.18 intensity exponent, and 99.94th-percentile luminance. |
| `skiv-manual` | Adjust shadows, midtones and highlights across the full input or on one side of the shoulder. |
| `mpcvr` | Use the measured image peak, fixed 203-nit SDR white, and MPCVR’s own spline and color mapping. The encoder applies its usual SDR transfer function and profile. |
| `logarithmic`, `extended-reinhard`, `reinhard` | Apply the selected curve with adjustable tonal and color controls. |

**Shoulder and HDR range** apply to all mappers except `skiv` and `mpcvr`.

- `--sdr-shoulder` sets the fraction of SDR white below which pixels stay unchanged.
- `--sdr-shoulder-range` caps the HDR range at the specified luminance in nits. A lower image peak takes precedence.
- `--sdr-shoulder-auto-range` uses the image peak without the manual cap.

- `--sdr-shoulder-code-values` interprets the shoulder as a fraction of sRGB code values.
- `--sdr-shoulder-auto` evaluates nine SKIV shoulders using highlight spread, local contrast and SDR brightness. It overrides `--sdr-shoulder-auto-threshold` and `--sdr-shoulder-code-values` for SKIV piecewise and manual.
- `--sdr-shoulder-auto-threshold` chooses the shoulder from HDR coverage and brightness for SKIV piecewise and manual.
- `--sdr-shoulder-abl [STOPS]` lowers the automatic SKIV shoulder in bright scenes by up to 0.5–4 stops in half-stop increments. The flag alone selects 0.5 stop. Requires `--sdr-shoulder-auto-threshold` or `--sdr-shoulder-auto` to take effect. Disabled by default.
- `--sdr-piecewise-auto-tone` rolls off rare highlights in SKIV piecewise using the HDR brightness distribution.

These three flags default to off. With auto tone curve enabled, `--sdr-piecewise-auto-tone-mode preserve-details` tones down broad HDR regions using their coverage and average brightness, excluding the brightest 10% of HDR pixels from that average. The default is `preserve-details`. To use all three together, run

```sh
build/jxrconvert input.jxr output.jpg --mode process --target jpeg --sdr-tone-map \
  --sdr-tone-mapper skiv-piecewise --sdr-shoulder-auto-threshold --sdr-shoulder-code-values --sdr-piecewise-auto-tone
```

**Tonal and color controls** apply to `skiv-manual`, `logarithmic`, `extended-reinhard`, and `reinhard`.

- For SKIV Manual, `--sdr-tone-curve-mode full-range` adjusts the input before compression (default). `piecewise-sdr` adjusts black to shoulder and `piecewise-hdr` adjusts shoulder to SDR white. Both keep the shoulder fixed.
- Use `--sdr-shadows`, `--sdr-midtones` and `--sdr-highlights` to adjust the curve manually.
- `--sdr-color-mapping ictcp` compresses ICtCp intensity and reduces highlight chroma to fit the working gamut.

#### RAW processing

| `--raw-mode` | HDR rendering |
|---|---|
| `source` (default) | Follow sensor headroom up to 10,000 nits. |
| `boost` | Expand highlights toward a default target of 1,500 nits. |
| `custom` | Use the supplied RAW adjustments. |

RAW adjustment flags select `custom` automatically unless you specify `--raw-mode`.

```sh
build/jxrconvert camera.dng output.avif --mode process --target avif-gainmap \
  --raw-exposure 0.5 --raw-wb kelvin --raw-kelvin 6000 \
  --raw-highlight-stops 1 --raw-shoulder 0.6 --raw-target-nits 1500
```

### Quality and performance

`--preset` accepts `high` (default), `medium`, `low`, `lossless`, or `custom`.
Any option in the table selects `custom` automatically and conflicts with an explicit non-custom preset.

| Option | Effect |
|---|---|
| `--quality 1..100` | Set JPEG, AVIF, or WebP quality. |
| `--jxl-distance 0..3` | Set JPEG XL distance. Lower values favor fidelity. |
| `--jxl-effort 1..10` | Set JPEG XL encoding effort. Lower values favor speed. Lossless float32 uses at least 4 to preserve pixel values. |
| `--avif-depth BITS` | Set the maximum AVIF bit depth to 8, 10, or 12. |
| `--downsize-gainmap` | Halve the gain map dimensions. |

The following options work with any quality preset:

| Option | Effect |
|---|---|
| `--no-jxl-xyb` | Keep embedded ICC profiles in lossy JXL source exports instead of converting matching sRGB/Display P3 ICC profiles to structured metadata and XYB coding. |
| `--avif-speed 0..10` | Set encoder speed for still and animated AVIF (default `6`, `0` is slowest; libaom treats `9` and `10` identically). |
| `--avif-chroma 444\|420\|422` | Set color sampling for still and animated AVIF. Omit to keep defaults (`4:4:4` for animation, original sampling for preserved still AVIF). Lossless AVIF only accepts `444`. Monochrome, alpha, and gain-map planes keep their own sampling. |
| `--threads N` | Set the codec CPU budget per conversion (`0` for automatic selection). |

### Gain-map encoding

Use `--gain-map "key=value,key=value"` with `--mode process` and one of
`--target jpeg-gainmap`, `--target avif-gainmap`, or `--target jxl-gainmap`.
Each setting overrides the selected preset for the gain map. Omitted settings
use the defaults below, and `--gain-map` can be combined with any quality preset.
If the input already has a gain map, these overrides trigger full HDR
reconstruction before generating a new map. Leave reconstruction on `auto`
or select `full` for that input.

| Setting | Effect |
|---|---|
| `scale=1..128` | Divide both gain-map dimensions by this factor. Use `1` for full size or `2` for half width and height. Choose either `scale` or `--downsize-gainmap`. |
| `quality=1..100` | Set gain-map quality for JPEG or AVIF. JXL converts this value to a distance. |
| `depth=8\|10\|12` | Set gain-map bit depth. JPEG supports only `8`. |
| `channels=auto\|rgb\|mono` | Use a multichannel map with `auto` (the default) or `rgb`. Use `mono` for a single channel. |
| `distance=0..15` | Set JXL gain-map distance directly. Lower values favor fidelity, and `0` encodes the map losslessly. Specify either `distance` or `quality`. |
| `jxl-mode=auto\|modular\|xyb\|non-xyb` | Set the JXL gain-map coding mode. Distance `0` always uses Modular. For positive distances, `auto` uses XYB VarDCT. |

#### Gain-map preset defaults

These defaults apply when generating a new map. Scale applies to all three
formats, and all presets default to `channels=auto` and `jxl-mode=auto`.

| Preset | Scale | JPEG quality / depth | AVIF quality / depth | JXL distance / depth |
|---|---:|---|---|---|
| `lossless` | 1 | 95 / 8-bit | 100 / base depth | 0 / 12-bit |
| `high` (default) | 2 | 90 / 8-bit | 85 / 8-bit | 1.0 / 8-bit |
| `medium` | 2 | 85 / 8-bit | 75 / 8-bit | 2.0 / 8-bit |
| `low` | 4 | 80 / 8-bit | 60 / 8-bit | 3.0 / 8-bit |
| `custom` with default settings | 1 | 90 / 8-bit | 90 / 8-bit | 0.5 / 8-bit |

With `custom`, the gain map inherits `--quality` for JPEG and AVIF or
`--jxl-distance` for JXL unless you set a gain-map quality or distance.
`--downsize-gainmap` sets the scale to `2`. When gain-map `depth` is omitted,
AVIF uses the resolved base depth at gain-map quality `100`. JXL defaults to
12-bit depth when the base distance is `0`, the gain-map distance is omitted or
set to `0`, and gain-map `quality` is omitted.

For example, `--gain-map "scale=2"` with the default `high` preset gives an
8-bit AVIF gain map at quality `85`. To set just the AVIF gain map to the
`medium` values, use `--gain-map "scale=2,quality=75,depth=8"`.
To match the `medium` SDR base settings as well, set quality `85` and a
maximum base depth of 10 bits.

```sh
build/jxrconvert input.jxr output.avif --mode process --target avif-gainmap \
  --preset custom --quality 85 --avif-depth 10 \
  --gain-map "scale=2,quality=75,depth=8"
```

### Transparency

| `--transparency-background` | Effect |
|---|---|
| `black` (default), `white` | Fill transparent areas in JPEG with the selected color. Other formats retain alpha where supported. |
| `black-remove-alpha`, `white-remove-alpha` | Flatten every format against the selected background in linear light. |

To flatten a transparent gain-map source, use `--mode process --gain-map-reconstruction full`.

See the [conversion matrix](conversion-matrix.md) for supported input and output combinations.
The [Desktop GUI](desktop-gui.md) offers the same background choices below **Gain map reconstruction**.
In the **Custom** quality panel, **JXL effort** set to **Auto** uses the encoding mode’s default.
