// The .NET wrapper over Mare's native C API (0.23.5, scope item 17's second half, todo 466).
//
// One file, because the C API is one header: every entry point in sdk/include/mare/mare.h has
// exactly one P/Invoke here and the managed class above it owns the handle. The rules the C
// header states are kept: the caller owns nothing it did not allocate, so every string this
// returns is marshalled out of engine memory rather than freed by .NET, and the engine is
// disposed deterministically (IDisposable) rather than at the garbage collector's convenience.
//
//   using var engine = new MareEngine(new MareEngineOptions { AssetRoot = "assets/generated" });
//   Console.WriteLine($"{engine.OpenAssets()} assets, API v{MareEngine.ApiVersion}");
//   if (engine.TryGetAsset("carrack_hull", out var info))
//       Console.WriteLine($"{info.Name}: {info.Lods} LODs, {info.TrisLod0} tris");
//
// Not compiled here: this machine has no .NET SDK, so the file is written against the ABI and
// reviewed, not built. `dotnet build sdk/dotnet` is the one command that proves it, and it is
// in the CI matrix's reach the moment a runner has the SDK.

using System;
using System.Runtime.InteropServices;

namespace Mare
{
    /// <summary>What to bring the engine up with. Every field is optional.</summary>
    public sealed class MareEngineOptions
    {
        /// <summary>The name in the engine's start-up line.</summary>
        public string Name { get; set; } = "mare .net";
        /// <summary>Where the run log goes (null: the engine's default, "logs").</summary>
        public string LogDir { get; set; }
        /// <summary>The asset store to open (null: MARE_ASSETS, else found up the tree).</summary>
        public string AssetRoot { get; set; }
        /// <summary>A second manifest registered on top of the store (null: the default).</summary>
        public string ExtraManifest { get; set; }
        /// <summary>Negative: cores - 1. Zero: synchronous (no worker threads).</summary>
        public int Workers { get; set; } = -1;
        /// <summary>1 trace .. 6 fatal; 0 leaves the engine's default (warn).</summary>
        public int ConsoleLevel { get; set; }
    }

    /// <summary>An asset as the loader sees it, after fitting.</summary>
    public readonly struct MareAssetInfo
    {
        /// <summary>The name in the engine's start-up line.</summary>
        public string Name { get; }
        /// <summary>The asset type (ship, part, building...).</summary>
        public string Type { get; }
        /// <summary>How many LOD levels the asset carries.</summary>
        public int Lods { get; }
        /// <summary>Triangles at the first LOD.</summary>
        public int TrisLod0 { get; }
        /// <summary>Extent along x of the normalised bounds.</summary>
        public float SizeX { get; }
        /// <summary>Extent along y of the normalised bounds.</summary>
        public float SizeY { get; }
        /// <summary>Extent along z of the normalised bounds.</summary>
        public float SizeZ { get; }
        /// <summary>The normalisation scale applied on import.</summary>
        public float Scale { get; }
        /// <summary>Whether the asset carries its own albedo texture.</summary>
        public bool Textured { get; }

        internal MareAssetInfo(in Native.AssetInfo n)
        {
            Name = Marshal.PtrToStringAnsi(n.Name);
            Type = Marshal.PtrToStringAnsi(n.Type);
            Lods = n.Lods;
            TrisLod0 = n.TrisLod0;
            SizeX = n.SizeX; SizeY = n.SizeY; SizeZ = n.SizeZ;
            Scale = n.Scale;
            Textured = n.Textured != 0;
        }

        /// <summary>A one-line description: name, type, LODs, triangles, size.</summary>
        public override string ToString() =>
            $"{Name} ({Type}) {Lods} LODs, {TrisLod0} tris, {SizeX:0.##} x {SizeY:0.##} x {SizeZ:0.##}, scale {Scale:0.####}{(Textured ? ", textured" : "")}";
    }

    /// <summary>
    /// A live engine. One at a time per process, as the native side enforces; dispose it to
    /// shut the subsystems down in order rather than waiting for finalisation.
    /// </summary>
    public sealed class MareEngine : IDisposable
    {
        private IntPtr _handle;

        /// <summary>Creates the engine with the given options (or the defaults) and checks the native API version.</summary>
        public MareEngine(MareEngineOptions options = null)
        {
            options ??= new MareEngineOptions();
            if (ApiVersion != Native.ExpectedApiVersion)
                throw new InvalidOperationException(
                    $"mare native API is v{ApiVersion}, this wrapper was written for v{Native.ExpectedApiVersion}");

            var desc = new Native.EngineDesc
            {
                Name = Marshal.StringToHGlobalAnsi(options.Name ?? "mare .net"),
                LogDir = MaybeAnsi(options.LogDir),
                AssetRoot = MaybeAnsi(options.AssetRoot),
                ExtraManifest = MaybeAnsi(options.ExtraManifest),
                Workers = options.Workers,
                ConsoleLevel = options.ConsoleLevel,
            };
            try
            {
                _handle = Native.mare_engine_create(ref desc);
                if (_handle == IntPtr.Zero)
                    throw new InvalidOperationException("mare_engine_create failed (is another engine already up?)");
            }
            finally
            {
                Free(desc.Name); Free(desc.LogDir); Free(desc.AssetRoot); Free(desc.ExtraManifest);
            }
        }

        /// <summary>The native API version the library reports.</summary>
        public static int ApiVersion => Native.mare_api_version();
        /// <summary>The operating system the native library was built for.</summary>
        public static string PlatformName => Marshal.PtrToStringAnsi(Native.mare_platform_name());
        /// <summary>The platform backend compiled into the native library (glfw, null).</summary>
        public static string BackendName => Marshal.PtrToStringAnsi(Native.mare_backend_name());
        /// <summary>The engine's monotonic clock, in seconds.</summary>
        public static double TimeSeconds => Native.mare_time_seconds();

        /// <summary>How many worker threads this engine started.</summary>
        public int WorkerCount => Native.mare_engine_worker_count(Check());

        /// <summary>Registers the asset stores and returns how many assets are known.</summary>
        public int OpenAssets() => Native.mare_engine_open_assets(Check(), IntPtr.Zero, IntPtr.Zero);

        /// <summary>Registers the asset stores; returns the total and splits it into the store's and the extra manifest's counts.</summary>
        public int OpenAssets(out int store, out int extra)
        {
            store = 0; extra = 0;
            return Native.mare_engine_open_assets_counts(Check(), ref store, ref extra);
        }

        /// <summary>How many assets are registered.</summary>
        public int AssetCount => Native.mare_asset_count(Check());

        /// <summary>Looks up an asset by index; false when the index is out of range.</summary>
        public bool TryGetAsset(int index, out MareAssetInfo info)
        {
            var n = default(Native.AssetInfo);
            bool ok = Native.mare_asset_at(Check(), index, ref n) != 0;
            info = ok ? new MareAssetInfo(n) : default;
            return ok;
        }

        /// <summary>Looks up an asset by name; false when there is none.</summary>
        public bool TryGetAsset(string name, out MareAssetInfo info)
        {
            var n = default(Native.AssetInfo);
            bool ok = Native.mare_asset_find(Check(), name, ref n) != 0;
            info = ok ? new MareAssetInfo(n) : default;
            return ok;
        }

        /// <summary>Drops the CPU copy of an asset the engine loaded on your behalf.</summary>
        public void Release(string name) => Native.mare_asset_release(Check(), name);

        /// <summary>Writes a line to the engine's log under the given module name.</summary>
        public void Log(int level, string module, string text) => Native.mare_log(Check(), level, module, text);

        /// <summary>Takes the engine down: the pool joins, the assets unload, the log closes.</summary>
        public void Dispose()
        {
            if (_handle == IntPtr.Zero) return;
            Native.mare_engine_destroy(_handle);
            _handle = IntPtr.Zero;
            GC.SuppressFinalize(this);
        }

        /// <summary>Takes the engine down if Dispose was never called.</summary>
        ~MareEngine() => Dispose();

        private IntPtr Check() =>
            _handle != IntPtr.Zero ? _handle : throw new ObjectDisposedException(nameof(MareEngine));

        private static IntPtr MaybeAnsi(string s) => string.IsNullOrEmpty(s) ? IntPtr.Zero : Marshal.StringToHGlobalAnsi(s);
        private static void Free(IntPtr p) { if (p != IntPtr.Zero) Marshal.FreeHGlobal(p); }
    }

    /// <summary>The raw ABI. Everything here mirrors sdk/include/mare/mare.h one to one.</summary>
    internal static class Native
    {
        /// <summary>The native API version this wrapper was written against.</summary>
        public const int ExpectedApiVersion = 1;
        private const string Lib = "mare_sdk";      // mare_sdk.dll / libmare_sdk.so / libmare_sdk.dylib

        /// <summary>The native engine descriptor, laid out as mare.h declares it.</summary>
        [StructLayout(LayoutKind.Sequential)]
        public struct EngineDesc
        {
            public IntPtr Name, LogDir, AssetRoot, ExtraManifest;
            /// <summary>Worker threads for the job system: -1 = the engine decides, 0 = synchronous.</summary>
            public int Workers, ConsoleLevel;
        }

        /// <summary>The native asset record, laid out as mare.h declares it.</summary>
        [StructLayout(LayoutKind.Sequential)]
        public struct AssetInfo
        {
            public IntPtr Name, Type;
            /// <summary>How many LOD levels the asset carries.</summary>
            public int Lods, TrisLod0;
            /// <summary>Extent along x of the normalised bounds.</summary>
            public float SizeX, SizeY, SizeZ;
            /// <summary>The normalisation scale applied on import.</summary>
            public float Scale;
            public int Textured;
        }

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int mare_api_version();
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr mare_platform_name();
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr mare_backend_name();
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern double mare_time_seconds();

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr mare_engine_create(ref EngineDesc desc);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern void mare_engine_destroy(IntPtr e);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int mare_engine_worker_count(IntPtr e);

        [DllImport(Lib, EntryPoint = "mare_engine_open_assets", CallingConvention = CallingConvention.Cdecl)]
        public static extern int mare_engine_open_assets(IntPtr e, IntPtr store, IntPtr extra);
        [DllImport(Lib, EntryPoint = "mare_engine_open_assets", CallingConvention = CallingConvention.Cdecl)]
        public static extern int mare_engine_open_assets_counts(IntPtr e, ref int store, ref int extra);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int mare_asset_count(IntPtr e);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int mare_asset_at(IntPtr e, int index, ref AssetInfo info);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        public static extern int mare_asset_find(IntPtr e, [MarshalAs(UnmanagedType.LPStr)] string name, ref AssetInfo info);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        public static extern void mare_asset_release(IntPtr e, [MarshalAs(UnmanagedType.LPStr)] string name);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        public static extern void mare_log(IntPtr e, int level, [MarshalAs(UnmanagedType.LPStr)] string module, [MarshalAs(UnmanagedType.LPStr)] string text);
    }
}
