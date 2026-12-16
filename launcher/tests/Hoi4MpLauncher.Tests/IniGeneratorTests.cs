using System.Text;
using Hoi4MpLauncher.Core.Profiles;
using Xunit;

namespace Hoi4MpLauncher.Tests;

public sealed class IniGeneratorTests
{
    [Fact]
    public void GenerateActiveIni_PresetsAndZstdToggleAndOverrides_WorkCorrectly()
    {
        var gen = new IniGenerator();

        var lowSpec = LaunchProfile.GetById(PresetIds.MpLowSpecRescue);
        var ini = gen.GenerateActiveIni(lowSpec, zstdPayloadOverride: false, overrides: new Dictionary<string, Dictionary<string, string>>
        {
            ["frame_governor"] = new() { ["mp_target_render_ms"] = "40" },
            ["general"] = new() { ["log_bench"] = "0" }
        });

        Assert.Contains("[general]", ini);
        Assert.Contains("enabled = 1", ini);
        Assert.Contains("log_bench = 0", ini);
        Assert.Contains("[frame_governor]", ini);
        Assert.Contains("mp_all_speed_governor = 1", ini);
        Assert.Contains("mp_target_render_ms = 40", ini);
        Assert.Contains("mp_lag_rescue_duty_pct = 45", ini);
        Assert.Contains("entity_anim_interval_ms = 80", ini);
        Assert.Contains("[mp_transfer]", ini);
        Assert.Contains("mp_congestion_profile = 1", ini);
        Assert.Contains("mp_zstd_payload = 0", ini);
        Assert.Contains("[sim_accel]", ini);
        Assert.Contains("air_score_and_wings_opt = 1", ini);
    }

    [Fact]
    public void GenerateActiveIni_CongestedNetPreset_EmitsCongestedParametersAndZstdLevel5()
    {
        var gen = new IniGenerator();
        var congested = LaunchProfile.GetById(PresetIds.MpCongestedNet);
        var ini = gen.GenerateActiveIni(congested, zstdPayloadOverride: true);

        Assert.Contains("mp_congestion_profile = 1", ini);
        Assert.Contains("mp_init_in_flight_chunks = 8", ini);
        Assert.Contains("mp_max_in_flight_chunks = 20", ini);
        Assert.Contains("mp_init_burst_chunks = 4", ini);
        Assert.Contains("mp_min_in_flight_chunks = 4", ini);
        Assert.Contains("mp_rtt_inflate_ratio_pct = 140", ini);
        Assert.Contains("mp_rtt_inflate_margin_ms = 25", ini);
        Assert.Contains("mp_per_chunk_rto_min_sec = 2.5", ini);
        Assert.Contains("mp_zstd_payload = 1", ini);
        Assert.Contains("mp_zstd_level = 5", ini);
    }

    [Fact]
    public void WriteConfigurationFiles_WritesUtf8WithoutBomAndValidLaunchState()
    {
        string tempDir = Path.Combine(Path.GetTempPath(), "hoi4_ini_test_" + Guid.NewGuid().ToString("N"));
        try
        {
            var gen = new IniGenerator();
            var activePath = Path.Combine(tempDir, "profiles", "active.ini");
            var launchStatePath = Path.Combine(tempDir, "plugins", "launch_state.ini");
            var logDir = Path.Combine(tempDir, "logs", "latest");

            // 1. Accel preset
            gen.WriteConfigurationFiles(
                LaunchProfile.GetById(PresetIds.MpStandard),
                activePath,
                launchStatePath,
                logDir,
                zstdPayloadOverride: true);

            byte[] launchBytes = File.ReadAllBytes(launchStatePath);
            Assert.False(launchBytes.Length >= 3 && launchBytes[0] == 0xEF && launchBytes[1] == 0xBB && launchBytes[2] == 0xBF);
            string launchText = Encoding.UTF8.GetString(launchBytes);
            Assert.Contains("[launch]", launchText);
            Assert.Contains("mode = accel", launchText);
            Assert.Contains($"config_path = {activePath}", launchText);
            Assert.Contains($"log_dir = {logDir}", launchText);
            Assert.Contains("profile_name = mp_standard", launchText);

            // 2. Vanilla clean preset
            gen.WriteConfigurationFiles(
                LaunchProfile.GetById(PresetIds.VanillaClean),
                activePath,
                launchStatePath,
                logDir);

            string cleanText = File.ReadAllText(launchStatePath, Encoding.UTF8);
            Assert.Contains("mode = clean", cleanText);
            Assert.Contains("profile_name = vanilla_clean", cleanText);
        }
        finally
        {
            if (Directory.Exists(tempDir)) Directory.Delete(tempDir, recursive: true);
        }
    }

    [Fact]
    public void Compose_CombinesLowSpecAndNetworkStabilizeAndIgnoresTogglesInCleanMode()
    {
        var gen = new IniGenerator();
        var standard = LaunchProfile.GetById(PresetIds.MpStandard);

        var combined = LaunchProfile.Compose(standard, lowSpecRescue: true, networkStabilize: true);
        Assert.Equal("mp_low_spec_congested", combined.Id);

        var ini = gen.GenerateActiveIni(combined, zstdPayloadOverride: false);
        Assert.Contains("mp_target_render_ms = 33", ini);
        Assert.Contains("mp_lag_rescue_duty_pct = 45", ini);
        Assert.Contains("entity_anim_interval_ms = 80", ini);
        Assert.Contains("mp_congestion_profile = 1", ini);
        Assert.Contains("mp_max_in_flight_chunks = 20", ini);
        Assert.Contains("mp_rtt_inflate_ratio_pct = 140", ini);
        Assert.Contains("mp_zstd_payload = 0", ini);
        Assert.Contains("mp_zstd_level = 5", ini);

        var clean = LaunchProfile.Compose(LaunchProfile.GetById(PresetIds.VanillaClean), lowSpecRescue: true, networkStabilize: true);
        Assert.True(clean.IsCleanMode);
        Assert.Equal(PresetIds.VanillaClean, clean.Id);
    }
}
