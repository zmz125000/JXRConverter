#include "image_orientation.h"
#include "avif_chroma.h"
#include "output_file.h"
#include "image_size.h"
// Derived from LocalViewer; see NOTICE and COPYING. Android entry points removed.
#include "codec_api.h"
#include "hdr_parallel.h"
#include "regular_decode.h"
#include "heif_decode.h"
#include "gain_map.h"

#include "ultrahdr/jpegdecoderhelper.h"
#include "ultrahdr/jpegencoderhelper.h"
#include "ultrahdr/icc.h"
#include <avif/avif.h>
#include "skcms.h"
#include <jxl/decode_cxx.h>
#include <jxl/cms.h>
#include <jxl/resizable_parallel_runner_cxx.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
using Image = std::unique_ptr<avifImage, decltype(&avifImageDestroy)>;
using Decoder = std::unique_ptr<avifDecoder, decltype(&avifDecoderDestroy)>;
using Uhdr = std::unique_ptr<uhdr_codec_private_t, void (*)(uhdr_codec_private_t*)>;
constexpr unsigned kLimit = AVIF_DEFAULT_IMAGE_SIZE_LIMIT;
bool ok(uhdr_error_info_t e) { return e.error_code == UHDR_CODEC_OK; }
// Source decoders expose RGBA even for inputs without alpha. Inspect only the
// alpha samples, retaining integer codes and custom ICC profiles when opaque.
bool opaque_rgba(const void* pixels,size_t count,unsigned bits,bool floating=false) {
    const auto* data=static_cast<const uint8_t*>(pixels);
    const unsigned bytes=bits>16?4:bits>8?2:1;
    for(size_t i=0;i<count;++i) {
        const auto* p=data+(i*4+3)*bytes;
        if(bytes==1) {if(*p!=255)return false;}
        else if(bytes==2) {
            uint16_t v;std::memcpy(&v,p,2);
            if(floating?!(half_to_float(v)>=1.f):v!=65535)return false;
        } else {float v;std::memcpy(&v,p,4);if(!(v>=1.f))return false;}
    }
    return true;
}

// Original EXIF orientation remains structural even when photographic EXIF is disabled.
unsigned orientation(const uint8_t* data, size_t size) {
    if (!data || size < 8) return 1;
    const bool le = data[0] == 'I' && data[1] == 'I';
    if (!le && !(data[0] == 'M' && data[1] == 'M')) return 1;
    auto u16 = [&](size_t p) -> uint32_t { return le ? data[p] | uint32_t(data[p+1]) << 8 : uint32_t(data[p]) << 8 | data[p+1]; };
    auto u32 = [&](size_t p) -> uint32_t { return le ? u16(p) | u16(p+2) << 16 : u16(p) << 16 | u16(p+2); };
    const size_t at = u32(4);
    if (at > size - 2) return 1;
    const size_t n = u16(at);
    if (n > (size - at - 2) / 12) return 1;
    for (size_t i=0; i<n; ++i) {
        const size_t p = at + 2 + 12*i;
        if (u16(p) == 0x112 && u16(p+2) == 3 && u32(p+4) == 1) {
            const auto v = u16(p+8); return v >= 1 && v <= 8 ? v : 1;
        }
    }
    return 1;
}
std::vector<uint8_t> orientation_exif(unsigned value) {
    return {'M','M',0,42,0,0,0,8,0,1,1,18,0,3,0,0,0,1,0,static_cast<uint8_t>(value),0,0,0,0,0,0};
}
uhdr_color_gamut_t gamut(int p) { return p == 9 ? UHDR_CG_BT_2100 : p == 12 ? UHDR_CG_DISPLAY_P3 : UHDR_CG_BT_709; }
int primary(uhdr_color_gamut_t p) { return p == UHDR_CG_BT_2100 ? 9 : p == UHDR_CG_DISPLAY_P3 ? 12 : 1; }
// AV1 stores 8/10/12-bit samples; only wider sources fall back to the configured AVIF depth.
unsigned avif_source_depth(unsigned bits, const StillEncodeQuality& quality) {
    return std::min(bits <= 8 ? 8u : bits <= 10 ? 10u : 12u,quality.avif_depth());
}

Image from_rgb(unsigned w, unsigned h, const void* pixels, bool sixteen, unsigned depth,
               int primaries, int transfer, StillEncodeQuality quality, bool map = false, bool gray = false) {
    const auto format=gray?AVIF_PIXEL_FORMAT_YUV400:
        avif_pixel_format(map?jxrc::AvifChroma::automatic:quality.avif_chroma);
    Image image(avifImageCreate(w,h,depth,format),avifImageDestroy);
    if (!image || !fits_working_image(w,h)) return Image(nullptr,avifImageDestroy);
    image->colorPrimaries = static_cast<avifColorPrimaries>(primaries);
    image->transferCharacteristics = static_cast<avifTransferCharacteristics>(transfer);
    // Identity keeps RGB codes exact only when lossless; lossy AV1 quantizes the U/V planes
    // harder, which would shift R and B. AV1 forbids identity for monochrome.
    image->matrixCoefficients = quality.avif_lossless() && !gray ? AVIF_MATRIX_COEFFICIENTS_IDENTITY :
        primaries == 9 ? AVIF_MATRIX_COEFFICIENTS_BT2020_NCL : AVIF_MATRIX_COEFFICIENTS_BT709;
    image->yuvRange = AVIF_RANGE_FULL;
    avifRGBImage rgb; avifRGBImageSetDefaults(&rgb,image.get());
    rgb.format = AVIF_RGB_FORMAT_RGBA; rgb.depth = sixteen ? 16 : 8;
    rgb.pixels = static_cast<uint8_t*>(const_cast<void*>(pixels)); rgb.rowBytes = w*4*(sixteen?2:1);
    if (avifImageRGBToYUV(image.get(),&rgb) != AVIF_RESULT_OK) image.reset();
    return image;
}
bool rgb_pixels(const avifImage* image, unsigned depth, std::vector<uint8_t>& pixels) {
    if (!image || !image->width || !image->height || !fits_working_image(image->width,image->height)) return false;
    pixels.resize(size_t(image->width)*image->height*4*(depth>8?2:1));
    avifRGBImage rgb; avifRGBImageSetDefaults(&rgb,image);
    rgb.format=AVIF_RGB_FORMAT_RGBA; rgb.depth=depth; rgb.alphaPremultiplied=AVIF_FALSE;
    rgb.pixels=pixels.data(); rgb.rowBytes=image->width*4*(depth>8?2:1);
    return avifImageYUVToRGB(image,&rgb)==AVIF_RESULT_OK;
}
std::vector<uint8_t> jpeg_icc(const void* input,size_t size) {
    const auto* data=static_cast<const uint8_t*>(input);
    struct Part {const uint8_t* data=nullptr;size_t size=0;};
    std::vector<Part> parts;size_t at=2,total=0;
    while(at+4<=size) {
        if(data[at++]!=255)break;
        while(at<size && data[at]==255)++at;
        if(at>=size)break;
        const unsigned marker=data[at++];if(marker==0xda || marker==0xd9)break;
        if(marker==1 || (marker>=0xd0 && marker<=0xd7))continue;
        if(at+2>size)break;
        const size_t length=size_t(data[at])<<8|data[at+1];
        if(length<2 || length>size-at)break;
        const auto* payload=data+at+2;
        if(marker==0xe2 && length>=16 && !std::memcmp(payload,"ICC_PROFILE\0",12)) {
            const unsigned sequence=payload[12],count=payload[13];
            if(!count || !sequence || sequence>count)return {};
            if(parts.empty())parts.resize(count);
            if(parts.size()!=count || parts[sequence-1].data)return {};
            parts[sequence-1]={payload+14,length-16};total+=length-16;
            if(total>16*1024*1024)return {};
        }
        at+=length;
    }
    std::vector<uint8_t> profile;profile.reserve(total);
    for(const auto& part:parts) {
        if(!part.data)return {};
        profile.insert(profile.end(),part.data,part.data+part.size);
    }
    return profile;
}

Image jpeg_image(const void* bytes,size_t size, StillEncodeQuality quality, bool map,
                 std::vector<uint8_t>* icc = nullptr, std::vector<uint8_t>* exif = nullptr,
                 unsigned max_edge = 0) {
    auto raster=decode_jpeg(static_cast<const uint8_t*>(bytes),size,false,false,max_edge);
    auto profile=std::move(raster.icc);
    const uint8_t prefix[]={'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
    std::vector<uint8_t> tagged(prefix,prefix+sizeof(prefix));tagged.insert(tagged.end(),profile.begin(),profile.end());
    auto cg=ultrahdr::IccHelper::readIccColorGamut(tagged.data(),tagged.size());
    const bool gray_profile=profile.size()>=20 && !std::memcmp(profile.data()+16,"GRAY",4);
    auto image=from_rgb(raster.width,raster.height,raster.pixels.data(),false,8,map?2:primary(cg),map?2:!profile.empty()?2:13,quality,map,gray_profile||raster.gray);
    if (icc) *icc=std::move(profile);
    if (exif) *exif=std::move(raster.exif);
    return image;
}

bool is_apple_gainmap_jpeg(const void* map_data, size_t map_size) {
    if (!map_data || !map_size) return false;
    ultrahdr::JpegDecoderHelper helper;
    if (helper.parseImage(const_cast<void*>(map_data), map_size).error_code != UHDR_CODEC_OK) return false;
    if (helper.getIsoMetadataSize() > 0) return false;
    const auto* xmp_ptr = static_cast<const char*>(helper.getXMPPtr());
    const size_t xmp_size = helper.getXMPSize();
    if (!xmp_ptr || !xmp_size) return false;
    const std::string_view xmp(xmp_ptr, xmp_size);
    return xmp.find("HDRGainMapVersion") != std::string_view::npos &&
           xmp.find("hdrgm:") == std::string_view::npos;
}

// Apple HDRGainMap JPEGs apply linear gain 1 + (H - 1) * m^2.2 (libultrahdr#501 / #536)
// and prefer Exif MakerNote tag 33/48 headroom over XMP HDRGainMapHeadroom.
// Remap those codes into ISO 21496-1 log domain so every downstream consumer matches.
Image decode_jpeg_map_image(const void* map_data, size_t map_size, const std::vector<uint8_t>& exif,
                            const uhdr_gainmap_metadata_t& src_meta, StillEncodeQuality quality,
                            unsigned max_edge, std::vector<uint8_t>* map_icc,
                            uhdr_gainmap_metadata_t& out_meta, bool& remapped_apple) {
    out_meta = src_meta;
    remapped_apple = false;
    if (!is_apple_gainmap_jpeg(map_data, map_size)) {
        return jpeg_image(map_data, map_size, quality, true, map_icc, nullptr, max_edge);
    }
    float boost = 0.f;
    try {
        boost = apple_gainmap_headroom(exif);
    } catch (...) {
        boost = 0.f;
    }
    if (!std::isfinite(boost) || boost <= 1.f) {
        boost = std::isfinite(src_meta.hdr_capacity_max) ? std::max(1.f, src_meta.hdr_capacity_max) : 1.f;
    }
    auto raster = decode_jpeg(static_cast<const uint8_t*>(map_data), map_size, false, false, max_edge);
    if (raster.pixels.empty() || !raster.width || !raster.height) return Image(nullptr, avifImageDestroy);
    if (boost > 1.f) {
        const double log_boost = std::log(double(boost));
        uint8_t lut[256];
        for (unsigned i = 0; i < 256; ++i) {
            const double linear = std::pow(i / 255.0, 2.2);
            const double code = std::log1p((double(boost) - 1.0) * linear) / log_boost;
            lut[i] = uint8_t(std::lround(std::clamp(code, 0.0, 1.0) * 255.0));
        }
        const size_t count = size_t(raster.width) * raster.height;
        for (size_t i = 0; i < count; ++i) {
            for (unsigned c = 0; c < 3; ++c) {
                raster.pixels[i * 4 + c] = lut[raster.pixels[i * 4 + c]];
            }
        }
    }
    auto profile = std::move(raster.icc);
    const bool gray_profile = profile.size() >= 20 && !std::memcmp(profile.data() + 16, "GRAY", 4);
    auto image = from_rgb(raster.width, raster.height, raster.pixels.data(), false, 8, 2, 2,
                          quality, true, gray_profile || raster.gray);
    if (map_icc) *map_icc = std::move(profile);
    out_meta = {};
    for (unsigned c = 0; c < 3; ++c) {
        out_meta.min_content_boost[c] = 1.f;
        out_meta.max_content_boost[c] = boost;
        out_meta.gamma[c] = 1.f;
    }
    out_meta.hdr_capacity_min = 1.f;
    out_meta.hdr_capacity_max = boost;
    out_meta.use_base_cg = 1;
    remapped_apple = true;
    return image;
}

int write_rgb_jpeg(unsigned,unsigned,const void*,const StillSourceColor&,const char*,StillEncodeQuality);
int jpeg_to_integer(const void* data,size_t size,int target,const char* path,StillEncodeQuality quality,bool keep_exif,int* info) {
    auto raster=decode_jpeg(static_cast<const uint8_t*>(data),size,false,true);
    if(raster.cmyk && (target==3 || target==kWebpSourceTarget || (target==1 && raster.icc.empty())))
        raster=decode_jpeg(static_cast<const uint8_t*>(data),size);
    if (target == 1) quality.release_input = [&raster] { std::vector<uint8_t>().swap(raster.pixels); };
    return convert_regular_source(raster,target,path,quality,keep_exif,info);
}

Image jxl_image(const uint8_t* data,size_t size,int target,StillEncodeQuality quality,bool keep_exif,std::vector<uint8_t>& icc,
                 std::vector<uint8_t>& exif,bool& unsupported,const char* output,int& encoded_result,int* output_info) {
    unsupported=false;
    auto runner=JxlResizableParallelRunnerMake(nullptr);
    auto decoder=JxlDecoderMake(nullptr);if(!decoder || !runner)return Image(nullptr,avifImageDestroy);
    JxlDecoderSetParallelRunner(decoder.get(),JxlResizableParallelRunner,runner.get());
    if(JxlDecoderSubscribeEvents(decoder.get(),JXL_DEC_BASIC_INFO|JXL_DEC_COLOR_ENCODING|JXL_DEC_FULL_IMAGE)!=JXL_DEC_SUCCESS)
        return Image(nullptr,avifImageDestroy);
    const auto* cms=JxlGetDefaultCms();if(cms)JxlDecoderSetCms(decoder.get(),*cms);
    JxlDecoderSetUnpremultiplyAlpha(decoder.get(),JXL_TRUE);
    JxlDecoderSetInput(decoder.get(),data,size);JxlDecoderCloseInput(decoder.get());
    JxlBasicInfo info{};JxlColorEncoding color{};bool structured=false,complete=false;
    std::vector<uint8_t> pixels;
    std::vector<uint8_t> black;
    int black_index=-1;
    bool cmyk=false;
    JxlPixelFormat format{4,JXL_TYPE_UINT8,JXL_NATIVE_ENDIAN,0};
    for(;;) {
        const auto status=JxlDecoderProcessInput(decoder.get());
        if(status==JXL_DEC_BASIC_INFO) {
            if(JxlDecoderGetBasicInfo(decoder.get(),&info)!=JXL_DEC_SUCCESS || !fits_working_image(info.xsize,info.ysize))return Image(nullptr,avifImageDestroy);
            for(unsigned i=0;i<info.num_extra_channels;++i) {
                JxlExtraChannelInfo extra;
                if(JxlDecoderGetExtraChannelInfo(decoder.get(),i,&extra)!=JXL_DEC_SUCCESS)return Image(nullptr,avifImageDestroy);
                if(extra.type==JXL_CHANNEL_BLACK)black_index=static_cast<int>(i);
            }
            if(black_index>=0 && info.alpha_bits) {unsupported=true;return Image(nullptr,avifImageDestroy);}
            JxlResizableParallelRunnerSetThreads(runner.get(),std::min<size_t>(4,hdr_pixel_jobs(size_t(info.xsize)*info.ysize)));
            format.data_type=info.exponent_bits_per_sample && target==1?
                (info.bits_per_sample<=16?JXL_TYPE_FLOAT16:JXL_TYPE_FLOAT):info.bits_per_sample>8?JXL_TYPE_UINT16:JXL_TYPE_UINT8;
        } else if(status==JXL_DEC_COLOR_ENCODING) {
            structured=JxlDecoderGetColorAsEncodedProfile(decoder.get(),JXL_COLOR_PROFILE_TARGET_ORIGINAL,&color)==JXL_DEC_SUCCESS;
            const bool scrgb=structured && info.intensity_target==80.f && color.white_point==JXL_WHITE_POINT_D65 &&
                color.primaries==JXL_PRIMARIES_SRGB && color.transfer_function==JXL_TRANSFER_FUNCTION_LINEAR;
            if(target!=1 && (info.exponent_bits_per_sample || target==3) && (info.intensity_target>255.f || scrgb) &&
               (!structured || (color.transfer_function!=JXL_TRANSFER_FUNCTION_PQ && color.transfer_function!=JXL_TRANSFER_FUNCTION_HLG))) {
                unsupported=true;return Image(nullptr,avifImageDestroy);
            }
            size_t count=0;
            if(JxlDecoderGetICCProfileSize(decoder.get(),JXL_COLOR_PROFILE_TARGET_ORIGINAL,&count)!=JXL_DEC_SUCCESS || count>16*1024*1024)return Image(nullptr,avifImageDestroy);
            icc.resize(count);
            // Non-XYB samples already are in the original space (libjxl rejects re-targeting them);
            // XYB would otherwise decode an ICC-only original as linear sRGB.
            if(count && (JxlDecoderGetColorAsICCProfile(decoder.get(),JXL_COLOR_PROFILE_TARGET_ORIGINAL,icc.data(),icc.size())!=JXL_DEC_SUCCESS ||
                (!info.uses_original_profile && JxlDecoderSetOutputColorProfile(decoder.get(),nullptr,icc.data(),icc.size())!=JXL_DEC_SUCCESS)))return Image(nullptr,avifImageDestroy);
            cmyk=icc.size()>=20&&!std::memcmp(icc.data()+16,"CMYK",4);
            if(cmyk && (black_index<0||info.exponent_bits_per_sample)) {unsupported=true;return Image(nullptr,avifImageDestroy);}
        } else if(status==JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            size_t count=0;if(JxlDecoderImageOutBufferSize(decoder.get(),&format,&count)!=JXL_DEC_SUCCESS)return Image(nullptr,avifImageDestroy);
            pixels.resize(count);if(JxlDecoderSetImageOutBuffer(decoder.get(),&format,pixels.data(),pixels.size())!=JXL_DEC_SUCCESS)return Image(nullptr,avifImageDestroy);
            if(cmyk) {
                if(JxlDecoderExtraChannelBufferSize(decoder.get(),&format,&count,black_index)!=JXL_DEC_SUCCESS)return Image(nullptr,avifImageDestroy);
                black.resize(count);
                if(JxlDecoderSetExtraChannelBuffer(decoder.get(),&format,black.data(),black.size(),black_index)!=JXL_DEC_SUCCESS)return Image(nullptr,avifImageDestroy);
            }
        } else if(status==JXL_DEC_FULL_IMAGE) {
            complete=true;break;
        } else if(status==JXL_DEC_SUCCESS||status==JXL_DEC_ERROR||status==JXL_DEC_NEED_MORE_INPUT)break;
    }
    if(!complete)return Image(nullptr,avifImageDestroy);
    decoder.reset();
    runner.reset();
    if(cmyk) {
        const size_t stride=format.data_type==JXL_TYPE_UINT8?1:2;
        for(size_t i=0;i<size_t(info.xsize)*info.ysize;++i)std::memcpy(pixels.data()+(i*4+3)*stride,black.data()+i*stride,stride);
        if(target!=0&&target!=1) {
            skcms_ICCProfile profile;
            const uint16_t endian=1;
            const auto type=stride==1?skcms_PixelFormat_RGBA_8888:*reinterpret_cast<const uint8_t*>(&endian)?skcms_PixelFormat_RGBA_16161616LE:skcms_PixelFormat_RGBA_16161616BE;
            if(!skcms_Parse(icc.data(),icc.size(),&profile)||!skcms_Transform(pixels.data(),type,skcms_AlphaFormat_Unpremul,&profile,pixels.data(),type,skcms_AlphaFormat_Opaque,skcms_sRGB_profile(),size_t(info.xsize)*info.ysize))return Image(nullptr,avifImageDestroy);
            icc.clear();cmyk=false;structured=true;
            color={};color.color_space=JXL_COLOR_SPACE_RGB;color.white_point=JXL_WHITE_POINT_D65;
            color.primaries=JXL_PRIMARIES_SRGB;color.transfer_function=JXL_TRANSFER_FUNCTION_SRGB;
        }
    }
    if(quality.remove_alpha&&info.alpha_bits&&!opaque_rgba(pixels.data(),size_t(info.xsize)*info.ysize,
        format.data_type==JXL_TYPE_UINT8?8:format.data_type==JXL_TYPE_FLOAT?32:16,
        format.data_type==JXL_TYPE_FLOAT||format.data_type==JXL_TYPE_FLOAT16)) {
        encoded_result=-97;return Image(nullptr,avifImageDestroy);
    }
    int p=2,t=2;
    if(structured) {
        p=color.primaries==JXL_PRIMARIES_P3?(color.white_point==JXL_WHITE_POINT_DCI?11:12):static_cast<int>(color.primaries);
        t=color.transfer_function==JXL_TRANSFER_FUNCTION_GAMMA?
            (std::abs(color.gamma-1.0/2.2)<0.0001?4:std::abs(color.gamma-1.0/2.8)<0.0001?5:2):static_cast<int>(color.transfer_function);
    }
    const unsigned orient=jxl_exif_orientation(data,size,keep_exif?&exif:nullptr);
    const unsigned bytes_per_pixel=format.data_type==JXL_TYPE_UINT8?4:format.data_type==JXL_TYPE_FLOAT?16:8;
    orient_image(pixels,info.xsize,info.ysize,orient,bytes_per_pixel);
    normalize_exif(exif);
    if(target==1) {
        StillSourceColor source;source.bits=info.bits_per_sample;source.exponent_bits=info.exponent_bits_per_sample;
        source.cmyk=cmyk;source.gray=info.num_color_channels==1;
        source.intensity_target=info.intensity_target;source.primaries=p;source.transfer=t;
        source.icc=icc.data();source.icc_size=icc.size();
        if(((t==16 || t==18) && (p==1 || p==9 || p==12)) ||
           (t==8 && p==1 && info.intensity_target==80.f))source.icc_size=0;
        quality.exif=exif.data();quality.exif_size=exif.size();
        quality.release_input = [&pixels] { std::vector<uint8_t>().swap(pixels); };
        const int result=encode_jxl_source(info.xsize,info.ysize,pixels.data(),info.bits_per_sample>8,source,output,quality);
        encoded_result=result==0?1:result;
        output_info[0]=info.xsize;output_info[1]=info.ysize;output_info[2]=0;output_info[3]=t;output_info[4]=static_cast<int>(std::ceil(info.intensity_target));
        return Image(nullptr,avifImageDestroy);
    }
    // An AVIF integer base cannot retain extended float/linear HDR verbatim.
    // Explicit HDR rendering remains available through the existing HDR targets.
    if(info.exponent_bits_per_sample && t!=16 && t!=18 && info.intensity_target>255.f) {
        unsupported=true;return Image(nullptr,avifImageDestroy);
    }
    if(target==3 || target==kWebpSourceTarget) {
        StillSourceColor source;source.bits=info.bits_per_sample>8?16:8;
        source.cmyk=cmyk;source.gray=info.num_color_channels==1;
        source.primaries=p;source.transfer=t;source.icc=icc.data();source.icc_size=icc.size();
        quality.exif=exif.data();quality.exif_size=exif.size();
        const bool sixteen=info.bits_per_sample>8;
        if(target==kWebpSourceTarget) {
            source.exponent_bits=info.exponent_bits_per_sample;
            encoded_result=encode_webp_source(info.xsize,info.ysize,pixels.data(),sixteen,source,output,quality);
            unsupported=encoded_result==0;
        } else {
            const int rc=encode_png_source(info.xsize,info.ysize,pixels.data(),sixteen,source,output,quality);
            encoded_result=rc==0?1:rc;
        }
        output_info[0]=info.xsize;output_info[1]=info.ysize;output_info[2]=0;output_info[3]=t;
        return Image(nullptr,avifImageDestroy);
    }
    const bool gain_map = (target == 0 || target == 2) && !info.have_animation && has_jxl_gain_map(data, size);
    if(target==0 && !gain_map) {
        StillSourceColor source;source.bits=info.bits_per_sample>8?16:8;
        source.cmyk=cmyk;source.gray=info.num_color_channels==1;
        source.primaries=p;source.transfer=t;source.icc=icc.data();source.icc_size=icc.size();
        quality.exif=exif.data();quality.exif_size=exif.size();
        encoded_result=write_rgb_jpeg(info.xsize,info.ysize,pixels.data(),source,output,quality);
        output_info[0]=info.xsize;output_info[1]=info.ysize;output_info[2]=0;output_info[3]=t;
        if(!encoded_result)unsupported=true;
        return Image(nullptr,avifImageDestroy);
    }
    const bool gray=icc.size()>=20 && !std::memcmp(icc.data()+16,"GRAY",4);
    const unsigned base_depth=target==0?8u:avif_source_depth(info.bits_per_sample,quality);
    auto image=from_rgb(info.xsize,info.ysize,pixels.data(),info.bits_per_sample>8,base_depth,p,t,quality,false,gray);
    if(image && !icc.empty() && avifImageSetProfileICC(image.get(),icc.data(),icc.size())!=AVIF_RESULT_OK)image.reset();
    // libjxl already applied orientation to the pixels.
    if(image && image->exif.size)avifRWDataFree(&image->exif);
    if(image && gain_map) {
        auto* gm = avifGainMapCreate();
        if(!gm)return Image(nullptr,avifImageDestroy);
        image->gainMap = gm;
        std::vector<float> gain_codes;
        unsigned gw = 0, gh = 0, gain_bits = 0;
        bool gain_gray = false;
        if(!decode_jxl_gain_map_for_export(data,size,gm,gain_codes,gw,gh,gain_bits,gain_gray,p))
            return Image(nullptr,avifImageDestroy);
        const bool gain_sixteen = target == 2 && gain_bits > 8;
        const size_t map_pixels = size_t(gw) * gh;
        std::vector<uint8_t> gain_rgba(map_pixels * 4 * (gain_sixteen ? 2 : 1));
        if(gain_sixteen) {
            for(size_t i = 0; i < map_pixels; ++i) {
                uint16_t rgba16[4]{
                    static_cast<uint16_t>(std::lround(gain_codes[i * 3] * 65535.f)),
                    static_cast<uint16_t>(std::lround(gain_codes[i * 3 + 1] * 65535.f)),
                    static_cast<uint16_t>(std::lround(gain_codes[i * 3 + 2] * 65535.f)),
                    65535u
                };
                std::memcpy(gain_rgba.data() + i * 8, rgba16, 8);
            }
        } else {
            for(size_t i = 0; i < map_pixels; ++i) {
                gain_rgba[i * 4 + 0] = static_cast<uint8_t>(std::lround(gain_codes[i * 3] * 255.f));
                gain_rgba[i * 4 + 1] = static_cast<uint8_t>(std::lround(gain_codes[i * 3 + 1] * 255.f));
                gain_rgba[i * 4 + 2] = static_cast<uint8_t>(std::lround(gain_codes[i * 3 + 2] * 255.f));
                gain_rgba[i * 4 + 3] = 255u;
            }
        }
        if(orient != 1) orient_image(gain_rgba, gw, gh, orient, gain_sixteen ? 8 : 4);
        const unsigned map_depth = gain_sixteen ? avif_source_depth(gain_bits, quality) : 8u;
        auto map = from_rgb(gw, gh, gain_rgba.data(), gain_sixteen, map_depth, 2, 2, quality, true, gain_gray);
        if(!map)return Image(nullptr,avifImageDestroy);
        gm->image = map.release();
    }
    return image;
}

bool from_uhdr_metadata(const uhdr_gainmap_metadata_t& src,avifGainMap* dst,int base_primary) {
    for(unsigned c=0;c<3;++c) {
        if (!avifDoubleToSignedFraction(std::log2(src.min_content_boost[c]),&dst->gainMapMin[c]) ||
            !avifDoubleToSignedFraction(std::log2(src.max_content_boost[c]),&dst->gainMapMax[c]) ||
            !avifDoubleToUnsignedFraction(src.gamma[c],&dst->gainMapGamma[c]) ||
            !avifDoubleToSignedFraction(src.offset_sdr[c],&dst->baseOffset[c]) ||
            !avifDoubleToSignedFraction(src.offset_hdr[c],&dst->alternateOffset[c])) return false;
    }
    if (!avifDoubleToUnsignedFraction(std::log2(src.hdr_capacity_min),&dst->baseHdrHeadroom) ||
        !avifDoubleToUnsignedFraction(std::log2(src.hdr_capacity_max),&dst->alternateHdrHeadroom)) return false;
    dst->useBaseColorSpace=src.use_base_cg?AVIF_TRUE:AVIF_FALSE;
    dst->altColorPrimaries=static_cast<avifColorPrimaries>(base_primary);
    dst->altTransferCharacteristics=AVIF_TRANSFER_CHARACTERISTICS_PQ;
    dst->altMatrixCoefficients=AVIF_MATRIX_COEFFICIENTS_BT709;
    dst->altYUVRange=AVIF_RANGE_FULL;dst->altDepth=16;dst->altPlaneCount=3;
    return true;
}
template<typename T> double fraction(T v) { return v.d ? double(v.n)/v.d : NAN; }
bool to_uhdr_metadata(const avifImage* base,uhdr_gainmap_metadata_t& dst) {
    const auto* src=base->gainMap;
    // Ultra HDR JPEG cannot represent an HDR base or arbitrary alternate ICC/primaries.
    if (!src || fraction(src->baseHdrHeadroom)>fraction(src->alternateHdrHeadroom)) return false;
    for(unsigned c=0;c<3;++c) {
        dst.min_content_boost[c]=static_cast<float>(std::exp2(fraction(src->gainMapMin[c])));
        dst.max_content_boost[c]=static_cast<float>(std::exp2(fraction(src->gainMapMax[c])));
        dst.gamma[c]=static_cast<float>(fraction(src->gainMapGamma[c]));
        dst.offset_sdr[c]=static_cast<float>(fraction(src->baseOffset[c]));dst.offset_hdr[c]=static_cast<float>(fraction(src->alternateOffset[c]));
    }
    dst.hdr_capacity_min=static_cast<float>(std::exp2(fraction(src->baseHdrHeadroom)));
    dst.hdr_capacity_max=static_cast<float>(std::exp2(fraction(src->alternateHdrHeadroom)));dst.use_base_cg=src->useBaseColorSpace;
    return true;
}
bool downsize_map(avifImage* base,unsigned scale) {
    if (!base->gainMap || !base->gainMap->image) return true;
    auto* map=base->gainMap->image;
    if(scale<=1)return true;
    const double factor=std::min({1.0,double((base->width+scale-1)/scale)/map->width,
        double((base->height+scale-1)/scale)/map->height});
    const unsigned w=std::max(1u,static_cast<unsigned>(std::floor(map->width*factor)));
    const unsigned h=std::max(1u,static_cast<unsigned>(std::floor(map->height*factor)));
    if (w==map->width && h==map->height) return true;
    avifDiagnostics diag{};
    return avifImageScale(map,w,h,&diag)==AVIF_RESULT_OK;
}
// ISO gain-map CICP is sufficient when it is equivalent to the source ICC.
// Keep RGB and gain-map math unchanged; never strip a custom profile by guessing.
bool gain_map_cicp(avifImage* image) {
    if(!image->gainMap || !image->icc.size)return true;
    skcms_ICCProfile source{};
    if(!skcms_Parse(image->icc.data,image->icc.size,&source))return false;
    for(auto cg : {UHDR_CG_BT_709,UHDR_CG_DISPLAY_P3,UHDR_CG_BT_2100}) {
        auto profile=ultrahdr::IccHelper::writeIccProfile(UHDR_CT_SRGB,cg);
        skcms_ICCProfile standard{};
        if(profile && profile->getLength()>ultrahdr::kICCIdentifierSize &&
           skcms_Parse(static_cast<const uint8_t*>(profile->getData())+ultrahdr::kICCIdentifierSize,
                       profile->getLength()-ultrahdr::kICCIdentifierSize,&standard) &&
           skcms_ApproximatelyEqualProfiles(&source,&standard)) {
            image->colorPrimaries=static_cast<avifColorPrimaries>(primary(cg));
            image->transferCharacteristics=AVIF_TRANSFER_CHARACTERISTICS_SRGB;
            if(image->gainMap->altColorPrimaries==0 || image->gainMap->altColorPrimaries==2)image->gainMap->altColorPrimaries=image->colorPrimaries;
            avifRWDataFree(&image->icc);return true;
        }
    }
    return false;
}

int write_avif_source(avifImage* image,const char* path,StillEncodeQuality quality) {
    if(!complete_avif_color_metadata(image,nullptr,true))return -81;
    if (quality.exif_size && avifImageSetMetadataExif(image,quality.exif,quality.exif_size)!=AVIF_RESULT_OK) return -81;
    std::unique_ptr<avifEncoder,decltype(&avifEncoderDestroy)> encoder(avifEncoderCreate(),avifEncoderDestroy);
    if(!encoder)return -81;
    encoder->codecChoice=AVIF_CODEC_CHOICE_AOM;encoder->quality=quality.avif();
    encoder->qualityAlpha=AVIF_QUALITY_LOSSLESS;encoder->qualityGainMap=quality.avif_gain_map_quality();
    encoder->speed=quality.avif_speed;encoder->maxThreads=std::min(4u,hdr_pixel_jobs(size_t(image->width)*image->height));encoder->autoTiling=AVIF_TRUE;
    avifRWData bytes=AVIF_DATA_EMPTY;
    const auto rc=avifEncoderWrite(encoder.get(),image,&bytes);
    if(rc!=AVIF_RESULT_OK) {avifRWDataFree(&bytes);return -82;}
    const bool good=write_output_bytes(path,bytes.data,bytes.size);
    avifRWDataFree(&bytes);return good?1:-83;
}
bool jpeg_encode_raw(uhdr_raw_image_t& raw,int quality,const std::vector<uint8_t>& icc,std::vector<uint8_t>& out) {
    // The RGB helper encodes 4:4:4, never 4:2:0.
    ultrahdr::JpegEncoderHelper enc;
    const bool split=icc.size()>65533;
    if(!ok(enc.compressImage(&raw,quality,split?nullptr:icc.data(),split?0:icc.size())))return false;
    const auto bytes=enc.getCompressedImage();
    out.assign(static_cast<const uint8_t*>(bytes.data),static_cast<const uint8_t*>(bytes.data)+bytes.data_sz);
    if(split) {
        constexpr size_t part_size=65519;
        const size_t raw_size=icc.size()-14,count=(raw_size+part_size-1)/part_size;
        if(count>255)return false;
        std::vector<uint8_t> markers;
        for(size_t part=0;part<count;++part) {
            const size_t at=part*part_size,n=std::min(part_size,raw_size-at),length=n+16;
            markers.insert(markers.end(),{255,226,static_cast<uint8_t>(length>>8),static_cast<uint8_t>(length)});
            markers.insert(markers.end(),icc.begin(),icc.begin()+12);
            markers.push_back(static_cast<uint8_t>(part+1));markers.push_back(static_cast<uint8_t>(count));
            markers.insert(markers.end(),icc.begin()+14+at,icc.begin()+14+at+n);
        }
        out.insert(out.begin()+2,markers.begin(),markers.end());
    }
    return true;
}
bool jpeg_compress(const avifImage* image,int quality,bool base,std::vector<uint8_t>& out,const avifImage* gain_owner=nullptr) {
    std::vector<uint8_t> rgba;
    if(!rgb_pixels(image,8,rgba))return false;
    // Compact in place; libultrahdr's RGB JPEG encoder consumes three channels.
    for (size_t i=0;i<size_t(image->width)*image->height;++i) {
        rgba[i*3]=rgba[i*4];rgba[i*3+1]=rgba[i*4+1];rgba[i*3+2]=rgba[i*4+2];
    }
    uhdr_raw_image_t raw{};raw.fmt=UHDR_IMG_FMT_24bppRGB888;raw.cg=gamut(image->colorPrimaries);
    raw.ct=UHDR_CT_SRGB;raw.range=UHDR_CR_FULL_RANGE;raw.w=image->width;raw.h=image->height;
    raw.planes[0]=rgba.data();raw.stride[0]=image->width;
    std::vector<uint8_t> icc;
    if(base || gain_owner) {
        const auto* profile_data=image->icc.data;size_t profile_size=image->icc.size;
        int profile_primaries=image->colorPrimaries;
        if(gain_owner) {
            const auto* gm=gain_owner->gainMap;
            profile_data=gm->altICC.data;profile_size=gm->altICC.size;
            profile_primaries=gm->altColorPrimaries;
            if(profile_primaries==0 || profile_primaries==2)profile_primaries=gain_owner->colorPrimaries;
            if(!profile_size && gm->useBaseColorSpace && gain_owner->icc.size) {
                profile_data=gain_owner->icc.data;profile_size=gain_owner->icc.size;
            }
        }
        if(profile_size) {
            const uint8_t prefix[]={'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
            icc.assign(prefix,prefix+sizeof(prefix));icc.insert(icc.end(),profile_data,profile_data+profile_size);
        } else {
            auto p=ultrahdr::IccHelper::writeIccProfile(gain_owner || image->transferCharacteristics==8?UHDR_CT_LINEAR:UHDR_CT_SRGB,gamut(profile_primaries));
            if(p)icc.assign(static_cast<const uint8_t*>(p->getData()),static_cast<const uint8_t*>(p->getData())+p->getLength());
        }
    }
    return jpeg_encode_raw(raw,quality,icc,out);
}
unsigned image_orientation(const avifImage* image) {
    const unsigned rotation[]={1,8,3,6};
    unsigned result=(image->transformFlags & AVIF_TRANSFORM_IROT)?rotation[image->irot.angle%4]:1;
    if(image->transformFlags & AVIF_TRANSFORM_IMIR) {
        const unsigned vertical[]={0,2,1,4,3,6,5,8,7};
        const unsigned horizontal[]={0,4,3,2,1,8,7,6,5};
        result=(image->imir.axis==0?horizontal:vertical)[result];
    }
    return result;
}
std::vector<uint8_t> with_orientation(const uint8_t* data,size_t size,unsigned value) {
    if(!data || size<8)return orientation_exif(value);
    std::vector<uint8_t> bytes(data,data+size);
    size_t offset=0;
    if(avifGetExifOrientationOffset(bytes.data(),bytes.size(),&offset)!=AVIF_RESULT_OK)return orientation_exif(value);
    if(offset<bytes.size()){bytes[offset]=value;return bytes;}
    const bool le=bytes[0]=='I';
    auto u16=[&](size_t p)->uint32_t{return le?bytes[p]|uint32_t(bytes[p+1])<<8:uint32_t(bytes[p])<<8|bytes[p+1];};
    auto u32=[&](size_t p)->uint32_t{return le?u16(p)|u16(p+2)<<16:u16(p)<<16|u16(p+2);};
    auto set16=[&](size_t p,uint32_t v){bytes[p]=le?v&255:v>>8;bytes[p+1]=le?v>>8:v&255;};
    auto set32=[&](size_t p,uint32_t v){if(le){set16(p,v);set16(p+2,v>>16);}else{set16(p,v>>16);set16(p+2,v);}};
    const size_t root=u32(4);if(root>size-2)return orientation_exif(value);
    const size_t n=u16(root);if(n>=65535 || n>(size-root-2)/12)return orientation_exif(value);
    const size_t next=root+2+n*12;
    const uint32_t next_ifd=next<=size-4?u32(next):0;
    const size_t fresh=(size+1)&~size_t(1);
    bytes.resize(fresh+2+(n+1)*12+4,0);
    std::memcpy(bytes.data()+fresh+2,bytes.data()+root+2,n*12);
    set16(fresh,static_cast<uint32_t>(n+1));const size_t entry=fresh+2+n*12;
    set16(entry,0x112);set16(entry+2,3);set32(entry+4,1);set16(entry+8,value);
    set32(fresh+2+(n+1)*12,next_ifd);set32(4,static_cast<uint32_t>(fresh));return bytes;
}

bool opaque_alpha(const avifImage* image) {
    if(!image->alphaPlane)return true;
    const uint32_t maximum=(1u<<image->depth)-1;
    for(uint32_t y=0;y<image->height;++y)for(uint32_t x=0;x<image->width;++x) {
        const auto* row=image->alphaPlane+size_t(y)*image->alphaRowBytes;
        const uint32_t alpha=image->depth>8?reinterpret_cast<const uint16_t*>(row)[x]:row[x];
        if(alpha!=maximum)return false;
    }
    return true;
}
bool insert_jpeg_exif(std::vector<uint8_t>& jpeg,const StillEncodeQuality& quality) {
    if(!quality.exif_size)return true;
    if(quality.exif_size>65527)return false;
    const size_t length=quality.exif_size+8;
    std::vector<uint8_t> marker={255,225,static_cast<uint8_t>(length>>8),static_cast<uint8_t>(length),'E','x','i','f',0,0};
    marker.insert(marker.end(),quality.exif,quality.exif+quality.exif_size);
    jpeg.insert(jpeg.begin()+2,marker.begin(),marker.end());return true;
}
// Integer RGB goes straight to the JPEG codec. Quantize wider samples once,
// at the 8-bit JPEG boundary; alpha compositing requires the render path.
int write_rgb_jpeg(unsigned w,unsigned h,const void* pixels,const StillSourceColor& color,
                   const char* path,StillEncodeQuality quality) {
    if(!pixels || !w || !h || !fits_working_image(w,h))return -94;
    if(color.cmyk) {
        if(!color.bits || color.bits>16 || color.channels!=4)return -94;
        return encode_cmyk_jpeg(w,h,static_cast<const uint8_t*>(pixels),color,path,quality);
    }
    if(!color.icc_size && color.transfer!=13 && color.transfer!=8)return 0;
    const bool wide=color.bits>8,alpha=color.channels==2||color.channels==4;
    const bool gray=color.gray || color.channels<=2 || (color.icc_size>=20 && !std::memcmp(color.icc+16,"GRAY",4));
    auto sample=[&](size_t i)->unsigned {
        if(!wide)return static_cast<const uint8_t*>(pixels)[i];
        uint16_t value;std::memcpy(&value,static_cast<const uint8_t*>(pixels)+i*2,2);return value;
    };
    const unsigned maximum=wide?65535:255;
    if(alpha)for(size_t i=0;i<size_t(w)*h;++i)if(sample(i*color.channels+color.channels-1)!=maximum)return 0;
    const bool direct=!wide && color.channels==(gray?1u:3u);
    std::vector<uint8_t> rgb;
    if(!direct) {
        rgb.resize(size_t(w)*h*(gray?1:3));
        for(size_t i=0;i<size_t(w)*h;++i)for(unsigned c=0;c<(gray?1u:3u);++c) {
            const unsigned value=sample(i*color.channels+(color.channels<=2?0:c));
            rgb[i*(gray?1:3)+c]=static_cast<uint8_t>((value*255u+maximum/2)/maximum);
        }
    }
    std::vector<uint8_t> icc;
    if(color.icc_size) {
        const uint8_t prefix[]={'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
        icc.assign(prefix,prefix+sizeof(prefix));icc.insert(icc.end(),color.icc,color.icc+color.icc_size);
    } else if(!gray) {
        auto profile=ultrahdr::IccHelper::writeIccProfile(color.transfer==8?UHDR_CT_LINEAR:UHDR_CT_SRGB,gamut(color.primaries));
        if(profile)icc.assign(static_cast<const uint8_t*>(profile->getData()),static_cast<const uint8_t*>(profile->getData())+profile->getLength());
    }
    uhdr_raw_image_t raw{};raw.fmt=gray?UHDR_IMG_FMT_8bppYCbCr400:UHDR_IMG_FMT_24bppRGB888;
    raw.cg=gamut(color.primaries);raw.ct=color.transfer==8?UHDR_CT_LINEAR:UHDR_CT_SRGB;
    raw.range=UHDR_CR_FULL_RANGE;raw.w=w;raw.h=h;raw.planes[0]=direct?const_cast<void*>(pixels):rgb.data();raw.stride[0]=w;
    std::vector<uint8_t> encoded;if(!jpeg_encode_raw(raw,quality.jpeg(),icc,encoded))return -86;
    std::vector<uint8_t> structural;
    if(!quality.exif_size && color.orientation!=1) {structural=orientation_exif(color.orientation);quality.exif=structural.data();quality.exif_size=structural.size();}
    if(!insert_jpeg_exif(encoded,quality))return -87;
    return write_output_bytes(path,encoded.data(),encoded.size())?1:-83;
}
int write_source_jpeg(const avifImage* image,const char* path,StillEncodeQuality quality) {
    // JPEG without a gain map needs the existing render path for absolute HDR
    // and alpha compositing. SDR source codes must not be gamma-encoded again.
    if(image->transferCharacteristics==16 || image->transferCharacteristics==18 ||
       (!image->icc.size && image->transferCharacteristics!=13 && image->transferCharacteristics!=8) ||
       (image->transformFlags & AVIF_TRANSFORM_CLAP) || !opaque_alpha(image))return 0;
    std::vector<uint8_t> oriented;
    if(image->transformFlags & (AVIF_TRANSFORM_IROT|AVIF_TRANSFORM_IMIR)) {
        oriented=with_orientation(quality.exif,quality.exif_size,image_orientation(image));
        quality.exif=oriented.data();quality.exif_size=oriented.size();
    }
    std::vector<uint8_t> encoded;
    if(!jpeg_compress(image,quality.jpeg(),true,encoded))return -86;
    if(!insert_jpeg_exif(encoded,quality))return -87;
    return write_output_bytes(path,encoded.data(),encoded.size())?1:-83;
}

int write_gainmap_jpeg(avifImage* image,const char* path,StillEncodeQuality quality,
                      const uint8_t* original_map=nullptr,size_t original_map_size=0) {
    if(image->transferCharacteristics!=AVIF_TRANSFER_CHARACTERISTICS_SRGB && image->icc.size==0)return -84;
    if(image->transformFlags & AVIF_TRANSFORM_CLAP)return -90;
    if(!opaque_alpha(image))return -97; // JPEG cannot retain alpha without changing gain-map math.
    std::vector<uint8_t> oriented;
    if(image->transformFlags & (AVIF_TRANSFORM_IROT|AVIF_TRANSFORM_IMIR)) {
        oriented=with_orientation(quality.exif,quality.exif_size,image_orientation(image));
        quality.exif=oriented.data();quality.exif_size=oriented.size();
    }
    uhdr_gainmap_metadata_t metadata{};
    if(!to_uhdr_metadata(image,metadata))return -85;
    std::vector<uint8_t> base,map;
    if(!jpeg_compress(image,quality.jpeg(),true,base))return -86;
    if(!insert_jpeg_exif(base,quality))return -87;
    if(!original_map && !jpeg_compress(image->gainMap->image,quality.jpeg_gain_map_quality(),false,map,image))return -86;
    Uhdr enc(uhdr_create_encoder(),uhdr_release_encoder);if(!enc)return -87;
    uhdr_compressed_image_t b{base.data(),base.size(),base.size(),gamut(image->colorPrimaries),UHDR_CT_SRGB,UHDR_CR_FULL_RANGE};
    uhdr_compressed_image_t g{original_map?const_cast<uint8_t*>(original_map):map.data(),original_map?original_map_size:map.size(),original_map?original_map_size:map.size(),gamut(image->gainMap->altColorPrimaries),UHDR_CT_LINEAR,UHDR_CR_FULL_RANGE};
    if(!ok(uhdr_enc_set_compressed_image(enc.get(),&b,UHDR_BASE_IMG)) || !ok(uhdr_enc_set_gainmap_image(enc.get(),&g,&metadata)))return -87;
    const auto status=uhdr_encode(enc.get());
    if(!ok(status)){std::fprintf(stderr,"Gain-map JPEG packaging failed: %s\n",status.has_detail?status.detail:"no codec detail");return -88;}
    const auto* bytes=uhdr_get_encoded_stream(enc.get());if(!bytes)return -88;
    return write_output_bytes(path,bytes->data,bytes->data_sz)?1:-83;
}
int write_source(avifImage* image,int target,const char* path,StillEncodeQuality quality,int* info,
                 const uint8_t* original_map=nullptr,size_t original_map_size=0,bool keep_exif=true) {
    if(!image)return -80;
    if(quality.remove_alpha) {
        if(!opaque_alpha(image))return -97; // Actual transparency needs linear compositing.
        avifImageFreePlanes(image,AVIF_PLANES_A);
    }
    const bool gain=image->gainMap && image->gainMap->image;
    if(gain && (target==3||target==kWebpSourceTarget))return -96;
    info[0]=image->width;info[1]=image->height;info[2]=gain && target!=1;info[3]=image->transferCharacteristics;
    if(gain && target!=1) {
        const auto oldW=image->gainMap->image->width,oldH=image->gainMap->image->height;
        if(!downsize_map(image,quality.jpeg_gain_map_scale()))return -89;
        if(oldW!=image->gainMap->image->width || oldH!=image->gainMap->image->height)original_map=nullptr;
    }
    const unsigned orient=(image->transformFlags&(AVIF_TRANSFORM_IROT|AVIF_TRANSFORM_IMIR))?
        image_orientation(image):orientation(quality.exif,quality.exif_size);
    if(orient>=5)std::swap(info[0],info[1]);
    if(target==0)return gain?write_gainmap_jpeg(image,path,quality,original_map,original_map_size):write_source_jpeg(image,path,quality);
    if(target==2) {
        // Equivalent ICCs can use CICP; custom ICCs remain intact in the ISO container.
        gain_map_cicp(image);
        const bool repair=quality.gain_map_reconstruction!=0;
        if(image->gainMap && ((repair&&image->gainMap->image->yuvFormat!=AVIF_PIXEL_FORMAT_YUV444)||
            (!quality.avif_lossless()&&image->gainMap->image->matrixCoefficients==AVIF_MATRIX_COEFFICIENTS_IDENTITY))) {
            auto* map=image->gainMap->image;Image packed(nullptr,avifImageDestroy);
            if(repair) {
                std::vector<float> codes;unsigned w=0,h=0;
                if(!decode_gain_map_f32(image->gainMap,codes,w,h))return -91;
                std::vector<uint16_t> rgb(size_t(w)*h*4,65535);
                for(size_t i=0;i<size_t(w)*h;++i)for(unsigned c=0;c<3;++c)rgb[i*4+c]=uint16_t(std::lround(codes[i*3+c]*65535.f));
                packed=from_rgb(w,h,rgb.data(),true,map->depth,2,2,quality,true);
            } else {
                std::vector<uint8_t> rgb;const bool sixteen=map->depth>8;
                if(!rgb_pixels(map,sixteen?16:8,rgb))return -91;
                packed=from_rgb(map->width,map->height,rgb.data(),sixteen,map->depth,2,2,quality,true);
            }
            if(!packed)return -91;
            image->gainMap->image=packed.release();avifImageDestroy(map);
        }
        // Other decoded AVIF planes remain unchanged; lossless identity planes
        // are only repacked when the requested AV1 encode is lossy.
        return write_avif_source(image,path,quality);
    }
    StillSourceColor color; color.bits=image->depth;color.primaries=image->colorPrimaries;
    color.transfer=image->transferCharacteristics;color.icc=image->icc.data;color.icc_size=image->icc.size;
    if((color.transfer==16 || color.transfer==18) && (color.primaries==1 || color.primaries==9 || color.primaries==12))color.icc_size=0;
    color.orientation=orientation(quality.exif,quality.exif_size);
    if(image->transformFlags & (AVIF_TRANSFORM_IROT|AVIF_TRANSFORM_IMIR|AVIF_TRANSFORM_CLAP)) {
        if(image->transformFlags & AVIF_TRANSFORM_CLAP)return -90;
        color.orientation=image_orientation(image);
    }
    const bool sixteen=image->depth>8;
    std::vector<uint8_t> rgb;
    if(!rgb_pixels(image,sixteen?16:8,rgb))return -91;
    if(target==3 || target==kWebpSourceTarget) {
        if(!keep_exif)quality.exif_size=0;
        if(color.primaries==0||color.primaries==2)color.primaries=1;
        if(color.transfer==0||color.transfer==2)color.transfer=13;
    }
    if(target==kWebpSourceTarget)return encode_webp_source(image->width,image->height,rgb.data(),sixteen,color,path,quality);
    if (target == 1) quality.release_input = [&rgb] { std::vector<uint8_t>().swap(rgb); };
    const int rc=target==3?encode_png_source(image->width,image->height,rgb.data(),sixteen,color,path,quality):
        encode_jxl_source(image->width,image->height,rgb.data(),sixteen,color,path,quality);
    return rc==0?1:rc;
}
} // namespace

std::unique_ptr<avifImage,decltype(&avifImageDestroy)> decode_jpeg_gain_map(const uint8_t* data,size_t size,unsigned max_edge) {
    Uhdr decoder(uhdr_create_decoder(),uhdr_release_decoder);
    if(!decoder)return Image(nullptr,avifImageDestroy);
    uhdr_compressed_image_t compressed{const_cast<uint8_t*>(data),size,size,UHDR_CG_UNSPECIFIED,UHDR_CT_UNSPECIFIED,UHDR_CR_FULL_RANGE};
    if(!ok(uhdr_dec_set_image(decoder.get(),&compressed))||!ok(uhdr_dec_probe(decoder.get())))return Image(nullptr,avifImageDestroy);
    const auto* base=uhdr_dec_get_base_image(decoder.get());const auto* map=uhdr_dec_get_gainmap_image(decoder.get());
    const auto* metadata=uhdr_dec_get_gainmap_metadata(decoder.get());
    if(!base||!map||!metadata)return Image(nullptr,avifImageDestroy);
    const StillEncodeQuality exact(0);std::vector<uint8_t> icc,exif,mapIcc;
    auto image=jpeg_image(base->data,base->data_sz,exact,false,&icc,&exif,max_edge);
    if(!image)return Image(nullptr,avifImageDestroy);
    // Gain sampling maps pixel centers between the decoded rendition sizes.
    const unsigned gain_edge=max_edge?std::max(image->width,image->height):0;
    uhdr_gainmap_metadata_t effective_meta{};bool remapped_apple=false;
    auto gain=decode_jpeg_map_image(map->data,map->data_sz,exif,*metadata,exact,gain_edge,&mapIcc,effective_meta,remapped_apple);
    if(!gain)return Image(nullptr,avifImageDestroy);
    if(!icc.empty()&&avifImageSetProfileICC(image.get(),icc.data(),icc.size())!=AVIF_RESULT_OK)return Image(nullptr,avifImageDestroy);
    if(!exif.empty()&&avifImageSetMetadataExif(image.get(),exif.data(),exif.size())!=AVIF_RESULT_OK)return Image(nullptr,avifImageDestroy);
    image->gainMap=avifGainMapCreate();if(!image->gainMap)return Image(nullptr,avifImageDestroy);
    image->gainMap->image=gain.release();
    if(!from_uhdr_metadata(effective_meta,image->gainMap,image->colorPrimaries))return Image(nullptr,avifImageDestroy);
    if(!mapIcc.empty()) {
        const uint8_t prefix[]={'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
        std::vector<uint8_t> tagged(prefix,prefix+sizeof(prefix));tagged.insert(tagged.end(),mapIcc.begin(),mapIcc.end());
        const auto alternate=ultrahdr::IccHelper::readIccColorGamut(tagged.data(),tagged.size());
        if(alternate!=UHDR_CG_UNSPECIFIED)image->gainMap->altColorPrimaries=static_cast<avifColorPrimaries>(primary(alternate));
        else if(avifRWDataSet(&image->gainMap->altICC,mapIcc.data(),mapIcc.size())!=AVIF_RESULT_OK)return Image(nullptr,avifImageDestroy);
    }
    return image;
}

std::unique_ptr<avifImage,decltype(&avifImageDestroy)> decode_heif_avif(const uint8_t* data,size_t size,unsigned edge,const uint8_t** original_map,size_t* original_map_size,std::vector<float>* gain_codes) {
    auto source=decode_heif(data,size,edge,gain_codes!=nullptr);const auto& base=source.base;
    if(gain_codes)*gain_codes=std::move(source.gain_codes);
    if(original_map)*original_map=source.encoded_gain;
    if(original_map_size)*original_map_size=source.encoded_gain_size;
    // Pack the original integer RGB codes with identity/full range at their
    // native depth; output quality is applied only by the requested encoder.
    const StillEncodeQuality exact(0);
    auto image=from_rgb(base.width,base.height,base.pixels.data(),base.bits>8,base.bits,base.primaries,base.transfer,exact);
    if(!image)throw std::runtime_error("Cannot pack HEIC source pixels");
    if(!base.icc.empty()&&avifImageSetProfileICC(image.get(),base.icc.data(),base.icc.size())!=AVIF_RESULT_OK)throw std::runtime_error("Cannot retain HEIC ICC");
    if(!base.exif.empty()&&avifImageSetMetadataExif(image.get(),base.exif.data(),base.exif.size())!=AVIF_RESULT_OK)throw std::runtime_error("Cannot retain HEIC EXIF");
    if(!source.gain.pixels.empty()){
        const auto& gain=source.gain;auto map=from_rgb(gain.width,gain.height,gain.pixels.data(),false,8,2,2,exact,true,true);
        image->gainMap=avifGainMapCreate();if(!map||!image->gainMap)throw std::runtime_error("Cannot allocate HEIC gain map");
        image->gainMap->image=map.release();uhdr_gainmap_metadata_t metadata{};
        for(unsigned c=0;c<3;++c){metadata.min_content_boost[c]=1;metadata.max_content_boost[c]=source.max_boost;metadata.gamma[c]=1;}
        metadata.hdr_capacity_min=1;metadata.hdr_capacity_max=source.display_ratio;metadata.use_base_cg=1;
        if(!from_uhdr_metadata(metadata,image->gainMap,base.primaries))throw std::runtime_error("Cannot retain HEIC gain-map metadata");
        gain_map_cicp(image.get());
    }
    return image;
}

// 0=not handled; 1=encoded; negative=real error, never silently discard a detected gain map.
int convert_source(const uint8_t* data, size_t size, int kind, int target,
                   const char* output, StillEncodeQuality quality, bool keep_exif, int* out_info) try {
    if (!data || !size || !output || !out_info) return -80;
    struct Path { const char* p; const char* get() const { return p; } } path{output};
    Image image(nullptr,avifImageDestroy);Decoder decoder(nullptr,avifDecoderDestroy);
    avifImage* decoded_image=nullptr;
    Uhdr jpeg(nullptr,uhdr_release_decoder);std::vector<uint8_t> exif,icc;
    const uint8_t* original_map=nullptr;size_t original_map_size=0;
    if(kind==1) {
        decoder.reset(avifDecoderCreate());if(!decoder)return -80;
        decoder->imageSizeLimit=kLimit;
        decoder->imageDimensionLimit=0;
        decoder->ignoreExif=AVIF_FALSE;decoder->ignoreXMP=AVIF_TRUE;
        decoder->imageContentToDecode=target==1?AVIF_IMAGE_CONTENT_DECODE_DEFAULT:AVIF_IMAGE_CONTENT_ALL;
        // Avoid libaom's row-parallel coefficient buffer spike during AV1 decode.
        decoder->maxThreads=1;
        if(avifDecoderSetIOMemory(decoder.get(),data,size)!=AVIF_RESULT_OK)return -92;
        auto parsed=avifDecoderParse(decoder.get());
        if(parsed!=AVIF_RESULT_OK) {decoder->ignoreExif=AVIF_TRUE;parsed=avifDecoderParse(decoder.get());}
        if(parsed!=AVIF_RESULT_OK)return -92;
        if(target==0 && !decoder->image->gainMap &&
           (decoder->image->transferCharacteristics==16 || decoder->image->transferCharacteristics==18))return 0;
        if(avifDecoderNextImage(decoder.get())!=AVIF_RESULT_OK)return -93;
        decoded_image=decoder->image;
        if(decoded_image->exif.size)exif.assign(decoded_image->exif.data,decoded_image->exif.data+decoded_image->exif.size);
        if (target == 2) {
            // Keep only the decoded planes while the AV1 encoder is running.
            image.reset(avifImageCreateEmpty());
            if (!image || avifImageCopy(image.get(), decoded_image, AVIF_PLANES_ALL) != AVIF_RESULT_OK) return -80;
            // libavif 1.4 omits the alternate range when copying a gain map.
            if (image->gainMap) image->gainMap->altYUVRange = decoded_image->gainMap->altYUVRange;
            decoded_image = nullptr;
            decoder.reset();
        }
    } else if(kind==0) {
        jpeg.reset(uhdr_create_decoder());if(!jpeg)return -80;
        uhdr_compressed_image_t source{const_cast<uint8_t*>(data),size_t(size),size_t(size),UHDR_CG_UNSPECIFIED,UHDR_CT_UNSPECIFIED,UHDR_CR_FULL_RANGE};
        const bool gain=ok(uhdr_dec_set_image(jpeg.get(),&source)) && ok(uhdr_dec_probe(jpeg.get()));
        const auto* base=gain?uhdr_dec_get_base_image(jpeg.get()):nullptr;
        if(target==1 || target==3 || target==kWebpSourceTarget || (target==0&&!gain)) {
            int info[5]{};
            const int rc=jpeg_to_integer(base?base->data:data,base?base->data_sz:size,target,path.get(),quality,keep_exif,info);
            std::copy(info,info+5,out_info);return rc;
        }
        image=jpeg_image(base?base->data:data,base?base->data_sz:size,quality,false,&icc,&exif);
        if(!image)return -94;
        if(!icc.empty() && avifImageSetProfileICC(image.get(),icc.data(),icc.size())!=AVIF_RESULT_OK)return -80;
        if(gain && target!=1) {
            const auto* map=uhdr_dec_get_gainmap_image(jpeg.get());const auto* metadata=uhdr_dec_get_gainmap_metadata(jpeg.get());
            if(!map||!metadata)return -95;
            std::vector<uint8_t> gain_icc;uhdr_gainmap_metadata_t effective_meta{};bool remapped_apple=false;
            auto gain_image=decode_jpeg_map_image(map->data,map->data_sz,exif,*metadata,quality,0,&gain_icc,effective_meta,remapped_apple);
            image->gainMap=avifGainMapCreate();if(!gain_image||!image->gainMap)return -95;
            image->gainMap->image=gain_image.release();
            if(!from_uhdr_metadata(effective_meta,image->gainMap,image->colorPrimaries))return -95;
            if(!gain_icc.empty()) {
                const uint8_t prefix[]={'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
                std::vector<uint8_t> tagged(prefix,prefix+sizeof(prefix));tagged.insert(tagged.end(),gain_icc.begin(),gain_icc.end());
                const auto alternate=ultrahdr::IccHelper::readIccColorGamut(tagged.data(),tagged.size());
                if(alternate!=UHDR_CG_UNSPECIFIED)image->gainMap->altColorPrimaries=static_cast<avifColorPrimaries>(primary(alternate));
                else if(avifRWDataSet(&image->gainMap->altICC,gain_icc.data(),gain_icc.size())!=AVIF_RESULT_OK)return -95;
            }
            if(!remapped_apple){original_map=static_cast<const uint8_t*>(map->data);original_map_size=map->data_sz;}
        }
    } else if(kind==7) {
        image=decode_heif_avif(data,size,0,&original_map,&original_map_size);
        if(image->exif.size)exif.assign(image->exif.data,image->exif.data+image->exif.size);
    } else if(kind==3) {
        bool unsupported=false;
        int encoded=0;int info[5]{};
        image=jxl_image(data,size,target,quality,keep_exif,icc,exif,unsupported,path.get(),encoded,info);
        if(encoded){std::copy(info,info+5,out_info);return encoded;}
        if(unsupported)return 0;
        if(!image)return -94;
    } else return 0;
    avifImage* source_image=decoded_image?decoded_image:image.get();
    if((target==1||target==3||target==kWebpSourceTarget)&&source_image->gainMap&&quality.gain_map_reconstruction!=2) {
        // These SDR/source formats cannot carry an ISO gain map. Off/Auto
        // deliberately export the stored base; Full uses the F32 render path.
        avifGainMapDestroy(source_image->gainMap);source_image->gainMap=nullptr;
    }
    const auto source_format=source_image->yuvFormat;
    const auto format=source_format==AVIF_PIXEL_FORMAT_YUV400?source_format:
        avif_pixel_format(quality.avif_chroma,source_format);
    const bool change_format=source_format!=format;
    const bool repack_identity=kind==7||(!quality.avif_lossless()&&source_image->matrixCoefficients==AVIF_MATRIX_COEFFICIENTS_IDENTITY);
    if(target==2&&(repack_identity||change_format)) {
        // HEIF uses identity RGB packing internally. Change that matrix before
        // lossy encoding, and resample decoded AVIF when explicitly requested.
        gain_map_cicp(source_image);
        if(!quality.avif_lossless()||change_format) {
            std::vector<uint8_t> rgb;const bool sixteen=source_image->depth>8;
            if(!rgb_pixels(source_image,sixteen?16:8,rgb))return -91;
            avifImageFreePlanes(source_image,AVIF_PLANES_ALL);
            if(kind==7)source_image->depth=avif_source_depth(source_image->depth,quality);
            if(repack_identity&&!quality.avif_lossless())
                source_image->matrixCoefficients=source_image->colorPrimaries==9?AVIF_MATRIX_COEFFICIENTS_BT2020_NCL:AVIF_MATRIX_COEFFICIENTS_BT709;
            source_image->yuvFormat=format;
            if(change_format)source_image->yuvChromaSamplePosition=AVIF_CHROMA_SAMPLE_POSITION_UNKNOWN;
            avifRGBImage packed;avifRGBImageSetDefaults(&packed,source_image);packed.format=AVIF_RGB_FORMAT_RGBA;
            packed.depth=sixteen?16:8;packed.pixels=rgb.data();packed.rowBytes=source_image->width*4*(sixteen?2:1);
            if(avifImageRGBToYUV(source_image,&packed)!=AVIF_RESULT_OK)return -91;
        }
        if(kind==7&&source_image->gainMap) {
            source_image->gainMap->altDepth=std::max(10u,source_image->depth);
            source_image->gainMap->altMatrixCoefficients=source_image->matrixCoefficients;
        }
    }
    const unsigned orient=orientation(exif.data(),exif.size());
    if(!keep_exif)exif=orientation_exif(orient);
    quality.exif=exif.data();quality.exif_size=exif.size();
    // AVIF's stored transforms are authoritative; applying EXIF to an already transformed
    // source would overwrite them. Keep the source metadata directly in that case.
    if(target==2&&(kind==7||(kind==1&&(orient==1||
       (source_image->transformFlags&(AVIF_TRANSFORM_IROT|AVIF_TRANSFORM_IMIR)))))) {
        if(!keep_exif)avifRWDataFree(&source_image->exif);
        quality.exif=nullptr;quality.exif_size=0;
    }
    int info[5]{};const int result=write_source(source_image,target,path.get(),quality,info,original_map,original_map_size,keep_exif);
    std::copy(info,info+5,out_info);return result;
} catch(const std::exception& error) {std::fprintf(stderr,"Source conversion failed: %s\n",error.what());return -99;}
catch(...) {return -99;}


int source_orientation(const uint8_t* data,size_t size,int kind,std::vector<uint8_t>* exif) {
    if(kind==0) {
        const auto image=decode_jpeg(data,size,true);
        const unsigned orient=image.orientation;
        if(exif)*exif=with_orientation(image.exif.data(),image.exif.size(),1);
        return orient;
    }
    if(kind==1) {
        Decoder dec(avifDecoderCreate(),avifDecoderDestroy);if(!dec)return -1;
        dec->imageSizeLimit=kLimit;dec->imageDimensionLimit=0;
        dec->ignoreExif=AVIF_FALSE;
        if(avifDecoderSetIOMemory(dec.get(),data,size)!=AVIF_RESULT_OK||avifDecoderParse(dec.get())!=AVIF_RESULT_OK)return -1;
        if(dec->image->transformFlags&AVIF_TRANSFORM_CLAP)return -1;
        return dec->image->transformFlags&(AVIF_TRANSFORM_IROT|AVIF_TRANSFORM_IMIR)?image_orientation(dec->image):orientation(dec->image->exif.data,dec->image->exif.size);
    }
    return 1;
}
void normalize_exif(std::vector<uint8_t>& exif) {
    if(!exif.empty())exif=with_orientation(exif.data(),exif.size(),1);
}
std::vector<uint8_t> source_jpeg_icc(const uint8_t* data,size_t size) { return jpeg_icc(data,size); }

int convert_regular_source(const RegularImage& raster, int target, const char* path,
                           StillEncodeQuality quality, bool keep_exif, int* info) {
    if(!raster.floating_pixels.empty())return 0; // Float HDR needs the shared F32 processing path.
    if(quality.remove_alpha&&!raster.cmyk&&raster.channels==4&&!opaque_rgba(raster.pixels.data(),size_t(raster.width)*raster.height,raster.bits))return -97;
    std::vector<uint8_t> exif=keep_exif?raster.exif:std::vector<uint8_t>{};
    if(exif.empty())exif=orientation_exif(raster.orientation);
    quality.exif=exif.data();quality.exif_size=exif.size();
    info[0]=raster.width;info[1]=raster.height;info[2]=0;info[3]=raster.transfer;
    if(target==3 || target==kWebpSourceTarget) {
        StillSourceColor color;color.bits=raster.bits;color.orientation=raster.orientation;
        color.channels=raster.channels;color.cmyk=raster.cmyk;color.gray=raster.gray;
        color.primaries=raster.primaries;color.transfer=raster.transfer;
        color.icc=raster.icc.data();color.icc_size=raster.icc.size();
        if(!keep_exif)quality.exif_size=0;
        if(color.orientation>=5)std::swap(info[0],info[1]);
        if(target==kWebpSourceTarget)
            return encode_webp_source(raster.width,raster.height,raster.pixels.data(),raster.bits>8,color,path,quality);
        const int rc=encode_png_source(raster.width,raster.height,raster.pixels.data(),raster.bits>8,color,path,quality);
        return rc==0?1:rc;
    }
    if(target==1) {
        if(raster.orientation>=5)std::swap(info[0],info[1]);
        StillSourceColor color;color.bits=raster.bits;color.orientation=raster.orientation;
        color.channels=raster.channels;color.cmyk=raster.cmyk;color.gray=raster.gray;
        color.primaries=raster.primaries;color.transfer=raster.transfer;
        color.icc=raster.icc.data();color.icc_size=raster.icc.size();
        const int rc=encode_jxl_source(raster.width,raster.height,raster.pixels.data(),raster.bits>8,color,path,quality);
        return rc==0?1:rc;
    }
    if(target==0) {
        if(raster.orientation>=5)std::swap(info[0],info[1]);
        StillSourceColor color;color.bits=raster.bits;color.orientation=raster.orientation;
        color.channels=raster.channels;color.cmyk=raster.cmyk;color.gray=raster.gray;
        color.primaries=raster.primaries;color.transfer=raster.transfer;
        color.icc=raster.icc.data();color.icc_size=raster.icc.size();
        return write_rgb_jpeg(raster.width,raster.height,raster.pixels.data(),color,path,quality);
    }
    // AVIF cannot retain all 16-bit codes: use the explicitly selected 10/12-bit depth.
    auto image=from_rgb(raster.width,raster.height,raster.pixels.data(),raster.bits>8,
        avif_source_depth(raster.bits,quality),raster.icc.empty()?raster.primaries:2,raster.icc.empty()?raster.transfer:2,quality,false,raster.gray||(raster.icc.size()>=20 && !std::memcmp(raster.icc.data()+16,"GRAY",4)));
    if(!image)return -94;
    if(!raster.icc.empty() && avifImageSetProfileICC(image.get(),raster.icc.data(),raster.icc.size())!=AVIF_RESULT_OK)return -80;
    return write_source(image.get(),target,path,quality,info);
}
