#include "text.h"
#include <windows.h>
#include <winnls.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite_2.h>
#include <dwrite_3.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <map>
#include <mutex>
#include <tuple>
#include <vector>

#pragma comment(lib,"d2d1.lib")
#pragma comment(lib,"dwrite.lib")

using Microsoft::WRL::ComPtr;

namespace text {
namespace {
constexpr wchar_t Replacement=wchar_t(0xFFFD);
constexpr wchar_t Ellipsis=wchar_t(0x2026);

bool isSurrogate(wchar_t c){return c>=0xD800 && c<=0xDFFF;}
bool isHigh(wchar_t c){return c>=0xD800 && c<=0xDBFF;}
bool isLow(wchar_t c){return c>=0xDC00 && c<=0xDFFF;}

uint32_t decode(const std::wstring& s,size_t i,size_t& step){
    wchar_t c=s[i];
    if(isHigh(c) && i+1<s.size() && isLow(s[i+1])){
        step=2;
        return 0x10000+((uint32_t(c)-0xD800)<<10)+(uint32_t(s[i+1])-0xDC00);
    }
    step=1;
    return uint32_t(c);
}

void append(std::wstring& out,uint32_t cp){
    if(cp<=0xFFFF){
        if(isSurrogate(wchar_t(cp)))out+=Replacement;
        else out+=wchar_t(cp);
    }else{
        cp-=0x10000;
        out+=wchar_t(0xD800+(cp>>10));
        out+=wchar_t(0xDC00+(cp&0x3FF));
    }
}

bool bidiControl(uint32_t cp){
    return cp==0x061C || cp==0x200E || cp==0x200F ||
           (cp>=0x202A && cp<=0x202E) || (cp>=0x2066 && cp<=0x2069);
}

bool invisibleControl(uint32_t cp){
    return cp==0x00AD || cp==0x200B || cp==0x2060 || cp==0xFEFF ||
           cp==0x2028 || cp==0x2029;
}

// A title made only of joiners, variation selectors or tag characters has no
// visible glyph. It must be dropped rather than rendered as an empty card.
bool blank(uint32_t cp){
    return cp==0x00A0 || cp==0x1680 || (cp>=0x2000 && cp<=0x200A) ||
           cp==0x202F || cp==0x205F || cp==0x3000 || std::iswspace(wint_t(cp));
}

bool visibleContent(const std::wstring& value){
    for(size_t i=0;i<value.size();){
        size_t step{};
        uint32_t cp=decode(value,i,step);
        if(cp==0x200C || cp==0x200D || (cp>=0xFE00 && cp<=0xFE0F) ||
           (cp>=0xE0020 && cp<=0xE007F) || (cp>=0xE0100 && cp<=0xE01EF)){
            i+=step;continue;
        }
        if(blank(cp)){i+=step;continue;}
        return true;
    }
    return false;
}

// Only the known codepoint-lookup service is removed. A sender's real link is
// left alone, including one that happens to discuss Unicode on another host.
bool linkBoundary(wchar_t c){
    return c<=0x20 || c==L'(' || c==L'[' || c==L'{' || c==L'<' || c==L'"' ||
           c==L'\'' || c==L'\u2018' || c==L'\u201C';
}

bool lookupHost(const std::wstring& candidate){
    std::wstring lower=candidate;
    for(auto& c:lower)c=wchar_t(std::towlower(c));
    size_t scheme=lower.find(L"://");
    size_t start=scheme==std::wstring::npos?0:scheme+3;
    size_t end=start;
    while(end<lower.size() && lower[end]!=L'/' && lower[end]!=L'?' && lower[end]!=L'#')++end;
    auto authority=lower.substr(start,end-start);
    auto at=authority.rfind(L'@');
    if(at!=std::wstring::npos)authority.erase(0,at+1);
    auto colon=authority.rfind(L':');
    if(colon!=std::wstring::npos)authority.erase(colon);
    if(!authority.empty() && authority.back()==L'.')authority.pop_back();
    if(authority!=L"unicodecharacter.com" && authority!=L"www.unicodecharacter.com")return false;
    auto path=lower.substr(end);
    return path.rfind(L"/characters",0)==0;
}

// Scan inside URL-shaped text too: a lookup link can be the value of an outer
// URL query, or sit directly after '=' or ':' with no whitespace boundary.
std::wstring removeLookupOccurrences(std::wstring out){
    for(;;){
        std::wstring lower=out;
        for(auto& c:lower)c=wchar_t(std::towlower(c));
        size_t hit=lower.find(L"www.unicodecharacter.com./characters");
        for(const wchar_t* pattern:{L"unicodecharacter.com./characters",
                                    L"www.unicodecharacter.com/characters",
                                    L"unicodecharacter.com/characters"}){
            auto found=lower.find(pattern);
            if(found!=std::wstring::npos && (hit==std::wstring::npos || found<hit))hit=found;
        }
        if(hit==std::wstring::npos)break;
        size_t end=hit;
        while(end<out.size()){
            wchar_t c=out[end];
            if(c<=0x20 || c==0x7F || c==L'<' || c==L'>' || c==L'"' || c==L'\u201D' || c==L'\u2019')break;
            ++end;
        }
        out.erase(hit,end-hit);
    }
    return out;
}

std::wstring removeLookupUrls(const std::wstring& input){
    std::wstring out;
    out.reserve(input.size());
    for(size_t i=0;i<input.size();){
        bool start=_wcsnicmp(input.c_str()+i,L"http://",7)==0 || _wcsnicmp(input.c_str()+i,L"https://",8)==0;
        bool bare=!start && (i==0 || linkBoundary(input[i-1])) &&
            (_wcsnicmp(input.c_str()+i,L"unicodecharacter.com/characters",31)==0 ||
             _wcsnicmp(input.c_str()+i,L"www.unicodecharacter.com/characters",35)==0 ||
             _wcsnicmp(input.c_str()+i,L"unicodecharacter.com./characters",32)==0 ||
             _wcsnicmp(input.c_str()+i,L"www.unicodecharacter.com./characters",36)==0);
        if(!start && !bare){
            out+=input[i++];
            continue;
        }
        size_t begin=i;
        size_t end=i;
        while(end<input.size()){
            wchar_t c=input[end];
            if(c<=0x20 || c==0x7F || c==L'<' || c==L'>' || c==L'"' || c==L'\u201D' || c==L'\u2019')break;
            ++end;
        }
        auto candidate=input.substr(begin,end-begin);
        if(lookupHost(candidate)){
            bool bracketed=begin>0 && end<input.size() && input[begin-1]==L'<' && input[end]==L'>';
            if(bracketed)out.pop_back();
            i=bracketed?end+1:end;
        }else{
            out.append(input,begin,end-begin);
            i=end;
        }
    }
    return removeLookupOccurrences(std::move(out));
}

bool legacyBidiRtl(uint32_t cp){
    return (cp>=0x0590 && cp<=0x05FF) || (cp>=0x0600 && cp<=0x08FF) ||
           (cp>=0xFB1D && cp<=0xFDFF) || (cp>=0xFE70 && cp<=0xFEFF);
}

bool strongRtl(uint32_t cp){
    // Ignore digits and punctuation; the first strong letter chooses the
    // paragraph base direction. Embedded runs are still laid out by Uniscribe's
    // bidi algorithm inside DirectWrite.
    if(cp<0x41 || (cp>=0x2000 && cp<=0x206F))return false;
    return legacyBidiRtl(cp);
}

bool extend(uint32_t cp){
    if((cp>=0x0300 && cp<=0x036F) || (cp>=0x0483 && cp<=0x0489) ||
       (cp>=0x1AB0 && cp<=0x1AFF) || (cp>=0x1DC0 && cp<=0x1DFF) ||
       (cp>=0x20D0 && cp<=0x20FF) || (cp>=0xFE20 && cp<=0xFE2F))return true;
    if((cp>=0xFE00 && cp<=0xFE0F) || (cp>=0xE0100 && cp<=0xE01EF))return true;
    if(cp>=0x1F3FB && cp<=0x1F3FF)return true;
    if(cp==0x20E3 || cp==0x200D)return true;
    if(cp>=0xE0020 && cp<=0xE007F)return true;
    if(cp<=0xFFFF){
        wchar_t c=wchar_t(cp);WORD type{};
        if(GetStringTypeW(CT_CTYPE3,&c,1,&type) &&
           (type & (C3_NONSPACING|C3_DIACRITIC|C3_VOWELMARK)))return true;
    }
    return false;
}

bool regional(uint32_t cp){return cp>=0x1F1E6 && cp<=0x1F1FF;}

std::vector<size_t> graphemeEnds(const std::wstring& s){
    std::vector<size_t> ends;
    for(size_t i=0;i<s.size();){
        size_t step{};
        uint32_t cp=decode(s,i,step);
        size_t end=i+step;
        if(regional(cp) && end<s.size()){
            size_t nextStep{};
            if(regional(decode(s,end,nextStep)))end+=nextStep;
        }
        for(;;){
            size_t nextStep{};
            if(end>=s.size())break;
            uint32_t next=decode(s,end,nextStep);
            if(!extend(next) || next==0x200D)break;
            end+=nextStep;
        }
        while(end<s.size()){
            size_t zwjStep{};
            if(decode(s,end,zwjStep)!=0x200D)break;
            end+=zwjStep;
            if(end>=s.size())break;
            size_t nextStep{};
            decode(s,end,nextStep);
            end+=nextStep;
            for(;;){
                size_t extStep{};
                if(end>=s.size())break;
                uint32_t next=decode(s,end,extStep);
                if(!extend(next) || next==0x200D)break;
                end+=extStep;
            }
        }
        ends.push_back(end);
        i=end;
    }
    return ends;
}

bool rtlText(const std::wstring& s){
    for(size_t i=0;i<s.size();){
        size_t step{};
        uint32_t cp=decode(s,i,step);
        if((cp>=L'A' && cp<=L'Z') || (cp>=L'a' && cp<=L'z'))return false;
        if(strongRtl(cp))return true;
        i+=step;
    }
    return false;
}

struct FormatKey {
    std::wstring family;
    int size;
    bool bold;
    bool centered;
    bool rtl;
    bool operator<(const FormatKey& other)const{
        return std::tie(family,size,bold,centered,rtl)<
               std::tie(other.family,other.size,other.bold,other.centered,other.rtl);
    }
};

class Engine {
public:
    std::recursive_mutex gate;
    ComPtr<IDWriteFactory> write;
    ComPtr<IDWriteFactory2> write2;
    ComPtr<IDWriteFontFallback> fallback;
    ComPtr<ID2D1Factory> d2d;
    ComPtr<ID2D1RenderTarget> target;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> wicBitmap;
    std::map<FormatKey,ComPtr<IDWriteTextFormat>> formats;

    bool initialize(){
        if(ready)return true;
        if(failed)return false;
        failed=true;
        CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
        if(FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),
                                      reinterpret_cast<IUnknown**>(write.GetAddressOf()))))return false;
        write.As(&write2);
        buildFallback();
        if(FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,__uuidof(ID2D1Factory),nullptr,
                                    reinterpret_cast<void**>(d2d.GetAddressOf()))))return false;
        if(!makeLayer(1400,320))return false;
        ready=true;
        failed=false;
        return true;
    }

    ComPtr<IDWriteTextFormat> format(const wchar_t* family,float size,bool bold,bool centered,bool rtl){
        if(!initialize())return {};
        FormatKey key{family?family:L"Segoe UI",int(std::lround(size*100)),bold,centered,rtl};
        auto found=formats.find(key);
        if(found!=formats.end())return found->second;
        ComPtr<IDWriteTextFormat> result;
        HRESULT hr=write->CreateTextFormat(key.family.c_str(),nullptr,
            bold?DWRITE_FONT_WEIGHT_BOLD:DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL,DWRITE_FONT_STRETCH_NORMAL,size,L"",&result);
        if(FAILED(hr) || !result)return {};
        result->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        result->SetTextAlignment(centered?DWRITE_TEXT_ALIGNMENT_CENTER:DWRITE_TEXT_ALIGNMENT_LEADING);
        result->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        result->SetReadingDirection(rtl?DWRITE_READING_DIRECTION_RIGHT_TO_LEFT:DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);
        formats[key]=result;
        return result;
    }

    ComPtr<IDWriteTextLayout> layout(const std::wstring& value,float size,bool bold,bool centered,
                                     const wchar_t* family,float maxWidth,float maxHeight){
        auto fmt=format(family,size,bold,centered,rtlText(value));
        if(!fmt)return {};
        ComPtr<IDWriteTextLayout> result;
        if(FAILED(write->CreateTextLayout(value.c_str(),UINT32(value.size()),fmt.Get(),
                                          maxWidth,maxHeight,&result)) || !result)return {};
        ComPtr<IDWriteTextLayout2> modern;
        if(SUCCEEDED(result.As(&modern)) && fallback)modern->SetFontFallback(fallback.Get());
        return result;
    }

    bool ensure(int width,int height){
        if(width<=layerWidth && height<=layerHeight)return target && wicBitmap;
        return makeLayer(std::max(width,layerWidth),std::max(height,layerHeight));
    }

    void close(){
        formats.clear();
        target.Reset();
        wicBitmap.Reset();
        wic.Reset();
        fallback.Reset();
        d2d.Reset();
        write2.Reset();
        write.Reset();
        ready=false;
        failed=false;
        layerWidth=0;
        layerHeight=0;
    }

private:
    bool ready{};
    bool failed{};
    int layerWidth{};
    int layerHeight{};

    void buildFallback(){
        if(!write2)return;
        ComPtr<IDWriteFontFallback> system;
        write2->GetSystemFontFallback(&system);
        ComPtr<IDWriteFontFallbackBuilder> builder;
        if(FAILED(write2->CreateFontFallbackBuilder(&builder)))return;
        auto add=[&](uint32_t first,uint32_t last,std::initializer_list<const wchar_t*> names){
            DWRITE_UNICODE_RANGE range{first,last};
            std::vector<const wchar_t*> families(names);
            builder->AddMapping(&range,1,families.data(),UINT32(families.size()));
        };
        // These are the fonts that ship with Windows and contain the visible
        // equivalents. The system fallback is appended last and is what finds
        // coverage in any other installed font.
        add(0x1D400,0x1D7FF,{L"Cambria Math",L"Segoe UI Symbol"});
        add(0x2200,0x22FF,{L"Cambria Math",L"Segoe UI Symbol"});
        add(0x1D00,0x1D7F,{L"Segoe UI",L"Charis SIL",L"Arial Unicode MS"});
        add(0x2460,0x24FF,{L"Segoe UI Symbol",L"Segoe UI"});
        add(0xFF00,0xFFEF,{L"Segoe UI",L"Microsoft YaHei UI",L"Malgun Gothic"});
        add(0x2600,0x27BF,{L"Segoe UI Emoji",L"Segoe UI Symbol"});
        add(0x1F000,0x1FAFF,{L"Segoe UI Emoji",L"Segoe UI Symbol"});
        add(0x1F1E6,0x1F1FF,{L"Segoe UI Emoji",L"Segoe UI Symbol"});
        add(0xFE00,0xFE0F,{L"Segoe UI Emoji",L"Segoe UI Symbol"});
        add(0xE0100,0xE01EF,{L"Segoe UI Emoji"});
        add(0x0590,0x05FF,{L"Segoe UI",L"Arial"});
        add(0x0600,0x08FF,{L"Segoe UI",L"Arial",L"Tahoma"});
        if(system)builder->AddMappings(system.Get());
        ComPtr<IDWriteFontFallback> made;
        if(SUCCEEDED(builder->CreateFontFallback(&made)) && made)fallback=made;
        else fallback=system;
    }

    bool makeLayer(int width,int height){
        if(width<=0 || height<=0)return false;
        layerWidth=0;
        layerHeight=0;
        target.Reset();
        wicBitmap.Reset();
        if(!wic && FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&wic))))return false;
        if(FAILED(wic->CreateBitmap(UINT(width),UINT(height),GUID_WICPixelFormat32bppPBGRA,
                                    WICBitmapCacheOnLoad,&wicBitmap)))return false;
        auto properties=D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED));
        if(FAILED(d2d->CreateWicBitmapRenderTarget(wicBitmap.Get(),&properties,&target)))return false;
        layerWidth=width;layerHeight=height;
        return true;
    }
};

Engine engine;

void fallbackDraw(Gdiplus::Graphics& g,const std::wstring& value,float x,float y,float width,
                  float height,float size,unsigned color,bool bold,bool centered,const wchar_t* family){
    Gdiplus::Font font(family?family:L"Segoe UI",size,bold?Gdiplus::FontStyleBold:Gdiplus::FontStyleRegular,
                       Gdiplus::UnitPixel);
    Gdiplus::SolidBrush brush{Gdiplus::Color(color)};
    Gdiplus::StringFormat format(Gdiplus::StringFormat::GenericTypographic());
    format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    format.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    if(centered)format.SetAlignment(Gdiplus::StringAlignmentCenter);
    g.DrawString(value.c_str(),int(value.size()),&font,Gdiplus::RectF(x,y,width,height),&format,&brush);
}

struct Probe final:IDWriteTextRenderer {
    FontReport report;
    ULONG references{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out)override{
        if(!out)return E_POINTER;
        *out=nullptr;
        if(id!=IID_IUnknown && id!=__uuidof(IDWriteTextRenderer) && id!=__uuidof(IDWritePixelSnapping))return E_NOINTERFACE;
        *out=this;AddRef();return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef()override{return ++references;}
    ULONG STDMETHODCALLTYPE Release()override{auto n=--references;if(!n)delete this;return n;}
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*,BOOL* disabled)override{
        if(!disabled)return E_POINTER;*disabled=TRUE;return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*,DWRITE_MATRIX* matrix)override{
        if(!matrix)return E_POINTER;
        *matrix=DWRITE_MATRIX{1,0,0,1,0,0};return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*,FLOAT* dpi)override{
        if(!dpi)return E_POINTER;*dpi=1.f;return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*,FLOAT,FLOAT,DWRITE_MEASURING_MODE,
        DWRITE_GLYPH_RUN const* run,DWRITE_GLYPH_RUN_DESCRIPTION const*,IUnknown*)override{
        if(!run)return S_OK;
        ++report.glyphRuns;
        if(run->glyphIndices){
            for(UINT32 i=0;i<run->glyphCount;++i)
                if(run->glyphIndices[i]==0)++report.missingGlyphs;
        }
        if(report.firstFamily.empty() && run->fontFace){
            ComPtr<IDWriteFontFace3> face;
            if(SUCCEEDED(run->fontFace->QueryInterface(IID_PPV_ARGS(&face))) && face){
                ComPtr<IDWriteLocalizedStrings> names;
                if(SUCCEEDED(face->GetFamilyNames(&names)) && names && names->GetCount()){
                    UINT32 length{};
                    if(SUCCEEDED(names->GetStringLength(0,&length))){
                        std::wstring name(length+1,L'\0');
                        if(SUCCEEDED(names->GetString(0,name.data(),length+1)))
                            report.firstFamily.assign(name.data(),length);
                    }
                }
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*,FLOAT,FLOAT,DWRITE_UNDERLINE const*,IUnknown*)override{return S_OK;}
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*,FLOAT,FLOAT,DWRITE_STRIKETHROUGH const*,IUnknown*)override{return S_OK;}
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*,FLOAT,FLOAT,IDWriteInlineObject*,BOOL,BOOL,IUnknown*)override{return S_OK;}
};

std::vector<DWRITE_CLUSTER_METRICS> clusters(const ComPtr<IDWriteTextLayout>& layout){
    UINT32 count{};
    if(!layout)return {};
    // GetClusterMetrics returns E_NOT_SUFFICIENT_BUFFER on the sizing call; the
    // count is still authoritative. Do not discard it as a failure.
    layout->GetClusterMetrics(nullptr,0,&count);
    if(!count)return {};
    std::vector<DWRITE_CLUSTER_METRICS> result(count);
    UINT32 actual{};
    if(FAILED(layout->GetClusterMetrics(result.data(),count,&actual)))return {};
    result.resize(actual);
    return result;
}
}

std::wstring sanitize(const std::wstring& input){
    std::wstring clean;
    clean.reserve(input.size());
    for(size_t i=0;i<input.size();){
        size_t step{};
        uint32_t cp=decode(input,i,step);
        if(cp>=0xD800 && cp<=0xDFFF){append(clean,Replacement);i+=step;continue;}
        if(bidiControl(cp)){i+=step;continue;}
        if(invisibleControl(cp)){
            // These are word/line separators, not ornamental marks. Removing
            // one blindly would glue the words on either side together.
            if(cp==0x200B || cp==0x2060 || cp==0x2028 || cp==0x2029){
                if(!clean.empty() && clean.back()!=L' ')clean+=L' ';
            }
            i+=step;continue;
        }
        if(cp<0x20 || (cp>=0x7F && cp<=0x9F)){
            if(clean.empty() || clean.back()!=L' ')clean+=L' ';
            i+=step;continue;
        }
        append(clean,cp);
        i+=step;
    }
    clean=removeLookupUrls(clean);
    while(!clean.empty() && clean.front()==L' ')clean.erase(clean.begin());
    while(!clean.empty() && clean.back()==L' ')clean.pop_back();
    if(!visibleContent(clean))return {};
    return clean;
}

float measure(const std::wstring& value,float size,bool bold,const wchar_t* family){
    auto safe=sanitize(value);
    if(safe.empty() || size<=0)return 0;
    std::lock_guard lock(engine.gate);
    auto layout=engine.layout(safe,size,bold,false,family,100000.f,10000.f);
    if(!layout)return 0;
    DWRITE_TEXT_METRICS metrics{};
    if(FAILED(layout->GetMetrics(&metrics)))return 0;
    return std::max(metrics.width,metrics.widthIncludingTrailingWhitespace);
}

std::wstring truncate(const std::wstring& value,float maxWidth,float size,bool bold,const wchar_t* family){
    auto safe=sanitize(value);
    if(safe.empty() || maxWidth<=0 || size<=0)return {};
    std::lock_guard lock(engine.gate);
    auto layout=engine.layout(safe,size,bold,false,family,100000.f,10000.f);
    if(!layout)return safe;
    DWRITE_TEXT_METRICS metrics{};
    if(FAILED(layout->GetMetrics(&metrics)) || metrics.width<=maxWidth)return safe;

    auto dots=engine.layout(std::wstring(1,Ellipsis),size,bold,false,family,100000.f,10000.f);
    DWRITE_TEXT_METRICS dotMetrics{};
    if(!dots || FAILED(dots->GetMetrics(&dotMetrics)))return safe;
    float available=maxWidth-dotMetrics.width;
    if(available<=0)return dotMetrics.width<=maxWidth?std::wstring(1,Ellipsis):std::wstring{};

    auto metricsByCluster=clusters(layout);
    if(metricsByCluster.empty())return safe;
    // DWRITE_CLUSTER_METRICS is documented in logical order and carries no
    // offset field, so pair cumulative widths with logical grapheme ends.
    std::vector<size_t> ends;
    std::vector<float> widths;
    size_t end=0;float width=0;
    for(auto& cluster:metricsByCluster){
        end+=cluster.length;width+=cluster.width;
        ends.push_back(end);widths.push_back(width);
    }
    auto boundaries=graphemeEnds(safe);
    size_t best{};
    for(size_t boundary:boundaries){
        auto at=std::upper_bound(ends.begin(),ends.end(),boundary);
        if(at==ends.begin())continue;
        auto index=size_t(at-ends.begin())-1;
        if(ends[index]>boundary)continue;
        if(widths[index]<=available)best=boundary;
    }
    if(!best)return available>=dotMetrics.width?std::wstring(1,Ellipsis):std::wstring{};
    while(best>0 && safe[best-1]==L' ')--best;
    if(!best)return std::wstring(1,Ellipsis);
    return safe.substr(0,best)+Ellipsis;
}

FontReport fontReport(const std::wstring& value,float size,bool bold,const wchar_t* family){
    FontReport report;
    auto safe=sanitize(value);
    if(safe.empty() || size<=0)return report;
    std::lock_guard lock(engine.gate);
    auto layout=engine.layout(safe,size,bold,false,family,100000.f,10000.f);
    if(!layout)return report;
    ComPtr<Probe> probe;
    probe.Attach(new Probe);
    if(SUCCEEDED(layout->Draw(nullptr,probe.Get(),0,0)))report=probe->report;
    return report;
}

void draw(Gdiplus::Graphics& g,const std::wstring& value,float x,float y,float width,float height,
          float size,unsigned color,bool bold,bool centered,const wchar_t* family){
    auto safe=sanitize(value);
    if(safe.empty() || width<=0 || height<=0 || size<=0)return;
    auto display=truncate(safe,width,size,bold,family);
    if(display.empty())return;

    Gdiplus::Matrix matrix;
    g.GetTransform(&matrix);
    Gdiplus::PointF points[3]={{0,0},{1,0},{0,1}};
    matrix.TransformPoints(points,3);
    Gdiplus::PointF origin=points[0],p1=points[1];
    float sx=std::sqrt((p1.X-origin.X)*(p1.X-origin.X)+(p1.Y-origin.Y)*(p1.Y-origin.Y));
    float scale=std::max(1.f,sx);
    // Keep the DirectWrite path even for unusually large surfaces. Rendering at
    // a capped resolution still uses the fallback chain; GDI+ would lose it.
    scale=std::min(scale,std::min(4096.f/width,2048.f/height));
    if(scale<=0){
        fallbackDraw(g,display,x,y,width,height,size,color,bold,centered,family);
        return;
    }
    int pixelWidth=int(std::ceil(width*scale));
    int pixelHeight=int(std::ceil(height*scale));
    if(pixelWidth<=0 || pixelHeight<=0){
        fallbackDraw(g,display,x,y,width,height,size,color,bold,centered,family);
        return;
    }

    {
        std::lock_guard lock(engine.gate);
        if(!engine.initialize()){
            fallbackDraw(g,display,x,y,width,height,size,color,bold,centered,family);
            return;
        }
        if(!engine.ensure(pixelWidth,pixelHeight) || !engine.target || !engine.wicBitmap){
            fallbackDraw(g,display,x,y,width,height,size,color,bold,centered,family);
            return;
        }
        auto layout=engine.layout(display,size*scale,bold,centered,family,float(pixelWidth),float(pixelHeight));
        if(!layout){
            fallbackDraw(g,display,x,y,width,height,size,color,bold,centered,family);
            return;
        }
        ComPtr<ID2D1SolidColorBrush> brush;
        D2D1_COLOR_F d2dColor=D2D1::ColorF(
            ((color>>16)&0xFF)/255.f,((color>>8)&0xFF)/255.f,(color&0xFF)/255.f,((color>>24)&0xFF)/255.f);
        engine.target->BeginDraw();
        HRESULT brushResult=engine.target->CreateSolidColorBrush(d2dColor,&brush);
        if(FAILED(brushResult)){
            engine.target->EndDraw();
            fallbackDraw(g,display,x,y,width,height,size,color,bold,centered,family);
            return;
        }
        engine.target->SetTransform(D2D1::Matrix3x2F::Identity());
        engine.target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        // Only this rectangle is copied to the card. Clearing the entire
        // shared scratch bitmap for every tab icon stalls the first frame.
        engine.target->PushAxisAlignedClip(D2D1::RectF(0,0,float(pixelWidth),float(pixelHeight)),
                                           D2D1_ANTIALIAS_MODE_ALIASED);
        engine.target->Clear(D2D1::ColorF(0,0,0,0));
        engine.target->DrawTextLayout(D2D1::Point2F(0,0),layout.Get(),brush.Get(),
                                      D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        engine.target->PopAxisAlignedClip();
        HRESULT endResult=engine.target->EndDraw();
        if(FAILED(endResult)){
            fallbackDraw(g,display,x,y,width,height,size,color,bold,centered,family);
            return;
        }
        ComPtr<IWICBitmapLock> pixelLock;
        if(FAILED(engine.wicBitmap->Lock(nullptr,WICBitmapLockRead,&pixelLock))){
            fallbackDraw(g,display,x,y,width,height,size,color,bold,centered,family);
            return;
        }
        UINT stride{},bytes{};BYTE* data{};
        if(FAILED(pixelLock->GetStride(&stride)) || FAILED(pixelLock->GetDataPointer(&bytes,&data)) || !data){
            fallbackDraw(g,display,x,y,width,height,size,color,bold,centered,family);
            return;
        }
        Gdiplus::Bitmap layer(pixelWidth,pixelHeight,int(stride),
                              PixelFormat32bppPARGB,data);
        if(layer.GetLastStatus()!=Gdiplus::Ok){
            fallbackDraw(g,display,x,y,width,height,size,color,bold,centered,family);
            return;
        }
        g.DrawImage(&layer,Gdiplus::RectF(x,y,width,height),0.f,0.f,
                    Gdiplus::REAL(pixelWidth),Gdiplus::REAL(pixelHeight),Gdiplus::UnitPixel);
    }
}

void shutdown(){
    std::lock_guard lock(engine.gate);
    engine.close();
}
}
