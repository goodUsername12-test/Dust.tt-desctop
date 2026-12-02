using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text.Json;

namespace DustCode.Desktop.Native;

public sealed class NativeBridge : IDisposable
{
    private const string DllName = "dustcode_native";

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate void NativeEventCallback(IntPtr eventJsonUtf8, IntPtr userdata);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    private static extern IntPtr dc_version();

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    private static extern IntPtr dc_create(IntPtr configPathUtf8, IntPtr workdirUtf8);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    private static extern void dc_destroy(IntPtr handle);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    private static extern void dc_set_event_callback(IntPtr handle, NativeEventCallback? callback, IntPtr userdata);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    private static extern IntPtr dc_call_json(IntPtr handle, IntPtr commandJsonUtf8);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    private static extern void dc_free_string(IntPtr ptr);

    static NativeBridge()
    {
        NativeLibrary.SetDllImportResolver(typeof(NativeBridge).Assembly, ResolveNativeLibrary);
    }

    private static IntPtr ResolveNativeLibrary(string libraryName, Assembly assembly, DllImportSearchPath? searchPath)
    {
        if (!string.Equals(libraryName, DllName, StringComparison.OrdinalIgnoreCase))
        {
            return IntPtr.Zero;
        }

        string fileName = OperatingSystem.IsWindows() ? "dustcode_native.dll" : "libdustcode_native.so";
        var candidates = new List<string>();

        if (!string.IsNullOrEmpty(AppContext.BaseDirectory))
        {
            candidates.Add(Path.Combine(AppContext.BaseDirectory, fileName));
        }

        string? procPath = Environment.ProcessPath;
        if (!string.IsNullOrEmpty(procPath))
        {
            string? procDir = Path.GetDirectoryName(procPath);
            if (!string.IsNullOrEmpty(procDir))
            {
                candidates.Add(Path.Combine(procDir, fileName));
            }
        }

        foreach (string path in candidates)
        {
            if (File.Exists(path) && NativeLibrary.TryLoad(path, out IntPtr lib))
            {
                return lib;
            }
        }

        if (NativeLibrary.TryLoad(fileName, assembly, searchPath, out IntPtr fallback))
        {
            return fallback;
        }

        return IntPtr.Zero;
    }

    private IntPtr _handle;
    private readonly NativeEventCallback _pinnedCallback;
    private bool _disposed;
    private readonly object _disposeLock = new();

    public event Action<JsonElement>? NativeEventReceived;

    public static string GetVersion()
    {
        IntPtr ptr = dc_version();
        return Marshal.PtrToStringUTF8(ptr) ?? "unknown";
    }

    public NativeBridge(string? configPath = null, string? workdir = null)
    {
        IntPtr cfgPtr = configPath != null ? Marshal.StringToCoTaskMemUTF8(configPath) : IntPtr.Zero;
        IntPtr wdPtr = workdir != null ? Marshal.StringToCoTaskMemUTF8(workdir) : IntPtr.Zero;
        try
        {
            _handle = dc_create(cfgPtr, wdPtr);
        }
        finally
        {
            if (cfgPtr != IntPtr.Zero) Marshal.FreeCoTaskMem(cfgPtr);
            if (wdPtr != IntPtr.Zero) Marshal.FreeCoTaskMem(wdPtr);
        }

        if (_handle == IntPtr.Zero)
        {
            throw new InvalidOperationException("Failed to initialize DustCode native C++20 engine.");
        }

        _pinnedCallback = OnNativeEvent;
        dc_set_event_callback(_handle, _pinnedCallback, IntPtr.Zero);
    }

    private void OnNativeEvent(IntPtr eventJsonUtf8, IntPtr userdata)
    {
        if (eventJsonUtf8 == IntPtr.Zero) return;
        try
        {
            string? raw = Marshal.PtrToStringUTF8(eventJsonUtf8);
            if (string.IsNullOrEmpty(raw)) return;
            using JsonDocument doc = JsonDocument.Parse(raw);
            JsonElement cloned = doc.RootElement.Clone();
            NativeEventReceived?.Invoke(cloned);
        }
        catch
        {
            // Never allow managed exceptions to cross native C callback boundaries.
        }
    }

    public JsonElement CallSync(object commandPayload)
    {
        string json = JsonSerializer.Serialize(commandPayload);
        return CallRawSync(json);
    }

    public JsonElement CallRawSync(string commandJson)
    {
        lock (_disposeLock)
        {
            if (_disposed || _handle == IntPtr.Zero)
            {
                using var errDoc = JsonDocument.Parse("{\"ok\":false,\"error\":\"Native bridge disposed\"}");
                return errDoc.RootElement.Clone();
            }
        }

        IntPtr cmdPtr = Marshal.StringToCoTaskMemUTF8(commandJson);
        IntPtr resultPtr = IntPtr.Zero;
        try
        {
            resultPtr = dc_call_json(_handle, cmdPtr);
            string raw = resultPtr != IntPtr.Zero
                ? (Marshal.PtrToStringUTF8(resultPtr) ?? "{\"ok\":false,\"error\":\"Empty native response\"}")
                : "{\"ok\":false,\"error\":\"Null native response\"}";
            using JsonDocument doc = JsonDocument.Parse(raw);
            return doc.RootElement.Clone();
        }
        finally
        {
            Marshal.FreeCoTaskMem(cmdPtr);
            if (resultPtr != IntPtr.Zero)
            {
                dc_free_string(resultPtr);
            }
        }
    }

    public Task<JsonElement> CallAsync(object commandPayload)
    {
        string json = JsonSerializer.Serialize(commandPayload);
        return Task.Run(() => CallRawSync(json));
    }

    public void Dispose()
    {
        IntPtr handleToDestroy;
        lock (_disposeLock)
        {
            if (_disposed) return;
            _disposed = true;
            handleToDestroy = _handle;
            _handle = IntPtr.Zero;
        }

        if (handleToDestroy != IntPtr.Zero)
        {
            dc_set_event_callback(handleToDestroy, null, IntPtr.Zero);
            dc_destroy(handleToDestroy);
        }
    }
}
