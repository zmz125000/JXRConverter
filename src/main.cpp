#include "jxrc/converter.hpp"
#include <cmath>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
namespace {
void help() {
    std::cout << "jxrconvert " << jxrc::version() << R"( - LocalViewer image conversion library/CLI
Usage: jxrconvert INPUT OUTPUT --target TARGET [OPTIONS]
Inputs: JPEG, HEIC/HEIF, AVIF, JXL, PNG, WebP, TIFF, BMP, GIF, JPEG XR and LibRaw formats
Targets: jpeg, jpeg-gainmap, jxl, jxl-linear, jxl-scrgb, jxl-pq, jxl-gainmap, avif, avif-pq, avif-gainmap, png, png-hdr, png-hlg, jxl-hlg, avif-hlg, webp
  --mode preserve|process       Default: preserve; no automatic processing fallback
  --preset lossless|high|medium|low|custom    Default: high
  --quality 1..100              Custom JPEG/AVIF/WebP quality (selects custom preset)
  --jxl-distance 0..3           Custom JXL distance (selects custom preset)
  --jxl-effort 1..10            Custom JXL encoder effort (selects custom preset)
  --avif-depth 8|10|12          Custom AVIF maximum depth (selects custom preset)
  --png-depth 8|16              PNG depth (independent of codec quality presets)
  --no-auto-bit-depth           Use the selected PNG depth rather than source depth
  --downsize-gainmap            Halve gain-map size (selects custom preset)
  --jpeg-transcoding           Lossless JPEG coefficients to SDR JXL (no pixel edits)
  --threads 0..65535            Per-conversion CPU budget; 0 = automatic
  --keep-exif                   Keep source EXIF where supported
  --transparency-background white|black|white-remove-alpha|black-remove-alpha
                               Default: black; remove-alpha flattens every output format
  --gain-map-reconstruction off|auto|full    Default: auto; Full enables HDR conversion of gain-map sources
  --overwrite                   Replace existing output after successful encoding
Processing controls (PQ/HLG targets require process mode):
  HLG uses the BT.2100 1000-nit reference display (gamma 1.2).
  --sdr-tone-map                Map HDR highlights into SDR outputs and gain-map bases
  --sdr-tone-mapper skiv-custom|skiv-manual|skiv|mpcvr|logarithmic|extended-reinhard|reinhard (default skiv-custom)
                               MPCVR measures the source peak and uses fixed 203-nit SDR white.
  --sdr-color-mapping max-rgb|luminance|per-channel|ictcp  Default: luminance
  --sdr-shadows -1..1 --sdr-midtones -1..1 --sdr-highlights -1..1  Default: 0
  --sdr-shoulder 0..0.95        Fraction of 203 nits left unchanged (default 0.50)
  --sdr-hdr-range 204..10000    HDR peak ceiling in nits (default 2000)
  --sdr-auto-tone-curve         Dim bright HDR midtones automatically (default on; supported in SKIV manual)
  --no-sdr-auto-tone-curve      Use the manual midtones control
  --sdr-auto-hdr-range          Use the F32 image peak instead of fixed nits
  --exposure -3..3              Non-RAW linear-light exposure in stops
  --max-edge PIXELS             Limit longest edge without upscaling or changing color (0 disables)
  --export-color-space auto|preserve|srgb|display-p3|bt2020
                               Auto: BT.2020 for processed PQ/HLG, source gamut for SDR.
                               Preserve: require source gamut, fail on unsupported conversion.
  --srgb-clamp                 Alias for --export-color-space srgb (keeps HDR transfer/range)
  --no-convert-gamut           Keep scRGB / BT.709 primaries (conversion defaults on)
  --no-extended-bt2020          Disable extended BT.2020 working conversion for JXL
RAW controls (process mode):
  --raw-mode source|boost|custom  Source headroom, default boost, or custom controls
  --raw-auto-exposure           Meter linear RAW to 18% gray before the camera look
  --raw-ae-no-highlight-protection  Disable the auto-exposure RGB highlight guard
  --raw-exposure -3..3          Exposure in stops; compensation when auto is on
  --raw-wb camera|auto|daylight|cloudy|shade|tungsten|fluorescent|flash|kelvin
  --raw-kelvin 2000..12000      Used with --raw-wb kelvin
  --raw-highlight-stops 0..3    Highlight expansion
  --raw-shoulder 0..1           Highlight shoulder
  --raw-target-nits 1000..10000 HDR ceiling
  --raw-shadows -1..1 --raw-midtones -1..1 --raw-highlights -1..1
  --raw-no-camera-look          Disable SDR camera look
  --raw-linear-hdr              Bypass camera look in HDR
Lossless is a codec preset; JPEG remains lossy. Preserve retains source transfer,
profiles and transferable gain maps; it does not promise bit-identical RGB.
WebP is 8-bit SDR. Use process mode to convert HDR to WebP.
Plain JPEG/AVIF targets also retain existing base + gain maps in process mode
when exposure is zero and resizing is disabled.
)";
}
float number(const std::string& s) {
    size_t n=0;float v=std::stof(s,&n);if(n!=s.size()||!std::isfinite(v))throw std::invalid_argument("Invalid number: "+s);return v;
}
int integer(const std::string& s) {
    size_t n=0;int v=std::stoi(s,&n);if(n!=s.size())throw std::invalid_argument("Invalid integer: "+s);return v;
}
template<class T> T choice(const std::string& s,const std::map<std::string,T>& values) {
    auto it=values.find(s);if(it==values.end())throw std::invalid_argument("Unknown selection: "+s);return it->second;
}
int run(const std::vector<std::string>& argv) {
    const auto argc=argv.size();
    if(argc==2&&argv[1]=="--help"){help();return 0;}
    if(argc==2&&argv[1]=="--version"){std::cout<<jxrc::version()<<'\n';return 0;}
    if(argc<3){help();return 2;}
    jxrc::Options o;bool target=false,custom=false,preset=false,raw_custom=false,raw_mode=false;
    for(size_t i=3;i<argc;++i) {
        const auto& arg=argv[i];
        if(arg.rfind("--raw-",0)==0&&arg!="--raw-mode")raw_custom=true;
        auto value=[&]()->std::string{if(++i>=argc)throw std::invalid_argument("Missing value for "+arg);return argv[i];};
        using T=jxrc::Target;using P=jxrc::Preset;
        if(arg=="--target") {o.target=choice<T>(value(),{{"jpeg",T::jpeg},{"jpeg-gainmap",T::jpeg_gainmap},{"jxl",T::jxl},{"jxl-linear",T::jxl_linear},{"jxl-scrgb",T::jxl_scrgb},{"jxl-pq",T::jxl_pq},{"jxl-gainmap",T::jxl_gainmap},{"avif",T::avif},{"avif-pq",T::avif_pq},{"avif-gainmap",T::avif_gainmap},{"png",T::png},{"png-hdr",T::png_hdr},{"png-pq",T::png_hdr},{"png-hlg",T::png_hlg},{"jxl-hlg",T::jxl_hlg},{"avif-hlg",T::avif_hlg},{"webp",T::webp}});target=true;}
        else if(arg=="--mode")o.mode=choice<jxrc::Mode>(value(),{{"preserve",jxrc::Mode::preserve},{"process",jxrc::Mode::process}});
        else if(arg=="--preset"){o.quality.preset=choice<P>(value(),{{"lossless",P::lossless},{"high",P::high},{"medium",P::medium},{"low",P::low},{"custom",P::custom}});preset=true;}
        else if(arg=="--quality"){o.quality.codec_quality=integer(value());custom=true;}
        else if(arg=="--jxl-distance"){o.quality.jxl_distance=number(value());custom=true;}
        else if(arg=="--jxl-effort") {
            const int effort=integer(value());
            if(effort<1||effort>10)throw std::invalid_argument("JXL effort must be between 1 and 10");
            o.quality.jxl_effort=static_cast<uint8_t>(effort);custom=true;
        }
        else if(arg=="--avif-depth"){o.quality.avif_depth=integer(value());custom=true;}
        else if(arg=="--png-depth")o.quality.png_depth=integer(value());
        else if(arg=="--no-auto-bit-depth")o.quality.auto_bit_depth=false;
        else if(arg=="--downsize-gainmap"){o.quality.downsize_gainmap=true;custom=true;}
        else if(arg=="--jpeg-transcoding")o.jpeg_transcoding=true;
        else if(arg=="--threads"){int n=integer(value());if(n<0)throw std::invalid_argument("threads must be nonnegative");o.threads=unsigned(n);}
        else if(arg=="--transparency-background")o.transparency_background=choice<jxrc::TransparencyBackground>(value(),{{"black",jxrc::TransparencyBackground::black},{"white",jxrc::TransparencyBackground::white},{"white-remove-alpha",jxrc::TransparencyBackground::white_remove_alpha},{"black-remove-alpha",jxrc::TransparencyBackground::black_remove_alpha}});
        else if(arg=="--keep-exif")o.keep_exif=true;
        else if(arg=="--gain-map-reconstruction")o.gain_map_reconstruction=choice<jxrc::GainMapReconstruction>(value(),{{"off",jxrc::GainMapReconstruction::off},{"auto",jxrc::GainMapReconstruction::automatic},{"full",jxrc::GainMapReconstruction::full_image}});
        else if(arg=="--overwrite")o.overwrite=true;
        else if(arg=="--export-color-space")o.export_color_space=choice<jxrc::ExportColorSpace>(value(),{
            {"auto",jxrc::ExportColorSpace::automatic},{"preserve",jxrc::ExportColorSpace::preserve},
            {"srgb",jxrc::ExportColorSpace::srgb},{"display-p3",jxrc::ExportColorSpace::display_p3},
            {"bt2020",jxrc::ExportColorSpace::bt2020}});
        else if(arg=="--srgb-clamp")o.srgb_clamp=true;
        else if(arg=="--sdr-tone-map")o.sdr_tone_map=true;
        else if(arg=="--sdr-tone-mapper")o.sdr_tone_mapper=choice<jxrc::SdrToneMapper>(value(),{{"skiv-manual",jxrc::SdrToneMapper::skiv_manual},{"skiv",jxrc::SdrToneMapper::skiv},{"skiv-custom",jxrc::SdrToneMapper::skiv_custom},{"mpcvr",jxrc::SdrToneMapper::mpcvr},{"logarithmic",jxrc::SdrToneMapper::logarithmic},{"reinhard",jxrc::SdrToneMapper::reinhard},{"extended-reinhard",jxrc::SdrToneMapper::extended_reinhard}});
        else if(arg=="--sdr-color-mapping")o.sdr_color_mapping=choice<jxrc::SdrColorMapping>(value(),{{"max-rgb",jxrc::SdrColorMapping::max_rgb},{"luminance",jxrc::SdrColorMapping::luminance},{"per-channel",jxrc::SdrColorMapping::per_channel},{"ictcp",jxrc::SdrColorMapping::ictcp}});
        else if(arg=="--sdr-shadows")o.sdr_shadows=number(value());
        else if(arg=="--sdr-midtones")o.sdr_midtones=number(value());
        else if(arg=="--sdr-highlights")o.sdr_highlights=number(value());
        else if(arg=="--sdr-shoulder")o.sdr_shoulder=number(value());
        else if(arg=="--sdr-hdr-range")o.sdr_hdr_range_nits=integer(value());
        else if(arg=="--sdr-auto-tone-curve")o.sdr_auto_tone_curve=true;
        else if(arg=="--no-sdr-auto-tone-curve")o.sdr_auto_tone_curve=false;
        else if(arg=="--sdr-auto-hdr-range")o.sdr_auto_hdr_range=true;
        else if(arg=="--convert-gamut")o.convert_gamut=true;
        else if(arg=="--no-convert-gamut")o.convert_gamut=false;
        else if(arg=="--no-extended-bt2020")o.extended_bt2020=false;
        else if(arg=="--exposure")o.exposure=number(value());
        else if(arg=="--max-edge"){const int v=integer(value());if(v<0)throw std::invalid_argument("max-edge must be nonnegative");o.max_edge=v;}
        else if(arg=="--raw-mode"){o.raw.hdr_mode=choice<jxrc::RawHdrMode>(value(),{{"source",jxrc::RawHdrMode::source},{"boost",jxrc::RawHdrMode::boost},{"custom",jxrc::RawHdrMode::custom}});raw_mode=true;}
        else if(arg=="--raw-auto-exposure")o.raw.auto_exposure=true;
        else if(arg=="--raw-ae-no-highlight-protection")o.raw.auto_exposure_protect_highlights=false;
        else if(arg=="--raw-exposure")o.raw.exposure=number(value());
        else if(arg=="--raw-wb")o.raw.white_balance=choice<int>(value(),{{"camera",0},{"auto",1},{"daylight",2},{"cloudy",3},{"shade",4},{"tungsten",5},{"fluorescent",6},{"flash",7},{"kelvin",8}});
        else if(arg=="--raw-kelvin")o.raw.kelvin=integer(value());
        else if(arg=="--raw-highlight-stops")o.raw.highlight_stops=number(value());
        else if(arg=="--raw-shoulder")o.raw.shoulder=number(value());
        else if(arg=="--raw-target-nits")o.raw.target_nits=integer(value());
        else if(arg=="--raw-shadows")o.raw.shadows=number(value());
        else if(arg=="--raw-midtones")o.raw.midtones=number(value());
        else if(arg=="--raw-highlights")o.raw.highlights=number(value());
        else if(arg=="--raw-no-camera-look")o.raw.camera_look=false;
        else if(arg=="--raw-linear-hdr")o.raw.linear_hdr=true;
        else throw std::invalid_argument("Unknown option: "+arg);
    }
    if(raw_custom&&!raw_mode)o.raw.hdr_mode=jxrc::RawHdrMode::custom;
    if(!target)throw std::invalid_argument("--target is required");
    if(custom) {if(preset&&o.quality.preset!=jxrc::Preset::custom)throw std::invalid_argument("Custom quality flags conflict with the selected preset");o.quality.preset=jxrc::Preset::custom;}
    jxrc::ConversionSession session(std::filesystem::u8path(argv[1]));
    std::vector<std::filesystem::path> written;
    const auto result=session.convert_frames(std::filesystem::u8path(argv[2]),o,false,{},
        [&](const std::filesystem::path& path){written.push_back(path);});
    if(result.skipped){std::cout<<"Skipped existing output: "<<argv[2]<<'\n';return 0;}
    if(result.color_fallback)std::cerr<<"Warning: rendered custom source colors in a supported output gamut. Use --export-color-space preserve to require the original gamut.\n";
    for(const auto& path:written)
        std::cout<<result.width<<'x'<<result.height<<" "<<result.encoding<<" -> "<<path.u8string()<<'\n';
    return 0;
}
}
#ifdef _WIN32
int wmain(int argc,wchar_t** argv) try {
    std::vector<std::string> args;
    args.reserve(argc);
    for(int i=0;i<argc;++i)args.push_back(std::filesystem::path(argv[i]).u8string());
    return run(args);
}
#else
int main(int argc,char** argv) try {
    return run(std::vector<std::string>(argv,argv+argc));
}
#endif
catch(const std::invalid_argument& e){std::cerr<<"Invalid arguments: "<<e.what()<<'\n';return 2;}
catch(const std::out_of_range& e){std::cerr<<"Invalid numeric argument: "<<e.what()<<'\n';return 2;}
catch(const std::exception& e){std::cerr<<"Conversion failed: "<<e.what()<<'\n';return 1;}
