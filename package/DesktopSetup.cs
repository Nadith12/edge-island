using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using Windows.Management.Deployment;

[assembly: AssemblyTitle("Edge Island Setup")]
[assembly: AssemblyDescription("Edge Island Setup")]
[assembly: AssemblyProduct("Edge Island")]
[assembly: AssemblyInformationalVersion("1.3.0")]

internal static class DesktopSetup
{
    const string Version = "1.3.0";
    const string PackageName = "EdgeIsland.Desktop";
    const string Publisher = "CN=Edge Island, OID.2.25.9223372036854775807=1";
    static readonly string LocalPrograms = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Programs");
    static readonly string Folder = Path.Combine(LocalPrograms, "Edge Island");
    static readonly string App = Path.Combine(Folder, "EdgeIsland.exe");
    static readonly string Access = Path.Combine(Folder, "NotificationAccess.exe");
    static readonly string LogPath = Path.Combine(Path.GetTempPath(), "EdgeIslandSetup.log");

    static void Log(string message)
    {
        try { File.AppendAllText(LogPath, DateTime.Now.ToString("s") + " " + message + "\r\n"); }
        catch { }
    }

    [DllImport("api-ms-win-appmodel-runtime-l1-1-3.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    static extern int GetPackagePathByFullName2(string name, int pathType, ref uint length, StringBuilder path);
    [DllImport("api-ms-win-appmodel-runtime-l1-1-3.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    static extern int GetPackageFamilyName(IntPtr process, ref uint length, StringBuilder name);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern IntPtr FindWindow(string windowClass, string title);
    [DllImport("user32.dll")]
    static extern uint GetWindowThreadProcessId(IntPtr window, out int process);
    [DllImport("user32.dll")]
    static extern bool PostMessage(IntPtr window, uint message, IntPtr w, IntPtr l);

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
            using (var process = Process.GetProcessById(id))
            {
                uint size = 256;
                var family = new StringBuilder(256);
                bool ours = GetPackageFamilyName(process.Handle, ref size, family) == 0;
                string executable = null;
                try { executable = process.MainModule.FileName; } catch { }
                if (!ours && !String.Equals(executable, App, StringComparison.OrdinalIgnoreCase))
                    throw new InvalidOperationException(
                        "Exit the running portable Edge Island, then open Setup again.");
                PostMessage(dock, 0x10, IntPtr.Zero, IntPtr.Zero);
            }
        }

        // The tray guard can keep a second copy alive. Stop every process that is
        // genuinely running this installation; a portable copy is left alone.
        var deadline = DateTime.UtcNow.AddSeconds(12);
        do
        {
            bool found = false;
            foreach (var process in Process.GetProcessesByName("EdgeIsland"))
            {
                try
                {
                    string executable = process.MainModule.FileName;
                    if (!String.Equals(executable, App, StringComparison.OrdinalIgnoreCase)) continue;
                    found = true;
                    process.Kill();
                    process.WaitForExit(3000);
                }
                catch (Exception)
                {
                    // The process may already be exiting or its module may be denied.
                }
            }
            if (!found) return;
            Thread.Sleep(250);
        }
        while (DateTime.UtcNow < deadline);

        foreach (var process in Process.GetProcessesByName("EdgeIsland"))
        {
            try
            {
                if (String.Equals(process.MainModule.FileName, App, StringComparison.OrdinalIgnoreCase))
                    throw new IOException("Edge Island is still running. Open Setup again after it exits.");
            }
            catch (IOException) { throw; }
            catch (Exception) { }
        }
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

            try
            {
                var result = manager.AddPackageByUriAsync(new Uri(temporary), options)
                    .AsTask().GetAwaiter().GetResult();
                if (result.ExtendedErrorCode != null && result.ExtendedErrorCode.HResult != 0)
                    throw new InvalidOperationException(result.ErrorText, result.ExtendedErrorCode);
            }
            catch (Exception)
            {
                // Replace an older full/partial package with this sparse identity
                // package. Both removal and registration are per-user; no elevation.
                foreach (var package in manager.FindPackagesForUser(String.Empty))
                {
                    if (package.Id.Name != PackageName || package.Id.Publisher != Publisher) continue;
                    try
                    {
                        manager.RemovePackageAsync(package.Id.FullName)
                            .AsTask().GetAwaiter().GetResult();
                    }
                    catch (Exception) { }
                }
                var result = manager.AddPackageByUriAsync(new Uri(temporary), options)
                    .AsTask().GetAwaiter().GetResult();
                if (result.ExtendedErrorCode != null && result.ExtendedErrorCode.HResult != 0)
                    throw new InvalidOperationException(result.ErrorText, result.ExtendedErrorCode);
            }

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
        Directory.CreateDirectory(LocalPrograms);
        string stage = Path.Combine(LocalPrograms, ".EdgeIsland-stage-" + Guid.NewGuid().ToString("N"));
        string backup = Path.Combine(LocalPrograms, ".EdgeIsland-previous-" + Guid.NewGuid().ToString("N"));
        bool movedOld = false;
        try
        {
            Directory.CreateDirectory(Path.Combine(stage, "Assets"));
            Write(Path.Combine(stage, "EdgeIsland.exe"), Payload("EdgeIsland.exe"));
            Write(Path.Combine(stage, "NotificationAccess.exe"), Payload("NotificationAccess.exe"));
            Write(Path.Combine(stage, "EdgeIsland.ico"), Payload("EdgeIsland.ico"));
            foreach (var image in new[] { "Island44.png", "Island150.png", "Store.png" })
                Write(Path.Combine(stage, "Assets", image), Payload(image));

            // Complete staging before touching the working installation. If a copy
            // fails, the old install remains untouched and the stage is removed.
            CloseRunningCopy();
            if (Directory.Exists(Folder))
            {
                Directory.Move(Folder, backup);
                movedOld = true;
            }
            try
            {
                Directory.Move(stage, Folder);
            }
            catch
            {
                if (movedOld && !Directory.Exists(Folder) && Directory.Exists(backup))
                    Directory.Move(backup, Folder);
                throw;
            }
            movedOld = false;
            try { if (Directory.Exists(backup)) Directory.Delete(backup, true); }
            catch { }

            bool notifications = true;
            string notificationError = null;
            try { RegisterPackage(); }
            catch (Exception error) { notifications = false; notificationError = error.Message; }

            DesktopShortcut();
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
            Process.Start(new ProcessStartInfo(App) { WorkingDirectory = Folder, UseShellExecute = false });
        }
        catch
        {
            if (movedOld && !Directory.Exists(Folder) && Directory.Exists(backup))
                Directory.Move(backup, Folder);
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
            if (package.Id.Name != PackageName || package.Id.Publisher != Publisher) continue;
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
        CloseRunningCopy();
        RemovePackage();
        RemoveStartup();
        try
        {
            string shortcut = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), "Edge Island.lnk");
            if (File.Exists(shortcut)) File.Delete(shortcut);
        }
        catch { }
        if (Directory.Exists(Folder)) Directory.Delete(Folder, true);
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
