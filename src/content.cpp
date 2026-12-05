#include "content.h"
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <chrono>
#include <cwchar>
using Microsoft::WRL::ComPtr;
using namespace Gdiplus;
namespace content {
std::deque<Clip> clips;
std::deque<Notice> notices;
std::vector<Path> shelf;
namespace {
HWND receiver{};
DWORD ownSequence{},processedSequence{};
HANDLE encoder{},pipeInput{},job{};
Path movie;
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
    if(OpenClipboard(receiver)){if(EmptyClipboard())ok=SetClipboardData(format,handle)!=nullptr;CloseClipboard();}
    if(!ok){if(format==CF_BITMAP)DeleteObject(handle);else GlobalFree(handle);}
    else ownSequence=GetClipboardSequenceNumber();
    return ok;
}
void remember(Clip item){
    item.when=GetTickCount64();clips.push_front(std::move(item));size_t bytes=0,keep=0;
    for(auto& e:clips){bytes+=e.bytes;if(keep>=30 || bytes>64*1024*1024)break;++keep;}
    clips.resize(keep);changed();
}
std::shared_ptr<Bitmap> fromBitmap(HBITMAP h){
    BITMAP b{};if(!h || !GetObjectW(h,sizeof(b),&b) || b.bmWidth<=0 || b.bmHeight<=0 || uint64_t(b.bmWidth)*b.bmHeight>12000000)return {};
    auto image=std::make_shared<Bitmap>(b.bmWidth,b.bmHeight,PixelFormat32bppRGB);
    Graphics g(image.get());HDC dc=g.GetHDC(),src=CreateCompatibleDC(dc);auto old=SelectObject(src,h);
    bool ok=BitBlt(dc,0,0,b.bmWidth,b.bmHeight,src,0,0,SRCCOPY);SelectObject(src,old);DeleteDC(src);g.ReleaseHDC(dc);
    return ok?image:nullptr;
}
Path capturePath(const wchar_t* ext){
    SYSTEMTIME t{};GetLocalTime(&t);wchar_t name[100];
    swprintf_s(name,L"Capture-%04d%02d%02d-%02d%02d%02d-%03d.%s",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,ext);
    return saveFolder()/name;
}
void storeShot(std::shared_ptr<Bitmap> image){
    if(!image)return;
    CLSID png{};CLSIDFromString(L"{557cf406-1a04-11d3-9a73-0000f81ef32e}",&png);
    Path path=capturePath(L"png");bool saved=image->Save(path.c_str(),&png)==Ok;
    HBITMAP hb{};bool copied=image->GetHBITMAP(Color(0xff000000),&hb)==Ok && publish(CF_BITMAP,hb);
    Clip c;c.kind=Kind::Image;c.image=image;c.title=L"Image";c.bytes=size_t(image->GetWidth())*image->GetHeight()*4;remember(std::move(c));
    notice(copied?L"Screenshot copied to clipboard":L"Screenshot captured",saved?path.filename().wstring():L"Could not save PNG");
}
}
void init(HWND w){receiver=w;AddClipboardFormatListener(w);auto target=new DropTarget;RegisterDragDrop(w,target);target->Release();}
void shutdown(){
    RemoveClipboardFormatListener(receiver);RevokeDragDrop(receiver);
    if(recording())toggleRecording();if(job)CloseHandle(job);clips.clear();receiver=nullptr;
}
void notice(std::wstring title,std::wstring detail,std::shared_ptr<Bitmap> logo){
    static unsigned serial{};
    notices.push_front({std::move(title),std::move(detail),GetTickCount64(),std::move(logo),++serial});
    if(notices.size()>64)notices.pop_back();
    if(receiver)PostMessageW(receiver,NewNotice,serial,0);
}
bool clipboardChanged(){
    DWORD seq=GetClipboardSequenceNumber();if(seq==ownSequence || seq==processedSequence)return true;
    if(!OpenClipboard(receiver))return false;
    struct Close{~Close(){CloseClipboard();}} close;processedSequence=seq;
    if(IsClipboardFormatAvailable(RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing")))return true;
    if(auto flag=GetClipboardData(RegisterClipboardFormatW(L"CanIncludeInClipboardHistory"))){
        auto p=static_cast<DWORD*>(GlobalLock(flag));bool exclude=p && GlobalSize(flag)>=4 && *p==0;if(p)GlobalUnlock(flag);if(exclude)return true;
    }
    Clip c;
    if(IsClipboardFormatAvailable(CF_HDROP)){c.files=dropPaths((HDROP)GetClipboardData(CF_HDROP));if(c.files.empty())return true;c.kind=Kind::Files;c.title=c.files[0].filename().wstring();}
    else if(IsClipboardFormatAvailable(CF_BITMAP)){c.image=fromBitmap((HBITMAP)GetClipboardData(CF_BITMAP));if(!c.image)return true;c.kind=Kind::Image;c.title=L"Image";c.bytes=size_t(c.image->GetWidth())*c.image->GetHeight()*4;}
    else if(auto h=GetClipboardData(CF_UNICODETEXT)){
        auto p=static_cast<wchar_t*>(GlobalLock(h));if(!p)return true;
        c.text.assign(p,wcsnlen(p,std::min<size_t>(GlobalSize(h)/sizeof(wchar_t),65536)));GlobalUnlock(h);
        if(c.text.empty())return true;c.title=c.text;c.bytes=c.text.size()*2;
    }else return true;
    if(c.kind==Kind::Image)notice(L"Image copied to clipboard",L"Available in clipboard history");
    remember(std::move(c));return true;
}
bool copyText(const std::wstring& text){return publish(CF_UNICODETEXT,makeGlobal(text.c_str(),(text.size()+1)*sizeof(wchar_t)));}
void copyFiles(const std::vector<Path>& files){
    std::wstring data;for(auto& f:files){data+=f.native();data.push_back(0);}data.push_back(0);
    std::vector<BYTE> bytes(sizeof(DROPFILES)+data.size()*2);DROPFILES header{};header.pFiles=sizeof(header);header.fWide=TRUE;
    memcpy(bytes.data(),&header,sizeof(header));memcpy(bytes.data()+sizeof(header),data.data(),data.size()*2);
    publish(CF_HDROP,makeGlobal(bytes.data(),bytes.size()));
}
void restoreClip(size_t i){if(i>=clips.size())return;auto& c=clips[i];if(c.kind==Kind::Text)copyText(c.text);
    else if(c.kind==Kind::Files)copyFiles(c.files);else{HBITMAP h{};if(c.image->GetHBITMAP(Color(0xff000000),&h)==Ok)publish(CF_BITMAP,h);}}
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
Path saveFolder(){PWSTR base{};Path folder;if(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures,0,nullptr,&base))){folder=Path(base)/L"Edge Island";CoTaskMemFree(base);}
    std::error_code e;if(!folder.empty())std::filesystem::create_directories(folder,e);return folder;}
void takeShot(){
    int x=GetSystemMetrics(SM_XVIRTUALSCREEN),y=GetSystemMetrics(SM_YVIRTUALSCREEN),width=GetSystemMetrics(SM_CXVIRTUALSCREEN),height=GetSystemMetrics(SM_CYVIRTUALSCREEN);
    auto b=std::make_shared<Bitmap>(width,height,PixelFormat32bppRGB);
    {Graphics g(b.get());auto dc=g.GetHDC(),src=GetDC(nullptr);BitBlt(dc,0,0,width,height,src,x,y,SRCCOPY|CAPTUREBLT);ReleaseDC(nullptr,src);g.ReleaseHDC(dc);}
    storeShot(b);
}
bool recording(){return encoder!=nullptr;}
void checkRecording(){if(!encoder || WaitForSingleObject(encoder,0)!=WAIT_OBJECT_0)return;DWORD code{};GetExitCodeProcess(encoder,&code);
    CloseHandle(encoder);encoder=nullptr;if(pipeInput)CloseHandle(pipeInput);pipeInput=nullptr;if(job)CloseHandle(job);job=nullptr;
    notice(code==0?L"Recording saved":L"Recording stopped",movie.filename().wstring());}
void toggleRecording(){
    checkRecording();
    if(encoder){DWORD n{};WriteFile(pipeInput,"q\n",2,&n,nullptr);WaitForSingleObject(encoder,2500);checkRecording();return;}
    wchar_t path[32768]{};DWORD size=GetEnvironmentVariableW(L"PATH",nullptr,0);std::wstring paths(size,0);
    if(size)GetEnvironmentVariableW(L"PATH",paths.data(),size);
    if(!SearchPathW(paths.c_str(),L"ffmpeg.exe",nullptr,32768,path,nullptr)){notice(L"Recording unavailable",L"FFmpeg is required for recording");return;}
    movie=capturePath(L"mp4");
    std::wstring command=L"\""+std::wstring(path)+L"\" -hide_banner -loglevel error -f gdigrab -framerate 20 -i desktop -vf pad=ceil(iw/2)*2:ceil(ih/2)*2 -c:v libx264 -preset ultrafast -crf 25 -pix_fmt yuv420p -n \""+movie.wstring()+L"\"";
    HANDLE read{};SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
    if(!CreatePipe(&read,&pipeInput,&sa,0))return;SetHandleInformation(pipeInput,HANDLE_FLAG_INHERIT,0);
    HANDLE log=CreateFileW(L"NUL",GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr);
    STARTUPINFOW si{sizeof(si)};si.dwFlags=STARTF_USESTDHANDLES;si.hStdInput=read;si.hStdOutput=si.hStdError=log;PROCESS_INFORMATION pi{};
    if(CreateProcessW(path,command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW|CREATE_SUSPENDED,nullptr,nullptr,&si,&pi)){
        job=CreateJobObjectW(nullptr,nullptr);JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};limit.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        bool managed=job && SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limit,sizeof(limit)) && AssignProcessToJobObject(job,pi.hProcess);
        if(managed){encoder=pi.hProcess;ResumeThread(pi.hThread);}else{TerminateProcess(pi.hProcess,1);CloseHandle(pi.hProcess);if(job)CloseHandle(job);job=nullptr;}
        CloseHandle(pi.hThread);
    }
    CloseHandle(read);if(log!=INVALID_HANDLE_VALUE)CloseHandle(log);
    if(!encoder){CloseHandle(pipeInput);pipeInput=nullptr;notice(L"Recording could not start");}else notice(L"Screen recording started",L"Click Stop on the capture tab");
}
}

