#pragma once
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

namespace profile {
// WritePrivateProfileStringW still writes ANSI unless the file already has
// a UTF-16LE BOM. Preserve unknown sections and comments during conversion.
inline bool prepare(const std::wstring& path){
    if(path.empty())return false;
    static std::mutex conversion;
    std::lock_guard lock(conversion);
    std::filesystem::path file(path);
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(),ec);
    if(ec)return false;
    std::wstring contents(1,L'\xfeff');
    bool exists=std::filesystem::exists(file,ec);
    if(ec)return false;
    if(exists){
        std::ifstream input(file,std::ios::binary);
        if(!input)return false;
        char bom[2]{};
        if(input.read(bom,2) && bom[0]=='\xff' && bom[1]=='\xfe')return true;
        if(bom[0]=='\xfe' && bom[1]=='\xff')return false;
        input.clear();input.seekg(0,std::ios::end);
        auto length=input.tellg();
        if(length<0 || length>4*1024*1024)return false;
        input.seekg(0);
        std::string bytes(size_t(length),'\0');
        if(!input.read(bytes.data(),std::streamsize(bytes.size())) || bytes.find('\0')!=bytes.npos)return false;
        bool utf8=bytes.starts_with("\xef\xbb\xbf");
        if(utf8)bytes.erase(0,3);
        if(!bytes.empty()){
            UINT page=utf8?CP_UTF8:CP_ACP;
            int n=MultiByteToWideChar(page,MB_ERR_INVALID_CHARS,bytes.data(),int(bytes.size()),nullptr,0);
            if(!n)return false;
            contents.resize(1+n);
            if(!MultiByteToWideChar(page,MB_ERR_INVALID_CHARS,bytes.data(),int(bytes.size()),contents.data()+1,n))return false;
        }
    }
    auto temp=path+L".convert."+std::to_wstring(GetCurrentProcessId());
    HANDLE output=CreateFileW(temp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(output==INVALID_HANDLE_VALUE)return false;
    DWORD bytes=DWORD(contents.size()*sizeof(wchar_t)),written{};
    bool ok=WriteFile(output,contents.data(),bytes,&written,nullptr) && written==bytes;
    CloseHandle(output);
    // Sync clients sometimes hold a just-created file open for a few ms.
    // Retry only a transient sharing violation, never a permissions failure.
    for(int attempt=0;ok && attempt<4;++attempt){
        if(MoveFileExW(temp.c_str(),path.c_str(),exists?MOVEFILE_REPLACE_EXISTING:0))return true;
        if(GetLastError()!=ERROR_SHARING_VIOLATION || attempt==3)break;
        Sleep(10);
    }
    DeleteFileW(temp.c_str());
    return false;
}
}
