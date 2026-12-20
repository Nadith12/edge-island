using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using Windows.Management.Deployment;

[assembly: AssemblyTitle("Edge Island Setup")]
[assembly: AssemblyDescription("Edge Island Setup")]
[assembly: AssemblyProduct("Edge Island")]
[assembly: AssemblyInformationalVersion("1.5.10")]
[assembly: AssemblyFileVersion("1.5.10.0")]

internal static class DesktopSetup
{
    const string PackageName = "EdgeIsland.Desktop";
    static readonly string LocalPrograms = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Programs");
    static readonly string Folder = Path.Combine(LocalPrograms, "Edge Island");
    static readonly string App = Path.Combine(Folder, "EdgeIsland.exe");
    // The retired standalone player. Only this folder and its Start-menu
    // shortcut are removed; the Brave profile and music.ini in
    // %LOCALAPPDATA%\EdgeIsland\music are the player's state and stay.
    static readonly string LegacyMusicFolder = Path.Combine(LocalPrograms, "Edge Island Music");
    static readonly string LegacyMusicApp = Path.Combine(LegacyMusicFolder, "EdgeIslandMusic.exe");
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

    static void ExtractMedia(string stage)
    {
        string expected = Encoding.ASCII.GetString(Payload("MediaRuntime.zip.sha256"));
        using (var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("MediaRuntime.zip"))
        using (var sha = SHA256.Create())
        {
            if (stream == null || BitConverter.ToString(sha.ComputeHash(stream)).Replace("-", "") != expected)
                throw new InvalidDataException("The media package failed its integrity check.");
            stream.Position = 0;
            using (var archive = new ZipArchive(stream, ZipArchiveMode.Read))
            {
                foreach (ZipArchiveEntry entry in archive.Entries)
                {
                    string path = Path.GetFullPath(Path.Combine(stage, entry.FullName));
                    if (!path.StartsWith(Path.Combine(stage, "vlc") + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase) &&
                        !path.StartsWith(Path.Combine(stage, "tools") + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase))
                        throw new InvalidDataException("Unexpected media file path.");
                    Directory.CreateDirectory(Path.GetDirectoryName(path));
                    using (var input = entry.Open())
                    using (var output = new FileStream(path, FileMode.CreateNew, FileAccess.Write))
                    {
                        input.CopyTo(output);
                        if (output.Length != entry.Length) throw new InvalidDataException("Incomplete media file.");
                    }
                }
            }
        }
    }

    // Scanners can hold a freshly written executable briefly. Retry only
    // sharing violations for which the original names are still intact.
    static void ReplaceFile(string source, string target, string backup)
    {
        for (int attempt = 0; ; ++attempt)
        {
            try
            {
                File.Replace(source, target, backup);
                return;
            }
            catch (IOException error)
            {
                int code = error.HResult & 0xffff;
                if (attempt >= 5 || (code != 32 && code != 33 && code != 1175) ||
                    !File.Exists(source) || !File.Exists(target) || File.Exists(backup))
                    throw new IOException("Could not replace " + target + ". " + error.Message, error);
                Thread.Sleep(100 * (attempt + 1));
            }
        }
    }

    // A detached Brave child can keep the installation directory as its
    // working directory. Replace the app's own files without renaming that
    // directory. Put the new executable in place only after its dependencies.
    static void UpgradeFiles(string stage, string destination, string backup, Stack<string> installed)
    {
        var files = new List<string>(Directory.GetFiles(stage, "*", SearchOption.AllDirectories));
        string exe = Path.Combine(stage, "EdgeIsland.exe");
        files.Remove(exe);
        files.Add(exe);
        foreach (string file in files)
        {
            string relative = file.Substring(stage.Length + 1);
            string path = Path.Combine(destination, relative);
            string previous = Path.Combine(backup, relative);
            string directory = Path.GetDirectoryName(path);
            for (string parent = directory; parent.Length >= destination.Length; parent = Path.GetDirectoryName(parent))
            {
                if (Directory.Exists(parent) && (File.GetAttributes(parent) & FileAttributes.ReparsePoint) != 0)
                    throw new IOException("The installation contains a redirected directory.");
            }
            Directory.CreateDirectory(directory);
            if (File.Exists(path))
            {
                Directory.CreateDirectory(Path.GetDirectoryName(previous));
                ReplaceFile(file, path, previous);
            }
            else File.Move(file, path);
            installed.Push(relative);
        }
    }

    static void RestoreFiles(string destination, string backup, Stack<string> installed)
    {
        Exception failure = null;
        while (installed.Count > 0)
        {
            string relative = installed.Pop();
            string path = Path.Combine(destination, relative);
            string previous = Path.Combine(backup, relative);
            try
            {
                if (File.Exists(previous)) ReplaceFile(previous, path, null);
                else File.Delete(path);
            }
            catch (Exception error)
            {
                if (failure == null) failure = error;
                Log("Unable to roll back " + path + ": " + error);
            }
        }
        if (failure != null) throw new IOException("Some files could not be restored. Backup: " + backup, failure);
    }

    static void CloseLegacyMusic()
    {
        foreach (var process in Process.GetProcessesByName("EdgeIslandMusic"))
        {
            try
            {
                bool ours = false;
                try
                {
                    string module = process.MainModule.FileName;
                    ours = String.Equals(module, LegacyMusicApp, StringComparison.OrdinalIgnoreCase) ||
                           module.StartsWith(LegacyMusicFolder + Path.DirectorySeparatorChar,
                                             StringComparison.OrdinalIgnoreCase);
                }
                catch (Exception) { }
                if (!ours) continue;
                try { process.CloseMainWindow(); } catch (Exception) { }
                if (!process.WaitForExit(3000)) process.Kill();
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
    }

    static void RemoveLegacyMusic()
    {
        try
        {
            if (Directory.Exists(LegacyMusicFolder)) Directory.Delete(LegacyMusicFolder, true);
        }
        catch (Exception) { }
        try
        {
            string shortcut = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.StartMenu),
                "Programs", "Edge Island Music.lnk");
            if (File.Exists(shortcut)) File.Delete(shortcut);
        }
        catch (Exception) { }
    }

    static void CloseRunningCopy()
    {
        // The app and the taskbar guard share the same executable. Killing
        // both would remove the only process able to restore Explorer. The
        // guard exits first. The app may still be finishing library reads
        // on both sites or draining a download before it releases the EXE.
        var elapsed = Stopwatch.StartNew();
        int requested = 0;
        do
        {
            var dock = FindWindow("EdgeIsland.Native", "Edge Island Taskbar");
            if (dock != IntPtr.Zero)
            {
                int id;
                GetWindowThreadProcessId(dock, out id);
                if (id != 0 && id != requested)
                {
                    try
                    {
                        using (var process = Process.GetProcessById(id))
                        {
                            if (!IsInstalledProcess(process))
                                throw new InvalidOperationException(
                                    "Exit the running portable Edge Island, then open Setup again.");
                            if (PostMessage(dock, 0x10, IntPtr.Zero, IntPtr.Zero)) requested = id;
                        }
                    }
                    catch (ArgumentException) { } // The app exited during the lookup.
                }
            }
            if (!AnyInstalledProcess()) return;
            Thread.Sleep(250);
        } while (elapsed.Elapsed < TimeSpan.FromSeconds(90));

        if (AnyInstalledProcess())
            throw new IOException("Edge Island is still running. Exit it from the clock menu and try Setup again.");
    }

    static void DesktopShortcut(string path)
    {
        dynamic shell = Activator.CreateInstance(Type.GetTypeFromProgID("WScript.Shell"));
        dynamic shortcut = shell.CreateShortcut(path);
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
        bool newFolder = false;
        bool restartPrevious = false;
        var installed = new Stack<string>();
        string shortcut = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory),
                                       "Edge Island.lnk");
        byte[] priorShortcut = File.Exists(shortcut) ? File.ReadAllBytes(shortcut) : null;
        bool shortcutTouched = false;
        try
        {
            Step("Creating the staging folder", () => Directory.CreateDirectory(Path.Combine(stage, "Assets")));
            Step("Copying EdgeIsland.exe", () => Write(Path.Combine(stage, "EdgeIsland.exe"), Payload("EdgeIsland.exe")));
            Step("Copying the application icon", () =>
                Write(Path.Combine(stage, "EdgeIsland.ico"), Payload("EdgeIsland.ico")));
            foreach (var image in new[] { "Island44.png", "Island150.png", "Store.png" })
                Step("Copying " + image, () => Write(Path.Combine(stage, "Assets", image), Payload(image)));
            Step("Preparing the video player and playlist downloader", () => ExtractMedia(stage));

            // Complete staging before touching the working installation. If a copy
            // fails, the old install remains untouched and the stage is removed.
            restartPrevious = AnyInstalledProcess();
            Step("Stopping the running copy of Edge Island", CloseRunningCopy);
            // The old music app owned the same Brave profile. Stop it before the
            // new single-exe player starts so two browsers cannot share the
            // profile and the old tray icon cannot linger.
            Step("Stopping the retired music player", CloseLegacyMusic);
            if (Directory.Exists(Folder))
            {
                Step("Updating Edge Island", () => UpgradeFiles(stage, Folder, backup, installed));
            }
            else
            {
                Step("Installing Edge Island", () => Directory.Move(stage, Folder));
                newFolder = true;
            }

            shortcutTouched = true;
            Step("Creating the desktop shortcut", () => DesktopShortcut(shortcut));
            Process launched = null;
            Step("Starting Edge Island", () =>
            {
                launched = Process.Start(new ProcessStartInfo(App) { WorkingDirectory = Folder, UseShellExecute = false });
            });
            // This is an ordinary per-user launch; no package activation forwards it.
            using (launched)
            {
                if (launched == null || launched.WaitForExit(5000))
                    throw new IOException("Edge Island exited during startup.");
            }

            // The installation has succeeded. The backup is no longer the rollback
            // point; remove it only now so shortcut or launch failures can restore it.
            installed.Clear();
            newFolder = false;
            restartPrevious = false;
            shortcutTouched = false;
            // Preserve the old player's files and package identity if an
            // upgrade rolls back before the new executable starts.
            RemoveLegacyMusic();
            try { RemovePackage(); } catch { }
            try { if (Directory.Exists(backup)) Directory.Delete(backup, true); }
            catch { }
        }
        catch
        {
            try
            {
                if (newFolder) Directory.Delete(Folder, true);
                RestoreFiles(Folder, backup, installed);
                if (Directory.Exists(backup)) Directory.Delete(backup, true);
                if (restartPrevious && File.Exists(App) && !AnyInstalledProcess())
                    Process.Start(new ProcessStartInfo(App) { WorkingDirectory = Folder, UseShellExecute = false });
            }
            catch (Exception e) { Log("Previous installation preserved at " + backup + ": " + e); }
            if (shortcutTouched)
            {
                try
                {
                    if (priorShortcut != null) File.WriteAllBytes(shortcut, priorShortcut);
                    else File.Delete(shortcut);
                }
                catch (Exception e) { Log("Unable to restore desktop shortcut: " + e); }
            }
            throw;
        }
        finally
        {
            try { if (Directory.Exists(stage)) Directory.Delete(stage, true); }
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
        try
        {
            dynamic service = Activator.CreateInstance(Type.GetTypeFromProgID("Schedule.Service"));
            service.Connect();
            using (var identity = System.Security.Principal.WindowsIdentity.GetCurrent())
                service.GetFolder(@"\").DeleteTask("Edge Island - " + identity.User.Value, 0);
        }
        catch (COMException) { } // Task Scheduler may be unavailable or the task already removed.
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
        Step("Stopping the retired music player", CloseLegacyMusic);
        Step("Removing the retired music player", RemoveLegacyMusic);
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
