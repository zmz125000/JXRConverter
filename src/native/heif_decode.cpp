#include "image_size.h"
// HEIC container/HEVC decoding is native on every platform. Apple/ProXDR
// gain-map interpretation follows LocalViewer's HeifContainer/AppleGainMapDecode.
#include "heif_decode.h"
#include "animation_decode.h"
#include "hdr_parallel.h"
#include "linear_color_profile.h"
#include "ultrahdr/jpegdecoderhelper.h"
#include <libheif/heif.h>
#include <libheif/heif_sequences.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <future>
#include <stdexcept>

namespace {

void check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
void checked(heif_error error){if(error.code!=heif_error_Ok)throw std::runtime_error(std::string("HEIC: ")+(error.message?error.message:"decode failed"));}
using Context=std::unique_ptr<heif_context,decltype(&heif_context_free)>;
using Handle=std::unique_ptr<heif_image_handle,decltype(&heif_image_handle_release)>;
using Image=std::unique_ptr<heif_image,decltype(&heif_image_release)>;
Context open_input(const uint8_t* data,size_t size) {
    Context context(heif_context_alloc(),heif_context_free);
    check(context!=nullptr,"Cannot allocate HEIC decoder");
    auto* limits=heif_context_get_security_limits(context.get());
    limits->max_image_size_pixels=UINT32_MAX;
    limits->max_color_profile_size=16*1024*1024;
    heif_context_set_max_decoding_threads(context.get(),std::min(4u,hdr_pixel_jobs(UINT32_MAX)));
    checked(heif_context_read_from_memory_without_copy(context.get(),data,size,nullptr));
    return context;
}

struct Input {
    Context context;
    Handle base{nullptr,heif_image_handle_release},gain{nullptr,heif_image_handle_release};
    std::vector<uint8_t> exif;
    explicit Input(Context ctx):context(std::move(ctx)){
        heif_image_handle* handle=nullptr;checked(heif_context_get_primary_image_handle(context.get(),&handle));base.reset(handle);
        check(heif_image_handle_get_width(handle)>0&&heif_image_handle_get_height(handle)>0&&fits_working_image(heif_image_handle_get_width(handle),heif_image_handle_get_height(handle)),"HEIC dimensions exceed limit");
        heif_item_id id=0;
        if(heif_image_handle_get_list_of_metadata_block_IDs(handle,"Exif",&id,1)==1){
            const auto n=heif_image_handle_get_metadata_size(handle,id);check(n<=1024*1024,"HEIC EXIF exceeds limit");
            std::vector<uint8_t> raw(n);checked(heif_image_handle_get_metadata(handle,id,raw.data()));
            if(n>=4){const size_t at=4+size_t(raw[0])*16777216+size_t(raw[1])*65536+size_t(raw[2])*256+raw[3];if(at<n)exif.assign(raw.begin()+at,raw.end());}
        }
        const int count=heif_image_handle_get_number_of_auxiliary_images(handle,0);check(count>=0&&count<=1024,"HEIC auxiliary count exceeds limit");
        std::vector<heif_item_id> ids(count);heif_image_handle_get_list_of_auxiliary_image_IDs(handle,0,ids.data(),count);
        for(auto aux:ids){
            heif_image_handle* candidate=nullptr;checked(heif_image_handle_get_auxiliary_image_handle(handle,aux,&candidate));Handle owned(candidate,heif_image_handle_release);
            const char* type=nullptr;checked(heif_image_handle_get_auxiliary_type(candidate,&type));const std::string urn=type?type:"";heif_image_handle_release_auxiliary_type(candidate,&type);
            if(urn.find("urn:com:apple:photo:2020:aux:hdrgainmap")!=std::string::npos){check(!gain,"Multiple HEIC gain maps are unsupported");gain=std::move(owned);}
            else if(urn.find("gainmap")!=std::string::npos||urn.find("21496")!=std::string::npos)throw std::runtime_error("Unsupported HEIC gain-map metadata; refusing to discard the map");
        }
    }
};
struct Proxdr {const uint8_t* jpeg=nullptr;size_t size=0;float boost=1,display=1;};
Proxdr proxdr(const uint8_t* data,size_t size){
    Proxdr out;if(size<256)return out;const auto* end=data+size;const auto* tail=end-std::min<size_t>(size,768);
    const uint8_t magic[]={'j','x','r','s'},name[]={'l','o','c','a','l','.','h','d','r'};
    if(std::search(tail,end,magic,magic+4)==end||std::search(tail,end,name,name+9)==end)return out;
    const auto* marker=std::find_end(data,end,magic,magic+4);
    const uint8_t json[]={'[','{'};const auto* catalog=std::find_end(data,marker,json,json+2);
    check(catalog!=marker,"Malformed ProXDR catalog");
    const uint8_t eoi[]={255,217},soi[]={255,216,255};const auto* last=std::find_end(data,catalog,eoi,eoi+2);check(last!=catalog,"Missing ProXDR gain map");
    const auto* first=std::find_end(data,last,soi,soi+3);check(first!=last&&first-data>=84,"Malformed ProXDR JPEG");
    const size_t metadataOffset=size_t(last-data)+18,catalogOffset=size_t(catalog-data);check(metadataOffset<=catalogOffset&&catalogOffset-metadataOffset>=144,"Malformed ProXDR metadata");const auto* metadata=data+metadataOffset;
    auto f32=[&](size_t offset){uint32_t word=0;for(unsigned i=0;i<4;++i)word|=uint32_t(metadata[offset+i])<<(i*8);float f;std::memcpy(&f,&word,4);return f;};
    // A neutral gain map (maximum ratio 1) is valid too. Do not invent
    // headroom or reject the HEIC just because the camera recorded no boost.
    out.boost=f32(16);out.display=f32(132);check(std::isfinite(out.boost)&&out.boost>=1&&out.boost<=64,"Invalid ProXDR boost");
    if(!std::isfinite(out.display)||out.display<1.01f||out.display>64)out.display=1000.f/203;
    out.display=std::max(out.display,out.boost);out.jpeg=first;out.size=size_t(last+2-first);return out;
}
using Nclx=std::unique_ptr<heif_color_profile_nclx,decltype(&heif_nclx_color_profile_free)>;
Nclx read_color(RegularImage& raster,heif_image* decoded,heif_image_handle* handle=nullptr) {
    heif_color_profile_nclx* raw=nullptr;
    // Some conversion shortcuts (notably identity/GBR to interleaved RGB),
    // and scaling, omit profiles on the decoded image. With passthrough enabled
    // the source handle still describes these unchanged transfer-encoded codes.
    if((heif_image_get_nclx_color_profile(decoded,&raw).code!=heif_error_Ok||!raw)&&handle)
        heif_image_handle_get_nclx_color_profile(handle,&raw);
    Nclx nclx(raw,heif_nclx_color_profile_free);
    if(nclx){raster.primaries=nclx->color_primaries;raster.transfer=nclx->transfer_characteristics;}
    const bool decodedIcc=heif_image_get_raw_color_profile_size(decoded)!=0;
    const auto iccSize=decodedIcc?heif_image_get_raw_color_profile_size(decoded):handle?heif_image_handle_get_raw_color_profile_size(handle):0;
    check(iccSize<=16u*1024*1024,"HEIC ICC exceeds limit");
    if(iccSize){raster.icc.resize(iccSize);checked(decodedIcc?heif_image_get_raw_color_profile(decoded,raster.icc.data()):heif_image_handle_get_raw_color_profile(handle,raster.icc.data()));if(!nclx){raster.primaries=2;raster.transfer=2;}}
    return nclx;
}

Image decode_pixels(heif_image_handle* handle,bool map,unsigned edge){
    heif_decoding_options* rawOptions=heif_decoding_options_alloc();check(rawOptions,"Cannot allocate HEIC options");
    std::unique_ptr<heif_decoding_options,decltype(&heif_decoding_options_free)> options(rawOptions,heif_decoding_options_free);options->convert_hdr_to_8bit=0;
    // Keeping integer precision alone does not retain the source color space:
    // libheif otherwise targets sRGB and can leave PQ/HLG codes tagged as SDR.
    // Perform only the source YCbCr-to-RGB conversion here; our shared color
    // pipeline applies the source transfer and gamut afterward.
    options->output_image_nclx_profile_passthrough=1;
    heif_image* decoded=nullptr;
    // Decode original integer precision. Apple gain maps use the luma codes,
    // rather than RGB conversion which could apply an unrelated color profile.
    const int bits=heif_image_handle_get_luma_bits_per_pixel(handle);check(bits>=8&&bits<=16,"Unsupported HEIC sample depth");
    const auto chroma=map?heif_chroma_undefined:bits>8?heif_chroma_interleaved_RRGGBBAA_LE:heif_chroma_interleaved_RGBA;
    checked(heif_decode_image(handle,&decoded,map?heif_colorspace_undefined:heif_colorspace_RGB,chroma,options.get()));Image image(decoded,heif_image_release);
    if(edge&&std::max(heif_image_get_primary_width(decoded),heif_image_get_primary_height(decoded))>int(edge)){
        const unsigned w=heif_image_get_primary_width(decoded),h=heif_image_get_primary_height(decoded),longest=std::max(w,h);heif_image* small=nullptr;
        checked(heif_image_scale_image(decoded,&small,std::max(1u,unsigned(uint64_t(w)*edge/longest)),std::max(1u,unsigned(uint64_t(h)*edge/longest)),nullptr));image.reset(small);decoded=small;
    }
    return image;
}

RegularImage decode_base(heif_image_handle* handle,unsigned edge) {
    const auto image=decode_pixels(handle,false,edge);
    auto* decoded=image.get();
    const int bits=heif_image_handle_get_luma_bits_per_pixel(handle);
    RegularImage raster;raster.width=heif_image_get_primary_width(decoded);raster.height=heif_image_get_primary_height(decoded);raster.bits=bits;raster.format="HEIC";
    check(raster.width&&raster.height&&fits_working_image(raster.width,raster.height),"Invalid HEIC image dimensions");
    int stride=0;const auto channel=heif_channel_interleaved;const uint8_t* pixels=heif_image_get_plane_readonly(decoded,channel,&stride);check(pixels&&stride>0,"Missing HEIC pixels");
    const unsigned actualBits=heif_image_get_bits_per_pixel_range(decoded,channel);check(actualBits>=8&&actualBits<=16,"Invalid HEIC decoded precision");
    const bool sixteen=bits>8;const unsigned max=(1u<<actualBits)-1;
    raster.pixels.resize(size_t(raster.width)*raster.height*(sixteen?8:4));
    const bool premultiplied=heif_image_is_premultiplied_alpha(decoded);
    if(!sixteen&&!premultiplied&&actualBits==8) {
        for(unsigned y=0;y<raster.height;++y)
            std::memcpy(raster.pixels.data()+size_t(y)*raster.width*4,pixels+size_t(y)*stride,size_t(raster.width)*4);
        read_color(raster,decoded,handle);
        return raster;
    }
    for(unsigned y=0;y<raster.height;++y)for(unsigned x=0;x<raster.width;++x){
        const uint8_t* p=pixels+size_t(y)*stride+x*(sixteen?8:4);
        unsigned codes[4]{};
        for(unsigned c=0;c<4;++c){codes[c]=sixteen?p[c*2]|unsigned(p[c*2+1])<<8:p[c];}
        for(unsigned c=0;c<4;++c){double value=std::min(codes[c],max)/double(max);if(premultiplied&&c<3)value=codes[3]?std::min(1.,double(codes[c])/codes[3]):0.;
            const size_t at=(size_t(y)*raster.width+x)*4+c;if(sixteen){const uint16_t code=uint16_t(std::lround(value*65535));std::memcpy(raster.pixels.data()+at*2,&code,2);}else raster.pixels[at]=uint8_t(std::lround(value*255));}
    }
    read_color(raster,decoded,handle);
    return raster;
}
using Track=std::unique_ptr<heif_track,decltype(&heif_track_release)>;

Track visual_track(const heif_context* context) {
    Track video(nullptr,heif_track_release);
    if(!heif_context_has_sequence(context))return video;
    const int count=heif_context_number_of_sequence_tracks(context);
    if(count<=0)return video;
    std::vector<uint32_t> ids(size_t(count),0);
    heif_context_get_track_ids(context,ids.data());
    for(const auto id:ids) {
        Track track(heif_context_get_track(context,id),heif_track_release);
        if(!track)continue;
        const auto handler=heif_track_get_track_handler_type(track.get());
        if(handler==heif_track_type_image_sequence)return track;
        if(handler==heif_track_type_video&&!video)video=std::move(track);
    }
    return video;
}

class Sequence {
public:
    explicit Sequence(heif_track* track):track_(track) {
        check(bool(options_),"Cannot allocate HEIF sequence options");
        options_->output_image_nclx_profile_passthrough=1;
        options_->convert_hdr_to_8bit=0;
        // Import each stored frame once, including sequences that loop forever.
        options_->ignore_sequence_editlist=1;
    }
    Image next() {
        heif_image* decoded=nullptr;
        const auto result=heif_track_decode_next_image(track_,&decoded,heif_colorspace_undefined,heif_chroma_undefined,options_.get());
        Image image(decoded,heif_image_release);
        if(result.code==heif_error_End_of_sequence)return Image(nullptr,heif_image_release);
        checked(result);
        check(bool(image),"Missing HEIF sequence frame");
        return image;
    }
private:
    heif_track* track_;
    std::unique_ptr<heif_decoding_options,decltype(&heif_decoding_options_free)> options_{
        heif_decoding_options_alloc(),heif_decoding_options_free};
};

RegularImage sequence_frame(heif_image* frame,bool pixels) {
    RegularImage raster;
    const int width=heif_image_get_primary_width(frame),height=heif_image_get_primary_height(frame);
    check(width>0&&height>0&&fits_working_image(width,height),"Invalid HEIF sequence frame dimensions");
    raster.width=unsigned(width);raster.height=unsigned(height);raster.format="HEIC";
    const auto nclx=read_color(raster,frame);
    const int depth=heif_image_get_bits_per_pixel_range(frame,heif_channel_Y);
    check(depth==8||depth==10||depth==12,"Unsupported HEIF sequence sample depth");
    raster.bits=unsigned(depth);
    if(!pixels)return raster;

    // Use the decoded YUV planes directly. Asking libheif to return RGB for a
    // sequence can replace the original NCLX, even with passthrough requested.
    avifPixelFormat format;
    switch(heif_image_get_chroma_format(frame)) {
    case heif_chroma_monochrome:format=AVIF_PIXEL_FORMAT_YUV400;break;
    case heif_chroma_420:format=AVIF_PIXEL_FORMAT_YUV420;break;
    case heif_chroma_422:format=AVIF_PIXEL_FORMAT_YUV422;break;
    case heif_chroma_444:format=AVIF_PIXEL_FORMAT_YUV444;break;
    default:throw std::runtime_error("Unsupported HEIF sequence pixel layout");
    }
    avifImage image{};
    image.width=raster.width;image.height=raster.height;image.depth=raster.bits;
    image.yuvFormat=format;
    image.yuvRange=nclx&&nclx->full_range_flag?AVIF_RANGE_FULL:AVIF_RANGE_LIMITED;
    image.colorPrimaries=static_cast<avifColorPrimaries>(raster.primaries);
    image.transferCharacteristics=static_cast<avifTransferCharacteristics>(raster.transfer);
    image.matrixCoefficients=static_cast<avifMatrixCoefficients>(
        nclx?uint16_t(nclx->matrix_coefficients):uint16_t(AVIF_MATRIX_COEFFICIENTS_UNSPECIFIED));
    const auto plane=[&](heif_channel channel,uint32_t& row_bytes) {
        size_t stride=0;
        const auto* data=heif_image_get_plane_readonly2(frame,channel,&stride);
        check(data&&stride>0&&stride<=UINT32_MAX,"Missing HEIF sequence color plane");
        check(heif_image_get_bits_per_pixel_range(frame,channel)==depth,"Mixed HEIF sequence plane depths");
        row_bytes=uint32_t(stride);
        return const_cast<uint8_t*>(data); // libavif borrows the input planes read-only.
    };
    image.yuvPlanes[0]=plane(heif_channel_Y,image.yuvRowBytes[0]);
    if(format!=AVIF_PIXEL_FORMAT_YUV400) {
        image.yuvPlanes[1]=plane(heif_channel_Cb,image.yuvRowBytes[1]);
        image.yuvPlanes[2]=plane(heif_channel_Cr,image.yuvRowBytes[2]);
    }
    if(heif_image_has_channel(frame,heif_channel_Alpha)) {
        image.alphaPlane=plane(heif_channel_Alpha,image.alphaRowBytes);
        image.alphaPremultiplied=heif_image_is_premultiplied_alpha(frame);
    }
    avifRGBImage rgba{};
    avifRGBImageSetDefaults(&rgba,&image);
    rgba.format=AVIF_RGB_FORMAT_RGBA;
    rgba.depth=depth>8?16:8;
    rgba.chromaUpsampling=AVIF_CHROMA_UPSAMPLING_BEST_QUALITY;
    rgba.maxThreads=int(jxrc_limit_threads(4));
    check(raster.width<=UINT32_MAX/(rgba.depth/2),"HEIF sequence row is too wide");
    rgba.rowBytes=raster.width*(rgba.depth/2);
    raster.pixels.resize(size_t(rgba.rowBytes)*raster.height);
    rgba.pixels=raster.pixels.data();
    check(avifImageYUVToRGB(&image,&rgba)==AVIF_RESULT_OK,"Cannot convert HEIF sequence pixels to RGB");
    return raster;
}

}

bool is_heif_input(const uint8_t* data,size_t size){
    if(!data||size<16||std::memcmp(data+4,"ftyp",4))return false;
    const size_t box=size_t(data[0])*16777216+size_t(data[1])*65536+size_t(data[2])*256+data[3];if(box<16||box>size)return false;
    for(size_t at=8;at+4<=box;at+=4){if(at==12)continue;for(const auto* brand:{"heic","heix","hevc","hevx","heim","heis","hevm","hevs","msf1"})if(!std::memcmp(data+at,brand,4))return true;}
    return false;
}
float apple_gainmap_headroom(const std::vector<uint8_t>& bytes){
    if(bytes.size()<8)return 0;
    auto u16=[&](size_t p,bool be)->uint32_t{if(p>bytes.size()-2)throw std::runtime_error("Truncated Apple EXIF");return be?uint32_t(bytes[p])*256+bytes[p+1]:uint32_t(bytes[p+1])*256+bytes[p];};
    auto u32=[&](size_t p,bool be)->uint32_t{if(p>bytes.size()-4)throw std::runtime_error("Truncated Apple EXIF");return be?u16(p,be)*65536+u16(p+2,be):u16(p+2,be)*65536+u16(p,be);};
    const bool be=bytes[0]=='M';if(!be&&bytes[0]!='I')return 0;
    size_t at=u32(4,be);bool maker=false,have=false;size_t origin=0;bool order=be;double tag33=0,tag48=0;
    for(unsigned depth=0;at&&depth<4;++depth){const size_t count=u16(at,order);check(count<=512&&at+2<=bytes.size()&&count<=(bytes.size()-at-2)/12,"Invalid Apple EXIF directory");bool jumped=false;
        for(size_t i=0;i<count;++i){const size_t p=at+2+i*12;const auto tag=u16(p,order),type=u16(p+2,order),value=u32(p+8,order);
            if(!maker&&tag==0x8769){at=value;jumped=true;break;}
            if(!maker&&tag==0x927c&&value<=bytes.size()-14&&!std::memcmp(bytes.data()+value,"Apple iOS\0",10)){origin=value;order=bytes[value+12]=='M';at=value+14;maker=true;jumped=true;break;}
            if(maker&&(tag==33||tag==48)&&(type==5||type==10)&&u32(p+4,order)==1){const size_t pos=origin+value;const auto denominator=u32(pos+4,order);if(!denominator)continue;const double numerator=type==10?int32_t(u32(pos,order)):double(u32(pos,order));if(tag==33)tag33=numerator/denominator;else tag48=numerator/denominator;have=true;}
        }
        if(maker&&have)break;if(!jumped)at=u32(at+2+count*12,order);
    }
    if(!have)return 0;
    const double stops=tag33<1?(tag48<=.01?-20*tag48+1.8:-.101*tag48+1.601):(tag48<=.01?-70*tag48+3:-.303*tag48+2.303);
    const double headroom=std::pow(2.,std::max(0.,stops));check(std::isfinite(headroom)&&headroom<=64,"Invalid Apple HDR headroom");return float(headroom);
}
jxrc::ImageInfo inspect_heif(const uint8_t* data,size_t size){
    auto context=open_input(data,size);
    if(auto track=visual_track(context.get())) {
        Sequence sequence(track.get());
        const auto first=sequence.next();
        check(bool(first),"HEIF sequence contains no frames");
        auto info=inspect_regular(sequence_frame(first.get(),false));
        info.animated=true;
        return info;
    }
    Input input(std::move(context));const auto* base=input.base.get();jxrc::ImageInfo info;info.format="HEIC";info.width=heif_image_handle_get_width(base);info.height=heif_image_handle_get_height(base);info.bits=heif_image_handle_get_luma_bits_per_pixel(base);
    info.gainmap=bool(input.gain)||proxdr(data,size).jpeg;heif_color_profile_nclx* color=nullptr;
    if(heif_image_handle_get_nclx_color_profile(base,&color).code==heif_error_Ok&&color) {
        info.source_primaries=source_primaries(color->color_primaries);
        info.transfer=color->transfer_characteristics==16?"PQ":color->transfer_characteristics==18?"HLG":color->transfer_characteristics==8?"Linear":"SDR";
        info.primaries=color->color_primaries==9?"BT.2020":color->color_primaries==12?"Display P3":"BT.709";
        heif_nclx_color_profile_free(color);
    }else{info.transfer="SDR";info.primaries="ICC";}
    info.wide_gamut=info.primaries=="BT.2020"||info.primaries=="Display P3";
    const auto iccSize=heif_image_handle_get_raw_color_profile_size(base);
    if(iccSize&&iccSize<=16u*1024*1024) {
        std::vector<uint8_t> icc(iccSize);
        if(heif_image_handle_get_raw_color_profile(base,icc.data()).code==heif_error_Ok) {
            if(info.transfer=="SDR")info.source_primaries=source_primaries(2,icc.data(),icc.size());
            info.wide_gamut|=icc_needs_wide_gamut(icc.data(),icc.size());
        }
    }
    info.hdr=info.gainmap||info.transfer=="PQ"||info.transfer=="HLG"||info.transfer=="Linear";if(info.gainmap)info.transfer="Gain map";return info;
}
bool decode_heif_animation(const uint8_t* data,size_t size,const AnimationFrameReader& frame,
                           bool first_only,const std::function<bool()>& cancelled) {
    const auto context=open_input(data,size);
    const auto track=visual_track(context.get());
    if(!track)return false;
    Sequence sequence(track.get());
    bool decoded=false;
    for(;;) {
        if(cancelled&&cancelled())throw std::runtime_error("HEIF sequence decode cancelled");
        const auto image=sequence.next();
        if(!image)break;
        frame({sequence_frame(image.get(),true),{}});
        decoded=true;
        if(first_only)break;
    }
    check(decoded,"HEIF sequence contains no frames");
    return true;
}

namespace {
void decode_proxdr_map(const Proxdr& oppo,HeifSource& source) {
    ultrahdr::JpegDecoderHelper decoder;
    check(decoder.parseImage(oppo.jpeg,oppo.size).error_code==UHDR_CODEC_OK,"Invalid ProXDR gain-map JPEG");
    check(fits_working_image(decoder.getDecompressedImageWidth(),decoder.getDecompressedImageHeight()),"ProXDR gain map exceeds limit");
    check(decoder.decompressImage(oppo.jpeg,oppo.size,ultrahdr::DECODE_STREAM).error_code==UHDR_CODEC_OK,"ProXDR gain-map decode failed");
    const auto image=decoder.getDecompressedImage();
    check(image.fmt==UHDR_IMG_FMT_8bppYCbCr400||image.fmt==UHDR_IMG_FMT_24bppRGB888||image.fmt==UHDR_IMG_FMT_32bppRGBA8888,"Unsupported ProXDR map layout");
    source.gain.width=image.w;source.gain.height=image.h;source.gain.bits=8;
    source.gain.pixels.resize(size_t(image.w)*image.h*4);
    const unsigned channels=image.fmt==UHDR_IMG_FMT_8bppYCbCr400?1:image.fmt==UHDR_IMG_FMT_24bppRGB888?3:4;
    for(unsigned y=0;y<image.h;++y) {
        const auto* row=static_cast<const uint8_t*>(image.planes[0])+size_t(y)*image.stride[0]*channels;
        auto* out=source.gain.pixels.data()+size_t(y)*image.w*4;
        for(unsigned x=0;x<image.w;++x) {
            for(unsigned c=0;c<3;++c)out[c]=row[channels==1?0:c];
            out[3]=255;
            row+=channels;out+=4;
        }
    }
    source.max_boost=oppo.boost;source.display_ratio=oppo.display;
    source.encoded_gain=oppo.jpeg;source.encoded_gain_size=oppo.size;
}

void decode_apple_map(heif_image_handle* handle,unsigned edge,float boost,bool keep_codes,HeifSource& source) {
    const auto map=decode_pixels(handle,true,edge);
    const unsigned w=heif_image_get_primary_width(map.get()),h=heif_image_get_primary_height(map.get());
    check(fits_working_image(w,h),"Invalid HEIC gain-map dimensions");
    int stride=0;
    const auto* luma=heif_image_get_plane_readonly(map.get(),heif_channel_Y,&stride);
    const unsigned bits=heif_image_get_bits_per_pixel_range(map.get(),heif_channel_Y);
    const bool sixteen=heif_image_handle_get_luma_bits_per_pixel(handle)>8;
    check(luma&&stride>0&&bits>=8&&bits<=16,"Invalid HEIC gain-map luma");
    const unsigned maximum=(1u<<bits)-1,rgba_max=sixteen?65535:255;
    const double log_boost=std::log(boost);
    struct GainCode {float linear;uint8_t encoded;};
    std::vector<GainCode> table(maximum+1);
    for(unsigned i=0;i<=maximum;++i) {
        // Keep the original normalized precision before the nonlinear remap.
        const double v=std::lround(double(i)/maximum*rgba_max)/double(rgba_max);
        const double linear=v<.081?v/4.5:std::pow((v+.099)/1.099,1/.45);
        const float code=float(std::log1p((boost-1)*linear)/log_boost);
        table[i]={code,uint8_t(std::lround(255*code))};
    }
    source.gain.width=w;source.gain.height=h;source.gain.bits=8;
    source.gain.pixels.resize(size_t(w)*h*4);
    if(keep_codes)source.gain_codes.resize(size_t(w)*h*3);
    for(unsigned y=0;y<h;++y) {
        const auto* row=luma+size_t(y)*stride;
        for(unsigned x=0;x<w;++x) {
            uint16_t index=row[x];
            if(sixteen)std::memcpy(&index,row+size_t(x)*2,2);
            const auto value=table[std::min<unsigned>(index,maximum)];
            const size_t i=size_t(y)*w+x;
            std::fill_n(source.gain.pixels.data()+i*4,3,value.encoded);
            source.gain.pixels[i*4+3]=255;
            if(keep_codes)std::fill_n(source.gain_codes.data()+i*3,3,value.linear);
        }
    }
    source.max_boost=source.display_ratio=boost;
}
} // namespace

HeifSource decode_heif(const uint8_t* data,size_t size,unsigned edge,bool keep_gain_codes) {
    Input input(open_input(data,size));
    const auto oppo=proxdr(data,size);
    float apple_boost=1.f;
    if(!oppo.jpeg&&input.gain) {
        apple_boost=apple_gainmap_headroom(input.exif);
        check(apple_boost>1,"Missing Apple gain-map headroom; refusing to discard the map");
    }

    std::future<HeifSource> pending_gain;
    const size_t pixels=size_t(heif_image_handle_get_width(input.base.get()))*
                        heif_image_handle_get_height(input.base.get());
    const unsigned jobs=std::min(5u,hdr_pixel_jobs(pixels));
    if(jobs>1&&(oppo.jpeg||input.gain)) {
        try {
            pending_gain=std::async(std::launch::async,[=]{
                JxrcThreadBudget budget(1);
                HeifSource gain;
                if(oppo.jpeg)decode_proxdr_map(oppo,gain);
                else {
                    // Libheif's in-memory reader and item caches are shared
                    // within a context. Give the auxiliary decode its own.
                    Input auxiliary(open_input(data,size));
                    check(bool(auxiliary.gain),"Missing Apple gain map");
                    decode_apple_map(auxiliary.gain.get(),edge,apple_boost,keep_gain_codes,gain);
                }
                return gain;
            });
        } catch(const std::system_error&) {
            // A worker could not be started. Use the same decoders serially.
        }
        if(pending_gain.valid())heif_context_set_max_decoding_threads(input.context.get(),jobs-1);
    }
    auto base=decode_base(input.base.get(),edge);
    base.exif=std::move(input.exif);
    normalize_exif(base.exif);
    HeifSource source;
    if(pending_gain.valid())source=pending_gain.get();
    else if(oppo.jpeg)decode_proxdr_map(oppo,source);
    else if(input.gain)decode_apple_map(input.gain.get(),edge,apple_boost,keep_gain_codes,source);
    source.base=std::move(base);
    return source;
}
