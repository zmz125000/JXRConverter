#pragma once
#include "jxrc/converter.hpp"
#include "hdr_encode.h"
#include "hdr_parallel.h"
#include <optional>
#include <stdexcept>

namespace jxrc {
namespace output_color {

inline bool display_hdr(Target t) {
    return t==Target::avif_pq || t==Target::jxl_pq || t==Target::png_hdr ||
           t==Target::avif_hlg || t==Target::jxl_hlg || t==Target::png_hlg;
}

inline bool sdr_output(Target t) {
    return t==Target::jpeg || t==Target::jxl || t==Target::avif ||
           t==Target::png || t==Target::webp;
}

inline bool gain_map_output(Target t) {
    return t==Target::jpeg_gainmap || t==Target::avif_gainmap || t==Target::jxl_gainmap;
}

inline bool sdr_base_output(Target t) {
    return sdr_output(t) || gain_map_output(t);
}

inline bool named(ExportColorSpace space) {
    return space==ExportColorSpace::srgb || space==ExportColorSpace::display_p3 || space==ExportColorSpace::bt2020;
}

inline void validate_request(const Options& o) {
    using E=ExportColorSpace;
    const auto space=o.export_color_space;
    if(o.image_gamma!=SdrVideoGamma::automatic && (o.mode!=Mode::process||o.jpeg_transcoding||o.image_gamma>SdrVideoGamma::srgb))
        throw std::invalid_argument("Manual SDR gamma requires pixel processing and an explicit transfer");
    if(space>E::bt2020)throw std::invalid_argument("Invalid export color space");
    if(o.srgb_clamp && space!=E::automatic && space!=E::srgb)
        throw std::invalid_argument("--srgb-clamp conflicts with --export-color-space");
    if(named(space) && o.mode==Mode::preserve)
        throw std::invalid_argument("An explicit output gamut requires --mode process");
    if(named(space) && o.jpeg_transcoding)
        throw std::invalid_argument("JPEG coefficient transcoding cannot convert the output gamut");
    if(o.target==Target::jxl_scrgb && (space==E::bt2020 || space==E::display_p3))
        throw std::invalid_argument("jxl-scrgb requires extended BT.709 primaries");
    if(display_hdr(o.target) && o.sdr_tone_map)
        throw std::invalid_argument("--sdr-tone-map cannot be applied to PQ or HLG output");
}

struct Policy {
    // Empty keeps the decoder's working gamut. Signed scRGB output has its
    // own final BT.709 / 80-nit conversion after all linear operations.
    std::optional<uhdr_color_gamut_t> destination;
    bool force_render=false;
    bool strict=false;
    bool hdr_precision=false;
    bool clamp=false;
};

inline Policy resolve(const Options& o,ColorPrimaries source,bool scrgb,bool extended,bool hdr_input) {
    using E=ExportColorSpace;
    using P=ColorPrimaries;
    Policy policy;
    const auto request=o.srgb_clamp?E::srgb:o.export_color_space;
    policy.strict=request==E::preserve;
    if(o.mode==Mode::preserve)return policy;
    policy.hdr_precision=display_hdr(o.target);
    policy.force_render=named(request);
    policy.clamp=request==E::srgb;
    const bool sdr_base=sdr_base_output(o.target);
    if(policy.force_render) {
        policy.destination=request==E::srgb?UHDR_CG_BT_709:
                           request==E::display_p3?UHDR_CG_DISPLAY_P3:UHDR_CG_BT_2100;
    } else if(o.target==Target::jxl_scrgb) {
        if(policy.strict && (source==P::bt2020 || source==P::display_p3))
            throw std::runtime_error("Cannot preserve these primaries in jxl-scrgb. Use jxl-linear or auto");
    } else if(scrgb) {
        // Signed BT.709 values can represent colors outside the BT.709 triangle.
        // Respect the legacy opt-out only in auto mode. Use Display P3 for
        // auto SDR/gain-map outputs to avoid overly wide 8/10-bit BT.2020.
        if(policy.strict || o.convert_gamut)
            policy.destination=(!policy.strict && sdr_base)?UHDR_CG_DISPLAY_P3:UHDR_CG_BT_2100;
    } else if((policy.hdr_precision || hdr_input) && !policy.strict) {
        policy.destination=sdr_base?UHDR_CG_DISPLAY_P3:UHDR_CG_BT_2100;
    } else if(source==P::bt2020)
        policy.destination=(!policy.strict && sdr_base)?UHDR_CG_DISPLAY_P3:UHDR_CG_BT_2100;
    else if(source==P::display_p3)policy.destination=UHDR_CG_DISPLAY_P3;
    else if(source==P::bt709 && !extended)policy.destination=UHDR_CG_BT_709;
    if(o.image_gamma!=SdrVideoGamma::automatic)policy.force_render=true;
    return policy;
}

// D65 linear RGB. Compose through signed BT.709 without clipping between
// matrices. The two non-709 gamuts overlap but neither transform is a retag.
inline void rematrix(std::vector<float>& rgba,uhdr_color_gamut_t from,uhdr_color_gamut_t to,bool clamp) {
    if(rgba.empty() || (from==to && !clamp))return;
    const size_t count=rgba.size()/4;
    hdr_parallel_pixels(count,hdr_pixel_jobs(count),[&](size_t begin,size_t end,unsigned) {
        for(size_t i=begin*4;i<end*4;i+=4) {
            auto& r=rgba[i];auto& g=rgba[i+1];auto& b=rgba[i+2];
            if(from==UHDR_CG_BT_2100)linear_bt2020_to_bt709(r,g,b);
            else if(from==UHDR_CG_DISPLAY_P3)linear_p3_to_bt709(r,g,b);
            if(to==UHDR_CG_BT_2100)linear_bt709_to_bt2020(r,g,b);
            else if(to==UHDR_CG_DISPLAY_P3) {
                // Inverse of linear_p3_to_bt709.
                const float nr=.822461969f*r+.177538031f*g;
                const float ng=.033194199f*r+.966805801f*g;
                b=.017082631f*r+.072397441f*g+.910519929f*b;
                r=nr;g=ng;
            }
            if(clamp)for(unsigned c=0;c<3;++c)
                if(!std::isfinite(rgba[i+c])||rgba[i+c]<0.f)rgba[i+c]=0.f;
        }
    });
}
}
}
