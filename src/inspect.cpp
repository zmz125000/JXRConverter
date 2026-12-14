#include "native/image_size.h"
#include "jxrc/converter.hpp"
#include "codec_api.h"
#include "input_format.h"
#include "heif_decode.h"
#include "regular_decode.h"
#include "linear_color_profile.h"
#include <avif/avif.h>
#include <algorithm>
#include <jxl/decode_cxx.h>
#include <libraw/libraw.h>
#include <fstream>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace jxrc {
ImageInfo inspect(const std::filesystem::path& input) {
    return inspect(input,{});
}
ImageInfo inspect(const std::filesystem::path& input,const std::function<bool()>& cancelled) {
    if(cancelled&&cancelled())throw std::runtime_error("Inspection cancelled");
    std::ifstream stream(input,std::ios::binary|std::ios::ate);
    if(!stream)throw std::runtime_error("Cannot open image");
    auto length=stream.tellg();if(length<=0||length>512LL*1024*1024)throw std::runtime_error("Input exceeds inspection limit");
    std::vector<uint8_t> bytes(static_cast<size_t>(length));stream.seekg(0);
    for(size_t offset=0;offset<bytes.size();) {
        if(cancelled&&cancelled())throw std::runtime_error("Inspection cancelled");
        const size_t count=cancelled?std::min<size_t>(256*1024,bytes.size()-offset):bytes.size()-offset;
        if(!stream.read(reinterpret_cast<char*>(bytes.data()+offset),count))throw std::runtime_error("Cannot read image");offset+=count;
    }
    stream.close();
    if(cancelled&&cancelled())throw std::runtime_error("Inspection cancelled");
    return inspect_bytes(bytes);
}
ImageInfo inspect_bytes(const std::vector<uint8_t>& bytes) {
    if(bytes.empty()||bytes.size()>512u*1024*1024)throw std::runtime_error("Input exceeds inspection limit");
    ImageInfo out;
    if(bytes.size()>2&&bytes[0]==255&&bytes[1]==216) {
        const auto jpeg=decode_jpeg(bytes.data(),bytes.size(),true);
        out.width=jpeg.width;out.height=jpeg.height;out.bits=jpeg.bits;out.format="JPEG";
        out.gainmap=is_uhdr_image(const_cast<uint8_t*>(bytes.data()),static_cast<int>(bytes.size()))==1;out.transfer="sRGB";
        if(out.gainmap)out.transfer="Gain map";
        out.hdr=out.gainmap;
        out.primaries=jpeg.icc.empty()?"sRGB":"ICC";
        out.source_primaries=source_primaries(1,jpeg.icc.data(),jpeg.icc.size());
        out.wide_gamut=!jpeg.cmyk&&icc_needs_wide_gamut(jpeg.icc.data(),jpeg.icc.size());
        if(jpeg.orientation>=5)std::swap(out.width,out.height);
    } else if(is_avif_input(bytes.data(),bytes.size())) {
        std::unique_ptr<avifDecoder,decltype(&avifDecoderDestroy)> dec(avifDecoderCreate(),avifDecoderDestroy);
        if(!dec)throw std::runtime_error("Cannot allocate AVIF inspector");
        dec->imageSizeLimit=AVIF_DEFAULT_IMAGE_SIZE_LIMIT;
        dec->imageDimensionLimit=0;
        if(avifDecoderSetIOMemory(dec.get(),bytes.data(),bytes.size())!=AVIF_RESULT_OK||avifDecoderParse(dec.get())!=AVIF_RESULT_OK)throw std::runtime_error("Unsupported AVIF/HEIF header");
        auto* image=dec->image;out.width=image->width;out.height=image->height;out.bits=image->depth;out.format="AVIF";
        out.gainmap=image->gainMap!=nullptr;out.animated=dec->imageCount>1;
        out.transfer=out.gainmap?"Gain map":image->transferCharacteristics==16?"PQ":image->transferCharacteristics==18?"HLG":image->transferCharacteristics==8?"Linear":"SDR";
        out.hdr=out.gainmap||image->transferCharacteristics==16||image->transferCharacteristics==18||image->transferCharacteristics==8;
        out.primaries=image->icc.size?"ICC":image->colorPrimaries==9?"BT.2020":image->colorPrimaries==12?"Display P3":"BT.709";
        out.source_primaries=source_primaries(image->colorPrimaries,image->icc.data,
            image->transferCharacteristics==16||image->transferCharacteristics==18?0:image->icc.size);
        out.wide_gamut=image->colorPrimaries==9||image->colorPrimaries==12||icc_needs_wide_gamut(image->icc.data,image->icc.size);
        int orientation=source_orientation(bytes.data(),bytes.size(),1,nullptr);if(orientation>=5)std::swap(out.width,out.height);
    } else if(is_heif_input(bytes.data(),bytes.size())) {
        out=inspect_heif(bytes.data(),bytes.size());
    } else if(bytes.size()>=2&&((bytes[0]==255&&bytes[1]==10)||(bytes.size()>=12&&!std::memcmp(bytes.data(),"\0\0\0\x0cJXL \r\n\x87\n",12)))) {
        auto dec=JxlDecoderMake(nullptr);
        if(!dec||JxlDecoderSubscribeEvents(dec.get(),JXL_DEC_BASIC_INFO|JXL_DEC_COLOR_ENCODING)!=JXL_DEC_SUCCESS)throw std::runtime_error("Cannot allocate JXL inspector");
        JxlDecoderSetInput(dec.get(),bytes.data(),bytes.size());JxlDecoderCloseInput(dec.get());
        float intensity=0;bool floating=false;
        for(;;){auto status=JxlDecoderProcessInput(dec.get());
            if(status==JXL_DEC_BASIC_INFO) {
                JxlBasicInfo info{};if(JxlDecoderGetBasicInfo(dec.get(),&info)!=JXL_DEC_SUCCESS)break;
                out.width=info.xsize;out.height=info.ysize;out.bits=info.bits_per_sample;out.format="JXL";
                intensity=info.intensity_target;out.animated=info.have_animation;out.hdr=intensity>=400.f;
                floating=info.exponent_bits_per_sample>0;
            }
            else if(status==JXL_DEC_COLOR_ENCODING){JxlColorEncoding color{};
                if(JxlDecoderGetColorAsEncodedProfile(dec.get(),JXL_COLOR_PROFILE_TARGET_ORIGINAL,&color)==JXL_DEC_SUCCESS) {
                    out.transfer=color.transfer_function==JXL_TRANSFER_FUNCTION_PQ?"PQ":color.transfer_function==JXL_TRANSFER_FUNCTION_HLG?"HLG":color.transfer_function==JXL_TRANSFER_FUNCTION_LINEAR?"Linear":"SDR";
                    out.hdr=out.hdr||(intensity==80.f&&color.transfer_function==JXL_TRANSFER_FUNCTION_LINEAR&&color.primaries==JXL_PRIMARIES_SRGB)||color.transfer_function==JXL_TRANSFER_FUNCTION_PQ||color.transfer_function==JXL_TRANSFER_FUNCTION_HLG;
                    out.primaries=color.primaries==JXL_PRIMARIES_2100?"BT.2020":color.primaries==JXL_PRIMARIES_P3?"Display P3":"BT.709";
                    out.wide_gamut=color.primaries!=JXL_PRIMARIES_SRGB&&color.color_space!=JXL_COLOR_SPACE_GRAY;
                    out.extended_rgb=floating && color.color_space==JXL_COLOR_SPACE_RGB && color.transfer_function==JXL_TRANSFER_FUNCTION_LINEAR;
                    out.scrgb=out.extended_rgb && color.white_point==JXL_WHITE_POINT_D65 &&
                        color.primaries==JXL_PRIMARIES_SRGB && intensity==80.f;
                    if(color.color_space!=JXL_COLOR_SPACE_GRAY)
                        out.source_primaries=color.white_point!=JXL_WHITE_POINT_D65?ColorPrimaries::custom:
                            color.primaries==JXL_PRIMARIES_P3?ColorPrimaries::display_p3:
                            color.primaries==JXL_PRIMARIES_2100?ColorPrimaries::bt2020:
                            color.primaries==JXL_PRIMARIES_SRGB?ColorPrimaries::bt709:ColorPrimaries::custom;
                } else {
                    out.transfer="ICC";out.primaries="ICC";
                    out.source_primaries=ColorPrimaries::custom;
                    size_t size=0;
                    if(JxlDecoderGetICCProfileSize(dec.get(),JXL_COLOR_PROFILE_TARGET_ORIGINAL,&size)==JXL_DEC_SUCCESS&&size&&size<=16u*1024*1024) {
                        std::vector<uint8_t> icc(size);
                        if(JxlDecoderGetColorAsICCProfile(dec.get(),JXL_COLOR_PROFILE_TARGET_ORIGINAL,icc.data(),icc.size())==JXL_DEC_SUCCESS) {
                            out.source_primaries=source_primaries(2,icc.data(),icc.size());
                            out.wide_gamut=icc_needs_wide_gamut(icc.data(),icc.size());
                        }
                    }
                }
                break;
            }else if(status==JXL_DEC_ERROR||status==JXL_DEC_NEED_MORE_INPUT||status==JXL_DEC_SUCCESS)break;
        }
        if(jxl_exif_orientation(bytes.data(),bytes.size())>=5)std::swap(out.width,out.height);
    } else if(bytes.size()>=4&&bytes[0]=='I'&&bytes[1]=='I'&&bytes[2]==0xbc&&bytes[3]==1) {
        out=inspect_jxr(bytes.data(),bytes.size());
    } else if(is_regular_image(bytes.data(),bytes.size())) {
        out=inspect_regular(bytes.data(),bytes.size());
    } else {
        auto storage=std::make_unique<LibRaw>();
        auto& raw=*storage;
        if(raw.open_buffer(bytes.data(),bytes.size())!=LIBRAW_SUCCESS)throw std::runtime_error("Image header inspection unavailable");
        out.width=raw.imgdata.sizes.width;out.height=raw.imgdata.sizes.height;out.raw=true;out.format="RAW";out.transfer="Sensor";out.primaries="Camera";
        if(raw.imgdata.sizes.flip==5||raw.imgdata.sizes.flip==6)std::swap(out.width,out.height);
        out.bits=raw.get_internal_data_pointer()->unpacker_data.tiff_bps;
    }
    if(!out.width||!out.height||!fits_working_image(out.width,out.height))throw std::runtime_error("Invalid or oversized image dimensions");
    return out;
}
}
