# Desktop GUI

The optional desktop application uses Qt 6 Widgets. The native converter and GUI use Exiv2 for photographic metadata. Exiv2 0.28.9 is built from source by default. Qt 6.12.0 is covered by CI; installed Qt 6.4+ remains supported.

On Ubuntu:

```sh
sudo apt-get update
sudo apt-get install -y qt6-base-dev libexiv2-dev ninja-build nasm
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DJXRC_BUILD_GUI=ON
cmake --build build --target jxrconverter -j 6
./build/jxrconverter
```

You can pass files or folders on the command line:

```sh
./build/jxrconverter /path/to/photos picture.avif
```

To use your distribution's Exiv2, configure with `-DJXRC_USE_SYSTEM_EXIV2=ON` (including Exiv2 0.27 compatibility).

On macOS, install `qt`, `cmake`, `ninja`, and `nasm` with Homebrew, and provide `-DCMAKE_PREFIX_PATH="$(brew --prefix qt)"` if Qt is not discovered. On Windows, provide Qt 6 Widgets with a matching compiler and architecture. Exiv2 is built automatically unless the system-library option is selected. Platform packaging and macOS/Windows GUI execution still need validation.

## Input support and processing

Native inputs include JPEG, HEIC/HEIF, AVIF, JXL, PNG, WebP, TIFF, BMP, GIF, JPEG XR, and LibRaw camera formats. Regular raster decoding is independent of OS/Qt decoders. HDR PNG input supports full-range cICP PQ/HLG with BT.709, BT.2020, or Display P3 primaries, including 8/16-bit samples.

Processing uses float32. Source-preserving JXL/AVIF exports retain the transfer and primaries (AVIF quantizes to its selected bit depth). PNG/TIFF retain 16-bit integer samples for preservation; lossless JXL can preserve those codes exactly. AVIF is limited to 12 bits and JPEG remains lossy. See [supported raster layouts](port-status.md) for restrictions.

Multiple outputs from the same prepared render share scalar color analysis as well as F32 pixels. PQ encoding collects the source RGB peak and content light levels for 8/10/12/16-bit quantization once; JXL, AVIF and PNG reuse the appropriate results. Matching-depth HLG exports also share their measured light levels. Changing the render invalidates its analysis. The cache does not retain additional full-image buffers, and does not substitute a source peak for quantized output metadata.

PNG SDR/source, PQ, and HLG outputs are available. PNG preservation and untouched SDR exports use source integer samples, profiles, and straight alpha; edited exports use float32 until final encoding. PNG depth is configured separately from quality presets; Auto bit depth defaults on and follows source precision. AVIF output depth choices include 8, 10, and 12 bits.

PQ and HLG PNG exports include `cLLI` content light levels, recalculated from the final encoded samples even for direct transcodes or depth changes. MaxCLL is the maximum display-linear RGB component in nits; MaxFALL is the frame average of each pixel's maximum RGB component (CTA-861 convention, without alpha weighting). HLG measurements use the same 1000-nit, gamma 1.2 reference display as the decoder. Metadata does not rescale PQ or HLG pixel values; SDR PNG does not receive `cLLI`.

Color metadata follows each format's native contract:

| Output | SDR color description | HDR color description |
| --- | --- | --- |
| JPEG | Matching ICC profile, or the preserved source ICC | Ultra HDR keeps an ICC-tagged SDR base plus both XMP and ISO 21496-1 gain-map metadata |
| PNG | Preserved ICC, or a matching ICC fallback for known SDR RGB CICP; grayscale can use native PNG color tags | Full-range RGB `cICP` plus measured `cLLI` for PQ/HLG |
| JXL | Native color encoding (also exposed as ICC by libjxl), or preserved source ICC | Native primaries/transfer and intensity metadata; scRGB explicitly uses BT.709 primaries and an 80-nit unit |
| AVIF | ICC plus CICP for processed SDR; direct exports retain custom ICCs and add fallbacks for supported RGB CICP | PQ/HLG CICP plus `clli`; ISO gain maps describe both renditions and alternate HDR light levels |

Generated ISO gain-map AVIF uses CICP for its SDR base, because adding a base ICC prevents libavif's gain-map reconstruction. AVIF light levels use the same maxRGB convention as PNG. Source AVIF content-light metadata is retained when present; newly generated HDR metadata is measured after transfer quantization. Mastering-display metadata (`mDCV`/`mdcv`) is not invented when the source mastering display is unknown.

HLG output is available for PNG, JXL, and AVIF in Process pixels mode. The encoders use the inverse BT.2100 display transform at a 1000-nit reference peak (gamma 1.2) before encoding HLG. Out-of-range values are clipped; HLG output does not add highlight detail to SDR inputs.

PQ JXL pixel-processing exports record the measured maximum RGB channel level in nits as `intensity_target` (MaxCLL), bounded to 1–10,000 nits. PQ codes still use the absolute 10,000-nit reference; the metadata does not rescale pixel brightness. Linear JXL retains its own luminance normalization, and direct scRGB JXL retains its 80-nit reference.

GUI input formats follow the converter's current codec support; the GUI does not add the Android-only formats listed in [port status](port-status.md).

Add videos by dragging them in or opening a folder with **Include videos** enabled. The **Video** tab appears whenever the library contains a video. Thumbnails load as they come into view and use a keyframe near 15% of the video duration. Image conversion skips video entries.

To convert whole videos, open **Video** next to **Conversion** on the right, choose the codec (H.264, HEVC or AV1), container (MP4, MKV, MOV or WebM), dynamic range, bit depth, chroma subsampling, video encoder settings and audio options, then use the usual **Convert all** or **Convert selected** buttons. **Auto** audio uses AAC in MP4/MOV, copies source audio in MKV (along with subtitle streams) and uses Opus in WebM. The FFmpeg build must include the selected encoder (such as `libx264`, `libx265`, `libaom-av1`, `libsvtav1` or NVIDIA NVENC).

**Auto** dynamic range follows the input transfer when supported by the selected codec and bit depth, and tone maps HDR to SDR for H.264 or 8-bit output. **PQ** and **HLG** require an HDR source and auto or 10-bit depth. Automatic mode re-encodes compatible source pixels directly and preserves variable frame timing. Color changes that need linear light and **Process pixels** stream frames through the float32 pipeline at the source's nominal frame rate. The SDR tone-mapping controls affect HDR-to-SDR video only and adapt to each frame. Stopping the queue cancels active video encodes and removes their partial outputs.

Double-click a video in the library to open a resizable frame-grab window. You can keep several windows open and seek with the slider, a timecode such as `00:01:23.450`, or the 1-, 5-, and 60-second jump buttons. **Play** shows a fast, silent preview. **Pause** decodes the displayed frame for an accurate still preview. **JXL (High)** beside the frame information defaults on and uses the image converter’s High preset. Uncheck it to save 16-bit PNG. **Save and add frame** writes a full-resolution frame to the output folder's `video_frames` subfolder. The folder icon opens that subfolder, and **Save frame as…** lets you pick a different destination. **Convert frame** reuses the last frame saved by that window when the position and format still match. Otherwise it captures a new frame. It uses the main window's current conversion settings and keeps the grab window open.

Video thumbnails and frame grabbing use the external `ffmpeg` and `ffprobe` executables from PATH or the application directory. SDR frames use an sRGB tag or an ICC profile, with sRGB as the fallback for untagged sources. **Convert frame** applies the same **Accept SDR formats** routing as image conversion. Tagged PQ and HLG keep their source transfer. Dolby Vision Profile 5 uses the RPU metadata to produce BT.2020 PQ and needs an FFmpeg build with libplacebo and Vulkan support. The picker shows an SDR preview for both SDR and HDR sources.

Pixel-processing exposure defaults to **0 EV** (unchanged exposure). **−3 EV** multiplies linear RGB by 1/8; **+3 EV** multiplies it by 8. Processing still decodes and re-encodes the image at 0 EV, with source-preserving fast paths where eligible. JPEG/AVIF gain-map photos and Apple/ProXDR HEIC photos exported to ordinary JPEG or AVIF keep the SDR base plus gain map when exposure is 0, resizing is disabled and sRGB clamp is off, including in Process pixels mode. Exposure, resizing or sRGB clamping requests use the float32 HDR render path instead. JPEG recompression remains lossy; this is base/map retention, not a promise of identical compressed bytes.

**Auto exposure** in RAW rendering is off by default and works in Source headroom,
Boost highlights and Custom modes. It meters the white-balanced linear image
before the camera look, tone sliders and HDR boost. A trimmed geometric mean
of up to 50,000 luminance samples targets 18% gray. A 99th-percentile RGB highlight
guard (**AE Protect highlights**, on by default) limits added brightening to keep diffuse highlights below camera white,
while retaining existing HDR headroom. Automatic correction is limited to ±6 EV. Black pixels are ignored; an entirely black image gets no
correction. In Custom mode, Exposure (EV) adds compensation to the metered result.
Metering does not depend on boost target or shoulder, and gain-map exports apply
the same exposure to their SDR base and HDR rendition. This adjusts brightness;
it cannot recover clipped sensor data. CLI/library: `--raw-auto-exposure` /
`RawControls::auto_exposure`. Disable the guard using `--raw-ae-no-highlight-protection`
or `RawControls::auto_exposure_protect_highlights = false`.

In Custom RAW settings, **Disable HDR boost** forces the effective HDR shoulder to 0 while retaining its saved value. This disables highlight lift and its accompanying color restoration; exposure, tone controls, Highlight stops compression and the target cap still apply. Unchecking restores the saved shoulder, and Reset RAW rendering clears the toggle.

RAW outputs bypass Pixel-processing Exposure (EV); use Custom RAW Exposure instead, before the camera look and HDR boost. This applies to every RAW output target, including gain maps. **Extended BT.2020 · JXL decoding** converts floating-point linear-sRGB JXL's extended colors into BT.2020 before clipping negative channels, preserving more wide-gamut color. This switch affects JXL decoding, not the output transfer function or other input formats.

**sRGB clamp** (Process pixels only, off by default) converts output colors to
sRGB/BT.709 primaries and clamps negative RGB channels. SDR targets use their
normal sRGB range; HDR targets retain their selected transfer and HDR brightness
range. It overrides both BT.2020 controls, including for linear JXL. Leave
the clamp off to keep signed scRGB samples. Processed PQ and HLG default to
BT.2020. The CLI
option is `--srgb-clamp`. GUI-generated filenames add `_srgb` before the extension
when enabled, for example `photo_sdr_srgb.avif`.

**Preview tone mapping** opens the first selected image, or the first visible
image if none is selected. When the list has no images, choose a file directly.
Click another image in the grid or table to change the preview. Press Space or
click the image icon to switch between full views. Drag the divider to compare SKIV (piecewise) at a fixed 50% linear shoulder
(101.5 nits) on the left with your current settings on the right. Click the snowflake to freeze the current right-hand render on the left. Click
it again to restore SKIV. Selecting another image clears the snapshot. Both sides
share the same viewport and source processing. You can keep editing the main
window. The preview uses an in-memory SDR render capped at 1600 pixels on the
long edge, so peak measurements can differ from a full-resolution export.

**Reset pixel processing** restores exposure, resizing, gamut conversion, and
sRGB clamp to their defaults. It leaves quality and RAW rendering settings alone.

**Output color space** follows Pixel processing. **Auto** keeps compatible direct
exports, uses BT.2020 for PQ/HLG and HDR linear JXL, and uses Display P3 for
wide/HDR SDR and gain-map outputs (plain BT.709 SDR stays BT.709).
Turn Auto off to choose SDR and HDR primaries independently. Each supports
sRGB/BT.709, Display P3, BT.2020 and Preserve source. Manual choices take
precedence over the earlier gamut controls and disable JPEG coefficient transfer.
SDR gamma offers sRGB, Gamma 2.2, Gamma 2.4 and Rec.709. Gain maps use the HDR
primaries with an sRGB base curve. PQ and HLG retain their transfer functions,
and scRGB always uses extended BT.709. These controls apply to still exports in
Process pixels mode. Video and GIF retain their own color handling.

**Load filters** on the top toolbar restores saved searches and image filters at
startup. It defaults off; display preferences and conversion settings still load.

**Wheel changes controls** applies to dropdowns, numeric inputs and sliders, including HDR boost target and shoulder. Scrolling over **Jobs** always switches jobs in menu order, independently of this toggle, and opens the Job view without opening the popup. Navigation stops at the first and last job.

The progress bar shows nonzero Pixel-processing exposure after sRGB clamp, for example `(Max Edge 2048, sRGB Clamp, EV +1)`. This EV applies to non-RAW inputs.
