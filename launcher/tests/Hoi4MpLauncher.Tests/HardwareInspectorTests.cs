using Hoi4MpLauncher.Core.Detection;
using Hoi4MpLauncher.Core.Profiles;
using Xunit;

namespace Hoi4MpLauncher.Tests;

public sealed class HardwareInspectorTests
{
    [Fact]
    public void RecommendPreset_HighSpecDesktop_RecommendsMpStandard()
    {
        var profile = new HardwareProfile(
            Avx2Supported: true,
            LogicalCores: 16,
            PhysicalCores: 8,
            IsHybridCpu: false,
            PerfCoreCount: 8,
            EffCoreCount: 0,
            TotalRamMb: 32768,
            GpuName: "NVIDIA GeForce RTX 4070",
            GpuVramMb: 12288,
            IsIntegratedGpuOnly: false);

        var (preset, reason) = HardwareInspector.RecommendPreset(profile);
        Assert.Equal(PresetIds.MpStandard, preset);
        Assert.Contains("AVX2", reason);
    }

    [Theory]
    [InlineData(8, 16384, false)]
    [InlineData(16, 8192, false)]
    [InlineData(12, 16384, true)]
    public void RecommendPreset_LowCoreOrLowRamOrIntegratedGpu_RecommendsLowSpecRescue(
        int logicalCores, ulong ramMb, bool integratedOnly)
    {
        var profile = new HardwareProfile(
            Avx2Supported: true,
            LogicalCores: logicalCores,
            PhysicalCores: logicalCores / 2,
            IsHybridCpu: false,
            PerfCoreCount: logicalCores / 2,
            EffCoreCount: 0,
            TotalRamMb: ramMb,
            GpuName: integratedOnly ? "Intel(R) UHD Graphics" : "RTX 3060",
            GpuVramMb: integratedOnly ? 128UL : 12288UL,
            IsIntegratedGpuOnly: integratedOnly);

        var (preset, _) = HardwareInspector.RecommendPreset(profile);
        Assert.Equal(PresetIds.MpLowSpecRescue, preset);
    }

    [Fact]
    public void Inspect_LiveMachine_ReturnsValidProfile()
    {
        var inspector = new HardwareInspector();
        var hw = inspector.Inspect();
        Assert.True(hw.LogicalCores > 0);
        Assert.True(hw.PhysicalCores > 0);
        Assert.True(hw.TotalRamMb > 0);
        Assert.False(string.IsNullOrWhiteSpace(hw.RecommendedPresetId));
    }
}
