#pragma once

#include "skcms.h"
#include "jxrc/converter.hpp"
#include "ultrahdr_api.h"
#include <cmath>
#include "hdr_parallel.h"
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>

// Shared BT.2020 profile for the linear working space and encoded SDR output.
inline bool make_bt2020_profile(skcms_ICCProfile* profile,const skcms_TransferFunction* transfer) {
    skcms_Init(profile);
    skcms_SetTransferFunction(profile,transfer);
    skcms_Matrix3x3 matrix{};
    if (!skcms_PrimariesToXYZD50(0.708f, 0.292f, 0.170f, 0.797f, 0.131f,
                                0.046f, 0.3127f, 0.3290f, &matrix)) return false;
    skcms_SetXYZD50(profile, &matrix);
    return skcms_MakeUsableAsDestination(profile);
}

inline bool make_linear_bt2020_profile(skcms_ICCProfile* profile) {
    return make_bt2020_profile(profile,skcms_Identity_TransferFunction());
}

// Match D50-adapted ICC colorants, allowing for fixed-point rounding.
// Unknown SDR profiles are transformed through the CMS into linear sRGB.
inline jxrc::ColorPrimaries profile_primaries(const skcms_ICCProfile& source) {
    using P=jxrc::ColorPrimaries;
    if(source.data_color_space==skcms_Signature_Gray)return P::unspecified;
    if(!source.has_toXYZD50 || source.data_color_space!=skcms_Signature_RGB || source.has_A2B)return P::custom;
    auto matches=[&](const skcms_Matrix3x3& matrix) {
        for(int r=0;r<3;++r)for(int c=0;c<3;++c)
            if(std::abs(source.toXYZD50.vals[r][c]-matrix.vals[r][c])>.002f)return false;
        return true;
    };
    if(matches(skcms_sRGB_profile()->toXYZD50))return P::bt709;
    skcms_Matrix3x3 p3{};
    if(skcms_PrimariesToXYZD50(.680f,.320f,.265f,.690f,.150f,.060f,.3127f,.3290f,&p3)&&matches(p3))
        return P::display_p3;
    skcms_ICCProfile bt2020{};
    if(make_linear_bt2020_profile(&bt2020)&&matches(bt2020.toXYZD50))return P::bt2020;
    return P::custom;
}

inline jxrc::ColorPrimaries source_primaries(unsigned cp,const uint8_t* icc=nullptr,size_t size=0) {
    using P=jxrc::ColorPrimaries;
    if(size) {
        skcms_ICCProfile profile{};
        return skcms_Parse(icc,size,&profile)?profile_primaries(profile):P::custom;
    }
    return cp==1?P::bt709:cp==9?P::bt2020:cp==12?P::display_p3:cp==2?P::unspecified:P::custom;
}

inline uhdr_color_gamut_t sdr_profile_gamut(const skcms_ICCProfile& source) {
    const auto p=profile_primaries(source);
    return p==jxrc::ColorPrimaries::bt2020?UHDR_CG_BT_2100:
           p==jxrc::ColorPrimaries::display_p3?UHDR_CG_DISPLAY_P3:UHDR_CG_BT_709;
}

inline bool make_linear_sdr_profile(const skcms_ICCProfile& source,skcms_ICCProfile* destination,
                                    uhdr_color_gamut_t& gamut) {
    gamut=sdr_profile_gamut(source);
    skcms_Init(destination);
    skcms_SetTransferFunction(destination,skcms_Identity_TransferFunction());
    skcms_SetXYZD50(destination,gamut==UHDR_CG_BT_709?&skcms_sRGB_profile()->toXYZD50:&source.toXYZD50);
    return skcms_MakeUsableAsDestination(destination);
}

inline bool transform_linear_rgba(float* pixels,size_t count,
                                  const skcms_ICCProfile& source,const skcms_ICCProfile& destination) {
    std::atomic_bool ok{true};
    hdr_parallel_pixels(count,hdr_pixel_jobs(count),[&](size_t begin,size_t end,unsigned) {
        auto* chunk=pixels+begin*4;
        if(!skcms_Transform(chunk,skcms_PixelFormat_RGBA_ffff,skcms_AlphaFormat_Unpremul,&source,
                            chunk,skcms_PixelFormat_RGBA_ffff,skcms_AlphaFormat_Unpremul,&destination,end-begin))
            ok.store(false,std::memory_order_relaxed);
    });
    return ok.load(std::memory_order_relaxed);
}

inline bool icc_needs_wide_gamut(const uint8_t* data,size_t size) {
    if(!size)return false;
    skcms_ICCProfile source{};
    if(!skcms_Parse(data,size,&source))return false;
    if(source.data_color_space==skcms_Signature_Gray)return false;
    if(!source.has_toXYZD50||source.has_A2B)return true;
    skcms_Matrix3x3 from_xyz{};
    if(!skcms_Matrix3x3_invert(&skcms_sRGB_profile()->toXYZD50,&from_xyz))return true;
    const auto to_srgb=skcms_Matrix3x3_concat(&from_xyz,&source.toXYZD50);
    // The extrema of each linear channel over the source RGB cube are the
    // sum of its negative/positive coefficients. Allow ICC matrix rounding.
    for(const auto& row:to_srgb.vals) {
        float low=0,high=0;
        for(const auto coefficient:row) {
            low+=std::min(coefficient,0.f);
            high+=std::max(coefficient,0.f);
        }
        if(low<-.005f||high>1.005f)return true;
    }
    return false;
}
