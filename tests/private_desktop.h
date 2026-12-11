#pragma once
#include <windows.h>
#include <cstdio>
#include <string>

// Never switch the input desktop. Start the entire test process on a fresh
// desktop so child processes (including the real guard) inherit it as well.
inline int onPrivateDesktop(const wchar_t* argument=L"--isolated"){
    std::wstring name=L"EdgeIsland.Tests."+std::to_wstring(GetCurrentProcessId());
    HDESK desktop=CreateDesktopW(name.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr);
    if(!desktop){std::printf("CreateDesktop failed: %lu\n",GetLastError());return 2;}
    wchar_t exe[32768]{};GetModuleFileNameW(nullptr,exe,ARRAYSIZE(exe));
    std::wstring command=L"\""+std::wstring(exe)+L"\" "+argument;
    STARTUPINFOW si{sizeof(si)};si.lpDesktop=name.data();
    PROCESS_INFORMATION pi{};DWORD result=2;
    if(CreateProcessW(exe,command.data(),nullptr,nullptr,TRUE,0,nullptr,nullptr,&si,&pi)){
        CloseHandle(pi.hThread);
        if(WaitForSingleObject(pi.hProcess,90000)==WAIT_OBJECT_0)GetExitCodeProcess(pi.hProcess,&result);
        else {std::printf("Test timed out\n");TerminateProcess(pi.hProcess,2);}
        CloseHandle(pi.hProcess);
    }else std::printf("CreateProcess failed: %lu\n",GetLastError());
    CloseDesktop(desktop);
    return int(result);
}
inline bool privateDesktop(){
    wchar_t name[128]{};DWORD bytes{};
    return GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,name,sizeof(name),&bytes)
        && std::wstring(name).starts_with(L"EdgeIsland.Tests.");
}
