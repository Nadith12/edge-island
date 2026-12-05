#include <windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Notifications.Management.h>
#include <winrt/Windows.UI.ViewManagement.h>

using namespace winrt;
using namespace Windows::ApplicationModel::Core;
using namespace Windows::UI::Core;
using namespace Windows::UI::Notifications::Management;

struct ConsentView : implements<ConsentView,IFrameworkViewSource,IFrameworkView> {
    IFrameworkView CreateView() {return *this;}
    void Initialize(CoreApplicationView const&) {}
    void SetWindow(CoreWindow const&) {}
    void Load(hstring const&) {}
    void Uninitialize() {}
    static fire_and_forget request() {
        try {co_await UserNotificationListener::Current().RequestAccessAsync();} catch(hresult_error const&) {}
        CoreApplication::Exit();
    }
    void Run() {
        using Windows::UI::ViewManagement::ApplicationView;
        using Windows::UI::ViewManagement::ApplicationViewWindowingMode;
        ApplicationView::PreferredLaunchViewSize({420,220});
        ApplicationView::PreferredLaunchWindowingMode(ApplicationViewWindowingMode::PreferredLaunchViewSize);
        auto window=CoreWindow::GetForCurrentThread();
        window.Activate();
        auto dispatcher=window.Dispatcher();
        dispatcher.RunAsync(CoreDispatcherPriority::Normal,[]{request();});
        dispatcher.ProcessEvents(CoreProcessEventsOption::ProcessUntilQuit);
    }
};
int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR,int) {
    init_apartment();
    CoreApplication::Run(make<ConsentView>());
    return 0;
}
