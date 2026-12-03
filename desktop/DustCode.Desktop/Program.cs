using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using DustCode.Desktop.Native;
using DustCode.Desktop.Services;
using DustCode.Desktop.Views;

namespace DustCode.Desktop;

public static class Program
{
    private const int AttachParentProcess = -1;

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool AttachConsole(int dwProcessId);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr GetStdHandle(int nStdHandle);

    private const int StdOutputHandle = -11;

    private static void EnsureConsoleForCli()
    {
        // If stdout is already redirected (e.g. PowerShell capture or CI), Console.Out works directly.
        // Otherwise attach to the parent console so interactive terminal invocations print cleanly.
        try
        {
            if (!Console.IsOutputRedirected)
            {
                IntPtr handle = GetStdHandle(StdOutputHandle);
                if (handle == IntPtr.Zero || handle == new IntPtr(-1))
                {
                    AttachConsole(AttachParentProcess);
                }
            }
        }
        catch
        {
            // Ignore when launched without a parent console.
        }
    }

    [STAThread]
    public static int Main(string[] args)
    {
        if (args.Length > 0)
        {
            string first = args[0].Trim();
            if (first is "--version" or "-v" or "version")
            {
                EnsureConsoleForCli();
                string nativeVer = "unknown";
                try { nativeVer = NativeBridge.GetVersion(); } catch { }
                Console.WriteLine($"DustCode Desktop 2.3.0 (Native C++20 Core {nativeVer})");
                Console.Out.Flush();
                return 0;
            }

            if (first is "--help" or "-h" or "help")
            {
                EnsureConsoleForCli();
                Console.WriteLine("DustCode Desktop 2.3.0 - Native C++20 & C# Coding Agent for Dust.tt");
                Console.WriteLine();
                Console.WriteLine("Usage:");
                Console.WriteLine("  dustcode.exe [project-folder]   Launch the DustCode Desktop UI");
                Console.WriteLine("  dustcode.exe --version          Print version and native core version");
                Console.WriteLine("  dustcode.exe --help             Show this help text");
                Console.WriteLine("  dustcode.exe --self-test        Run standalone C#/C++ integration & UI self-tests");
                Console.Out.Flush();
                return 0;
            }

            if (first is "--self-test")
            {
                EnsureConsoleForCli();
                int code = SelfTestRunner.RunAll();
                Console.Out.Flush();
                Console.Error.Flush();
                return code;
            }
        }

        string? initialWorkdir = null;
        if (args.Length > 0 && Directory.Exists(args[0]))
        {
            initialWorkdir = Path.GetFullPath(args[0]);
        }

        var app = new App();
        app.InitializeComponent();
        app.DispatcherUnhandledException += (_, e) =>
        {
            MessageBox.Show(
                $"DustCode encountered an unexpected error:\n\n{e.Exception.Message}",
                "DustCode Desktop",
                MessageBoxButton.OK,
                MessageBoxImage.Error);
            e.Handled = true;
        };

        var mainWindow = new MainWindow(initialWorkdir);
        return app.Run(mainWindow);
    }
}
