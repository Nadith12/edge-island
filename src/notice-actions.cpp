#include "notice-actions.h"
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <filesystem>
#include <vector>
#include <cwctype>

namespace notices {
namespace {
bool space(wchar_t c){
    return c==L' ' || c==L'\t' || c==L'\r' || c==L'\n' || c==L'\u00A0' || c==L'\u2002' || c==L'\u2003' ||
           c==L'\u2007' || c==L'\u2009' || c==L'\u202F' || c==L'\u3000';
}
bool alpha(wchar_t c){return (c>=L'a' && c<=L'z') || (c>=L'A' && c<=L'Z');}
bool eastPunctuation(wchar_t c){
    return c==L'\u3002' || c==L'\uFF0C' || c==L'\uFF1B' || c==L'\uFF1A' || c==L'\uFF01' ||
           c==L'\uFF1F' || c==L'\u3001' || c==L'\u2026' || c==L'\uFF0E';
}
bool punctuation(wchar_t c){
    return c==L'.' || c==L',' || c==L';' || c==L':' || c==L'!' || c==L'?' || eastPunctuation(c);
}
bool boundaryBefore(const std::wstring& s,size_t i){
    if(i==0)return true;
    wchar_t c=s[i-1];
    return space(c) || c==L'(' || c==L'[' || c==L'{' || c==L'<' || c==L'"' || c==L'\'' || c==L'`' ||
           c==L'\u201C' || c==L'\u2018' || c==L'\u300C' || c==L'\u300E' ||
           c==L'\uFF08' || c==L'\u3010' || c==L'\u300A' || c==L'\u3008' ||
           c==L':' || c==L',' || c==L';' || c==L'\uFF1A' || c==L'\uFF0C' || c==L'\uFF1B' ||
           c==L'\u3001' || c==L'\u3002' || c==L'\u2014' || c==L'\u2013';
}
bool urlStop(wchar_t c){
    return space(c) || c==L'<' || c==L'>' || c==L'"' || c==L'\0' ||
           c==L'\u201D' || c==L'\u2019' || c==L'\u300D' || c==L'\u300F' ||
           c==L'\uFF09' || c==L'\u3011' || c==L'\u300B' || c==L'\u3009' || c==L'\u3015' || c==L'\u3017' ||
           eastPunctuation(c);
}
bool pathStop(wchar_t c){
    return c==L'\r' || c==L'\n' || c==L'"' || c==L'<' || c==L'>' || c==L'|' || c==L'?' || c==L'*' ||
           c==L'\u201D' || c==L'\u2019' || c==L'\u300D' || c==L'\u300F' ||
           c==L'\uFF09' || c==L'\u3011' || c==L'\u300B' || c==L'\u3009' || c==L'\u3015' || c==L'\u3017' ||
           eastPunctuation(c);
}
std::wstring trimmed(std::wstring s){
    while(!s.empty() && space(s.front()))s.erase(s.begin());
    while(!s.empty() && space(s.back()))s.pop_back();
    return s;
}
bool unmatchedClose(const std::wstring& value,wchar_t close,wchar_t& open){
    switch(close){
    case L')':open=L'(';break;case L']':open=L'[';break;case L'}':open=L'{';break;
    case L'\uFF09':open=L'\uFF08';break;case L'\u3011':open=L'\u3010';break;
    case L'\u300B':open=L'\u300A';break;case L'\u3009':open=L'\u3008';break;
    case L'\u3015':open=L'\u3014';break;case L'\u3017':open=L'\u3016';break;
    case L'\u300D':open=L'\u300C';break;case L'\u300F':open=L'\u300E';break;
    default:return false;
    }
    return std::count(value.begin(),value.end(),open)<std::count(value.begin(),value.end(),close);
}
std::wstring trimEnds(std::wstring value,bool path){
    value=trimmed(std::move(value));
    auto trimTrailing=[&]{
        while(!value.empty()){
            wchar_t c=value.back();
            if(punctuation(c) || (!path && (c==L'\'' || c==L'"' || c==L'`'))){value.pop_back();continue;}
            wchar_t open{};if(unmatchedClose(value,c,open)){value.pop_back();continue;}
            break;
        }
    };
    trimTrailing();
    if(path){
        auto strip=[&](wchar_t a,wchar_t b){if(value.size()>=2 && value.front()==a && value.back()==b)value=value.substr(1,value.size()-2);};
        strip(L'"',L'"');strip(L'\'',L'\'');strip(L'`',L'`');strip(L'\u201C',L'\u201D');strip(L'\u2018',L'\u2019');
        strip(L'\u300C',L'\u300D');strip(L'\u300E',L'\u300F');strip(L'\uFF08',L'\uFF09');
        strip(L'(',L')');strip(L'[',L']');strip(L'{',L'}');
        trimTrailing();
    }
    return value;
}
std::wstring trimLink(std::wstring u){return trimEnds(std::move(u),false);}
std::wstring trimPath(std::wstring p){return trimEnds(std::move(p),true);}

// Remove whitespace, then paired outer quotes. Every public resolver starts here.
std::wstring unquote(std::wstring value){
    value=trimmed(std::move(value));
    for(int i=0;i<4;++i){
        if(value.size()<2)break;
        wchar_t front=value.front(),back=value.back();
        bool pair=(front==L'"' && back==L'"') || (front==L'\'' && back==L'\'') ||
                  (front==L'`' && back==L'`') || (front==L'\u201C' && back==L'\u201D') ||
                  (front==L'\u2018' && back==L'\u2019') || (front==L'\u300C' && back==L'\u300D') ||
                  (front==L'\u300E' && back==L'\u300F') || (front==L'\uFF08' && back==L'\uFF09');
        if(!pair)break;
        value=trimmed(value.substr(1,value.size()-2));
    }
    return value;
}
bool pathSeparator(wchar_t c){return c==L'\\' || c==L'/';}
bool remoteDrive(const std::wstring& value){
    if(value.size()<2 || !alpha(value[0]) || value[1]!=L':')return false;
    wchar_t root[4]={value[0],L':',L'\\',0};
    return GetDriveTypeW(root)==DRIVE_REMOTE;
}

// The only path gate. It rejects drive-only/root paths, UNC and namespace
// prefixes, relative paths and anything that does not exist. It also normalizes
// a trailing separator and returns the canonical lexical spelling.
bool safePath(std::wstring value,std::wstring& result,bool& directory){
    value=unquote(std::move(value));
    if(value.empty() || value==L"." || value==L"..")return false;
    if(pathSeparator(value.front()))return false;
    if(value.size()==2 && alpha(value[0]) && value[1]==L':')return false;
    if(value.size()<3 || !alpha(value[0]) || value[1]!=L':' || !pathSeparator(value[2]))return false;
    if(remoteDrive(value))return false;
    bool trailingSeparator=pathSeparator(value.back());
    while(value.size()>3 && pathSeparator(value.back()))value.pop_back();
    // Windows can silently strip a trailing space or dot from each component.
    // Reject those spellings before lexically_normal() can hide the difference.
    for(size_t start=3;start<value.size();){
        size_t end=value.find_first_of(L"\\/",start);
        if(end==std::wstring::npos)end=value.size();
        if(end>start && (value[end-1]==L' ' || value[end-1]==L'.'))return false;
        if(end==value.size())break;
        start=end+1;
    }
    try {
        value=std::filesystem::path(value).lexically_normal().wstring();
    }catch(...){
        return false;
    }
    if(value.empty() || value==L"." || value==L"..")return false;
    if(value.size()==3 && alpha(value[0]) && value[1]==L':' && pathSeparator(value[2]))return false;
    if(value.find(L':',2)!=std::wstring::npos)return false;
    DWORD attributes=GetFileAttributesW(value.c_str());
    if(attributes==INVALID_FILE_ATTRIBUTES || (attributes&FILE_ATTRIBUTE_DEVICE))return false;
    if(trailingSeparator && !(attributes&FILE_ATTRIBUTE_DIRECTORY))return false;
    result=value;
    directory=(attributes&FILE_ATTRIBUTE_DIRECTORY)!=0;
    return true;
}

// A codepoint lookup is not a sender-authored link. Reject the known lookup
// service even when a toast text element contains it verbatim.
bool lookupLink(const std::wstring& value){
    std::wstring lower=value;
    for(auto& c:lower)c=wchar_t(std::towlower(c));
    size_t start=lower.find(L"://");
    if(start==std::wstring::npos)return false;
    start+=3;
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

// Only absolute http:// and https:// URLs with a non-empty host are accepted.
// www. links are normalized to https:// before this gate.
bool safeUrl(std::wstring value){
    value=unquote(std::move(value));
    if(value.empty() || lookupLink(value))return false;
    size_t scheme=0;
    if(_wcsnicmp(value.c_str(),L"https://",8)==0)scheme=8;
    else if(_wcsnicmp(value.c_str(),L"http://",7)==0)scheme=7;
    else return false;
    for(wchar_t c:value)if(c<0x20 || c==0x7F || space(c) || c==L'\\' || c==L'"' || c==L'<' || c==L'>' || c==L'|')return false;
    size_t authorityStart=scheme;
    size_t authorityEnd=value.find_first_of(L"/?#",authorityStart);
    std::wstring authority=value.substr(authorityStart,authorityEnd==std::wstring::npos?std::wstring::npos:authorityEnd-authorityStart);
    if(authority.empty())return false;
    auto at=authority.rfind(L'@');
    if(at!=std::wstring::npos){
        authority.erase(0,at+1);
        if(authority.empty())return false;
    }
    std::wstring host=authority;
    bool ipv6=false;
    auto validatePort=[&](const std::wstring& port){
        if(port.empty() || port.size()>5)return false;
        unsigned number=0;
        for(wchar_t c:port){
            if(c<L'0' || c>L'9')return false;
            number=number*10+unsigned(c-L'0');
        }
        return number<=65535;
    };
    if(host.front()==L'['){
        auto close=host.find(L']');
        if(close==std::wstring::npos)return false;
        auto rest=host.substr(close+1);
        if(!rest.empty() && (rest.front()!=L':' || !validatePort(rest.substr(1))))return false;
        host=host.substr(1,close-1);
        ipv6=true;
    }else{
        auto colon=host.rfind(L':');
        if(colon!=std::wstring::npos){
            if(!validatePort(host.substr(colon+1)))return false;
            host=host.substr(0,colon);
        }
    }
    if(host.empty())return false;
    if(!ipv6 && _wcsicmp(host.c_str(),L"www")==0)return false;
    for(wchar_t c:host){
        if(space(c) || c==L'\\' || c==L'/' || c==L'<' || c==L'>' || c==L'"' || c==L'|' || c==L'?')return false;
        if(!ipv6 && c==L':')return false;
    }
    if(!ipv6 && (host.front()==L'.' || host.back()==L'.' || host.front()==L'-' || host.back()==L'-'))return false;
    if(host.find(L"..")!=std::wstring::npos)return false;
    if(std::all_of(host.begin(),host.end(),[](wchar_t c){return c==L'.' || c==L'-';}))return false;
    return true;
}

std::wstring pathFromFileUrl(const std::wstring& url){
    PWSTR value{};
    if(SUCCEEDED(PathCreateFromUrlAlloc(url.c_str(),&value,0))){
        std::wstring result(value);
        CoTaskMemFree(value);
        return result;
    }
    return {};
}
std::wstring stripClosingQuote(std::wstring value,wchar_t opener){
    if((opener==L'\'' || opener==L'"' || opener==L'`') && value.size()>1 && value.back()==opener)value.pop_back();
    return value;
}
std::wstring findPath(const std::wstring& text){
    std::wstring whole=trimPath(text);
    if(_wcsnicmp(whole.c_str(),L"file://",7)==0){
        auto p=pathFromFileUrl(whole);
        std::wstring checked;bool dir{};
        if(safePath(p,checked,dir))return checked;
    }
    {
        std::wstring checked;bool dir{};
        if(safePath(whole,checked,dir))return checked;
    }

    for(size_t i=0;i+7<=text.size();++i){
        if(!boundaryBefore(text,i) || _wcsnicmp(text.c_str()+i,L"file://",7)!=0)continue;
        size_t j=i;
        while(j<text.size() && !urlStop(text[j]))++j;
        std::wstring url=text.substr(i,j-i);
        for(int attempt=0;attempt<2 && !url.empty();++attempt){
            auto p=pathFromFileUrl(url);
            std::wstring checked;bool dir{};
            if(safePath(p,checked,dir))return checked;
            auto shorter=trimEnds(url,false);
            if(shorter==url)break;
            url=shorter;
        }
    }

    for(size_t i=0;i+2<text.size();++i){
        bool drive=alpha(text[i]) && text[i+1]==L':' && (text[i+2]==L'\\' || text[i+2]==L'/');
        // Never probe UNC shares: a dead server can block the notification listener
        // for seconds per candidate. Those notifications fall back to their app.
        if(!drive)continue;
        if(!boundaryBefore(text,i))continue;
        if(i>0 && (text[i-1]==L'/' || text[i-1]==L'\\' || text[i-1]==L':'))continue;
        if(remoteDrive(text.substr(i,2)))continue;
        size_t j=i;
        while(j<text.size() && !pathStop(text[j]))++j;
        wchar_t opener=i>0?text[i-1]:0;
        // A delimiter immediately after the candidate means this is not a path;
        // never salvage its valid prefix as a different target.
        if(j<text.size() && (text[j]==L'?' || text[j]==L'*' || text[j]==L'<' ||
                             text[j]==L'>' || text[j]==L'|'))continue;
        if(j<text.size() && text[j]==L'"' && opener!=L'"' && opener!=L'\'' && opener!=L'`')continue;
        std::wstring candidate=text.substr(i,j-i);
        size_t end=candidate.size();
        for(int attempt=0;attempt<32;++attempt){
            auto remainder=trimmed(candidate.substr(end));
            // Never shorten a missing path inside a directory name containing
            // spaces to an unrelated, existing sibling (e.g. "Work files\x").
            if(remainder.find_first_of(L"\\/")!=std::wstring::npos)break;
            auto raw=trimPath(candidate.substr(0,end));
            auto p=trimPath(stripClosingQuote(raw,opener));
            std::wstring checked;bool dir{};
            if(safePath(p,checked,dir) && (remainder.empty() || !dir))return checked;
            if(!end)break;
            size_t cut=candidate.rfind(L' ',end-1);
            if(cut==std::wstring::npos || cut==0)break;
            end=cut;
        }
    }
    return {};
}
std::wstring findLink(const std::wstring& text){
    for(size_t i=0;i<text.size();++i){
        bool http=_wcsnicmp(text.c_str()+i,L"http://",7)==0 || _wcsnicmp(text.c_str()+i,L"https://",8)==0;
        bool www=_wcsnicmp(text.c_str()+i,L"www.",4)==0;
        if((!http && !www) || !boundaryBefore(text,i))continue;
        size_t j=i;
        while(j<text.size() && !urlStop(text[j]))++j;
        std::wstring link=trimLink(text.substr(i,j-i));
        if(www)link=L"https://"+link;
        if(safeUrl(link))return link;
    }
    return {};
}
bool dangerousExtension(const std::wstring& extension){
    static const wchar_t* blocked[]={
        L".exe",L".com",L".bat",L".cmd",L".ps1",L".vbs",L".vbe",L".js",L".jse",L".wsf",L".wsh",
        L".msi",L".msp",L".scr",L".lnk",L".url",L".reg",L".hta",L".cpl",L".jar",L".py",L".pyw",
        L".application",L".appref-ms",L".gadget",L".pif",L".scf",L".settingcontent-ms",L".search-ms",L".library-ms",
        L".msix",L".msixbundle",L".appx",L".appxbundle",L".appinstaller",L".msc",L".diagcab",L".sct",L".shs"
    };
    for(auto blockedExtension:blocked)if(_wcsicmp(extension.c_str(),blockedExtension)==0)return true;
    return false;
}
bool openHandler(const std::wstring& association){
    if(association.empty())return false;
    wchar_t handler[MAX_PATH]{};
    DWORD length=ARRAYSIZE(handler);
    HRESULT result=AssocQueryStringW(ASSOCF_NONE,ASSOCSTR_EXECUTABLE,association.c_str(),L"open",handler,&length);
    if(FAILED(result) || !handler[0])return false;
    auto executable=std::filesystem::path(handler).filename().wstring();
    if(_wcsicmp(executable.c_str(),L"OpenWith.exe")==0)return false;
    DWORD attributes=GetFileAttributesW(handler);
    return attributes!=INVALID_FILE_ATTRIBUTES && !(attributes&FILE_ATTRIBUTE_DIRECTORY);
}
bool urlHandler(const std::wstring& url){
    if(_wcsnicmp(url.c_str(),L"https://",8)==0)return openHandler(L"https");
    if(_wcsnicmp(url.c_str(),L"http://",7)==0)return openHandler(L"http");
    return false;
}
Info makePath(const std::wstring& value){
    std::wstring path;bool directory{};
    if(!safePath(value,path,directory))return {};
    if(directory)return Info{Kind::Folder,path,L"",true};
    auto extension=std::filesystem::path(path).extension().wstring();
    if(dangerousExtension(extension))return {};
    return Info{Kind::File,path,L"",true};
}
bool executablePath(std::wstring value,std::wstring& result){
    value=unquote(std::move(value));
    bool directory{};
    if(!safePath(value,result,directory) || directory)return false;
    auto extension=std::filesystem::path(result).extension().wstring();
    if(_wcsicmp(extension.c_str(),L".exe")!=0)return false;
    DWORD type{};
    return GetBinaryTypeW(result.c_str(),&type)!=FALSE;
}
bool plausibleAumid(const std::wstring& value){
    if(value.empty() || value.size()>512)return false;
    bool alphanumeric=false;
    for(wchar_t c:value){
        if(c<0x20 || c==0x7F || space(c) || c==L'\\' || c==L'/' || c==L':' || c==L'"' ||
           c==L'<' || c==L'>' || c==L'|' || c==L'?' || c==L'*')return false;
        if(std::iswalnum(c))alphanumeric=true;
    }
    return alphanumeric;
}
bool registeredAumid(const std::wstring& value){
    if(!plausibleAumid(value))return false;
    HRESULT initialized=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    bool uninitialize=SUCCEEDED(initialized);
    Microsoft::WRL::ComPtr<IShellItem> item;
    HRESULT result=SHCreateItemInKnownFolder(FOLDERID_AppsFolder,0,value.c_str(),IID_PPV_ARGS(item.GetAddressOf()));
    if(uninitialize)CoUninitialize();
    return SUCCEEDED(result) && item;
}
bool appTarget(std::wstring value,std::wstring& result){
    value=unquote(std::move(value));
    if(executablePath(value,result))return true;
    if(registeredAumid(value)){result=value;return true;}
    return false;
}

// This is the single target gate used by resolve() and execute().
Info validated(Info info){
    info.target=unquote(std::move(info.target));
    if(info.kind==Kind::None || info.target.empty()){
        info.kind=Kind::None;info.target.clear();return info;
    }
    if(info.kind==Kind::Link){
        if(!safeUrl(info.target)){info.kind=Kind::None;info.target.clear();}
        else info.target=unquote(info.target);
        return info;
    }
    if(info.kind==Kind::App){
        std::wstring target;
        if(!appTarget(info.target,target)){info.kind=Kind::None;info.target.clear();}
        else info.target=std::move(target);
        return info;
    }
    if(info.kind==Kind::Window){
        if(info.target.size()>256 || std::any_of(info.target.begin(),info.target.end(),[](wchar_t c){return c<0x20 || c==0x7F;})){
            info.kind=Kind::None;info.target.clear();
        }
        return info;
    }
    std::wstring path;bool directory{};
    if(!safePath(info.target,path,directory)){
        info.kind=Kind::None;info.target.clear();return info;
    }
    if(directory){
        info.kind=Kind::Folder;
    }else{
        auto extension=std::filesystem::path(path).extension().wstring();
        if(dangerousExtension(extension) || !openHandler(extension)){info.kind=Kind::None;info.target.clear();return info;}
        info.kind=Kind::File;
    }
    info.target=std::move(path);
    return info;
}
bool activateWindow(const std::wstring& appName,std::wstring* error){
    struct Search { const std::wstring& name; HWND found{}; } search{appName};
    EnumWindows([](HWND window,LPARAM data)->BOOL{
        auto& search=*reinterpret_cast<Search*>(data);
        if(!IsWindowVisible(window) || GetWindowTextLengthW(window)==0)return TRUE;
        wchar_t title[512]{};
        if(!GetWindowTextW(window,title,ARRAYSIZE(title)))return TRUE;
        if(CompareStringOrdinal(title,-1,search.name.c_str(),-1,TRUE)==CSTR_EQUAL){
            search.found=window;return FALSE;
        }
        return TRUE;
    },reinterpret_cast<LPARAM>(&search));
    if(!search.found){if(error)error->clear();return false;}
    if(IsIconic(search.found))ShowWindowAsync(search.found,SW_RESTORE);
    SetForegroundWindow(search.found);
    return true;
}
bool startExecutable(const std::wstring& executable){
    std::wstring command=L"\""+executable+L"\"";
    std::vector<wchar_t> line(command.begin(),command.end());
    line.push_back(L'\0');
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if(!CreateProcessW(executable.c_str(),line.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&startup,&process))return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}
bool activateApp(const std::wstring& aumid,const std::wstring& appName,std::wstring* error){
    std::wstring executable;
    if(executablePath(aumid,executable)){
        // CreateProcess does not raise the elevation/UAC or Open With UI that
        // ShellExecute can. An elevation-required executable simply fails here.
        if(startExecutable(executable))return true;
        if(error)*error=appName.empty()?L"Could not open the source app":L"Could not open "+appName;
        return false;
    }
    if(!registeredAumid(aumid)){
        if(error)*error=L"Nothing to open in this notification";
        return false;
    }
    HRESULT hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    bool uninitialize=SUCCEEDED(hr);
    bool opened=false;
    Microsoft::WRL::ComPtr<IApplicationActivationManager> manager;
    hr=CoCreateInstance(CLSID_ApplicationActivationManager,nullptr,CLSCTX_LOCAL_SERVER,IID_PPV_ARGS(&manager));
    if(SUCCEEDED(hr)){
        CoAllowSetForegroundWindow(manager.Get(),nullptr);
        DWORD pid{};
        hr=manager->ActivateApplication(aumid.c_str(),nullptr,AO_NONE,&pid);
        opened=SUCCEEDED(hr);
    }
    if(uninitialize)CoUninitialize();
    if(!opened && !appName.empty())opened=activateWindow(appName,error);
    if(!opened && error)*error=appName.empty()?L"Could not open the source app":L"Could not open "+appName;
    return opened;
}
bool platform(Kind kind,const std::wstring& target,const std::wstring& appName,std::wstring* error){
    Info info;
    info.kind=kind;
    info.target=target;
    info.external=true;
    auto checked=validated(std::move(info));
    if(!checked.actionable()){
        if(error)*error=L"Nothing to open in this notification";
        return false;
    }
    if(checked.kind==Kind::App)return activateApp(checked.target,appName,error);
    if(checked.kind==Kind::Window)return activateWindow(checked.target,error);
    if(checked.kind==Kind::Link && !urlHandler(checked.target)){
        if(error)*error=L"No browser is registered for this link";
        return false;
    }
    SHELLEXECUTEINFOW exec{sizeof(exec)};
    exec.fMask=SEE_MASK_NOASYNC|SEE_MASK_FLAG_NO_UI;
    exec.lpVerb=L"open";
    exec.lpFile=checked.target.c_str();
    exec.nShow=SW_SHOWNORMAL;
    if(ShellExecuteExW(&exec))return true;
    if(error)*error=checked.kind==Kind::Link?L"Windows could not open the link":
        checked.kind==Kind::Folder?L"Windows could not open the folder":L"Windows could not open the file";
    return false;
}
}
Info resolve(const std::wstring& title,const std::wstring& body,const std::wstring& appName,const std::wstring& aumid){
    Info result;
    result.external=true;
    result.appName=appName;
    auto text=title+(body.empty()?L"":L"\n"+body);
    auto path=findPath(text);
    if(!path.empty()){
        auto resolved=makePath(path);
        if(resolved.kind!=Kind::None){
            resolved.appName=appName;
            auto checked=validated(std::move(resolved));
            if(checked.actionable())return checked;
        }
    }
    auto link=findLink(text);
    if(!link.empty()){
        result.kind=Kind::Link;
        result.target=std::move(link);
        return validated(std::move(result));
    }
    std::wstring app;
    if(appTarget(aumid,app)){
        result.kind=Kind::App;
        result.target=std::move(app);
    }else if(!appName.empty()){
        // The owning app is known but did not expose a launchable identity. A
        // visible window with its display name is the safest remaining action.
        result.kind=Kind::Window;
        result.target=trimmed(appName);
    }
    return validated(std::move(result));
}
Info windowsToast(const std::wstring& bodyProtocol, const std::wstring& appName) {
    Info info;
    info.appName = appName;
    info.external = info.nativeToast = true;
    if (safeUrl(bodyProtocol)) {
        info.kind = Kind::Link;
        info.target = bodyProtocol;
    }
    return info;
}

bool execute(const Info& info,const Executor& run,std::wstring* error){
    auto checked=validated(info);
    if(checked.kind==Kind::None || checked.target.empty()){
        if(error)*error=checked.external?L"Nothing to open in this notification":L"";
        return false;
    }
    if(!run){
        if(error)*error=L"Nothing to open in this notification";
        return false;
    }
    return run(checked.kind,checked.target,checked.appName,error);
}
bool open(const Info& info,std::wstring* error){
    return execute(info,platform,error);
}
}
