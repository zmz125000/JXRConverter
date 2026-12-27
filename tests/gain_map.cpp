#include "gain_map.h"
#include "hdr_encode.h"
#include <avif/internal.h>
#include <jxl/decode_cxx.h>
#include <jxl/gain_map.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <stdexcept>
void gain_map_f32_tests(const std::filesystem::path&);
void gain_map_policy_tests(const std::filesystem::path&);
void gain_map_benchmark(const std::filesystem::path&);

namespace {
using Image=std::unique_ptr<avifImage,decltype(&avifImageDestroy)>;
void check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
void near(float a,float b,float tolerance,const char* message){check(std::abs(a-b)<=tolerance*std::max(1.f,std::abs(b)),message);}
Image rgb(unsigned w,unsigned h,unsigned depth,unsigned cp,unsigned tc,const std::vector<float>& pixels) {
    Image image(avifImageCreate(w,h,depth,AVIF_PIXEL_FORMAT_YUV444),avifImageDestroy);
    image->colorPrimaries=avifColorPrimaries(cp);image->transferCharacteristics=avifTransferCharacteristics(tc);
    image->matrixCoefficients=AVIF_MATRIX_COEFFICIENTS_IDENTITY;image->yuvRange=AVIF_RANGE_FULL;
    const unsigned maximum=(1u<<depth)-1;std::vector<uint8_t> codes(pixels.size()*(depth==8?1:2));
    for(size_t i=0;i<pixels.size();++i){const uint16_t v=uint16_t(std::lround(pixels[i]*maximum));if(depth==8)codes[i]=uint8_t(v);else std::memcpy(codes.data()+i*2,&v,2);}
    avifRGBImage source;avifRGBImageSetDefaults(&source,image.get());source.format=AVIF_RGB_FORMAT_RGBA;
    source.pixels=codes.data();source.rowBytes=w*4*(depth==8?1:2);
    check(avifImageRGBToYUV(image.get(),&source)==AVIF_RESULT_OK,"Gain-map fixture packing");return image;
}
void metadata(avifImage* image,Image gain) {
    image->gainMap=avifGainMapCreate();auto* gm=image->gainMap;gm->image=gain.release();gm->useBaseColorSpace=AVIF_TRUE;
    gm->baseHdrHeadroom={0,1};gm->alternateHdrHeadroom={4,1};gm->altColorPrimaries=image->colorPrimaries;
    gm->altTransferCharacteristics=AVIF_TRANSFER_CHARACTERISTICS_PQ;gm->altMatrixCoefficients=AVIF_MATRIX_COEFFICIENTS_BT709;
    gm->altDepth=10;gm->altPlaneCount=3;gm->altYUVRange=AVIF_RANGE_FULL;
    for(unsigned c=0;c<3;++c){gm->gainMapMin[c]={-1,1};gm->gainMapMax[c]={3,1};gm->gainMapGamma[c]={c+1,1};gm->baseOffset[c]={1,64};gm->alternateOffset[c]={1,128};}
}
float quant(float v,unsigned depth){const float maximum=float((1u<<depth)-1);return std::round(v*maximum)/maximum;}
std::vector<uint8_t> profile(const std::filesystem::path& dir,unsigned cp) {
    const float pixels[4]={.2f,.3f,.4f,1};const auto path=dir/("gain-profile-"+std::to_string(cp)+".jpg");
    check(encode_still_export_f32(pixels,1,1,cp==9?2:cp==12?1:0,0,path.string().c_str(),StillEncodeQuality(0))==0,"Gain ICC fixture encode");
    std::ifstream file(path,std::ios::binary);std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),{});
    return source_jpeg_icc(bytes.data(),bytes.size());
}
uint32_t be32(const uint8_t* p) {
    return uint32_t(p[0])<<24|uint32_t(p[1])<<16|uint32_t(p[2])<<8|p[3];
}
JxlGainMapBundle jxl_gain_bundle(const std::vector<uint8_t>& encoded) {
    for(size_t offset=0;encoded.size()-offset>=8;) {
        const uint32_t size=be32(encoded.data()+offset);
        if(size<8||size>encoded.size()-offset)break;
        if(!std::memcmp(encoded.data()+offset+4,"jhgm",4)) {
            JxlGainMapBundle bundle{};
            size_t count=0;
            check(JxlGainMapReadBundle(&bundle,encoded.data()+offset+8,size-8,&count)&&count==size-8,
                  "Invalid JXL gain-map bundle");
            return bundle;
        }
        offset+=size;
    }
    throw std::runtime_error("Missing JXL gain-map box");
}
std::vector<uint16_t> decode_jxl_gain(const JxlGainMapBundle& bundle,unsigned w,unsigned h,unsigned expected_bits=12) {
    check(bundle.gain_map_size>=2&&bundle.gain_map[0]==0xff&&bundle.gain_map[1]==0x0a,"Gain image must be a bare codestream");
    auto decoder=JxlDecoderMake(nullptr);
    check(decoder&&JxlDecoderSubscribeEvents(decoder.get(),JXL_DEC_BASIC_INFO|JXL_DEC_FULL_IMAGE)==JXL_DEC_SUCCESS&&
          JxlDecoderSetInput(decoder.get(),bundle.gain_map,bundle.gain_map_size)==JXL_DEC_SUCCESS,"Read gain image");
    JxlDecoderCloseInput(decoder.get());
    std::vector<uint16_t> map(size_t(w)*h*3);
    const JxlPixelFormat format{3,JXL_TYPE_UINT16,JXL_NATIVE_ENDIAN,0};
    for(;;) {
        const auto status=JxlDecoderProcessInput(decoder.get());
        if(status==JXL_DEC_BASIC_INFO) {
            JxlBasicInfo info{};
            check(JxlDecoderGetBasicInfo(decoder.get(),&info)==JXL_DEC_SUCCESS&&info.xsize==w&&info.ysize==h&&
                  info.bits_per_sample==expected_bits&&!info.have_animation,"Static JXL gain-image dimensions or depth");
        } else if(status==JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            check(JxlDecoderSetImageOutBuffer(decoder.get(),&format,map.data(),map.size()*2)==JXL_DEC_SUCCESS,"Gain image buffer");
        } else if(status==JXL_DEC_FULL_IMAGE)return map;
        else throw std::runtime_error("Could not decode the JXL gain image");
    }
}

}

void gain_map_f32_tests(const std::filesystem::path& dir) {
    const std::vector<float> base={.1f,.3f,.6f,.7f, .2f,.4f,.7f,.8f, .3f,.5f,.8f,.9f};
    const std::vector<float> gain={.1f,.3f,.7f,1, .2f,.4f,.8f,1, .3f,.5f,.9f,1};
    for(unsigned depth:{8u,10u,12u})for(unsigned cp:{1u,9u,12u})for(bool useBase:{false,true}) {
        auto image=rgb(3,1,depth,cp,13,base);metadata(image.get(),rgb(3,1,depth,2,8,gain));
        auto* gm=image->gainMap;gm->useBaseColorSpace=useBase;gm->altColorPrimaries=AVIF_COLOR_PRIMARIES_SMPTE432;
        // The gain image's transfer label must never gamma-decode gain codes.
        gm->image->transferCharacteristics=AVIF_TRANSFER_CHARACTERISTICS_PQ;
        std::vector<float> codes,hdr,sdr;unsigned w=0,h=0;uhdr_color_gamut_t gamut;
        check(decode_gain_map_f32(gm,codes,w,h)&&w==3&&h==1,"Gain-only F32 decode");
        for(unsigned i=0;i<3;++i)for(unsigned c=0;c<3;++c)near(codes[i*3+c],quant(gain[i*4+c],depth),1e-7f,"Gain-only decoder applied a color transfer");
        check(reconstruct_gain_map_f32(image.get(),hdr,gamut,&sdr)&&gamut==UHDR_CG_DISPLAY_P3,"General gain reconstruction");
        const auto eotf=avifTransferCharacteristicsGetGammaToLinearFunction(AVIF_TRANSFER_CHARACTERISTICS_SRGB);
        double input[3][3],output[3][3];const auto math=useBase?avifColorPrimaries(cp):avifColorPrimaries(AVIF_COLOR_PRIMARIES_SMPTE432);
        check(avifColorPrimariesComputeRGBToRGBMatrix(avifColorPrimaries(cp),math,input)&&avifColorPrimariesComputeRGBToRGBMatrix(math,AVIF_COLOR_PRIMARIES_SMPTE432,output),"Reference color matrices");
        for(unsigned i=0;i<3;++i) {
            float linear[3],work[3]{},expected[3]{},expectedSdr[3]{};
            for(unsigned c=0;c<3;++c)linear[c]=eotf(quant(base[i*4+c],depth));
            for(unsigned r=0;r<3;++r)for(unsigned c=0;c<3;++c)work[r]+=float(input[r][c])*linear[c];
            float boosted[3];for(unsigned c=0;c<3;++c)boosted[c]=(work[c]+1.f/64)*std::exp2(-1+4*std::pow(codes[i*3+c],1.f/(c+1)))-1.f/128;
            for(unsigned r=0;r<3;++r)for(unsigned c=0;c<3;++c){expected[r]+=float(output[r][c])*boosted[c];expectedSdr[r]+=float(output[r][c])*work[c];}
            for(unsigned c=0;c<3;++c){near(hdr[i*4+c],expected[c],3e-5f,"F32 gain gamma/offset/gamut math");near(sdr[i*4+c],expectedSdr[c],3e-5f,"Paired SDR source changed");}
            near(hdr[i*4+3],quant(base[i*4+3],depth),1e-7f,"Gain reconstruction changed alpha");
        }
        gm->gainMapGamma[0].n=0;check(!reconstruct_gain_map_f32(image.get(),hdr,gamut),"Invalid gain gamma accepted");
    }
    // Bilinear interpolation is in encoded float codes, before gain gamma.
    auto scaled=rgb(3,1,8,1,8,{.25f,.25f,.25f,1,.25f,.25f,.25f,1,.25f,.25f,.25f,1});
    metadata(scaled.get(),rgb(2,1,8,2,8,{0,0,0,1,1,1,1,1}));
    for(unsigned c=0;c<3;++c){scaled->gainMap->gainMapMin[c]={0,1};scaled->gainMap->gainMapMax[c]={4,1};scaled->gainMap->gainMapGamma[c]={2,1};scaled->gainMap->baseOffset[c]={0,1};scaled->gainMap->alternateOffset[c]={0,1};}
    std::vector<float> hdr,sdr;uhdr_color_gamut_t gamut;
    check(reconstruct_gain_map_f32(scaled.get(),hdr,gamut,&sdr),"F32 gain resampling");
    near(hdr[4],quant(.25f,8)*std::exp2(4*std::sqrt(.5f)),1e-5f,"Gain resampling/gamma order or intermediate quantization");
    // F32 must retain headroom beyond both PQ and half-float limits.
    for(unsigned c=0;c<3;++c)scaled->gainMap->gainMapMax[c]={20,1};
    scaled->gainMap->alternateHdrHeadroom={20,1};
    check(reconstruct_gain_map_f32(scaled.get(),hdr,gamut)&&hdr[8]>200000,"F32 gain reconstruction clipped extended values");
    // An HDR base uses zero gain for HDR and a negative gain weight for SDR.
    scaled->gainMap->baseHdrHeadroom={20,1};scaled->gainMap->alternateHdrHeadroom={0,1};
    check(reconstruct_gain_map_f32(scaled.get(),hdr,gamut,&sdr),"HDR-base reconstruction");
    near(hdr[8],quant(.25f,8),1e-5f,"HDR base changed at full headroom");near(sdr[8],quant(.25f,8)/1048576.f,1e-7f,"Inverse gain from HDR base");
    // Equivalent ICC/CICP bases reconstruct to the same rendition. Unspecified
    // base CICP is legitimate when ICC supplies the transfer and primaries.
    auto tagged=rgb(3,1,10,12,13,base);metadata(tagged.get(),rgb(3,1,10,2,8,gain));
    std::vector<float> reference;check(reconstruct_gain_map_f32(tagged.get(),reference,gamut),"CICP reconstruction reference");
    const auto p3=profile(dir,12);check(!p3.empty()&&avifImageSetProfileICC(tagged.get(),p3.data(),p3.size())==AVIF_RESULT_OK,"Gain ICC fixture");
    {
        // Exercise row-parallel ICC and resampled gain reconstruction together.
        constexpr unsigned edge=512;
        std::vector<float> flat(size_t(edge)*edge*4,.25f);
        auto image=rgb(edge,edge,8,12,13,flat);
        check(avifImageSetProfileICC(image.get(),p3.data(),p3.size())==AVIF_RESULT_OK,"Large gain ICC fixture");
        metadata(image.get(),rgb(2,2,8,2,8,{0,0,0,1, .2f,.2f,.2f,1, .8f,.8f,.8f,1, 1,1,1,1}));
        for(unsigned c=0;c<3;++c) {
            image->gainMap->gainMapGamma[c]={1,1};
            image->gainMap->baseOffset[c]=image->gainMap->alternateOffset[c]={0,1};
        }
        check(reconstruct_gain_map_f32(image.get(),hdr,gamut,&sdr),"Large ICC gain reconstruction");
        for(unsigned y=0;y<edge;y+=7)for(unsigned x=0;x<edge;x+=7) {
            const float u=std::clamp((float(x)+.5f)*2/edge-.5f,0.f,1.f);
            const float v=std::clamp((float(y)+.5f)*2/edge-.5f,0.f,1.f);
            const float multiplier=std::exp2(-1.f+4.f*(.2f*u+.8f*v));
            const auto i=(size_t(y)*edge+x)*4;
            for(unsigned c=0;c<3;++c)near(hdr[i+c]/sdr[i+c],multiplier,3e-6f,"Resampled gain disagrees with the reference exponent");
            near(hdr[i+3],quant(.25f,8),1e-7f,"Parallel gain reconstruction changed alpha");
        }
    }
    tagged->colorPrimaries=AVIF_COLOR_PRIMARIES_UNSPECIFIED;tagged->transferCharacteristics=AVIF_TRANSFER_CHARACTERISTICS_UNSPECIFIED;
    check(reconstruct_gain_map_f32(tagged.get(),hdr,gamut),"ICC gain reconstruction with unspecified CICP");
    for(size_t i=0;i<hdr.size();++i)near(hdr[i],reference[i],.001f,"ICC gain reconstruction disagrees with CICP");
    const uint8_t invalid[]={1,2,3,4};check(avifImageSetProfileICC(tagged.get(),invalid,sizeof(invalid))==AVIF_RESULT_OK,"Malformed ICC fixture allocation");
    check(!reconstruct_gain_map_f32(tagged.get(),hdr,gamut),"Malformed ICC silently treated as SDR");
    auto alternate=rgb(3,1,10,1,13,base);metadata(alternate.get(),rgb(3,1,10,2,8,gain));
    alternate->gainMap->useBaseColorSpace=AVIF_FALSE;alternate->gainMap->altColorPrimaries=AVIF_COLOR_PRIMARIES_SMPTE432;
    check(reconstruct_gain_map_f32(alternate.get(),reference,gamut),"Alternate CICP reference");
    check(avifRWDataSet(&alternate->gainMap->altICC,p3.data(),p3.size())==AVIF_RESULT_OK,"Alternate ICC fixture");
    alternate->gainMap->altColorPrimaries=AVIF_COLOR_PRIMARIES_UNSPECIFIED;
    check(reconstruct_gain_map_f32(alternate.get(),hdr,gamut)&&gamut==UHDR_CG_BT_2100,"Alternate ICC math gamut");
    double matrix[3][3];check(avifColorPrimariesComputeRGBToRGBMatrix(AVIF_COLOR_PRIMARIES_SMPTE432,AVIF_COLOR_PRIMARIES_BT2020,matrix),"Alternate ICC comparison matrix");
    for(size_t i=0;i<hdr.size();i+=4)for(unsigned r=0;r<3;++r){float expected=0;for(unsigned c=0;c<3;++c)expected+=float(matrix[r][c])*reference[i+c];near(hdr[i+r],expected,.001f,"Alternate ICC reconstruction");}
    // Monochrome gain maps remain data, with the single code replicated to RGB.
    Image mono(avifImageCreate(2,1,8,AVIF_PIXEL_FORMAT_YUV400),avifImageDestroy);mono->yuvRange=AVIF_RANGE_FULL;mono->matrixCoefficients=AVIF_MATRIX_COEFFICIENTS_BT709;
    check(avifImageAllocatePlanes(mono.get(),AVIF_PLANES_YUV)==AVIF_RESULT_OK,"Monochrome map allocation");mono->yuvPlanes[0][0]=0;mono->yuvPlanes[0][1]=255;
    auto monoBase=rgb(3,1,8,1,8,{.25f,.25f,.25f,1,.25f,.25f,.25f,1,.25f,.25f,.25f,1});metadata(monoBase.get(),std::move(mono));
    std::vector<float> monoCodes;unsigned mw=0,mh=0;check(decode_gain_map_f32(monoBase->gainMap,monoCodes,mw,mh)&&monoCodes==std::vector<float>({0,0,0,1,1,1}),"Monochrome gain codes changed");
    // HLG applies the luma-based OOTF once, not a per-channel gamma shortcut.
    const std::vector<float> hlgCodes={.7f,.4f,.2f,1};auto hlg=rgb(1,1,12,9,18,hlgCodes);metadata(hlg.get(),rgb(1,1,8,2,8,{0,0,0,1}));
    for(unsigned c=0;c<3;++c){hlg->gainMap->gainMapMin[c]={0,1};hlg->gainMap->gainMapMax[c]={0,1};hlg->gainMap->baseOffset[c]={0,1};hlg->gainMap->alternateOffset[c]={0,1};}
    check(reconstruct_gain_map_f32(hlg.get(),hdr,gamut),"HLG base gain reconstruction");
    float scene[3];for(unsigned c=0;c<3;++c){const float v=quant(hlgCodes[c],12);scene[c]=v<=.5f?v*v/3.f:(std::exp((v-.55991073f)/.17883277f)+.28466892f)/12.f;}
    const float luminance=.2627f*scene[0]+.678f*scene[1]+.0593f*scene[2];
    for(unsigned c=0;c<3;++c)near(hdr[c],scene[c]*std::pow(luminance,.2f)*1000.f/203.f,2e-5f,"HLG gain reconstruction OOTF");
    const std::vector<float> floatingCodes={.1234567f,.2345678f,.3456789f};
    auto precise=rgb(1,1,8,1,8,{.25f,.25f,.25f,1});metadata(precise.get(),rgb(1,1,8,2,8,{0,0,0,1}));
    check(reconstruct_gain_map_f32(precise.get(),hdr,gamut,nullptr,&floatingCodes),"Unquantized HEIF gain codes");
    for(unsigned c=0;c<3;++c)near(hdr[c],(quant(.25f,8)+1.f/64)*std::exp2(-1+4*std::pow(floatingCodes[c],1.f/(c+1)))-1.f/128,1e-5f,"Floating gain codes were narrowed to integer samples");

    // Real encoder/decoder and multi-output session: preserve a deliberately
    // distinct SDR rendition rather than synthesizing it from the HDR pixels.
    std::vector<float> input(16*12*4),originalSdr(input.size());
    for(unsigned y=0;y<12;++y)for(unsigned x=0;x<16;++x){const size_t at=(size_t(y)*16+x)*4;
        input[at]=.1f+4*x/15.f;input[at+1]=.2f+2*y/11.f;input[at+2]=.5f;input[at+3]=1;
        originalSdr[at]=.05f+.4f*x/15;originalSdr[at+1]=.1f+.3f*y/11;originalSdr[at+2]=.2f;originalSdr[at+3]=1;
    }
    const auto source=dir/"f32-gain-source.avif";
    check(encode_avif_f32(16,12,input.data(),UHDR_CG_DISPLAY_P3,2,source.string().c_str(),StillEncodeQuality(0),originalSdr.data())==0,"Paired F32 gain fixture");
    auto read=[](const std::filesystem::path& path){std::ifstream f(path,std::ios::binary);return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)),{});};
    const auto sourceBytes=read(source);unsigned w=0,h=0;int hasGain=0,transfer=0;
    check(decode_avif_to_linear_f32(sourceBytes.data(),sourceBytes.size(),hdr,w,h,&hasGain,&transfer,&gamut,nullptr,&sdr)==0&&hasGain&&w==16&&h==12,"Paired AVIF F32 decode");
    for(size_t i=0;i<sdr.size();++i){near(sdr[i],originalSdr[i],.001f,"Original SDR rendition was tone mapped again");near(hdr[i],input[i],.01f,"F32 gain fixture HDR reconstruction");}
    {
        jxrc::Options convert;convert.mode=jxrc::Mode::process;convert.target=jxrc::Target::avif_gainmap;
        convert.quality.preset=jxrc::Preset::lossless;convert.export_color_space=jxrc::ExportColorSpace::bt2020;
        const auto wide=dir/"converted-gain.avif";
        check(jxrc::convert(source,wide,convert).gainmap,"Auto failed to regenerate converted gain map");
        const auto encoded=read(wide);
        std::vector<float> alternate,base;uhdr_color_gamut_t converted;
        check(decode_avif_to_linear_f32(encoded.data(),encoded.size(),alternate,w,h,&hasGain,&transfer,&converted,nullptr,&base)==0 &&
              converted==UHDR_CG_BT_2100 && hasGain && base.size()==sdr.size() && alternate.size()==hdr.size(),"Converted gain-map profile");
        auto compare=[&](std::vector<float> expected,const std::vector<float>& actual,float tolerance) {
            for(size_t i=0;i<expected.size();i+=4) {
                linear_p3_to_bt709(expected[i],expected[i+1],expected[i+2]);
                linear_bt709_to_bt2020(expected[i],expected[i+1],expected[i+2]);
                for(unsigned c=0;c<3;++c)near(actual[i+c],expected[i+c],tolerance,"Gain-map rendition gamut mismatch");
            }
        };
        compare(sdr,base,.002f);compare(hdr,alternate,.02f);
        auto automatic=convert;
        automatic.export_color_space=jxrc::ExportColorSpace::automatic;
        automatic.gain_map_reconstruction=jxrc::GainMapReconstruction::full_image;
        check(jxrc::convert_bytes(sourceBytes,automatic).data!=encoded,"Full reconstruction should not default to BT.2020");
        const auto autoBytes=jxrc::convert_bytes(sourceBytes,automatic).data;
        std::vector<float> autoAlt,autoBase;uhdr_color_gamut_t autoGamut;
        check(decode_avif_to_linear_f32(autoBytes.data(),autoBytes.size(),autoAlt,w,h,&hasGain,&transfer,&autoGamut,nullptr,&autoBase)==0 &&
              autoGamut==UHDR_CG_DISPLAY_P3 && hasGain && autoBase.size()==sdr.size() && autoAlt.size()==hdr.size(),
              "Full reconstruction should default to Display P3");
        convert.gain_map_reconstruction=jxrc::GainMapReconstruction::off;
        bool rejected=false;
        try{jxrc::convert(source,dir/"gain-off.avif",convert);}catch(const std::runtime_error&){rejected=true;}
        check(rejected,"Reused a gain map after changing its base gamut with reconstruction disabled");
    }
    // Fast repair preserves gain metadata while changing lossy identity/GBR
    // packing for both the base and the gain image to normal YCbCr.
    jxrc::Options fast;fast.mode=jxrc::Mode::process;fast.target=jxrc::Target::avif;fast.quality.preset=jxrc::Preset::low;
    const auto repaired=dir/"fast-gain-repair.avif";jxrc::convert(source,repaired,fast);
    auto before=std::unique_ptr<avifDecoder,decltype(&avifDecoderDestroy)>(avifDecoderCreate(),avifDecoderDestroy);
    auto after=std::unique_ptr<avifDecoder,decltype(&avifDecoderDestroy)>(avifDecoderCreate(),avifDecoderDestroy);
    before->imageContentToDecode=after->imageContentToDecode=AVIF_IMAGE_CONTENT_ALL;
    check(avifDecoderSetIOFile(before.get(),source.string().c_str())==AVIF_RESULT_OK&&avifDecoderParse(before.get())==AVIF_RESULT_OK,"Fast repair reference parse");
    check(avifDecoderSetIOFile(after.get(),repaired.string().c_str())==AVIF_RESULT_OK&&avifDecoderParse(after.get())==AVIF_RESULT_OK,"Fast repair output parse");
    check(after->image->matrixCoefficients==AVIF_MATRIX_COEFFICIENTS_BT709&&after->image->gainMap->image->matrixCoefficients==AVIF_MATRIX_COEFFICIENTS_BT709,"Lossy base/gain identity packing was retained");
    check(avifSameGainMapMetadata(before->image->gainMap,after->image->gainMap),"Fast repair modified gain-map math");
    std::vector<uint8_t> storedBase;
    for(auto reconstruction:{jxrc::GainMapReconstruction::off,jxrc::GainMapReconstruction::automatic,jxrc::GainMapReconstruction::full_image}) {
        jxrc::Options policy;policy.mode=jxrc::Mode::process;policy.gain_map_reconstruction=reconstruction;policy.target=jxrc::Target::png;policy.quality.preset=jxrc::Preset::lossless;
        const auto png=dir/("gain-policy-"+std::to_string(int(reconstruction))+".png");jxrc::convert(source,png,policy);
        if(reconstruction==jxrc::GainMapReconstruction::off)storedBase=read(png);
        else if(reconstruction==jxrc::GainMapReconstruction::automatic)check(read(png)==storedBase,"Auto reconstructed the full image for a source target");
        else check(read(png)!=storedBase,"Full failed to reconstruct for an SDR output target");
        for(auto target:{jxrc::Target::jpeg,jxrc::Target::avif}) {
            policy.target=target;const auto output=dir/("gain-policy-"+std::to_string(int(reconstruction))+"-"+std::to_string(int(target)));
            jxrc::convert(source,output,policy);check(jxrc::inspect(output).gainmap==(reconstruction!=jxrc::GainMapReconstruction::full_image),"Source/Full gain-map routing");
        }
        policy.target=jxrc::Target::avif_pq;
        if(reconstruction!=jxrc::GainMapReconstruction::full_image) {
            bool rejected=false;try{jxrc::convert(source,dir/("forbidden-pq-"+std::to_string(int(reconstruction))),policy);}catch(const std::exception& e){rejected=std::string(e.what()).find("Full gain-map reconstruction")!=std::string::npos;}
            check(rejected,"Off/Auto silently reconstructed a full HDR gain-map source");
        }
    }
    // This control is exclusively for gain-map inputs. Ordinary HDR sources
    // still take their normal processing path with any of the three settings.
    const auto ordinaryHdr=dir/"ordinary-hdr.jxl";
    check(encode_jxl_f32(16,12,input.data(),UHDR_CG_DISPLAY_P3,true,ordinaryHdr.string().c_str(),StillEncodeQuality(0),false)==0,"Non-gain-map HDR fixture");
    std::vector<uint8_t> ordinaryReference;
    for(auto reconstruction:{jxrc::GainMapReconstruction::off,jxrc::GainMapReconstruction::automatic,jxrc::GainMapReconstruction::full_image}) {
        jxrc::Options policy;policy.mode=jxrc::Mode::process;policy.target=jxrc::Target::png_hdr;policy.gain_map_reconstruction=reconstruction;
        const auto output=dir/("ordinary-policy-"+std::to_string(int(reconstruction))+".png");jxrc::convert(ordinaryHdr,output,policy);
        if(ordinaryReference.empty())ordinaryReference=read(output);else check(read(output)==ordinaryReference,"Gain-map policy changed a non-gain-map HDR source");
    }
    jxrc::ConversionSession session(source);jxrc::Options options;options.mode=jxrc::Mode::process;options.gain_map_reconstruction=jxrc::GainMapReconstruction::full_image;options.quality.preset=jxrc::Preset::lossless;
    for(auto target:{jxrc::Target::jxl_linear,jxrc::Target::avif_gainmap,jxrc::Target::jxl_gainmap,jxrc::Target::jxl_pq,jxrc::Target::png_hdr,jxrc::Target::png_hlg,jxrc::Target::jxl_hlg,jxrc::Target::avif_hlg,jxrc::Target::jpeg_gainmap,jxrc::Target::jxl_scrgb}) {
        // The paired rendition checks below compare channel values against the P3 fixture.
        options.export_color_space=(target==jxrc::Target::avif_gainmap || target==jxrc::Target::jxl_gainmap)
            ?jxrc::ExportColorSpace::preserve:jxrc::ExportColorSpace::automatic;
        options.target=target;const auto shared=dir/("gain-shared-"+std::to_string(int(target))),independent=dir/("gain-independent-"+std::to_string(int(target)));
        const auto result=session.convert(shared,options);jxrc::convert(source,independent,options);
        check(read(shared)==read(independent),"Gain-map multi-output F32 cache changed output");

        if(target==jxrc::Target::jxl_gainmap) {
            check(result.gainmap&&result.encoding=="gainmap","JXL output was not reported as gain map");
            const auto encoded=read(shared);
            const auto bundle=jxl_gain_bundle(encoded);
            check(bundle.has_color_encoding&&bundle.color_encoding.transfer_function==JXL_TRANSFER_FUNCTION_PQ&&
                  bundle.color_encoding.primaries==JXL_PRIMARIES_P3,"JXL alternate rendition color signaling");
            const auto map=decode_jxl_gain(bundle,16,12);
            std::vector<float> decodedBase, decodedHdr, decodedSdr;
            bool isHdr=false;
            check(decode_jxl_base_to_linear_f32(encoded.data(),encoded.size(),decodedBase,w,h,&gamut,
                                                nullptr)==0&&w==16&&h==12&&
                  gamut==UHDR_CG_DISPLAY_P3,"SDR fallback decode");
            check(decode_jxl_to_linear_f32(encoded.data(),encoded.size(),decodedHdr,w,h,&gamut,&isHdr,&transfer,
                                           false,nullptr,&decodedSdr)==0&&w==16&&h==12&&isHdr&&
                  gamut==UHDR_CG_DISPLAY_P3&&decodedSdr.size()==decodedBase.size(),"JXL gain-map HDR decode");
            const auto* meta=bundle.gain_map_metadata;
            check(bundle.gain_map_metadata_size==141&&be32(meta)==0&&meta[4]==0xc0&&be32(meta+5)==0,
                  "ISO 21496-1 JXL gain-map metadata");
            near(float(be32(meta+13))/be32(meta+17),std::log2(hdr[(16-1)*4]),.002f,"Gain-map headroom");
            for(size_t i=0;i<decodedBase.size()/4;++i)for(unsigned c=0;c<3;++c) {
                const auto* channel=meta+21+c*40;
                const float lo=float(int32_t(be32(channel)))/be32(channel+4);
                const float hi=float(int32_t(be32(channel+8)))/be32(channel+12);
                const float offset=float(be32(channel+24))/be32(channel+28);
                const float alternateOffset=float(be32(channel+32))/be32(channel+36);
                const float gain=std::exp2(lo+(hi-lo)*map[i*3+c]/65535.f);
                near(decodedBase[i*4+c],originalSdr[i*4+c],.002f,"JXL gain map discarded the original SDR base");
                near(decodedSdr[i*4+c],originalSdr[i*4+c],.002f,"JXL gain map paired SDR mismatch");
                near((decodedBase[i*4+c]+offset)*gain-alternateOffset,hdr[i*4+c],.002f,"JXL map failed HDR reconstruction");
                near(decodedHdr[i*4+c],hdr[i*4+c],.002f,"JXL gain-map decoder HDR mismatch");
            }
            auto reduced=options;
            reduced.quality.preset=jxrc::Preset::medium;
            reduced.sdr_tone_map=true;
            const auto smaller=dir/"reduced-gain.jxl";
            session.convert(smaller,reduced);
            const auto smallerBytes=read(smaller);
            decode_jxl_gain(jxl_gain_bundle(smallerBytes),8,6,8);
            jxrc::ConversionSession last(sourceBytes);
            last.set_render_reuse(false);
            check(last.convert_bytes(reduced).data==smallerBytes,"Early release changed tone-mapped JXL gain map");
            last.set_render_reuse(true);
            check(last.convert_bytes(options).data==encoded,"Session failed to rebuild the paired SDR base after release");
            check(jxrc::convert_bytes(sourceBytes,reduced).data==smallerBytes,"One-shot JXL gain map differs from cached output");
            std::vector<float> toneMapped;
            check(decode_jxl_base_to_linear_f32(smallerBytes.data(),smallerBytes.size(),toneMapped,w,h,&gamut,
                                                nullptr)==0&&toneMapped!=decodedBase,"JXL tone-mapped base");
        }
        if(target==jxrc::Target::avif_gainmap) {
            const auto encoded=read(shared);std::vector<float> rendered,paired;
            check(decode_avif_to_linear_f32(encoded.data(),encoded.size(),rendered,w,h,&hasGain,&transfer,&gamut,nullptr,&paired)==0,"Regenerated gain-map decode");
            for(size_t i=0;i<paired.size();++i)near(paired[i],originalSdr[i],.002f,"Regenerated gain map discarded the original SDR base");
        }
    }
    const auto jpeg=dir/"f32-gain-source.jpg";
    check(encode_still_export_f32(input.data(),16,12,1,1,jpeg.string().c_str(),StillEncodeQuality(0),originalSdr.data())==0,"JPEG gain fixture");
    const auto jpegBytes=read(jpeg);auto jpegSource=decode_jpeg_gain_map(jpegBytes.data(),jpegBytes.size());
    check(bool(jpegSource)&&reconstruct_gain_map_f32(jpegSource.get(),hdr,gamut,&sdr)&&hdr.size()==input.size()&&sdr.size()==input.size(),"JPEG gain-map F32 reconstruction");
    jxrc::Options jpegOptions;jpegOptions.mode=jxrc::Mode::process;jpegOptions.gain_map_reconstruction=jxrc::GainMapReconstruction::full_image;jpegOptions.target=jxrc::Target::jxl_linear;
    jxrc::convert(jpeg,dir/"jpeg-gain-f32.jxl",jpegOptions);
    const auto reducedJpeg=decode_jpeg_gain_map(jpegBytes.data(),jpegBytes.size(),5);
    check(reducedJpeg&&reducedJpeg->width==8&&reducedJpeg->height==6,"JPEG gain-map decode did not use reduced IDCT");
    const auto nativeJpeg=decode_jpeg_gain_map(jpegBytes.data(),jpegBytes.size(),6);
    check(nativeJpeg&&nativeJpeg->width==16&&nativeJpeg->height==12,"JPEG gain-map decode did not keep resize headroom");
    auto resizeJpeg=jpegOptions;
    resizeJpeg.target=jxrc::Target::avif_gainmap;
    resizeJpeg.max_edge=5;
    const auto resizedJpeg=jxrc::convert(jpeg,dir/"jpeg-gain-resized.avif",resizeJpeg);
    check(resizedJpeg.width==5&&resizedJpeg.height==3&&resizedJpeg.gainmap,"Resized JPEG gain-map conversion");
    // Reconstruction adds precision beyond either encoded plane. An 8-bit
    // JPEG or 10-bit AVIF base must not cap the reconstructed export's depth.
    const auto tenBitSource=dir/"f32-gain-source-10bit.avif";
    StillEncodeQuality tenBitQuality(0);tenBitQuality.source_bits=10;
    check(encode_avif_f32(16,12,input.data(),UHDR_CG_DISPLAY_P3,2,tenBitSource.string().c_str(),tenBitQuality,originalSdr.data())==0,"10-bit gain fixture");
    for(const auto& gainSource:{jpeg,tenBitSource}) {
        jxrc::ConversionSession depthSession(gainSource);
        auto depthOptions=jpegOptions;
        for(auto preset:{jxrc::Preset::lossless,jxrc::Preset::medium,jxrc::Preset::custom}) {
            depthOptions.quality.preset=preset;depthOptions.quality.avif_depth=8;
            for(auto target:{jxrc::Target::avif,jxrc::Target::avif_pq,jxrc::Target::avif_gainmap,jxrc::Target::avif_hlg}) {
                depthOptions.target=target;
                const auto output=dir/(gainSource.stem().string()+"-depth-"+std::to_string(int(preset))+"-"+std::to_string(int(target))+".avif");
                depthSession.convert(output,depthOptions);
                check(jxrc::inspect(output).bits==(preset==jxrc::Preset::lossless?12u:preset==jxrc::Preset::medium?10u:8u),"Full reconstruction retained the encoded base depth cap");
            }
        }
        depthOptions.target=jxrc::Target::png_hdr;
        const auto png=dir/(gainSource.stem().string()+"-depth.png");
        depthSession.convert(png,depthOptions);
        check(jxrc::inspect(png).bits==16,"Automatic PNG depth ignored reconstructed F32 precision");
        depthOptions.quality.auto_bit_depth=false;depthOptions.quality.png_depth=8;depthOptions.overwrite=true;
        depthSession.convert(png,depthOptions);
        check(jxrc::inspect(png).bits==8,"Full reconstruction ignored explicit PNG depth");
    }
    for(auto reconstruction:{jxrc::GainMapReconstruction::off,jxrc::GainMapReconstruction::automatic}) {
        auto baseOptions=jpegOptions;baseOptions.gain_map_reconstruction=reconstruction;baseOptions.quality.preset=jxrc::Preset::lossless;
        for(auto target:{jxrc::Target::avif,jxrc::Target::png}) {
            baseOptions.target=target;
            const auto output=dir/("jpeg-base-depth-"+std::to_string(int(reconstruction))+"-"+std::to_string(int(target)));
            jxrc::convert(jpeg,output,baseOptions);
            check(jxrc::inspect(output).bits==8,"Off/Auto changed the original base depth");
        }
    }
    // JXL Gainmap input regression: inspect, process (full), preserve, base-only, preview.
    {
        const auto jxlGainSource=dir/"gain-shared-12.jxl";
        {
            jxrc::Options gen;gen.mode=jxrc::Mode::process;gen.target=jxrc::Target::jxl_gainmap;
            gen.quality.preset=jxrc::Preset::lossless;gen.sdr_tone_map=true;gen.overwrite=true;
            jxrc::convert(ordinaryHdr,jxlGainSource,gen);
        }
        const auto jxlInfo=jxrc::inspect(jxlGainSource);
        check(jxlInfo.gainmap&&jxlInfo.hdr&&jxlInfo.transfer=="Gain map","JXL gain-map inspection failed");

        auto jxlBytes=read(jxlGainSource);
        auto controlBytes=jxlBytes;
        bool patched=false;
        for(size_t i=0;i+4<=controlBytes.size();++i) {
            if(!std::memcmp(controlBytes.data()+i,"jhgm",4)) {
                std::memcpy(controlBytes.data()+i,"test",4);
                patched=true;
                break;
            }
        }
        check(patched,"Failed to locate jhgm box in test JXL");
        const auto controlInfo=jxrc::inspect_bytes(controlBytes);
        check(!controlInfo.gainmap&&!controlInfo.hdr,"Control JXL should not report gainmap");

        jxrc::Options proc;proc.mode=jxrc::Mode::process;proc.gain_map_reconstruction=jxrc::GainMapReconstruction::full_image;
        proc.sdr_tone_map=true;proc.overwrite=true;
        proc.target=jxrc::Target::jpeg_gainmap;
        const auto outJpg=dir/"jxl-in-full.jpg";
        jxrc::convert(jxlGainSource,outJpg,proc);
        const auto jpgOutBytes=read(outJpg);
        const auto ctrlJpg=jxrc::convert_bytes(controlBytes,proc);
        check(jpgOutBytes!=ctrlJpg.data,"JXL gainmap input produced identical JPEG output to control");
        {
            auto jimg=decode_jpeg_gain_map(jpgOutBytes.data(),jpgOutBytes.size());
            std::vector<float> rec;unsigned rw=0,rh=0;uhdr_color_gamut_t rcg=UHDR_CG_BT_709;
            check(bool(jimg)&&reconstruct_gain_map_f32(jimg.get(),rec,rcg),"Reconstruct JPEG from JXL gainmap");
            float peak=0.f;for(size_t i=0;i<rec.size();i+=4)peak=std::max({peak,rec[i],rec[i+1],rec[i+2]});
            check(peak>3.0f,"JXL gainmap -> JPEG lost HDR headroom");
        }

        proc.target=jxrc::Target::avif_gainmap;
        const auto outAvif=dir/"jxl-in-full.avif";
        jxrc::convert(jxlGainSource,outAvif,proc);
        {
            const auto avifOutBytes=read(outAvif);
            std::vector<float> rec;unsigned rw=0,rh=0;int hg=0,tr=0;uhdr_color_gamut_t rcg=UHDR_CG_BT_709;
            check(decode_avif_to_linear_f32(avifOutBytes.data(),avifOutBytes.size(),rec,rw,rh,&hg,&tr,&rcg,nullptr)==0&&hg,
                  "Decode AVIF from JXL gainmap");
            float peak=0.f;for(size_t i=0;i<rec.size();i+=4)peak=std::max({peak,rec[i],rec[i+1],rec[i+2]});
            check(peak>3.0f,"JXL gainmap -> AVIF lost HDR headroom");
        }

        proc.target=jxrc::Target::jxl_pq;proc.sdr_tone_map=false;
        const auto outPq=dir/"jxl-in-pq.jxl";
        jxrc::convert(jxlGainSource,outPq,proc);
        {
            const auto pqBytes=read(outPq);
            std::vector<float> rec;unsigned rw=0,rh=0;bool ihdr=false;int tr=0;uhdr_color_gamut_t rcg=UHDR_CG_BT_709;
            check(decode_jxl_to_linear_f32(pqBytes.data(),pqBytes.size(),rec,rw,rh,&rcg,&ihdr,&tr,false,nullptr)==0&&ihdr,
                  "Decode PQ JXL from JXL gainmap");
            float peak=0.f;for(size_t i=0;i<rec.size();i+=4)peak=std::max({peak,rec[i],rec[i+1],rec[i+2]});
            check(peak>3.0f,"JXL gainmap -> PQ JXL lost HDR headroom");
        }

        jxrc::Options pres;pres.mode=jxrc::Mode::preserve;pres.overwrite=true;
        pres.target=jxrc::Target::jpeg_gainmap;
        const auto presJpg=dir/"jxl-in-preserve.jpg";
        const auto presJpgRes=jxrc::convert(jxlGainSource,presJpg,pres);
        check(presJpgRes.gainmap,"Preserve JXL gainmap -> JPEG did not report gainmap");
        {
            const auto b=read(presJpg);
            auto jimg=decode_jpeg_gain_map(b.data(),b.size());
            std::vector<float> rec;unsigned rw=0,rh=0;uhdr_color_gamut_t rcg=UHDR_CG_BT_709;
            check(bool(jimg)&&reconstruct_gain_map_f32(jimg.get(),rec,rcg),"Reconstruct preserved JPEG from JXL gainmap");
            float peak=0.f;for(size_t i=0;i<rec.size();i+=4)peak=std::max({peak,rec[i],rec[i+1],rec[i+2]});
            check(peak>3.0f,"Preserved JXL gainmap -> JPEG lost HDR headroom");
        }

        pres.target=jxrc::Target::avif_gainmap;
        const auto presAvif=dir/"jxl-in-preserve.avif";
        const auto presAvifRes=jxrc::convert(jxlGainSource,presAvif,pres);
        check(presAvifRes.gainmap,"Preserve JXL gainmap -> AVIF did not report gainmap");

        jxrc::Options baseEdit;baseEdit.mode=jxrc::Mode::process;baseEdit.target=jxrc::Target::jpeg;
        baseEdit.exposure=0.5f;baseEdit.overwrite=true;
        jxrc::convert(jxlGainSource,dir/"jxl-in-base-only.jpg",baseEdit);

        const auto pv=jxrc::preview(jxlGainSource,64);
        check(pv.width>0&&pv.height>0&&pv.rgba.size()==size_t(pv.width)*pv.height*4,"JXL gainmap preview failed");
    }
}

void gain_map_benchmark(const std::filesystem::path& dir) {
    constexpr unsigned W = 512, H = 512;
    const size_t pixels = size_t(W) * H;
    std::vector<float> input(pixels * 4, 1.f);
    for (unsigned y = 0; y < H; ++y) {
        for (unsigned x = 0; x < W; ++x) {
            const size_t i = (size_t(y) * W + x) * 4;
            float r = 0.2f, g = 0.2f, b = 0.2f;
            if (y < H / 2 && x < W / 2) {
                // Q1: Smooth HDR gradient (0.05 .. 8.0)
                const float u = float(x) / float(W / 2 - 1);
                const float v = float(y) / float(H / 2 - 1);
                const float lum = 0.05f * std::pow(160.f, u);
                r = lum * (0.85f + 0.3f * v);
                g = lum * (1.0f - 0.1f * v);
                b = lum * (0.9f + 0.2f * (1.f - v));
            } else if (y < H / 2 && x >= W / 2) {
                // Q2: High-saturation neon highlights (up to 6.0)
                const unsigned bx = (x - W / 2) / 64;
                const unsigned by = y / 64;
                const float level = 0.5f + 5.5f * float(by) / 3.f;
                if (bx == 0) { r = level; g = 0.05f; b = 0.05f; }
                else if (bx == 1) { r = 0.05f; g = level; b = 0.05f; }
                else if (bx == 2) { r = 0.05f; g = 0.05f; b = level; }
                else { r = level; g = 0.1f; b = level * 0.8f; }
            } else if (y >= H / 2 && x < W / 2) {
                // Q3: Sharp SDR (0.5) <-> HDR (6.0) step-edge boundary
                const unsigned local_x = x;
                const unsigned local_y = y - H / 2;
                const bool hdr_block = ((local_x / 32) + (local_y / 32)) % 2 == 1;
                const float v = hdr_block ? 6.0f : 0.5f;
                r = g = b = v;
            } else {
                // Q4: Fine HDR texture
                const float u = float(x - W / 2) * 0.35f;
                const float v = float(y - H / 2) * 0.35f;
                const float mod = 0.5f + 0.5f * std::sin(u) * std::cos(v);
                r = 0.2f + 3.8f * mod;
                g = 0.2f + 3.5f * (0.5f + 0.5f * std::sin(u * 0.7f + 0.5f));
                b = 0.2f + 3.2f * mod;
            }
            input[i] = r; input[i + 1] = g; input[i + 2] = b; input[i + 3] = 1.f;
        }
    }

    const auto src = dir / "bench_src.jxl";
    check(encode_jxl_f32(W, H, input.data(), UHDR_CG_DISPLAY_P3, true, src.string().c_str(), StillEncodeQuality(0), false) == 0, "Bench source encode");

    auto read_bytes = [](const std::filesystem::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {});
    };

    jxrc::ConversionSession session(src);

    // Measure base-only sizes at Preset::high for delta computation
    size_t jxl_base_bytes = 0, avif_base_bytes = 0, jpeg_base_bytes = 0;
    {
        for (auto [t, out_sz] : std::vector<std::pair<jxrc::Target, size_t*>>{
                {jxrc::Target::jxl, &jxl_base_bytes},
                {jxrc::Target::avif, &avif_base_bytes},
                {jxrc::Target::jpeg, &jpeg_base_bytes}}) {
            jxrc::Options bo;
            bo.mode = jxrc::Mode::process;
            bo.export_color_space = jxrc::ExportColorSpace::preserve;
            bo.target = t;
            bo.quality.preset = jxrc::Preset::high;
            bo.sdr_tone_map = true;
            const auto p = dir / ("base_" + std::to_string(int(t)));
            session.convert(p, bo);
            *out_sz = std::filesystem::file_size(p);
        }
    }

    struct Metrics {
        size_t total_bytes = 0;
        size_t gm_bytes = 0;
        double pq_psnr = 0;
        double lin_rmse = 0;
        double p999_err = 0;
        double q2_chroma_err = 0;
        double q3_overshoot = 0;
    };

    auto eval = [&](const std::vector<float>& rec, size_t total_bytes, size_t gm_bytes) -> Metrics {
        Metrics m;
        m.total_bytes = total_bytes;
        m.gm_bytes = gm_bytes;
        double pq_mse = 0, lin_mse = 0;
        std::vector<double> errs;
        errs.reserve(pixels);
        double q2_err_sum = 0;
        size_t q2_n = 0;
        double max_overshoot = 0;
        for (unsigned y = 0; y < H; ++y) {
            for (unsigned x = 0; x < W; ++x) {
                const size_t i = (size_t(y) * W + x) * 4;
                double px_err = 0;
                for (unsigned c = 0; c < 3; ++c) {
                    const double ref = input[i + c];
                    const double got = std::max(0.0, double(rec[i + c]));
                    const double dpq = double(linear_to_pq_code(float(got))) - double(linear_to_pq_code(float(ref)));
                    pq_mse += dpq * dpq;
                    const double d = got - ref;
                    lin_mse += d * d;
                    px_err = std::max(px_err, std::abs(d));
                }
                errs.push_back(px_err);
                if (y < H / 2 && x >= W / 2) {
                    const double sref = input[i] + input[i+1] + input[i+2] + 1e-6;
                    const double sgot = std::max(0.f, rec[i]) + std::max(0.f, rec[i+1]) + std::max(0.f, rec[i+2]) + 1e-6;
                    double cdiff = 0;
                    for (unsigned c = 0; c < 3; ++c)
                        cdiff = std::max(cdiff, std::abs(input[i+c] / sref - std::max(0.f, rec[i+c]) / sgot));
                    q2_err_sum += cdiff;
                    ++q2_n;
                }
                if (y >= H / 2 && x < W / 2) {
                    const double peak = std::max({double(rec[i]), double(rec[i+1]), double(rec[i+2])});
                    const double low = std::min({double(rec[i]), double(rec[i+1]), double(rec[i+2])});
                    if (input[i] > 1.0f) {
                        max_overshoot = std::max(max_overshoot, peak - 6.0);
                    } else {
                        max_overshoot = std::max(max_overshoot, peak - 0.5);
                        max_overshoot = std::max(max_overshoot, 0.5 - low);
                    }
                }
            }
        }
        std::sort(errs.begin(), errs.end());
        m.p999_err = errs[size_t(errs.size() * 0.999)];
        m.pq_psnr = pq_mse > 0 ? 10.0 * std::log10(1.0 / (pq_mse / (double(pixels) * 3.0))) : 99.9;
        m.lin_rmse = std::sqrt(lin_mse / (double(pixels) * 3.0));
        m.q2_chroma_err = q2_n ? q2_err_sum / double(q2_n) : 0.0;
        m.q3_overshoot = max_overshoot;
        return m;
    };

    auto run_case = [&](const std::string& label, jxrc::Target target, jxrc::Preset preset, const jxrc::GainMapOptions& gm) {
      try {
        jxrc::Options o;
        o.mode = jxrc::Mode::process;
        o.target = target;
        o.quality.preset = preset;
        o.sdr_tone_map = true;
        o.gain_map = gm;
        // PSNR and chroma metrics compare RGB channels directly in the source gamut.
        o.export_color_space = jxrc::ExportColorSpace::preserve;
        const auto out = dir / ("bench_" + label);
        session.convert(out, o);
        const auto bytes = read_bytes(out);
        std::vector<float> rec;
        unsigned rw = 0, rh = 0;
        uhdr_color_gamut_t cg = UHDR_CG_BT_709;
        size_t gm_bytes = 0;
        if (target == jxrc::Target::jxl_gainmap) {
            const auto bundle = jxl_gain_bundle(bytes);
            gm_bytes = bundle.gain_map_size;
            check(decode_jxl_base_to_linear_f32(bytes.data(), bytes.size(), rec, rw, rh, &cg, nullptr) == 0, "Decode JXL base");
            // Reconstruct HDR from JXL jhgm bundle
            auto avif_base = rgb(rw, rh, 8, 12, 13, rec);
            // Actually decode_jxl_to_linear_f32 returns linear; encode/reconstruct using avifGainMap
            auto gm_pixels = [&]() {
                auto dec = JxlDecoderMake(nullptr);
                check(dec && JxlDecoderSubscribeEvents(dec.get(), JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) == JXL_DEC_SUCCESS &&
                      JxlDecoderSetInput(dec.get(), bundle.gain_map, bundle.gain_map_size) == JXL_DEC_SUCCESS, "JXL gm dec");
                JxlDecoderCloseInput(dec.get());
                JxlBasicInfo info{};
                std::vector<float> gbuf;
                unsigned gw = 0, gh = 0;
                JxlPixelFormat fmt{};
                for (;;) {
                    const auto st = JxlDecoderProcessInput(dec.get());
                    if (st == JXL_DEC_BASIC_INFO) {
                        check(JxlDecoderGetBasicInfo(dec.get(), &info) == JXL_DEC_SUCCESS, "JXL gm info");
                        gw = info.xsize; gh = info.ysize;
                        fmt = {info.num_color_channels, JXL_TYPE_FLOAT, JXL_NATIVE_ENDIAN, 0};
                        gbuf.resize(size_t(gw) * gh * info.num_color_channels);
                    } else if (st == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
                        check(JxlDecoderSetImageOutBuffer(dec.get(), &fmt, gbuf.data(), gbuf.size() * sizeof(float)) == JXL_DEC_SUCCESS, "JXL gm buf");
                    } else if (st == JXL_DEC_FULL_IMAGE) {
                        for (float& v : gbuf) v = std::isfinite(v) ? std::clamp(v, 0.f, 1.f) : 0.f;
                        if (info.num_color_channels == 1) {
                            std::vector<float> rgb3(size_t(gw) * gh * 3);
                            for (size_t k = 0; k < size_t(gw) * gh; ++k) rgb3[k*3] = rgb3[k*3+1] = rgb3[k*3+2] = gbuf[k];
                            return std::tuple{rgb3, gw, gh};
                        }
                        return std::tuple{gbuf, gw, gh};
                    } else throw std::runtime_error("JXL gm decode failed");
                }
            }();
            const auto& [gcodes, gw, gh] = gm_pixels;
            const auto* meta = bundle.gain_map_metadata;
            const size_t msz = bundle.gain_map_metadata_size;
            check(msz >= 21, "ISO metadata too short");
            const uint8_t flags = meta[4];
            const bool multi = (flags & 0x80) != 0;
            const bool use_base = (flags & 0x40) != 0;
            const bool common_denom = (flags & 0x08) != 0;
            size_t pos = 5;
            auto rd_u32 = [&]() { uint32_t v = be32(meta + pos); pos += 4; return v; };
            auto rd_s32 = [&]() { int32_t v = int32_t(be32(meta + pos)); pos += 4; return v; };
            uint32_t cden = common_denom ? rd_u32() : 0;
            uint32_t bhn = rd_u32(), bhd = common_denom ? cden : rd_u32();
            uint32_t ahn = rd_u32(), ahd = common_denom ? cden : rd_u32();
            auto base_img = rgb(rw, rh, 16, 12, 13, [&]() {
                std::vector<float> srgb_enc(rec.size());
                for (size_t k = 0; k < rec.size(); ++k) srgb_enc[k] = (k % 4 == 3) ? rec[k] : srgb_oetf(rec[k]);
                return srgb_enc;
            }());
            base_img->gainMap = avifGainMapCreate();
            auto* g = base_img->gainMap;
            g->image = avifImageCreate(gw, gh, 8, AVIF_PIXEL_FORMAT_YUV444);
            g->useBaseColorSpace = use_base ? AVIF_TRUE : AVIF_FALSE;
            g->baseHdrHeadroom = {bhn, bhd};
            g->alternateHdrHeadroom = {ahn, ahd};
            g->altColorPrimaries = AVIF_COLOR_PRIMARIES_SMPTE432;
            g->altTransferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_PQ;
            g->altMatrixCoefficients = AVIF_MATRIX_COEFFICIENTS_BT709;
            g->altDepth = 10; g->altPlaneCount = 3; g->altYUVRange = AVIF_RANGE_FULL;
            const unsigned ch_count = multi ? 3u : 1u;
            for (unsigned c = 0; c < ch_count; ++c) {
                g->gainMapMin[c].n = rd_s32(); g->gainMapMin[c].d = common_denom ? cden : rd_u32();
                g->gainMapMax[c].n = rd_s32(); g->gainMapMax[c].d = common_denom ? cden : rd_u32();
                g->gainMapGamma[c].n = rd_u32(); g->gainMapGamma[c].d = common_denom ? cden : rd_u32();
                g->baseOffset[c].n = rd_s32(); g->baseOffset[c].d = common_denom ? cden : rd_u32();
                g->alternateOffset[c].n = rd_s32(); g->alternateOffset[c].d = common_denom ? cden : rd_u32();
            }
            if (!multi) {
                for (unsigned c = 1; c < 3; ++c) {
                    g->gainMapMin[c] = g->gainMapMin[0]; g->gainMapMax[c] = g->gainMapMax[0];
                    g->gainMapGamma[c] = g->gainMapGamma[0]; g->baseOffset[c] = g->baseOffset[0];
                    g->alternateOffset[c] = g->alternateOffset[0];
                }
            }
            check(reconstruct_gain_map_f32(base_img.get(), rec, cg, nullptr, &gcodes), "Reconstruct JXL gain map");
        } else if (target == jxrc::Target::avif_gainmap) {
            int hg = 0, tr = 0;
            check(decode_avif_to_linear_f32(bytes.data(), bytes.size(), rec, rw, rh, &hg, &tr, &cg, nullptr) == 0 && hg, "Decode AVIF gain map");
            gm_bytes = bytes.size() > avif_base_bytes ? bytes.size() - avif_base_bytes : 0;
        } else {
            auto jimg = decode_jpeg_gain_map(bytes.data(), bytes.size());
            check(bool(jimg) && reconstruct_gain_map_f32(jimg.get(), rec, cg), "Decode JPEG gain map");
            auto dec = std::unique_ptr<uhdr_codec_private_t, void(*)(uhdr_codec_private_t*)>(uhdr_create_decoder(), uhdr_release_decoder);
            uhdr_compressed_image_t ci{const_cast<uint8_t*>(bytes.data()), bytes.size(), bytes.size(), UHDR_CG_UNSPECIFIED, UHDR_CT_UNSPECIFIED, UHDR_CR_FULL_RANGE};
            uhdr_dec_set_image(dec.get(), &ci);
            uhdr_dec_probe(dec.get());
            const auto* gm_img = uhdr_dec_get_gainmap_image(dec.get());
            gm_bytes = gm_img ? gm_img->data_sz : 0;
        }
        const auto m = eval(rec, bytes.size(), gm_bytes);
        std::cout << std::left << std::setw(34) << label
                  << " | tot=" << std::setw(7) << m.total_bytes
                  << " gm=" << std::setw(7) << m.gm_bytes
                  << " | pqPSNR=" << std::fixed << std::setprecision(2) << std::setw(6) << m.pq_psnr
                  << " rmse=" << std::setprecision(4) << std::setw(7) << m.lin_rmse
                  << " p999=" << std::setprecision(3) << std::setw(6) << m.p999_err
                  << " chroma=" << std::setprecision(4) << std::setw(7) << m.q2_chroma_err
                  << " edge=" << std::setprecision(3) << std::setw(6) << m.q3_overshoot
                  << "\n";
      } catch (const std::exception& e) {
        std::cout << std::left << std::setw(34) << label << " | ERROR: " << e.what() << "\n";
      }
    };

    std::cout << "Base sizes (Preset::high 512x512): JXL=" << jxl_base_bytes
              << " AVIF=" << avif_base_bytes << " JPEG=" << jpeg_base_bytes << "\n";
    std::cout << "=== JXL Gain Map Benchmark ===\n";
    run_case("jxl_ref_s1_d0_12b_rgb_mod", jxrc::Target::jxl_gainmap, jxrc::Preset::high, {1, 0.f, 0, 12, jxrc::GainMapChannels::rgb, jxrc::GainMapJxlMode::modular});
    for (auto [mname, mode] : std::vector<std::pair<const char*, jxrc::GainMapJxlMode>>{
            {"mod", jxrc::GainMapJxlMode::modular},
            {"xyb", jxrc::GainMapJxlMode::xyb_vardct},
            {"nonxyb", jxrc::GainMapJxlMode::non_xyb_vardct}}) {
        for (float d : {0.5f, 1.0f, 2.0f, 3.0f}) {
            std::string lbl = std::string("jxl_s2_8b_rgb_") + mname + "_d" + std::to_string(int(d * 10));
            run_case(lbl, jxrc::Target::jxl_gainmap, jxrc::Preset::high, {2, d, 0, 8, jxrc::GainMapChannels::rgb, mode});
        }
    }
    for (unsigned s : {1u, 2u, 4u}) {
        for (int depth : {8, 10, 12}) {
            run_case("jxl_s" + std::to_string(s) + "_" + std::to_string(depth) + "b_rgb_mod_d10",
                     jxrc::Target::jxl_gainmap, jxrc::Preset::high, {s, 1.0f, 0, depth, jxrc::GainMapChannels::rgb, jxrc::GainMapJxlMode::modular});
        }
        run_case("jxl_s" + std::to_string(s) + "_8b_mono_mod_d10",
                 jxrc::Target::jxl_gainmap, jxrc::Preset::high, {s, 1.0f, 0, 8, jxrc::GainMapChannels::mono, jxrc::GainMapJxlMode::modular});
    }

    std::cout << "=== AVIF Gain Map Benchmark ===\n";
    run_case("avif_ref_s1_q100_12b_rgb", jxrc::Target::avif_gainmap, jxrc::Preset::high, {1, -1.f, 100, 12, jxrc::GainMapChannels::rgb});
    for (unsigned s : {1u, 2u, 4u}) {
        for (int q : {60, 75, 85, 90}) {
            run_case("avif_s" + std::to_string(s) + "_8b_rgb_q" + std::to_string(q),
                     jxrc::Target::avif_gainmap, jxrc::Preset::high, {s, -1.f, q, 8, jxrc::GainMapChannels::rgb});
        }
        run_case("avif_s" + std::to_string(s) + "_10b_rgb_q85",
                 jxrc::Target::avif_gainmap, jxrc::Preset::high, {s, -1.f, 85, 10, jxrc::GainMapChannels::rgb});
        run_case("avif_s" + std::to_string(s) + "_8b_mono_q75",
                 jxrc::Target::avif_gainmap, jxrc::Preset::high, {s, -1.f, 75, 8, jxrc::GainMapChannels::mono});
    }

    std::cout << "=== JPEG Gain Map Benchmark ===\n";
    run_case("jpeg_ref_s1_q95_8b_rgb", jxrc::Target::jpeg_gainmap, jxrc::Preset::high, {1, -1.f, 95, 8, jxrc::GainMapChannels::rgb});
    for (unsigned s : {1u, 2u, 4u}) {
        for (int q : {75, 85, 90}) {
            run_case("jpeg_s" + std::to_string(s) + "_8b_rgb_q" + std::to_string(q),
                     jxrc::Target::jpeg_gainmap, jxrc::Preset::high, {s, -1.f, q, 8, jxrc::GainMapChannels::rgb});
        }
        run_case("jpeg_s" + std::to_string(s) + "_8b_mono_q85",
                 jxrc::Target::jpeg_gainmap, jxrc::Preset::high, {s, -1.f, 85, 8, jxrc::GainMapChannels::mono});
    }
}

void gain_map_policy_tests(const std::filesystem::path& dir) {
    // 1. Contract & validation checks
    auto expect_invalid = [](const jxrc::Options& o, const char* msg) {
        bool threw = false;
        try { jxrc::validate(o); }
        catch (const std::invalid_argument&) { threw = true; }
        check(threw, msg);
    };
    {
        jxrc::Options o; o.mode = jxrc::Mode::preserve; o.target = jxrc::Target::avif_gainmap;
        o.gain_map.scale = 2;
        expect_invalid(o, "Preserve mode accepted explicit --gain-map");
    }
    {
        jxrc::Options o; o.mode = jxrc::Mode::preserve; o.target = jxrc::Target::avif_gainmap;
        o.quality.downsize_gainmap = true;
        expect_invalid(o, "Preserve mode accepted --downsize-gainmap");
    }
    {
        jxrc::Options o; o.mode = jxrc::Mode::process; o.target = jxrc::Target::jpeg_gainmap;
        o.gain_map.distance = 1.0f;
        expect_invalid(o, "JPEG gain map accepted distance");
    }
    {
        jxrc::Options o; o.mode = jxrc::Mode::process; o.target = jxrc::Target::avif_gainmap;
        o.gain_map.distance = 1.0f;
        expect_invalid(o, "AVIF gain map accepted distance");
    }
    {
        jxrc::Options o; o.mode = jxrc::Mode::process; o.target = jxrc::Target::jpeg_gainmap;
        o.gain_map.depth = 10;
        expect_invalid(o, "JPEG gain map accepted 10-bit depth");
        o.gain_map.depth = 12;
        expect_invalid(o, "JPEG gain map accepted 12-bit depth");
    }
    {
        jxrc::Options o; o.mode = jxrc::Mode::process; o.target = jxrc::Target::jxl_gainmap;
        o.gain_map.distance = 1.0f; o.gain_map.quality = 85;
        expect_invalid(o, "Accepted both gain-map distance and quality");
    }
    for (auto t : {jxrc::Target::png, jxrc::Target::jxl_pq, jxrc::Target::avif_pq, jxrc::Target::webp}) {
        jxrc::Options o; o.mode = jxrc::Mode::process; o.target = t;
        o.gain_map.scale = 2;
        expect_invalid(o, "Non-gain-map target accepted --gain-map");
    }
    {
        jxrc::Options o; o.mode = jxrc::Mode::process; o.target = jxrc::Target::jxl_gainmap;
        o.gain_map.quality = 85;
        jxrc::validate(o); // Valid via JxlEncoderDistanceFromQuality
    }

    // 2. Build 256x256 4-quadrant HDR fixture
    constexpr unsigned W = 256, H = 256;
    const size_t pixels = size_t(W) * H;
    std::vector<float> input(pixels * 4, 1.f);
    for (unsigned y = 0; y < H; ++y) {
        for (unsigned x = 0; x < W; ++x) {
            const size_t i = (size_t(y) * W + x) * 4;
            float r = 0.2f, g = 0.2f, b = 0.2f;
            if (y < H / 2 && x < W / 2) {
                const float u = float(x) / float(W / 2 - 1);
                const float v = float(y) / float(H / 2 - 1);
                const float lum = 0.05f * std::pow(160.f, u);
                r = lum * (0.85f + 0.3f * v); g = lum * (1.0f - 0.1f * v); b = lum * (0.9f + 0.2f * (1.f - v));
            } else if (y < H / 2 && x >= W / 2) {
                const unsigned bx = (x - W / 2) / 32;
                const unsigned by = y / 32;
                const float level = 0.5f + 5.5f * float(by) / 3.f;
                if (bx == 0) { r = level; g = 0.05f; b = 0.05f; }
                else if (bx == 1) { r = 0.05f; g = level; b = 0.05f; }
                else if (bx == 2) { r = 0.05f; g = 0.05f; b = level; }
                else { r = level; g = 0.1f; b = level * 0.8f; }
            } else if (y >= H / 2 && x < W / 2) {
                const bool hdr_block = ((x / 16) + ((y - H / 2) / 16)) % 2 == 1;
                r = g = b = hdr_block ? 6.0f : 0.5f;
            } else {
                const float u = float(x - W / 2) * 0.35f, v = float(y - H / 2) * 0.35f;
                const float mod = 0.5f + 0.5f * std::sin(u) * std::cos(v);
                r = 0.2f + 3.8f * mod; g = 0.2f + 3.5f * (0.5f + 0.5f * std::sin(u * 0.7f + 0.5f)); b = 0.2f + 3.2f * mod;
            }
            input[i] = r; input[i + 1] = g; input[i + 2] = b; input[i + 3] = 1.f;
        }
    }
    const auto src = dir / "policy_src.jxl";
    check(encode_jxl_f32(W, H, input.data(), UHDR_CG_DISPLAY_P3, true, src.string().c_str(), StillEncodeQuality(0), false) == 0, "Policy fixture encode");
    auto read_bytes = [](const std::filesystem::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {});
    };

    jxrc::ConversionSession session(src);

    // Off-reconstruction conflict on a gain-map source
    {
        const auto gm_src = dir / "policy_gm_src.avif";
        jxrc::Options go; go.mode = jxrc::Mode::process; go.target = jxrc::Target::avif_gainmap; go.sdr_tone_map = true;
        session.convert(gm_src, go);
        jxrc::Options off; off.mode = jxrc::Mode::process; off.target = jxrc::Target::avif_gainmap;
        off.gain_map_reconstruction = jxrc::GainMapReconstruction::off;
        off.gain_map.scale = 4;
        bool threw = false;
        try { jxrc::convert(gm_src, dir / "off_fail.avif", off); }
        catch (const std::runtime_error&) { threw = true; }
        check(threw, "Allowed modifying gain map with reconstruction=off");
    }

    // 3. Base Image invariance across Gain Map overrides
    for (auto target : {jxrc::Target::jxl_gainmap, jxrc::Target::avif_gainmap, jxrc::Target::jpeg_gainmap}) {
        jxrc::Options def_opt; def_opt.mode = jxrc::Mode::process; def_opt.target = target; def_opt.quality.preset = jxrc::Preset::high; def_opt.sdr_tone_map = true;
        auto mod_opt = def_opt; mod_opt.gain_map.scale = 4; mod_opt.gain_map.channels = jxrc::GainMapChannels::mono;
        const auto p1 = dir / ("inv_def_" + std::to_string(int(target)));
        const auto p2 = dir / ("inv_mod_" + std::to_string(int(target)));
        session.convert(p1, def_opt);
        session.convert(p2, mod_opt);
        const auto b1 = read_bytes(p1), b2 = read_bytes(p2);
        std::vector<float> base1, base2;
        unsigned bw1 = 0, bh1 = 0, bw2 = 0, bh2 = 0;
        uhdr_color_gamut_t cg1{}, cg2{};
        if (target == jxrc::Target::jxl_gainmap) {
            check(decode_jxl_base_to_linear_f32(b1.data(), b1.size(), base1, bw1, bh1, &cg1, nullptr) == 0, "Decode JXL base 1");
            check(decode_jxl_base_to_linear_f32(b2.data(), b2.size(), base2, bw2, bh2, &cg2, nullptr) == 0, "Decode JXL base 2");
        } else {
            const int kind = target == jxrc::Target::avif_gainmap ? 1 : 0;
            check(decode_gain_map_base_f32(b1.data(), b1.size(), kind, base1, bw1, bh1, &cg1, nullptr) == 0, "Decode base 1");
            check(decode_gain_map_base_f32(b2.data(), b2.size(), kind, base2, bw2, bh2, &cg2, nullptr) == 0, "Decode base 2");
        }
        check(bw1 == bw2 && bh1 == bh2 && base1 == base2, "Gain map override altered Base Image pixels");
    }

    // 4. 5-Metric Regression Suite (Size, PQ-PSNR/RMSE, Chroma Error, Boundary Overshoot)
    struct PolicyMetrics { size_t total = 0, gm = 0; double pq_psnr = 0, rmse = 0, chroma = 0, edge = 0; };
    auto measure = [&](jxrc::Target target, jxrc::Preset preset, const jxrc::GainMapOptions& gm, const std::string& tag) -> PolicyMetrics {
        jxrc::Options o; o.mode = jxrc::Mode::process; o.target = target; o.quality.preset = preset; o.sdr_tone_map = true; o.gain_map = gm;
        // PSNR and chroma metrics compare RGB channels directly in the source gamut.
        o.export_color_space = jxrc::ExportColorSpace::preserve;
        const auto out = dir / ("reg_" + tag);
        session.convert(out, o);
        const auto bytes = read_bytes(out);
        std::vector<float> rec;
        unsigned rw = 0, rh = 0; uhdr_color_gamut_t cg{};
        size_t gm_bytes = 0;
        if (target == jxrc::Target::jxl_gainmap) {
            const auto bundle = jxl_gain_bundle(bytes);
            gm_bytes = bundle.gain_map_size;
            if (gm.channels == jxrc::GainMapChannels::mono) {
                check(bundle.gain_map_metadata_size == 61, "JXL mono gain map must emit 61-byte ISO metadata");
            } else {
                check(bundle.gain_map_metadata_size == 141, "JXL RGB gain map must emit 141-byte ISO metadata");
            }
            check(decode_jxl_base_to_linear_f32(bytes.data(), bytes.size(), rec, rw, rh, &cg, nullptr) == 0, "Reg JXL base");
            auto dec = JxlDecoderMake(nullptr);
            check(dec && JxlDecoderSubscribeEvents(dec.get(), JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) == JXL_DEC_SUCCESS &&
                  JxlDecoderSetInput(dec.get(), bundle.gain_map, bundle.gain_map_size) == JXL_DEC_SUCCESS, "Reg JXL gm dec");
            JxlDecoderCloseInput(dec.get());
            JxlBasicInfo info{}; std::vector<float> gbuf; unsigned gw = 0, gh = 0; JxlPixelFormat fmt{};
            for (;;) {
                const auto st = JxlDecoderProcessInput(dec.get());
                if (st == JXL_DEC_BASIC_INFO) {
                    check(JxlDecoderGetBasicInfo(dec.get(), &info) == JXL_DEC_SUCCESS, "Reg JXL gm info");
                    gw = info.xsize; gh = info.ysize;
                    fmt = {info.num_color_channels, JXL_TYPE_FLOAT, JXL_NATIVE_ENDIAN, 0};
                    gbuf.resize(size_t(gw) * gh * info.num_color_channels);
                } else if (st == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
                    check(JxlDecoderSetImageOutBuffer(dec.get(), &fmt, gbuf.data(), gbuf.size() * sizeof(float)) == JXL_DEC_SUCCESS, "Reg JXL gm buf");
                } else if (st == JXL_DEC_FULL_IMAGE) break;
                else throw std::runtime_error("Reg JXL gm decode failed");
            }
            for (float& v : gbuf) v = std::isfinite(v) ? std::clamp(v, 0.f, 1.f) : 0.f;
            std::vector<float> gcodes = gbuf;
            if (info.num_color_channels == 1) {
                gcodes.resize(size_t(gw) * gh * 3);
                for (size_t k = 0; k < size_t(gw) * gh; ++k) gcodes[k*3] = gcodes[k*3+1] = gcodes[k*3+2] = gbuf[k];
            }
            const auto* meta = bundle.gain_map_metadata;
            const uint8_t flags = meta[4]; const bool multi = (flags & 0x80) != 0;
            const bool use_base = (flags & 0x40) != 0; const bool common_denom = (flags & 0x08) != 0;
            size_t pos = 5;
            auto rd_u32 = [&]() { uint32_t v = be32(meta + pos); pos += 4; return v; };
            auto rd_s32 = [&]() { int32_t v = int32_t(be32(meta + pos)); pos += 4; return v; };
            uint32_t cden = common_denom ? rd_u32() : 0;
            uint32_t bhn = rd_u32(), bhd = common_denom ? cden : rd_u32();
            uint32_t ahn = rd_u32(), ahd = common_denom ? cden : rd_u32();
            auto base_img = rgb(rw, rh, 16, 12, 13, [&]() {
                std::vector<float> srgb_enc(rec.size());
                for (size_t k = 0; k < rec.size(); ++k) srgb_enc[k] = (k % 4 == 3) ? rec[k] : srgb_oetf(rec[k]);
                return srgb_enc;
            }());
            base_img->gainMap = avifGainMapCreate();
            auto* g = base_img->gainMap;
            g->image = avifImageCreate(gw, gh, 8, AVIF_PIXEL_FORMAT_YUV444);
            g->useBaseColorSpace = use_base ? AVIF_TRUE : AVIF_FALSE;
            g->baseHdrHeadroom = {bhn, bhd}; g->alternateHdrHeadroom = {ahn, ahd};
            g->altColorPrimaries = AVIF_COLOR_PRIMARIES_SMPTE432; g->altTransferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_PQ;
            g->altMatrixCoefficients = AVIF_MATRIX_COEFFICIENTS_BT709; g->altDepth = 10; g->altPlaneCount = 3; g->altYUVRange = AVIF_RANGE_FULL;
            const unsigned ch_count = multi ? 3u : 1u;
            for (unsigned c = 0; c < ch_count; ++c) {
                g->gainMapMin[c].n = rd_s32(); g->gainMapMin[c].d = common_denom ? cden : rd_u32();
                g->gainMapMax[c].n = rd_s32(); g->gainMapMax[c].d = common_denom ? cden : rd_u32();
                g->gainMapGamma[c].n = rd_u32(); g->gainMapGamma[c].d = common_denom ? cden : rd_u32();
                g->baseOffset[c].n = rd_s32(); g->baseOffset[c].d = common_denom ? cden : rd_u32();
                g->alternateOffset[c].n = rd_s32(); g->alternateOffset[c].d = common_denom ? cden : rd_u32();
            }
            if (!multi) for (unsigned c = 1; c < 3; ++c) {
                g->gainMapMin[c] = g->gainMapMin[0]; g->gainMapMax[c] = g->gainMapMax[0];
                g->gainMapGamma[c] = g->gainMapGamma[0]; g->baseOffset[c] = g->baseOffset[0]; g->alternateOffset[c] = g->alternateOffset[0];
            }
            check(reconstruct_gain_map_f32(base_img.get(), rec, cg, nullptr, &gcodes), "Reg reconstruct JXL");
        } else if (target == jxrc::Target::avif_gainmap) {
            int hg = 0, tr = 0;
            check(decode_avif_to_linear_f32(bytes.data(), bytes.size(), rec, rw, rh, &hg, &tr, &cg, nullptr) == 0 && hg, "Reg AVIF decode");
            auto dec = std::unique_ptr<avifDecoder, decltype(&avifDecoderDestroy)>(avifDecoderCreate(), avifDecoderDestroy);
            dec->imageContentToDecode = AVIF_IMAGE_CONTENT_ALL;
            check(avifDecoderSetIOMemory(dec.get(), bytes.data(), bytes.size()) == AVIF_RESULT_OK &&
                  avifDecoderParse(dec.get()) == AVIF_RESULT_OK, "Reg AVIF parse");
            if (gm.channels == jxrc::GainMapChannels::mono) {
                check(dec->image->gainMap->image->yuvFormat == AVIF_PIXEL_FORMAT_YUV400, "AVIF mono must use YUV400");
            } else {
                check(dec->image->gainMap->image->yuvFormat == AVIF_PIXEL_FORMAT_YUV444, "AVIF RGB must use YUV444");
            }
            gm_bytes = bytes.size();
        } else {
            auto jimg = decode_jpeg_gain_map(bytes.data(), bytes.size());
            check(bool(jimg) && reconstruct_gain_map_f32(jimg.get(), rec, cg), "Reg JPEG decode");
            auto dec = std::unique_ptr<uhdr_codec_private_t, void(*)(uhdr_codec_private_t*)>(uhdr_create_decoder(), uhdr_release_decoder);
            uhdr_compressed_image_t ci{const_cast<uint8_t*>(bytes.data()), bytes.size(), bytes.size(), UHDR_CG_UNSPECIFIED, UHDR_CT_UNSPECIFIED, UHDR_CR_FULL_RANGE};
            uhdr_dec_set_image(dec.get(), &ci); uhdr_dec_probe(dec.get());
            const auto* gm_img = uhdr_dec_get_gainmap_image(dec.get());
            gm_bytes = gm_img ? gm_img->data_sz : 0;
        }
        PolicyMetrics m; m.total = bytes.size(); m.gm = gm_bytes;
        double pq_mse = 0, lin_mse = 0, q2_err = 0, max_edge = 0; size_t q2_n = 0;
        for (unsigned y = 0; y < H; ++y) for (unsigned x = 0; x < W; ++x) {
            const size_t i = (size_t(y) * W + x) * 4;
            for (unsigned c = 0; c < 3; ++c) {
                const double ref = input[i + c], got = std::max(0.0, double(rec[i + c]));
                const double dpq = double(linear_to_pq_code(float(got))) - double(linear_to_pq_code(float(ref)));
                pq_mse += dpq * dpq; lin_mse += (got - ref) * (got - ref);
            }
            if (y < H / 2 && x >= W / 2) {
                const double sref = input[i] + input[i+1] + input[i+2] + 1e-6;
                const double sgot = std::max(0.f, rec[i]) + std::max(0.f, rec[i+1]) + std::max(0.f, rec[i+2]) + 1e-6;
                double cdiff = 0;
                for (unsigned c = 0; c < 3; ++c) cdiff = std::max(cdiff, std::abs(input[i+c] / sref - std::max(0.f, rec[i+c]) / sgot));
                q2_err += cdiff; ++q2_n;
            }
            if (y >= H / 2 && x < W / 2) {
                const double peak = std::max({double(rec[i]), double(rec[i+1]), double(rec[i+2])});
                const double low = std::min({double(rec[i]), double(rec[i+1]), double(rec[i+2])});
                if (input[i] > 1.0f) max_edge = std::max(max_edge, peak - 6.0);
                else { max_edge = std::max(max_edge, peak - 0.5); max_edge = std::max(max_edge, 0.5 - low); }
            }
        }
        m.pq_psnr = pq_mse > 0 ? 10.0 * std::log10(1.0 / (pq_mse / (double(pixels) * 3.0))) : 99.9;
        m.rmse = std::sqrt(lin_mse / (double(pixels) * 3.0));
        m.chroma = q2_n ? q2_err / double(q2_n) : 0.0;
        m.edge = max_edge;
        return m;
    };

    // JXL Regression
    {
        const auto ref = measure(jxrc::Target::jxl_gainmap, jxrc::Preset::lossless, {}, "jxl_ref");
        const auto hi  = measure(jxrc::Target::jxl_gainmap, jxrc::Preset::high, {}, "jxl_high");
        const auto med = measure(jxrc::Target::jxl_gainmap, jxrc::Preset::medium, {}, "jxl_med");
        const auto low = measure(jxrc::Target::jxl_gainmap, jxrc::Preset::low, {}, "jxl_low");
        const auto mono = measure(jxrc::Target::jxl_gainmap, jxrc::Preset::high, {0, -1.f, 0, 0, jxrc::GainMapChannels::mono}, "jxl_mono");
        check(ref.pq_psnr >= 50.0 && ref.chroma < 0.002 && ref.edge < 0.1, "JXL Reference quality regression");
        check(hi.gm * 4 < ref.gm && low.gm < hi.gm && low.total < hi.total && hi.total < ref.total, "JXL Gain Map size regression");
        check(hi.pq_psnr >= 35.0 && med.pq_psnr >= 34.0 && low.pq_psnr >= 31.0, "JXL HDR reconstruction PSNR regression");
        check(hi.chroma < 0.015 && med.chroma < 0.015 && low.chroma < 0.02, "JXL RGB color preservation regression");
        if (!(hi.edge < 1.1 && med.edge < 1.1 && low.edge < 2.8)) {
            std::cout << "JXL edge: hi=" << hi.edge << " med=" << med.edge << " low=" << low.edge << "\n";
        }
        check(hi.edge < 1.1 && med.edge < 1.1 && low.edge < 2.8, "JXL highlight boundary artifact regression");
        check(mono.gm < hi.gm, "JXL mono gain map should be smaller than RGB");
    }

    // AVIF Regression
    {
        const auto ref = measure(jxrc::Target::avif_gainmap, jxrc::Preset::lossless, {}, "avif_ref");
        const auto hi  = measure(jxrc::Target::avif_gainmap, jxrc::Preset::high, {}, "avif_high");
        const auto med = measure(jxrc::Target::avif_gainmap, jxrc::Preset::medium, {}, "avif_med");
        const auto low = measure(jxrc::Target::avif_gainmap, jxrc::Preset::low, {}, "avif_low");
        const auto mono = measure(jxrc::Target::avif_gainmap, jxrc::Preset::high, {0, -1.f, 0, 0, jxrc::GainMapChannels::mono}, "avif_mono");
        check(ref.pq_psnr >= 50.0 && ref.chroma < 0.002 && ref.edge < 0.2, "AVIF Reference quality regression");
        check(hi.total * 3 < ref.total && low.total < med.total && med.total < hi.total, "AVIF total size regression");
        check(hi.pq_psnr >= 36.0 && med.pq_psnr >= 35.0 && low.pq_psnr >= 32.0, "AVIF HDR reconstruction PSNR regression");
        check(hi.chroma < 0.015 && med.chroma < 0.015 && low.chroma < 0.02, "AVIF RGB color preservation regression");
        check(hi.edge < 1.1 && med.edge < 1.1 && low.edge < 1.3, "AVIF highlight boundary artifact regression");
        check(mono.total <= hi.total, "AVIF mono gain map size regression");
    }

    // JPEG Regression
    {
        const auto ref = measure(jxrc::Target::jpeg_gainmap, jxrc::Preset::lossless, {}, "jpeg_ref");
        const auto hi  = measure(jxrc::Target::jpeg_gainmap, jxrc::Preset::high, {}, "jpeg_high");
        const auto med = measure(jxrc::Target::jpeg_gainmap, jxrc::Preset::medium, {}, "jpeg_med");
        const auto low = measure(jxrc::Target::jpeg_gainmap, jxrc::Preset::low, {}, "jpeg_low");
        const auto mono = measure(jxrc::Target::jpeg_gainmap, jxrc::Preset::high, {0, -1.f, 0, 0, jxrc::GainMapChannels::mono}, "jpeg_mono");
        check(ref.pq_psnr >= 34.0 && ref.chroma < 0.015 && ref.edge < 0.05, "JPEG Reference quality regression");
        if (!(hi.gm < ref.gm && low.gm < med.gm && med.gm < hi.gm && low.total < hi.total)) {
            std::cout << "JPEG gm: ref=" << ref.gm << " hi=" << hi.gm << " med=" << med.gm << " low=" << low.gm
                      << " | tot: hi=" << hi.total << " low=" << low.total << "\n";
        }
        check(hi.gm < ref.gm && low.gm < med.gm && med.gm < hi.gm && low.total < hi.total, "JPEG Gain Map size regression");
        check(hi.pq_psnr >= 33.0 && med.pq_psnr >= 33.0 && low.pq_psnr >= 31.0, "JPEG HDR reconstruction PSNR regression");
        check(hi.chroma < 0.015 && med.chroma < 0.015 && low.chroma < 0.02, "JPEG RGB color preservation regression");
        check(hi.edge < 1.1 && med.edge < 1.1 && low.edge < 1.3, "JPEG highlight boundary artifact regression");
        check(mono.gm < hi.gm, "JPEG mono gain map should be smaller than RGB");
    }
}
