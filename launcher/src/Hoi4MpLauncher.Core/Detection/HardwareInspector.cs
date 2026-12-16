using System.Runtime.InteropServices;
using System.Runtime.Intrinsics.X86;
using Hoi4MpLauncher.Core.Profiles;

namespace Hoi4MpLauncher.Core.Detection;

public sealed record HardwareProfile(
    bool Avx2Supported,
    int LogicalCores,
    int PhysicalCores,
    bool IsHybridCpu,
    int PerfCoreCount,
    int EffCoreCount,
    ulong TotalRamMb,
    string GpuName,
    ulong GpuVramMb,
    bool IsIntegratedGpuOnly)
{
    public string RecommendedPresetId { get; init; } = PresetIds.MpStandard;
    public string RecommendationReason { get; init; } = string.Empty;
}

public sealed class HardwareInspector
{
    public HardwareProfile Inspect()
    {
        bool avx2 = Avx2.IsSupported;
        int logicalCores = Environment.ProcessorCount;
        var (physicalCores, isHybrid, perfCores, effCores) = QueryCpuTopology(logicalCores);
        ulong totalRamMb = QueryTotalRamMb();
        var (gpuName, gpuVramMb, isIntegratedOnly) = QueryPrimaryGpuViaDxgi();

        var raw = new HardwareProfile(
            Avx2Supported: avx2,
            LogicalCores: logicalCores,
            PhysicalCores: physicalCores,
            IsHybridCpu: isHybrid,
            PerfCoreCount: perfCores,
            EffCoreCount: effCores,
            TotalRamMb: totalRamMb,
            GpuName: gpuName,
            GpuVramMb: gpuVramMb,
            IsIntegratedGpuOnly: isIntegratedOnly);

        var (presetId, reason) = RecommendPreset(raw);
        return raw with
        {
            RecommendedPresetId = presetId,
            RecommendationReason = reason
        };
    }

    /// <summary>
    /// Pure recommendation rule:
    /// LogicalCores &lt;= 8 OR TotalRamMb &lt;= 8192 (8 GB) OR IsIntegratedGpuOnly =&gt; mp_low_spec_rescue,
    /// otherwise =&gt; mp_standard.
    /// </summary>
    public static (string PresetId, string Reason) RecommendPreset(HardwareProfile profile)
    {
        var reasons = new List<string>();
        if (profile.LogicalCores <= 8)
            reasons.Add($"論理コア数 {profile.LogicalCores} (≤8)");
        if (profile.TotalRamMb > 0 && profile.TotalRamMb <= 8192)
            reasons.Add($"物理メモリ {profile.TotalRamMb / 1024.0:F1} GB (≤8GB)");
        if (profile.IsIntegratedGpuOnly)
            reasons.Add("内蔵GPU構成");

        if (reasons.Count > 0)
        {
            return (PresetIds.MpLowSpecRescue,
                $"低〜中スペック構成を検出（{string.Join(" / ", reasons)}）→ MP Low-Spec Rescue を推奨");
        }

        var avxNote = profile.Avx2Supported ? "AVX2対応" : "SSE2フォールバック動作";
        return (PresetIds.MpStandard,
            $"標準〜高スペック構成（{profile.LogicalCores}T / {profile.TotalRamMb / 1024.0:F1} GB / {avxNote}）→ MP Standard を推奨");
    }

    private static (int PhysicalCores, bool IsHybrid, int PerfCores, int EffCores) QueryCpuTopology(int fallbackLogical)
    {
        try
        {
            uint returnLength = 0;
            GetSystemCpuSetInformation(IntPtr.Zero, 0, out returnLength, IntPtr.Zero, 0);
            if (returnLength == 0)
                return (Math.Max(1, fallbackLogical / 2), false, 0, 0);

            IntPtr buffer = Marshal.AllocHGlobal((int)returnLength);
            try
            {
                if (!GetSystemCpuSetInformation(buffer, returnLength, out returnLength, IntPtr.Zero, 0))
                    return (Math.Max(1, fallbackLogical / 2), false, 0, 0);

                var coreEfficiency = new Dictionary<(ushort Group, byte CoreIndex), byte>();
                uint offset = 0;
                unsafe
                {
                    byte* basePtr = (byte*)buffer.ToPointer();
                    while (offset + 24 <= returnLength)
                    {
                        uint size = *(uint*)(basePtr + offset);
                        uint type = *(uint*)(basePtr + offset + 4);
                        if (size == 0 || offset + size > returnLength) break;

                        if (type == 0) // CpuSetInformation
                        {
                            ushort group = *(ushort*)(basePtr + offset + 12);
                            byte coreIndex = *(basePtr + offset + 15);
                            byte effClass = *(basePtr + offset + 18);
                            coreEfficiency[(group, coreIndex)] = effClass;
                        }

                        offset += size;
                    }
                }

                if (coreEfficiency.Count == 0)
                    return (Math.Max(1, fallbackLogical / 2), false, 0, 0);

                var distinctClasses = coreEfficiency.Values.Distinct().OrderByDescending(v => v).ToList();
                bool isHybrid = distinctClasses.Count > 1;
                int perfCores = 0;
                int effCores = 0;
                if (isHybrid)
                {
                    byte maxEffClass = distinctClasses[0];
                    perfCores = coreEfficiency.Values.Count(c => c == maxEffClass);
                    effCores = coreEfficiency.Count - perfCores;
                }
                else
                {
                    perfCores = coreEfficiency.Count;
                }

                return (coreEfficiency.Count, isHybrid, perfCores, effCores);
            }
            finally
            {
                Marshal.FreeHGlobal(buffer);
            }
        }
        catch
        {
            return (Math.Max(1, fallbackLogical / 2), false, 0, 0);
        }
    }

    private static ulong QueryTotalRamMb()
    {
        try
        {
            var mem = new MEMORYSTATUSEX { dwLength = (uint)Marshal.SizeOf<MEMORYSTATUSEX>() };
            if (GlobalMemoryStatusEx(ref mem))
            {
                return mem.ullTotalPhys / (1024UL * 1024UL);
            }
        }
        catch
        {
            // Ignore P/Invoke failure
        }

        return 0;
    }

    private static (string GpuName, ulong VramMb, bool IsIntegratedOnly) QueryPrimaryGpuViaDxgi()
    {
        const uint DXGI_ADAPTER_FLAG_SOFTWARE = 2;
        const uint VENDOR_MICROSOFT = 0x1414;
        const uint VENDOR_INTEL = 0x8086;
        const uint VENDOR_NVIDIA = 0x10DE;
        const uint VENDOR_AMD = 0x1002;
        const int DXGI_ERROR_NOT_FOUND = unchecked((int)0x887A0002);

        Guid iidFactory1 = new("770aae78-f26f-4dba-a829-253c83d1b387");
        nint factoryPtr = 0;

        try
        {
            int hr = CreateDXGIFactory1(in iidFactory1, out factoryPtr);
            if (hr < 0 || factoryPtr == 0)
                return ("Unknown GPU", 0, false);

            var adapters = new List<(string Name, ulong VramMb, bool IsIntegrated)>();

            unsafe
            {
                nint* factoryVtbl = *(nint**)factoryPtr;
                var enumAdapters1 = (delegate* unmanaged[Stdcall]<nint, uint, nint*, int>)factoryVtbl[12];

                for (uint i = 0; i < 16; i++)
                {
                    nint adapterPtr = 0;
                    int enumHr = enumAdapters1(factoryPtr, i, &adapterPtr);
                    if (enumHr == DXGI_ERROR_NOT_FOUND || enumHr < 0 || adapterPtr == 0)
                        break;

                    try
                    {
                        nint* adapterVtbl = *(nint**)adapterPtr;
                        var getDesc1 = (delegate* unmanaged[Stdcall]<nint, DXGI_ADAPTER_DESC1*, int>)adapterVtbl[10];
                        DXGI_ADAPTER_DESC1 desc = default;
                        if (getDesc1(adapterPtr, &desc) >= 0)
                        {
                            if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 || desc.VendorId == VENDOR_MICROSOFT)
                                continue;

                            string name = new string(desc.Description).TrimEnd('\0').Trim();
                            ulong vramMb = desc.DedicatedVideoMemory / (1024UL * 1024UL);

                            bool isIntegrated = ClassifyIntegratedGpu(name, desc.VendorId, vramMb,
                                VENDOR_INTEL, VENDOR_NVIDIA, VENDOR_AMD);
                            adapters.Add((string.IsNullOrEmpty(name) ? "Unknown GPU" : name, vramMb, isIntegrated));
                        }
                    }
                    finally
                    {
                        nint* adapterVtbl = *(nint**)adapterPtr;
                        var release = (delegate* unmanaged[Stdcall]<nint, uint>)adapterVtbl[2];
                        release(adapterPtr);
                    }
                }
            }

            if (adapters.Count == 0)
                return ("Unknown GPU", 0, false);

            var best = adapters
                .OrderBy(a => a.IsIntegrated ? 1 : 0)
                .ThenByDescending(a => a.VramMb)
                .First();
            bool integratedOnly = adapters.All(a => a.IsIntegrated);
            return (best.Name, best.VramMb, integratedOnly);
        }
        catch
        {
            return ("Unknown GPU", 0, false);
        }
        finally
        {
            if (factoryPtr != 0)
            {
                unsafe
                {
                    nint* factoryVtbl = *(nint**)factoryPtr;
                    var release = (delegate* unmanaged[Stdcall]<nint, uint>)factoryVtbl[2];
                    release(factoryPtr);
                }
            }
        }
    }

    private static bool ClassifyIntegratedGpu(
        string name, uint vendorId, ulong vramMb,
        uint vendorIntel, uint vendorNvidia, uint vendorAmd)
    {
        if (vendorId == vendorNvidia)
            return false;

        if (vendorId == vendorIntel)
        {
            // Discrete Intel Arc GPUs have >= 2GB dedicated VRAM and "Arc" in name.
            if (name.Contains("Arc", StringComparison.OrdinalIgnoreCase) && vramMb >= 2048)
                return false;
            return vramMb < 2048;
        }

        if (vendorId == vendorAmd)
        {
            // AMD APUs typically report 512MB dedicated VRAM (or < 1024MB).
            return vramMb < 1024;
        }

        return vramMb < 1024;
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetSystemCpuSetInformation(
        IntPtr Information,
        uint BufferLength,
        out uint ReturnedLength,
        IntPtr Process,
        uint Flags);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GlobalMemoryStatusEx(ref MEMORYSTATUSEX lpBuffer);

    [DllImport("dxgi.dll", ExactSpelling = true)]
    private static extern int CreateDXGIFactory1(in Guid riid, out nint ppFactory);

    [StructLayout(LayoutKind.Sequential)]
    private struct MEMORYSTATUSEX
    {
        public uint dwLength;
        public uint dwMemoryLoad;
        public ulong ullTotalPhys;
        public ulong ullAvailPhys;
        public ulong ullTotalPageFile;
        public ulong ullAvailPageFile;
        public ulong ullTotalVirtual;
        public ulong ullAvailVirtual;
        public ulong ullAvailExtendedVirtual;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private unsafe struct DXGI_ADAPTER_DESC1
    {
        public fixed char Description[128];
        public uint VendorId;
        public uint DeviceId;
        public uint SubSysId;
        public uint Revision;
        public nuint DedicatedVideoMemory;
        public nuint DedicatedSystemMemory;
        public nuint SharedSystemMemory;
        public long AdapterLuid;
        public uint Flags;
    }
}
