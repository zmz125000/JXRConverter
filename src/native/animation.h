#pragma once
#include "video_gamma.h"

#include "jxrc/converter.hpp"

namespace jxrc {

enum class AnimationFormat { gif, webp, png, jxl, avif };
enum class AnimationTransfer { sdr, pq, hlg, linear, scrgb };
enum class AnimationStack { off, first, previous };
enum class AnimationResize { off, fit_up, fit_down, fill_up, fill_down };

struct AnimationPlacement {
    AnimationStack stack = AnimationStack::off;
    AnimationResize resize = AnimationResize::off;
    unsigned horizontal = 1, vertical = 1; // Start, center, end on each axis.
};

struct AnimationFrame {
    unsigned width = 0, height = 0;
    unsigned primaries = 1;
    std::vector<float> rgba; // Straight alpha, display-linear RGB with 203-nit white.
    std::vector<uint8_t> rgba8; // Encoded in the output gamut with the sRGB transfer, mutually exclusive with rgba.
};

struct AnimationEncoding;
struct AnimationImageRenderer {
    static JXRC_API AnimationFrame render(const std::filesystem::path&, const Options&, const AnimationEncoding&,
                                         const AnimationPlacement&, const std::function<bool()>& cancelled);
    static JXRC_API void render_frames(const std::filesystem::path&, const Options&, const AnimationEncoding&,
                                       const AnimationPlacement&, const std::function<void(AnimationFrame&&)>&,
                                       const std::function<bool()>& cancelled);
private:
    static AnimationFrame render_frame(ConversionSession&, const Options&, const AnimationEncoding&,
                                       const AnimationPlacement&, const std::function<bool()>&, ::DecodedAnimationFrame*);
};

struct AnimationEncoding {
    AnimationFormat format;
    AnimationTransfer transfer;
    unsigned width, height, bits, primaries;
    unsigned delay_us;
    bool video = false;
    SdrVideoGamma video_gamma = SdrVideoGamma::rec709;
};

// The optional stack stores premultiplied linear pixels in the output gamut.
JXRC_API std::vector<float> compose_animation_frame(AnimationFrame&&, const AnimationEncoding&,
                                                  const AnimationPlacement&, const Options&, std::vector<float>& stack);
JXRC_API std::vector<uint8_t> animation_rgba8(const std::vector<float>&);
JXRC_API std::vector<uint16_t> animation_rgba16(const std::vector<float>&);
JXRC_API std::vector<uint8_t> place_animation_rgba8(AnimationFrame&&, const AnimationEncoding&,
                                                 const AnimationPlacement&, const Options&);
JXRC_API std::vector<uint16_t> animation_video_rgba16(const std::vector<uint8_t>&,SdrVideoGamma);
JXRC_API void update_gif_frame_controls(const std::filesystem::path&, bool clear_canvas,
                                       const std::vector<unsigned>& delays_us, const std::function<bool()>& cancelled);

class JXRC_API AnimationEncoder {
public:
    AnimationEncoder(const std::filesystem::path&, const AnimationEncoding&, const Options&);
    ~AnimationEncoder();
    void add(const std::vector<float>&, unsigned delay_us = 0);
    void add(const std::vector<uint8_t>&, unsigned delay_us = 0);
    void finish(const std::function<bool()>& cancelled);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
