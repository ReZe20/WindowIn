// L1b probe: real C# P/Invoke marshalling acceptance for windouyin_player.dll.
//
// The declarations below are copied verbatim from the host wrapper
// (WinDouYin/Controls/NativePlayer.cs, NativePlayerApi). Calling through the
// same DllImport signatures proves what the C++ probes can not: string (UTF-8),
// array, out-parameter, size_t and float/double marshalling across the ABI.
//
// Usage: PInvokeProbe [playerDll] [videoFile] [ffmpegDir]
//   defaults are discovered relative to the repo layout.
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;

internal static class NativePlayerApi
{
    private const string Dll = "windouyin_player.dll";

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern IntPtr wdy_player_create();

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void wdy_player_destroy(IntPtr handle);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_open(
        IntPtr handle,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path,
        uint width,
        uint height,
        float scaleX,
        float scaleY);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_get_swap_chain(IntPtr handle, out IntPtr swapChain);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_render(IntPtr handle);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_resize(
        IntPtr handle,
        uint width,
        uint height,
        float scaleX,
        float scaleY);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void wdy_player_set_paused(IntPtr handle, int paused);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void wdy_player_cancel(IntPtr handle);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void wdy_player_toggle_pause(IntPtr handle);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_seek(IntPtr handle, double seconds);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void wdy_player_set_volume(IntPtr handle, double volume);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_set_super_resolution(IntPtr handle, int mode, float scale);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_get_content_rect(
        IntPtr handle,
        out uint x,
        out uint y,
        out uint width,
        out uint height);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_cache_put(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string videoId,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string qualityKey,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string objectId,
        ulong totalLen,
        ulong block,
        [In] byte[] data,
        nuint dataLen,
        byte priority,
        int pinned);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern ulong wdy_player_cache_used_bytes();

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_cache_has(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string videoId,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string qualityKey,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string objectId,
        ulong block);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_set_content_rect(
        IntPtr handle,
        uint x,
        uint y,
        uint width,
        uint height);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_set_b2lite_activity(
        IntPtr handle,
        uint sourceWidth,
        uint sourceHeight,
        [In] float[] rowPct,
        nuint rowLength,
        [In] float[] columnPct,
        nuint columnLength);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_set_b2lite_activity_with_luma(
        IntPtr handle,
        uint sourceWidth,
        uint sourceHeight,
        [In] float[] rowPct,
        nuint rowLength,
        [In] float[] columnPct,
        nuint columnLength,
        [In] byte[] luma,
        nuint lumaLength,
        uint lumaWidth,
        uint lumaHeight,
        nuint lumaStride);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_set_b2lite_counts_with_luma(
        IntPtr handle,
        uint sourceWidth,
        uint sourceHeight,
        [In] ulong[] rowCounts,
        nuint rowLength,
        [In] ulong[] columnCounts,
        nuint columnLength,
        ulong frames,
        [In] byte[]? luma,
        nuint lumaLength,
        uint lumaWidth,
        uint lumaHeight,
        nuint lumaStride);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern double wdy_player_position(IntPtr handle);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern double wdy_player_duration(IntPtr handle);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_video_width(IntPtr handle);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_video_height(IntPtr handle);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_is_paused(IntPtr handle);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_has_frame(IntPtr handle);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void wdy_player_stop(IntPtr handle);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int wdy_player_last_error(IntPtr handle, IntPtr buffer, UIntPtr length);
}

internal static class Program
{
    private static int _fails;
    private static int _checks;

    private static void Expect(bool ok, string what)
    {
        _checks++;
        if (!ok)
        {
            _fails++;
            Console.WriteLine("  FAIL: " + what);
        }
    }

    private static string? FindRepoRoot()
    {
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir is not null)
        {
            if (Directory.Exists(Path.Combine(dir.FullName, ".nuget-packages"))
                && Directory.Exists(Path.Combine(dir.FullName, "cpp")))
            {
                return dir.FullName;
            }
            dir = dir.Parent;
        }
        return null;
    }

    private static string? FindFfmpegDir(string repoRoot)
    {
        // 2026-12-16 起 FFmpeg 运行时在 <repo>/native/ffmpeg/win-x64（不再跟随 WinDouYin.Mpv 包）
        string bundled = Path.Combine(repoRoot, "native", "ffmpeg", "win-x64");
        if (Directory.Exists(bundled) && File.Exists(Path.Combine(bundled, "avcodec-62.dll")))
        {
            return bundled;
        }
        string mpv = Path.Combine(repoRoot, ".nuget-packages", "windouyin.mpv");
        if (!Directory.Exists(mpv))
        {
            return null;
        }
        foreach (string version in Directory.GetDirectories(mpv).OrderByDescending(x => x))
        {
            string native = Path.Combine(version, "runtimes", "win-x64", "native");
            if (File.Exists(Path.Combine(native, "avcodec-62.dll")))
            {
                return native;
            }
        }
        return null;
    }

    private static string LastErrorText(IntPtr handle)
    {
        uint needed = (uint)NativePlayerApi.wdy_player_last_error(handle, IntPtr.Zero, UIntPtr.Zero);
        if (needed == 0)
        {
            return string.Empty;
        }
        IntPtr buf = Marshal.AllocHGlobal((int)needed + 1);
        try
        {
            int n = NativePlayerApi.wdy_player_last_error(handle, buf, (UIntPtr)(needed + 1));
            Expect(n == (int)needed, "last_error returns needed length");
            string text = Marshal.PtrToStringUTF8(buf) ?? string.Empty;
            Expect(text.Length == (int)needed, "last_error NUL-terminated full copy");
            return text;
        }
        finally
        {
            Marshal.FreeHGlobal(buf);
        }
    }

    private static int Main(string[] args)
    {
        string? repoRoot = FindRepoRoot();
        string dll = args.Length > 0
            ? Path.GetFullPath(args[0])
            : Path.Combine(repoRoot ?? ".", "cpp", "build", "windouyin_player.dll");
        string video = args.Length > 1
            ? args[1]
            : Path.Combine(Path.GetTempPath(), "wdy_testclip.mp4");
        string? ffmpegDir = args.Length > 2
            ? args[2]
            : (repoRoot is null ? null : FindFfmpegDir(repoRoot));

        if (!File.Exists(dll))
        {
            Console.WriteLine($"player DLL not found: {dll}");
            return 2;
        }
        if (!File.Exists(video))
        {
            Console.WriteLine($"test video not found: {video}");
            return 2;
        }
        if (!string.IsNullOrEmpty(ffmpegDir))
        {
            // Runtime SetEnvironmentVariable is read by the DLL through
            // GetEnvironmentVariableW (ffmpeg.cpp uses env_util).
            Environment.SetEnvironmentVariable("WDY_FFMPEG_DIR", ffmpegDir);
            Console.WriteLine($"ffmpeg dir: {ffmpegDir}");
        }

        NativeLibrary.SetDllImportResolver(typeof(NativePlayerApi).Assembly,
            (name, assembly, path) =>
            {
                if (string.Equals(name, "windouyin_player.dll", StringComparison.OrdinalIgnoreCase))
                {
                    return NativeLibrary.Load(dll);
                }
                return IntPtr.Zero;
            });

        Console.WriteLine($"player dll: {dll}");
        Console.WriteLine($"video: {video}");

        IntPtr h = NativePlayerApi.wdy_player_create();
        Expect(h != IntPtr.Zero, "create returns a handle");
        if (h == IntPtr.Zero)
        {
            Console.WriteLine("L1b PINVOKE PROBE: FAIL (no handle)");
            return 1;
        }

        try
        {
            // Error path first: last_error marshalling (buffer null / small / full).
            int bad = NativePlayerApi.wdy_player_open(h, "C:/wdy_probe_missing_xyz.mp4", 320, 240, 1f, 1f);
            Expect(bad != 0, "open(missing file) fails");
            string err = LastErrorText(h);
            Expect(err.Length > 0, "last_error carries the open failure text");

            int rc = NativePlayerApi.wdy_player_open(h, video, 320, 240, 1f, 1f);
            Expect(rc == 0, $"open(video) == 0 (rc={rc} err={LastErrorText(h)})");

            Expect(NativePlayerApi.wdy_player_video_width(h) == 320, "video_width == 320");
            Expect(NativePlayerApi.wdy_player_video_height(h) == 240, "video_height == 240");
            Expect(NativePlayerApi.wdy_player_duration(h) > 0.5, "duration > 0.5s");

            rc = NativePlayerApi.wdy_player_get_swap_chain(h, out IntPtr swapChain);
            Expect(rc == 0 && swapChain != IntPtr.Zero, "get_swap_chain returns a COM pointer");

            // First frame is decoded asynchronously: tick until it lands.
            rc = 0;
            for (int i = 0; i < 200 && NativePlayerApi.wdy_player_has_frame(h) == 0; i++)
            {
                rc = NativePlayerApi.wdy_player_render(h);
                Expect(rc == 0, $"render() tick {i} == 0 (rc={rc})");
                if (NativePlayerApi.wdy_player_has_frame(h) == 0) Thread.Sleep(10);
            }
            Expect(NativePlayerApi.wdy_player_has_frame(h) == 1, "has_frame after warm render loop");
            Expect(NativePlayerApi.wdy_player_position(h) >= 0.0, "position >= 0");

            NativePlayerApi.wdy_player_set_paused(h, 1);
            Expect(NativePlayerApi.wdy_player_is_paused(h) == 1, "set_paused(1) -> is_paused");
            NativePlayerApi.wdy_player_toggle_pause(h);
            Expect(NativePlayerApi.wdy_player_is_paused(h) == 0, "toggle_pause flips back");

            rc = NativePlayerApi.wdy_player_seek(h, 1.0);
            Expect(rc == 0, $"seek(1.0) == 0 (rc={rc})");
            rc = NativePlayerApi.wdy_player_resize(h, 640, 480, 1f, 1f);
            Expect(rc == 0, $"resize(640x480) == 0 (rc={rc})");

            NativePlayerApi.wdy_player_set_volume(h, 0.5);
            rc = NativePlayerApi.wdy_player_set_super_resolution(h, 1, 2.0f);
            Expect(rc == 0, $"set_super_resolution(FSR, 2.0) == 0 (rc={rc})");
            rc = NativePlayerApi.wdy_player_set_super_resolution(h, 0, 0f);
            Expect(rc == 0, $"set_super_resolution(off) == 0 (rc={rc})");

            // get_content_rect returns 0 when a pending rect exists, 1 otherwise.
            rc = NativePlayerApi.wdy_player_set_content_rect(h, 10, 5, 300, 230);
            Expect(rc == 0, $"set_content_rect(10,5,300,230) == 0 (rc={rc})");
            rc = NativePlayerApi.wdy_player_get_content_rect(h, out uint cx, out uint cy, out uint cw, out uint ch);
            Expect(rc == 0 && cx == 10 && cy == 5 && cw == 300 && ch == 230,
                   $"get_content_rect roundtrip (rc={rc} {cw}x{ch}+{cx}+{cy})");
            rc = NativePlayerApi.wdy_player_set_content_rect(h, 0, 0, 0, 0);
            Expect(rc == 0, $"set_content_rect(clear) == 0 (rc={rc})");
            rc = NativePlayerApi.wdy_player_get_content_rect(h, out _, out _, out _, out _);
            Expect(rc == 1, $"get_content_rect after clear returns 1/no-rect (rc={rc})");

            float[] rowPct = [1f, 1f, 0f, 0f];
            float[] colPct = [1f, 1f, 1f, 1f];
            rc = NativePlayerApi.wdy_player_set_b2lite_activity(
                h, 320, 240, rowPct, (nuint)rowPct.Length, colPct, (nuint)colPct.Length);
            Expect(rc == 0, $"set_b2lite_activity == 0 (rc={rc})");

            byte[] luma = new byte[64 * 64];
            Array.Fill(luma, (byte)120);
            ulong[] rowCounts = [4, 4, 0, 0];
            ulong[] colCounts = [4, 4, 4, 4];
            rc = NativePlayerApi.wdy_player_set_b2lite_counts_with_luma(
                h, 320, 240, rowCounts, (nuint)rowCounts.Length,
                colCounts, (nuint)colCounts.Length, 3, luma, (nuint)luma.Length, 64, 64, 64);
            Expect(rc == 0, $"set_b2lite_counts_with_luma == 0 (rc={rc})");

            rc = NativePlayerApi.wdy_player_set_b2lite_activity_with_luma(
                h, 320, 240, rowPct, (nuint)rowPct.Length, colPct, (nuint)colPct.Length,
                luma, (nuint)luma.Length, 64, 64, 64);
            Expect(rc == 0, $"set_b2lite_activity_with_luma == 0 (rc={rc})");

            // Cache exports (static): put/has/used_bytes with UTF-8 strings.
            byte[] block = [1, 2, 3, 4, 5, 6, 7, 8];
            // Unique key per run: a repeated key would overwrite the same block
            // and used_bytes would legitimately not grow.
            string cacheVid = "probe_vid_" + Environment.TickCount64;
            ulong before = NativePlayerApi.wdy_player_cache_used_bytes();
            rc = NativePlayerApi.wdy_player_cache_put(
                cacheVid, "q1080", "probe_obj", 8, 0, block, (nuint)block.Length, 1, 0);
            Expect(rc == 0, $"cache_put == 0 (rc={rc})");
            Expect(NativePlayerApi.wdy_player_cache_has(cacheVid, "q1080", "probe_obj", 0) == 1,
                "cache_has finds the block");
            Expect(NativePlayerApi.wdy_player_cache_used_bytes() >= before + 8,
                "cache_used_bytes grew by the block");

            NativePlayerApi.wdy_player_cancel(h);
            NativePlayerApi.wdy_player_stop(h);
            Expect(NativePlayerApi.wdy_player_has_frame(h) == 0, "stop clears has_frame");
        }
        catch (Exception ex)
        {
            _fails++;
            Console.WriteLine($"  EXCEPTION: {ex.GetType().Name}: {ex.Message}");
        }
        finally
        {
            NativePlayerApi.wdy_player_destroy(h);
        }

        // Handle lifecycle: create/destroy must be repeatable.
        for (int i = 0; i < 3; i++)
        {
            IntPtr again = NativePlayerApi.wdy_player_create();
            Expect(again != IntPtr.Zero, $"create/destroy cycle {i}");
            NativePlayerApi.wdy_player_destroy(again);
        }

        Console.WriteLine($"L1b PINVOKE PROBE: {(_fails == 0 ? "PASS" : "FAIL")} ({_fails} failures / {_checks} checks)");
        return _fails == 0 ? 0 : 1;
    }
}
