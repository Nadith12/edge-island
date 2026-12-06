using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Forms;
using Windows.Management.Deployment;

[assembly: AssemblyTitle("Edge Island Setup")]
[assembly: AssemblyDescription("Edge Island Setup")]
[assembly: AssemblyProduct("Edge Island")]
[assembly: AssemblyInformationalVersion("1.3.3")]
[assembly: AssemblyFileVersion("1.3.3.0")]

internal static class DesktopSetup
{
    const string PackageName = "EdgeIsland.Desktop";
    const string Publisher = "CN=Edge Island, OID.2.25.9223372036854775807=1";
    static readonly string LocalPrograms = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Programs");
    static readonly string Folder = Path.Combine(LocalPrograms, "Edge Island");
    static readonly string App = Path.Combine(Folder, "EdgeIsland.exe");
    static readonly string LogPath = Path.Combine(Path.GetTempPath(), "EdgeIslandSetup.log");

    static void Log(string message)
    {
        try { File.AppendAllText(LogPath, DateTime.Now.ToString("s") + " " + message + "\r\n"); }
        catch { }
    }

    static void Step(string name, Action action)
    {
        try { action(); }
        catch (Exception error)
        {
            throw new IOException(name + " failed: " + error.Message, error);
        }
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern IntPtr FindWindow(string windowClass, string title);
    [DllImport("user32.dll")]
    static extern uint GetWindowThreadProcessId(IntPtr window, out int process);
    [DllImport("user32.dll")]
    static extern bool PostMessage(IntPtr window, uint message, IntPtr w, IntPtr l);

    static bool IsInstalledProcess(Process process)
    {
        try
        {
            return String.Equals(process.MainModule.FileName, App, StringComparison.OrdinalIgnoreCase);
        }
        catch (Exception)
        {
            return false;
        }
    }

    static bool AnyInstalledProcess()
    {
        foreach (var process in Process.GetProcessesByName("EdgeIsland"))
        {
            try
            {
                if (IsInstalledProcess(process)) return true;
            }
            finally
            {
                process.Dispose();
            }
        }
        return false;
    }

    static string RegisteredFamily()
    {
        var manager = new PackageManager();
        foreach (var package in manager.FindPackagesForUser(String.Empty))
        {
            if (package.Id.Name != PackageName || package.Id.Publisher != Publisher) continue;
            try
            {
                if (String.Equals(package.InstalledLocation.Path.TrimEnd('\\'), Folder,
                        StringComparison.OrdinalIgnoreCase))
                    return package.Id.FamilyName;
            }
            catch (Exception) { }
        }
        return null;
    }

    static byte[] Payload(string name)
    {
        using (var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream(name))
        {
            if (stream == null) throw new InvalidOperationException("Installer payload is missing: " + name);
            using (var copy = new MemoryStream()) { stream.CopyTo(copy); return copy.ToArray(); }
        }
    }

    static void Write(string path, byte[] bytes)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path));
        File.WriteAllBytes(path, bytes);
    }

    static void CloseRunningCopy()
    {
        var dock = FindWindow("EdgeIsland.Native", "Edge Island Taskbar");
        if (dock != IntPtr.Zero)
        {
            int id;
            GetWindowThreadProcessId(dock, out id);
            bool ours = false;
            try
            {
                using (var process = Process.GetProcessById(id)) ours = IsInstalledProcess(process);
            }
            catch (Exception) { }
            if (!ours)
                throw new InvalidOperationException(
                    "Exit the running portable Edge Island, then open Setup again.");
            PostMessage(dock, 0x10, IntPtr.Zero, IntPtr.Zero);
        }

        // Give the app's own WM_CLOSE path time to restore the Windows taskbar
        // and stop its guard. Only then fall back to terminating the copies that
        // are genuinely running this installation.
        var gracefulUntil = DateTime.UtcNow.AddSeconds(6);
        while (DateTime.UtcNow < gracefulUntil)
        {
            if (!AnyInstalledProcess()) return;
            Thread.Sleep(150);
        }

        var deadline = DateTime.UtcNow.AddSeconds(12);
        do
        {
            bool found = false;
            foreach (var process in Process.GetProcessesByName("EdgeIsland"))
            {
                try
                {
                    if (!IsInstalledProcess(process)) continue;
                    found = true;
                    process.Kill();
                    process.WaitForExit(3000);
                }
                catch (Exception)
                {
                    // The process may already be exiting or its module may be denied.
                }
                finally
                {
                    process.Dispose();
                }
            }
            if (!found) return;
            Thread.Sleep(250);
        }
        while (DateTime.UtcNow < deadline);

        if (AnyInstalledProcess())
            throw new IOException("Edge Island is still running. Open Setup again after it exits.");
    }

    static void RegisterPackage()
    {
        var manager = new PackageManager();
        string temporary = Path.Combine(Path.GetTempPath(),
            "EdgeIslandIdentity-" + Guid.NewGuid().ToString("N") + ".msix");
        try
        {
            var bytes = Payload("Identity.msix");
            using (var file = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                file.Write(bytes, 0, bytes.Length);

            var options = new AddPackageOptions {
                AllowUnsigned = false,
                ExternalLocationUri = new Uri(Folder + Path.DirectorySeparatorChar)
            };
            var result = manager.AddPackageByUriAsync(new Uri(temporary), options)
                .AsTask().GetAwaiter().GetResult();
            if (result.ExtendedErrorCode != null && result.ExtendedErrorCode.HResult != 0)
                throw new InvalidOperationException(result.ErrorText, result.ExtendedErrorCode);

            string family = RegisteredFamily();
            if (family == null)
                throw new InvalidOperationException(
                    "Windows registered Edge Island files but did not attach notification identity.");
            // A direct launch has no package identity; use this AUMID to hand the
            // launch to the registered package when notification identity is on.
            File.WriteAllText(Path.Combine(Folder, "package-aumid.txt"), family + "!Desktop");
        }
        finally
        {
            if (File.Exists(temporary)) File.Delete(temporary);
        }
    }

    static void DesktopShortcut()
    {
        string desktop = Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory);
        dynamic shell = Activator.CreateInstance(Type.GetTypeFromProgID("WScript.Shell"));
        dynamic shortcut = shell.CreateShortcut(Path.Combine(desktop, "Edge Island.lnk"));
        shortcut.TargetPath = App;
        shortcut.WorkingDirectory = Folder;
        shortcut.IconLocation = Path.Combine(Folder, "EdgeIsland.ico") + ",0";
        shortcut.Description = "Open Edge Island";
        shortcut.Save();
    }

    static void Install()
    {
        Step("Creating the Programs folder", () => Directory.CreateDirectory(LocalPrograms));
        string stage = Path.Combine(LocalPrograms, ".EdgeIsland-stage-" + Guid.NewGuid().ToString("N"));
        string backup = Path.Combine(LocalPrograms, ".EdgeIsland-previous-" + Guid.NewGuid().ToString("N"));
        bool movedOld = false;
        bool swapped = false;
        bool packageTouched = false;
        bool hadPackage = false;
        try { hadPackage = RegisteredFamily() != null; }
        catch (Exception) { }
        try
        {
            Step("Creating the staging folder", () => Directory.CreateDirectory(Path.Combine(stage, "Assets")));
            Step("Copying EdgeIsland.exe", () => Write(Path.Combine(stage, "EdgeIsland.exe"), Payload("EdgeIsland.exe")));
            Step("Copying NotificationAccess.exe", () =>
                Write(Path.Combine(stage, "NotificationAccess.exe"), Payload("NotificationAccess.exe")));
            Step("Copying the application icon", () =>
                Write(Path.Combine(stage, "EdgeIsland.ico"), Payload("EdgeIsland.ico")));
            foreach (var image in new[] { "Island44.png", "Island150.png", "Store.png" })
                Step("Copying " + image, () => Write(Path.Combine(stage, "Assets", image), Payload(image)));

            // Complete staging before touching the working installation. If a copy
            // fails, the old install remains untouched and the stage is removed.
            Step("Stopping the running copy of Edge Island", CloseRunningCopy);
            if (Directory.Exists(Folder))
            {
                Step("Moving the previous installation aside", () =>
                {
                    Directory.Move(Folder, backup);
                    movedOld = true;
                });
            }
            Step("Swapping the new installation into place", () =>
            {
                Directory.Move(stage, Folder);
                swapped = true;
            });

            bool notifications = true;
            string notificationError = null;
            // Only a package created by this install belongs to the rollback
            // point. An upgrade must not remove the previous working identity
            // when a later shortcut or launch step fails.
            packageTouched = !hadPackage;
            try { RegisterPackage(); }
            catch (Exception error) { notifications = false; notificationError = error.Message; }

            Step("Creating the desktop shortcut", DesktopShortcut);
            if (!notifications)
            {
                try
                {
                    File.WriteAllText(Path.Combine(Folder, "notification-access.txt"),
                        "Windows did not enable notification access for this account.\r\n" +
                        "The app is installed and running; the Windows notification listener stays off.\r\n\r\n" +
                        notificationError);
                }
                catch { }
            }
            Process launched = null;
            Step("Starting Edge Island", () =>
            {
                launched = Process.Start(new ProcessStartInfo(App) { WorkingDirectory = Folder, UseShellExecute = false });
            });
            // A registered package forwards a direct launch and exits; the
            // packaged process is the one that must survive. Without an identity
            // the direct process itself must stay alive.
            if (launched == null || (launched.WaitForExit(5000) && !AnyInstalledProcess()))
                throw new IOException("Edge Island exited during startup.");

            // The installation has succeeded. The backup is no longer the rollback
            // point; remove it only now so shortcut or launch failures can restore it.
            swapped = false;
            movedOld = false;
            try { if (Directory.Exists(backup)) Directory.Delete(backup, true); }
            catch { }
        }
        catch
        {
            // A failure after registration must not leave a registered identity
            // pointing at the folder this rollback is about to delete.
            if (packageTouched)
            {
                try { RemovePackage(); }
                catch { }
            }
            // A failure after the directory swap must put the previous installation
            // back rather than leaving a new folder with no working shortcut.
            try
            {
                if (swapped && Directory.Exists(Folder)) Directory.Delete(Folder, true);
            }
            catch { }
            try
            {
                if (movedOld && !Directory.Exists(Folder) && Directory.Exists(backup))
                    Directory.Move(backup, Folder);
            }
            catch { }
            throw;
        }
        finally
        {
            try { if (Directory.Exists(stage)) Directory.Delete(stage, true); }
            catch { }
            try { if (!movedOld && Directory.Exists(backup)) Directory.Delete(backup, true); }
            catch { }
        }
    }

    static void RemovePackage()
    {
        var manager = new PackageManager();
        foreach (var package in manager.FindPackagesForUser(String.Empty))
        {
            if (package.Id.Name != PackageName) continue;
            var result = manager.RemovePackageAsync(package.Id.FullName)
                .AsTask().GetAwaiter().GetResult();
            if (result.ExtendedErrorCode != null && result.ExtendedErrorCode.HResult != 0)
                throw new InvalidOperationException(result.ErrorText, result.ExtendedErrorCode);
        }
    }

    static void RemoveStartup()
    {
        using (var run = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(
            @"Software\Microsoft\Windows\CurrentVersion\Run", true))
        {
            if (run != null) run.DeleteValue("Edge Island", false);
        }
        using (var approved = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(
            @"Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run", true))
        {
            if (approved != null) approved.DeleteValue("Edge Island", false);
        }
    }

    static void Uninstall()
    {
        Step("Stopping Edge Island", CloseRunningCopy);
        Step("Removing the notification identity", RemovePackage);
        Step("Removing the startup entry", RemoveStartup);
        try
        {
            string shortcut = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), "Edge Island.lnk");
            if (File.Exists(shortcut)) File.Delete(shortcut);
        }
        catch { }
        Step("Deleting the installed folder", () =>
        {
            if (Directory.Exists(Folder)) Directory.Delete(Folder, true);
        });
    }

    [STAThread]
    static int Main(string[] args)
    {
        if (args.Length == 1 && args[0] == "--register")
        {
            try { RegisterPackage(); return 0; }
            catch (Exception e) { Log("Registration failed: " + e); return 1; }
        }
        if (args.Length == 1 && args[0] == "--uninstall")
        {
            try { Uninstall(); return 0; }
            catch (Exception e)
            {
                Log("Uninstall failed: " + e);
                MessageBox.Show("Uninstall failed: " + e.Message, "Edge Island Setup",
                    MessageBoxButtons.OK, MessageBoxIcon.Error);
                return 1;
            }
        }

        bool first;
        using (var single = new Mutex(true, @"Local\EdgeIsland.DesktopSetup", out first))
        {
            if (!first) return 1;
            try
            {
                Install();
                return 0;
            }
            catch (Win32Exception e)
            {
                if (e.NativeErrorCode == 1223) return 1223;
                Log("Install failed: " + e);
                MessageBox.Show("Install failed: " + e.Message, "Edge Island setup",
                    MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
            catch (Exception e)
            {
                Log("Install failed: " + e);
                MessageBox.Show("Install failed: " + e.Message, "Edge Island setup",
                    MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
            return 1;
        }
    }
}
