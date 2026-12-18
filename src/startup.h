#pragma once
#include <taskschd.h>
#include <sddl.h>
#include <comdef.h>
#include <wrl/client.h>
#pragma comment(lib,"taskschd.lib")
#pragma comment(lib,"comsuppw.lib")

namespace startup {
// Keep Windows Startup Apps as the user's on/off switch. The ordinary Run
// entry also covers machines on which the scheduler is disabled by policy.
inline void configureLogon(const std::wstring& executable, bool enable) {
    using Microsoft::WRL::ComPtr;
    BYTE buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    DWORD length{};
    if (!GetTokenInformation(GetCurrentProcessToken(), TokenUser, buffer, sizeof(buffer), &length)) return;
    LPWSTR value{};
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer)->User.Sid, &value)) return;
    const std::wstring sid(value);
    LocalFree(value);
    try {
        ComPtr<ITaskService> service;
        if (FAILED(CoCreateInstance(CLSID_TaskScheduler,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&service)))) return;
        _variant_t empty;
        if (FAILED(service->Connect(empty,empty,empty,empty))) return;
        ComPtr<ITaskFolder> folder;
        if (FAILED(service->GetFolder(_bstr_t(L"\\"),&folder))) return;
        _bstr_t name((L"Edge Island - " + sid).c_str());
        if (!enable) {
            folder->DeleteTask(name,0);
            return;
        }
        ComPtr<IRegisteredTask> existing;
        if (SUCCEEDED(folder->GetTask(name,&existing))) return;
        ComPtr<ITaskDefinition> task;
        if (FAILED(service->NewTask(0,&task))) return;
        ComPtr<ITaskSettings> settings;
        if (FAILED(task->get_Settings(&settings)) ||
            FAILED(settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE)) ||
            FAILED(settings->put_StopIfGoingOnBatteries(VARIANT_FALSE)) ||
            FAILED(settings->put_ExecutionTimeLimit(_bstr_t(L"PT0S"))) ||
            FAILED(settings->put_MultipleInstances(TASK_INSTANCES_IGNORE_NEW))) return;
        ComPtr<ITriggerCollection> triggers;
        ComPtr<ITrigger> trigger;
        ComPtr<ILogonTrigger> logon;
        if (FAILED(task->get_Triggers(&triggers)) ||
            FAILED(triggers->Create(TASK_TRIGGER_LOGON,&trigger)) ||
            FAILED(trigger.As(&logon)) || FAILED(logon->put_UserId(_bstr_t(sid.c_str())))) return;
        ComPtr<IActionCollection> actions;
        ComPtr<IAction> action;
        ComPtr<IExecAction> run;
        if (FAILED(task->get_Actions(&actions)) || FAILED(actions->Create(TASK_ACTION_EXEC,&action)) ||
            FAILED(action.As(&run)) || FAILED(run->put_Path(_bstr_t(executable.c_str()))) ||
            FAILED(run->put_Arguments(_bstr_t(L"--early-start")))) return;
        ComPtr<IRegisteredTask> registered;
        folder->RegisterTaskDefinition(name,task.Get(),TASK_CREATE,_variant_t(sid.c_str()),empty,
                                       TASK_LOGON_INTERACTIVE_TOKEN,empty,&registered);
    } catch (const _com_error&) {
        // The Windows Run entry is still available.
    }
}
}
