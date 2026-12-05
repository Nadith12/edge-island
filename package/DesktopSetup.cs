using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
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

internal static class DesktopSetup
{
    const string Family = "EdgeIsland.Desktop_ffcw8jxm42ek2";
    const string Identity = "EdgeIsland.Desktop_1.2.0.0_x64__ffcw8jxm42ek2";
    static readonly string Folder = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Programs", "Edge Island");
    static readonly string App = Path.Combine(Folder, "EdgeIsland.exe");

    [DllImport("api-ms-win-appmodel-runtime-l1-1-3.dll", CharSet=CharSet.Unicode, ExactSpelling=true)]
    static extern int GetPackagePathByFullName2(string name, int pathType, ref uint length, StringBuilder path);
    [DllImport("api-ms-win-appmodel-runtime-l1-1-3.dll", CharSet=CharSet.Unicode, ExactSpelling=true)]
    static extern int GetPackageFamilyName(IntPtr process, ref uint length, StringBuilder name);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    static extern IntPtr FindWindow(string windowClass, string title);
    [DllImport("user32.dll")]
    static extern uint GetWindowThreadProcessId(IntPtr window, out int process);
    [DllImport("user32.dll")]
    static extern bool PostMessage(IntPtr window, uint message, IntPtr w, IntPtr l);

    static bool Registered()
    {
        uint length = 0;
        if (GetPackagePathByFullName2(Identity, 5, ref length, null) != 122 || length == 0) return false;
        var path = new StringBuilder((int)length);
        return GetPackagePathByFullName2(Identity, 5, ref length, path) == 0 &&
            String.Equals(path.ToString().TrimEnd('\\'), Folder, StringComparison.OrdinalIgnoreCase);
    }

    static byte[] Payload(string name)
    {
        using (var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream(name))
        using (var copy = new MemoryStream()) { stream.CopyTo(copy); return copy.ToArray(); }
    }

    static bool Matches(string path, byte[] bytes)
    {
        if (!File.Exists(path) || new FileInfo(path).Length != bytes.Length) return false;
        using (var hash = SHA256.Create())
        using (var file = File.OpenRead(path))
            return Convert.ToBase64String(hash.ComputeHash(file)) == Convert.ToBase64String(hash.ComputeHash(bytes));
    }

    static void Put(string path, byte[] bytes)
    {
        if (Matches(path, bytes)) return;
        string temporary = Path.Combine(Path.GetDirectoryName(path), Guid.NewGuid().ToString("N") + ".tmp");
        try {
            File.WriteAllBytes(temporary, bytes);
            if (File.Exists(path)) File.Replace(temporary, path, null); else File.Move(temporary, path);
        } finally { if (File.Exists(temporary)) File.Delete(temporary); }
    }

    static void CloseRunningCopy()
    {
        var dock = FindWindow("EdgeIsland.Native", "Edge Island Taskbar");
        if (dock == IntPtr.Zero) return;
        int id; GetWindowThreadProcessId(dock, out id);
        using (var process = Process.GetProcessById(id)) {
            uint size = 256;
            var family = new StringBuilder(256);
            bool ours = GetPackageFamilyName(process.Handle, ref size, family) == 0 && family.ToString() == Family;
            if (!ours && !String.Equals(process.MainModule.FileName, App, StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("Exit the running portable Edge Island, then open Setup again.");
            PostMessage(dock, 0x10, IntPtr.Zero, IntPtr.Zero);
            if (!process.WaitForExit(10000)) throw new IOException("Edge Island is still closing. Open Setup again in a moment.");
        }
    }

    static int RegisterEmbeddedPackage()
    {
        string temporary = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles),
            "EdgeIslandRegistration-" + Guid.NewGuid().ToString("N") + ".msix");
        try {
            using (var file = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None)) {
                var bytes = Payload("Identity.msix");
                file.Write(bytes, 0, bytes.Length);
            }
            var options = new AddPackageOptions { AllowUnsigned = true, ExternalLocationUri = new Uri(Folder + Path.DirectorySeparatorChar) };
            var result = new PackageManager().AddPackageByUriAsync(new Uri(temporary), options).AsTask().GetAwaiter().GetResult();
            if (result.ExtendedErrorCode != null && result.ExtendedErrorCode.HResult != 0)
                throw new InvalidOperationException(result.ErrorText, result.ExtendedErrorCode);
            return 0;
        } finally { if (File.Exists(temporary)) File.Delete(temporary); }
    }

    static void Register()
    {
        var info = new ProcessStartInfo {
            FileName = Assembly.GetExecutingAssembly().Location, Arguments = "--register",
            UseShellExecute = true, Verb = "runas"
        };
        using (var registration = Process.Start(info)) {
            registration.WaitForExit();
            if (registration.ExitCode != 0 || !Registered())
                throw new InvalidOperationException("Windows could not register Edge Island for this account. Windows must approve the initial installation.");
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

    [STAThread]
    static int Main(string[] args)
    {
        if (args.Length == 1 && args[0] == "--register") {
            try { return RegisterEmbeddedPackage(); }
            catch (Exception e) { MessageBox.Show(e.Message, "Edge Island Setup"); return 1; }
        }
        bool first;
        using (var single = new Mutex(true, @"Local\EdgeIsland.DesktopSetup", out first)) {
            if (!first) return 1;
            try {
                var binary = Payload("EdgeIsland.exe");
                bool needsRegistration = !Registered();
                if (needsRegistration || !Matches(App, binary)) CloseRunningCopy();
                Directory.CreateDirectory(Folder);
                Directory.CreateDirectory(Path.Combine(Folder, "Assets"));
                Put(App, binary);
                Put(Path.Combine(Folder, "EdgeIsland.ico"), Payload("EdgeIsland.ico"));
                foreach (var image in new[] {"Island44.png", "Island150.png", "Store.png"})
                    Put(Path.Combine(Folder, "Assets", image), Payload(image));
                if (needsRegistration) Register();
                DesktopShortcut();
                Process.Start(new ProcessStartInfo(App) {WorkingDirectory=Folder, UseShellExecute=false});
                return 0;
            } catch (Win32Exception e) {
                if (e.NativeErrorCode == 1223) return 1223;
                MessageBox.Show(e.Message, "Edge Island setup", MessageBoxButtons.OK, MessageBoxIcon.Error);
            } catch (Exception e) {
                MessageBox.Show(e.Message, "Edge Island setup", MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
            return 1;
        }
    }
}
