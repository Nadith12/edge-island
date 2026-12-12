#include "content.h"
#include "recorder.h"
#include "screen.h"
#include "text.h"
#include <algorithm>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <chrono>
#include <cwchar>
#include <cwctype>
#include <fstream>
using Microsoft::WRL::ComPtr;
using namespace Gdiplus;
namespace content {
std::deque<Clip> clips;
std::deque<Notice> notices;
std::vector<Path> shelf;
namespace {
Path screenshotPath,videoPath;
Path knownFolder(REFKNOWNFOLDERID id,const wchar_t* child){
    PWSTR base{};Path folder;
    if(SUCCEEDED(SHGetKnownFolderPath(id,0,nullptr,&base))){folder=Path(base)/child;CoTaskMemFree(base);}
    return folder;
}
Path ensureFolder(const Path& folder){
    if(folder.empty())return folder;
    std::error_code error;
    if(!std::filesystem::exists(folder,error))std::filesystem::create_directories(folder,error);
    return folder;
}
constexpr uint64_t MaxImagePixels=12000000;
constexpr size_t MaxImageFile=32*1024*1024;
constexpr size_t MaxHistoryBytes=64*1024*1024;
constexpr size_t MaxHistoryItems=30;
HWND receiver{};
DWORD ownSequence{},processedSequence{};
void changed(){if(receiver)PostMessageW(receiver,Changed,0,0);}
std::vector<Path> dropPaths(HDROP drop){
    std::vector<Path> paths;
    UINT count=std::min(DragQueryFileW(drop,0xffffffff,nullptr,0),128u);
    for(UINT i=0;i<count;++i){
        UINT n=DragQueryFileW(drop,i,nullptr,0);if(!n || n>32767)continue;
        std::wstring s(n+1,0);if(DragQueryFileW(drop,i,s.data(),n+1)){s.resize(n);paths.emplace_back(s);}
    }
    return paths;
}
struct DropTarget final:IDropTarget{
    ULONG refs=1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out)override{
        if(!out)return E_POINTER;*out=nullptr;if(id!=IID_IUnknown && id!=IID_IDropTarget)return E_NOINTERFACE;
        *out=this;AddRef();return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef()override{return ++refs;}
    ULONG STDMETHODCALLTYPE Release()override{auto n=--refs;if(!n)delete this;return n;}
    bool accept{};
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* obj,DWORD,POINTL,DWORD* effect)override{
        FORMATETC f{CF_HDROP,nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};accept=obj->QueryGetData(&f)==S_OK;
        if(accept)SendMessageW(receiver,DragShelf,0,0);*effect=accept?(*effect&DROPEFFECT_COPY):0;return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD,POINTL,DWORD* effect)override{*effect=accept?(*effect&DROPEFFECT_COPY):0;return S_OK;}
    HRESULT STDMETHODCALLTYPE DragLeave()override{accept=false;return S_OK;}
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* obj,DWORD,POINTL,DWORD* effect)override{
        FORMATETC f{CF_HDROP,nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};STGMEDIUM m{};
        *effect=DROPEFFECT_NONE;if(SUCCEEDED(obj->GetData(&f,&m))){addFiles(dropPaths((HDROP)m.hGlobal));ReleaseStgMedium(&m);*effect=DROPEFFECT_COPY;}accept=false;return S_OK;
    }
};
HANDLE makeGlobal(const void* bytes,size_t count){
    HGLOBAL block=GlobalAlloc(GMEM_MOVEABLE,count);if(!block)return nullptr;
    auto p=GlobalLock(block);if(!p){GlobalFree(block);return nullptr;}memcpy(p,bytes,count);GlobalUnlock(block);return block;
}
bool publish(UINT format,HANDLE handle){
    if(!handle)return false;
    bool ok=false;
    if(OpenClipboard(receiver)){
        if(EmptyClipboard() && SetClipboardData(format,handle)){ok=true;ownSequence=GetClipboardSequenceNumber();}
        CloseClipboard();
    }
    if(!ok){if(format==CF_BITMAP)DeleteObject(handle);else GlobalFree(handle);}
    return ok;
}
bool sameContent(const Clip& a,const Clip& b){
    if(a.kind==Kind::Text || b.kind==Kind::Text)
        return a.kind==Kind::Text && b.kind==Kind::Text && !a.text.empty() && a.text==b.text;
    return a.image && b.image && a.hash && a.hash==b.hash &&
        a.image->GetWidth()==b.image->GetWidth() && a.image->GetHeight()==b.image->GetHeight();
}
bool remember(Clip item){
    item.when=GetTickCount64();
    auto match=std::find_if(clips.begin(),clips.end(),[&](const Clip& e){return sameContent(e,item);});
    if(match!=clips.end()){
        // One capture can arrive as several clipboard updates; keep one card per item.
        // A bitmap card is preferred over the temporary file card from the same screenshot.
        if(item.kind==Kind::Image && match->kind==Kind::Files){
            clips.erase(match);
        }else{
            Clip existing=std::move(*match);clips.erase(match);existing.when=item.when;clips.push_front(std::move(existing));changed();return false;
        }
    }
    clips.push_front(std::move(item));size_t bytes=0,keep=0;
    for(auto& e:clips){
        if(keep>=MaxHistoryItems || (keep>0 && bytes+e.bytes>MaxHistoryBytes))break;
        bytes+=e.bytes;++keep;
    }
    clips.resize(keep);changed();return true;
}
std::shared_ptr<Bitmap> detachedBitmap(Bitmap* source){
    if(!source || source->GetLastStatus()!=Ok)return {};
    UINT width=source->GetWidth(),height=source->GetHeight();if(!width || !height)return {};
    auto copy=std::make_shared<Bitmap>(width,height,PixelFormat32bppARGB);
    if(copy->GetLastStatus()!=Ok)return {};
    {Graphics g(copy.get());g.DrawImage(source,0,0,int(width),int(height));}
    return copy;
}
std::shared_ptr<Bitmap> fromBitmap(HBITMAP h){
    BITMAP b{};if(!h || !GetObjectW(h,sizeof(b),&b) || b.bmWidth<=0 || b.bmHeight<=0 || uint64_t(b.bmWidth)*b.bmHeight>MaxImagePixels)return {};
    auto image=std::make_shared<Bitmap>(b.bmWidth,b.bmHeight,PixelFormat32bppRGB);
    Graphics g(image.get());HDC dc=g.GetHDC(),src=CreateCompatibleDC(dc);auto old=SelectObject(src,h);
    bool ok=BitBlt(dc,0,0,b.bmWidth,b.bmHeight,src,0,0,SRCCOPY);SelectObject(src,old);DeleteDC(src);g.ReleaseHDC(dc);
    if(!ok)return {};
    auto copy=detachedBitmap(image.get());return copy?copy:image;
}
size_t imageHash(Bitmap* image){
    if(!image)return 0;
    UINT width=image->GetWidth(),height=image->GetHeight(),bits=GetPixelFormatSize(image->GetPixelFormat());if(!width || !height || bits<24)return 0;
    Rect rect(0,0,width,height);BitmapData data{};
    if(image->LockBits(&rect,ImageLockModeRead,image->GetPixelFormat(),&data)!=Ok)return 0;
    if(!data.Scan0){image->UnlockBits(&data);return 0;}
    int stride=data.Stride,bytesPerPixel=int(bits/8),channels=bytesPerPixel==4?3:bytesPerPixel;
    auto bytes=static_cast<const BYTE*>(data.Scan0);size_t colour=14695981039346656037ull,full=colour;
    BYTE firstAlpha{};bool anyAlpha{},alphaVaries{};
    for(UINT y=0;y<height;++y){auto line=bytes+static_cast<long long>(y)*stride;
        for(UINT x=0;x<width;++x){
            auto pixel=line+size_t(x)*bytesPerPixel;
            for(int c=0;c<channels;++c){colour^=pixel[c];colour*=1099511628211ull;full^=pixel[c];full*=1099511628211ull;}
            if(bytesPerPixel==4){BYTE alpha=pixel[3];full^=alpha;full*=1099511628211ull;
                if(!anyAlpha){firstAlpha=alpha;anyAlpha=true;}else if(alpha!=firstAlpha)alphaVaries=true;}
        }}
    image->UnlockBits(&data);
    // Ignore a uniform alpha: a DIB copy and a PNG copy of one screenshot can disagree
    // on it. Keep alpha in the key when the picture really has transparency.
    return alphaVaries?full:colour;
}
std::shared_ptr<Bitmap> fromPng(HANDLE handle){
    size_t size=GlobalSize(handle);if(size<24 || size>MaxImageFile)return {};
    auto bytes=static_cast<BYTE*>(GlobalLock(handle));if(!bytes)return {};
    struct Unlock{HANDLE h;~Unlock(){GlobalUnlock(h);}} unlock{handle};
    if(bytes[0]!=0x89 || bytes[1]!='P' || bytes[2]!='N' || bytes[3]!='G')return {};
    uint32_t width=(uint32_t(bytes[16])<<24)|(uint32_t(bytes[17])<<16)|(uint32_t(bytes[18])<<8)|bytes[19];
    uint32_t height=(uint32_t(bytes[20])<<24)|(uint32_t(bytes[21])<<16)|(uint32_t(bytes[22])<<8)|bytes[23];
    if(!width || !height || uint64_t(width)*height>MaxImagePixels)return {};
    ComPtr<IStream> stream;stream.Attach(SHCreateMemStream(bytes,UINT(size)));if(!stream)return {};
    auto decoded=std::make_shared<Bitmap>(stream.Get(),FALSE);
    return detachedBitmap(decoded.get());
}
std::shared_ptr<Bitmap> fromFile(const Path& path){
    std::error_code error;auto size=std::filesystem::file_size(path,error);if(error || size>MaxImageFile)return {};
    auto loaded=std::make_shared<Bitmap>(path.c_str());
    if(loaded->GetLastStatus()!=Ok)return {};
    UINT width=loaded->GetWidth(),height=loaded->GetHeight();if(!width || !height || uint64_t(width)*height>MaxImagePixels)return {};
    return detachedBitmap(loaded.get());
}
bool isTemporaryFile(const Path& path){
    auto lower=[](std::wstring text){for(auto& ch:text)ch=wchar_t(std::towlower(ch));return text;};
    std::wstring raw=path.wstring(),prefix=lower(raw);
    if(prefix.rfind(L"\\\\?\\unc\\",0)==0)raw=L"\\\\"+raw.substr(8);
    else if(prefix.rfind(L"\\\\?\\",0)==0)raw=raw.substr(4);
    wchar_t resolved[32768]{};DWORD count=GetLongPathNameW(raw.c_str(),resolved,32768);
    auto file=lower(count && count<32768?std::wstring(resolved,count):raw);
    auto under=[&](const std::wstring& root){return !root.empty() && file.size()>root.size() && file.compare(0,root.size(),root)==0;};
    wchar_t buffer[32768]{};DWORD length=GetTempPathW(32768,buffer);
    if(length && length<32768 && under(lower(std::wstring(buffer,length))))return true;
    wchar_t local[32768]{};count=GetEnvironmentVariableW(L"LOCALAPPDATA",local,32768);
    if(count && count<32768){
        auto root=lower(std::wstring(local,count));
        if(under(root+L"\\temp\\") || (under(root+L"\\packages\\") && file.find(L"\\tempstate\\")!=std::wstring::npos) || under(root+L"\\microsoft\\windows\\inetcache\\") || under(root+L"\\microsoft\\windows\\localcache\\"))return true;
    }
    wchar_t system[32768]{};count=GetEnvironmentVariableW(L"SystemRoot",system,32768);
    if(count && count<32768 && under(lower(std::wstring(system,count))+L"\\temp\\"))return true;
    return false;
}
std::shared_ptr<Bitmap> clipboardImage(){
    if(IsClipboardFormatAvailable(CF_BITMAP)){
        if(auto image=fromBitmap((HBITMAP)GetClipboardData(CF_BITMAP)))return image;
    }
    for(const wchar_t* name:{L"PNG",L"image/png"}){
        UINT format=RegisterClipboardFormatW(name);
        if(format && IsClipboardFormatAvailable(format)){
            if(auto image=fromPng(GetClipboardData(format)))return image;
        }
    }
    return {};
}
Path screenshotFolderPath(){
    if(screenshotPath.empty())screenshotPath=knownFolder(FOLDERID_Pictures,L"Screenshots");
    return screenshotPath;
}
Path videoFolderPath(){
    if(videoPath.empty())videoPath=knownFolder(FOLDERID_Videos,L"Capture");
    return videoPath;
}
void setSaveFoldersImpl(const Path& screenshots,const Path& videos){
    screenshotPath=screenshots;videoPath=videos;
}
Path capturePath(const wchar_t* ext){
    SYSTEMTIME t{};GetLocalTime(&t);wchar_t name[100];
    swprintf_s(name,L"Capture-%04d%02d%02d-%02d%02d%02d-%03d.%s",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,ext);
    auto folder=_wcsicmp(ext,L"png")==0?screenshotFolderPath():videoFolderPath();
    if(folder.empty())return {};
    ensureFolder(folder);
    return folder/name;
}
std::vector<BYTE> pngBytes(Bitmap* image){
    std::vector<BYTE> bytes;
    if(!image)return bytes;
    CLSID png{};CLSIDFromString(L"{557cf406-1a04-11d3-9a73-0000f81ef32e}",&png);
    ComPtr<IStream> stream;stream.Attach(SHCreateMemStream(nullptr,0));
    if(!stream || image->Save(stream.Get(),&png)!=Ok)return bytes;
    STATSTG stat{};if(FAILED(stream->Stat(&stat,STATFLAG_NONAME)))return bytes;
    auto size=size_t(stat.cbSize.QuadPart);if(!size || size>MaxImageFile)return bytes;
    bytes.resize(size);
    LARGE_INTEGER zero{};stream->Seek(zero,STREAM_SEEK_SET,nullptr);
    ULONG read{};if(FAILED(stream->Read(bytes.data(),ULONG(size),&read)) || read!=size)bytes.clear();
    return bytes;
}
HGLOBAL dibHandle(Bitmap* image){
    if(!image)return nullptr;
    UINT width=image->GetWidth(),height=image->GetHeight();
    if(!width || !height || uint64_t(width)*height>MaxImagePixels)return nullptr;
    Rect rect(0,0,width,height);BitmapData data{};
    if(image->LockBits(&rect,ImageLockModeRead,image->GetPixelFormat(),&data)!=Ok)return nullptr;
    if(!data.Scan0){image->UnlockBits(&data);return nullptr;}
    int bytesPerPixel=int(GetPixelFormatSize(image->GetPixelFormat())/8);
    if(bytesPerPixel<3){image->UnlockBits(&data);return nullptr;}
    size_t stride=size_t(width)*4,bytes=sizeof(BITMAPINFOHEADER)+stride*height;
    HGLOBAL block=GlobalAlloc(GMEM_MOVEABLE,bytes);
    if(!block){image->UnlockBits(&data);return nullptr;}
    auto base=static_cast<BYTE*>(GlobalLock(block));
    if(!base){GlobalFree(block);image->UnlockBits(&data);return nullptr;}
    auto header=reinterpret_cast<BITMAPINFOHEADER*>(base);*header=BITMAPINFOHEADER{};
    header->biSize=sizeof(BITMAPINFOHEADER);header->biWidth=LONG(width);header->biHeight=LONG(height);header->biPlanes=1;
    header->biBitCount=32;header->biCompression=BI_RGB;header->biSizeImage=DWORD(stride*height);
    auto out=base+sizeof(BITMAPINFOHEADER);auto pixels=static_cast<const BYTE*>(data.Scan0);
    for(UINT y=0;y<height;++y){
        auto src=pixels+(data.Stride>0?static_cast<long long>(height-1-y)*data.Stride:static_cast<long long>(y)*data.Stride);
        auto dst=out+size_t(y)*stride;
        for(UINT x=0;x<width;++x){auto pixel=src+size_t(x)*bytesPerPixel;auto target=dst+size_t(x)*4;
            target[0]=pixel[0];target[1]=pixel[1];target[2]=pixel[2];target[3]=255;}
    }
    GlobalUnlock(block);image->UnlockBits(&data);return block;
}
bool publishImage(Bitmap* image,const std::vector<BYTE>* encodedPng=nullptr){
    if(!image)return false;
    UINT pngFormat=RegisterClipboardFormatW(L"PNG");
    std::vector<BYTE> produced;
    if(!encodedPng){produced=pngBytes(image);encodedPng=&produced;}
    HGLOBAL png=encodedPng->empty()?nullptr:makeGlobal(encodedPng->data(),encodedPng->size()),dib=dibHandle(image);
    bool ok=false;
    if(OpenClipboard(receiver)){
        if(EmptyClipboard()){
            bool any=false;
            // PNG lets browsers and chat apps decode the paste; a plain bottom-up DIB keeps legacy apps working.
            if(pngFormat && png && SetClipboardData(pngFormat,png)){png=nullptr;any=true;}
            if(dib && SetClipboardData(CF_DIB,dib)){dib=nullptr;any=true;}
            if(any){ownSequence=GetClipboardSequenceNumber();ok=true;}
        }
        CloseClipboard();
    }
    if(png)GlobalFree(png);
    if(dib)GlobalFree(dib);
    return ok;
}
HGLOBAL dropHandle(const std::vector<Path>& files){
    std::wstring data;for(auto& f:files){data+=f.native();data.push_back(0);}data.push_back(0);
    std::vector<BYTE> bytes(sizeof(DROPFILES)+data.size()*2);DROPFILES header{};header.pFiles=sizeof(header);header.fWide=TRUE;
    memcpy(bytes.data(),&header,sizeof(header));memcpy(bytes.data()+sizeof(header),data.data(),data.size()*2);
    return makeGlobal(bytes.data(),bytes.size());
}
}
Path screenshotFolder(){return screenshotFolderPath();}
Path videoFolder(){return videoFolderPath();}
Path defaultVideoFolder(){return knownFolder(FOLDERID_Videos,L"Capture");}
Path legacyVideoFolder(){return knownFolder(FOLDERID_Pictures,L"Edge Island");}
void setSaveFolders(const Path& screenshots,const Path& videos){setSaveFoldersImpl(screenshots,videos);}
void init(HWND w){receiver=w;AddClipboardFormatListener(w);auto target=new DropTarget;RegisterDragDrop(w,target);target->Release();}
void shutdown(){
    RemoveClipboardFormatListener(receiver);RevokeDragDrop(receiver);
    if(recorder::active())recorder::stop();clips.clear();receiver=nullptr;
}
void notice(std::wstring title,std::wstring detail,std::shared_ptr<Bitmap> logo,notices::Info action){
    static unsigned serial{};
    title=text::sanitize(std::move(title));
    detail=text::sanitize(std::move(detail));
    if(title.empty())return;
    notices.push_front({std::move(title),std::move(detail),GetTickCount64(),std::move(logo),++serial,std::move(action)});
    if(notices.size()>64)notices.pop_back();
    if(receiver)PostMessageW(receiver,NewNotice,serial,0);
}
void clipboardNotice(std::wstring title){
    notices::Info action;
    action.kind=notices::Kind::Clipboard;
    notice(std::move(title),L"Available in clipboard history",{},std::move(action));
}
bool clipboardChanged(){
    if(!OpenClipboard(receiver))return false;
    DWORD seq=GetClipboardSequenceNumber();
    if(seq==ownSequence || seq==processedSequence){CloseClipboard();return true;}
    Clip c;
    {
        struct Close{~Close(){CloseClipboard();}} close;processedSequence=seq;
        if(IsClipboardFormatAvailable(RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing")))return true;
        if(auto flag=GetClipboardData(RegisterClipboardFormatW(L"CanIncludeInClipboardHistory"))){
            auto p=static_cast<DWORD*>(GlobalLock(flag));bool exclude=p && GlobalSize(flag)>=4 && *p==0;if(p)GlobalUnlock(flag);if(exclude)return true;
        }
        std::vector<Path> files;
        if(IsClipboardFormatAvailable(CF_HDROP))files=dropPaths((HDROP)GetClipboardData(CF_HDROP));
        bool transient=false;
        for(auto& file:files)if(isTemporaryFile(file)){transient=true;break;}
        if(!files.empty() && !transient){
            c.kind=Kind::Files;c.files=std::move(files);c.title=c.files[0].filename().wstring();
        }else if(auto image=clipboardImage()){
            c.kind=Kind::Image;c.image=std::move(image);c.title=L"Image";c.bytes=size_t(c.image->GetWidth())*c.image->GetHeight()*4;
        }else if(!files.empty()){
            c.kind=Kind::Files;c.files=std::move(files);c.title=c.files[0].filename().wstring();
        }else if(auto h=GetClipboardData(CF_UNICODETEXT)){
            auto p=static_cast<wchar_t*>(GlobalLock(h));if(!p)return true;
            c.text.assign(p,wcsnlen(p,std::min<size_t>(GlobalSize(h)/sizeof(wchar_t),65536)));GlobalUnlock(h);
            if(c.text.empty())return true;c.title=c.text;c.bytes=c.text.size()*2;
        }else return true;
    }
    if(c.kind==Kind::Files && c.files.size()==1 && isTemporaryFile(c.files[0])){
        c.image=fromFile(c.files[0]);
        if(c.image)c.bytes=size_t(c.image->GetWidth())*c.image->GetHeight()*4;
    }
    if(c.kind==Kind::Image || (c.kind==Kind::Files && c.image))c.hash=imageHash(c.image.get());
    bool isImage=c.kind==Kind::Image;
    if(remember(std::move(c)) && isImage)clipboardNotice(L"Image copied to clipboard");
    return true;
}
bool copyText(const std::wstring& text){return publish(CF_UNICODETEXT,makeGlobal(text.c_str(),(text.size()+1)*sizeof(wchar_t)));}
bool copyFiles(const std::vector<Path>& files){return publish(CF_HDROP,dropHandle(files));}
bool restoreClip(size_t i){
    if(i>=clips.size())return false;
    auto& c=clips[i];
    if(c.kind==Kind::Text)return copyText(c.text);
    if(c.kind==Kind::Files){
        if(c.image)return publishImage(c.image.get());
        bool exists=!c.files.empty();
        for(auto& file:c.files){std::error_code error;if(!std::filesystem::exists(file,error) || error){exists=false;break;}}
        if(exists)return copyFiles(c.files);
        return false;
    }
    if(!c.image)return false;
    return publishImage(c.image.get());
}
void addFiles(const std::vector<Path>& files){for(auto& p:files){if(std::find(shelf.begin(),shelf.end(),p)==shelf.end() && shelf.size()<128)shelf.push_back(p);}changed();}
void dragFile(const Path& p){
    PIDLIST_ABSOLUTE id{};if(FAILED(SHParseDisplayName(p.c_str(),nullptr,&id,0,nullptr)))return;
    PCIDLIST_ABSOLUTE ids[]={id};ComPtr<IShellItemArray> arr;ComPtr<IDataObject> obj;
    if(SUCCEEDED(SHCreateShellItemArrayFromIDLists(1,ids,&arr)) && SUCCEEDED(arr->BindToHandler(nullptr,BHID_DataObject,IID_PPV_ARGS(&obj)))){
        DWORD effect{};SHDoDragDrop(receiver,obj.Get(),nullptr,DROPEFFECT_COPY,&effect);
    }CoTaskMemFree(id);
}
std::vector<Path> pickFiles(HWND owner,bool multiple){
    ComPtr<IFileOpenDialog> dlg;std::vector<Path> files;if(FAILED(CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dlg))))return files;
    FILEOPENDIALOGOPTIONS opts{};dlg->GetOptions(&opts);dlg->SetOptions(opts|FOS_FORCEFILESYSTEM|FOS_FILEMUSTEXIST|(multiple?FOS_ALLOWMULTISELECT:0));
    if(FAILED(dlg->Show(owner)))return files;ComPtr<IShellItemArray> arr;if(FAILED(dlg->GetResults(&arr)))return files;
    DWORD n{};arr->GetCount(&n);for(DWORD i=0;i<n;++i){ComPtr<IShellItem> item;PWSTR p{};if(SUCCEEDED(arr->GetItemAt(i,&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH,&p))){files.emplace_back(p);CoTaskMemFree(p);}}return files;
}
Path pickFolder(HWND owner,const Path& current){
    ComPtr<IFileOpenDialog> dlg;
    if(FAILED(CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dlg))))return {};
    FILEOPENDIALOGOPTIONS opts{};dlg->GetOptions(&opts);
    dlg->SetOptions(opts|FOS_PICKFOLDERS|FOS_FORCEFILESYSTEM|FOS_PATHMUSTEXIST);
    dlg->SetTitle(L"Choose a capture folder");
    if(!current.empty()){
        ComPtr<IShellItem> start;
        if(SUCCEEDED(SHCreateItemFromParsingName(current.c_str(),nullptr,IID_PPV_ARGS(&start))))dlg->SetFolder(start.Get());
    }
    if(FAILED(dlg->Show(owner)))return {};
    ComPtr<IShellItem> item;PWSTR path{};
    if(SUCCEEDED(dlg->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH,&path))){Path folder(path);CoTaskMemFree(path);return folder;}
    return {};
}
Path newCapturePath(const wchar_t* ext){return capturePath(ext);}
std::shared_ptr<Bitmap> captureScreen(int display){
    screen::Bounds bounds;
    bool found=false;
    if(display>=0){
        auto monitors=screen::displays();
        if(size_t(display)<monitors.size())found=screen::bounds(monitors[display],bounds);
    }
    if((!found && !screen::bounds(bounds)) || uint64_t(bounds.width)*bounds.height>64000000)return {};
    auto image=std::make_shared<Bitmap>(bounds.width,bounds.height,PixelFormat32bppRGB);
    if(image->GetLastStatus()!=Ok)return {};
    bool copied=false;
    {Graphics g(image.get());auto dc=g.GetHDC();HDC screen=GetDC(nullptr);
    if(dc && screen)copied=BitBlt(dc,0,0,bounds.width,bounds.height,screen,bounds.left,bounds.top,SRCCOPY|CAPTUREBLT);
    if(screen)ReleaseDC(nullptr,screen);if(dc)g.ReleaseHDC(dc);}
    return copied?image:std::shared_ptr<Bitmap>{};
}
bool copyImage(std::shared_ptr<Bitmap> image){
    if(!image)return false;
    bool copied=publishImage(image.get());
    if(copied){
        auto stored=detachedBitmap(image.get());if(!stored)stored=image;
        Clip c;c.kind=Kind::Image;c.image=stored;c.title=L"Image";
        c.bytes=size_t(stored->GetWidth())*stored->GetHeight()*4;c.hash=imageHash(stored.get());remember(std::move(c));
    }
    return copied;
}
Path saveImage(std::shared_ptr<Bitmap> image){
    if(!image)return {};
    auto png=pngBytes(image.get());if(png.empty())return {};
    Path path=capturePath(L"png");
    std::ofstream file(path,std::ios::binary|std::ios::trunc);
    if(!file)return {};
    file.write(reinterpret_cast<const char*>(png.data()),std::streamsize(png.size()));file.close();
    return file?path:Path{};
}
bool recording(){return recorder::active();}
void checkRecording(){recorder::check();}
void toggleRecording(int display){
    if(recorder::active()){recorder::stop();return;}
    recorder::check();
    if(recorder::start(display)){
        std::wstring where=L"All screens";
        if(display>=0){
            auto monitors=screen::displays();
            if(size_t(display)<monitors.size())where=screen::displayLabel(monitors[display],display+1);
        }
        notice(L"Recording started",where+(recorder::hasAudio()?L" · system sound":L" · no system sound"));
    }else notice(L"Recording could not start",recorder::error());
}
bool recordingAudio(){return recorder::hasAudio();}
Path lastRecording(){return recorder::last();}
}

