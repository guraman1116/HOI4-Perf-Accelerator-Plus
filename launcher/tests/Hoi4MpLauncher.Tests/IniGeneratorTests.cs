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
        Assert.Contains("entity_anim_interval_ms = 0", ini);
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
        Assert.Contains("entity_anim_interval_ms = 0", ini);
        Assert.Contains("mp_congestion_profile = 1", ini);
        Assert.Contains("mp_max_in_flight_chunks = 20", ini);
        Assert.Contains("mp_rtt_inflate_ratio_pct = 140", ini);
        Assert.Contains("mp_zstd_payload = 0", ini);
        Assert.Contains("mp_zstd_level = 5", ini);

        var clean = LaunchProfile.Compose(LaunchProfile.GetById(PresetIds.VanillaClean), lowSpecRescue: true, networkStabilize: true);
        Assert.True(clean.IsCleanMode);
        Assert.Equal(PresetIds.VanillaClean, clean.Id);
    }

    [Fact]
    public void Tier2BreakingConfig_HashMatchesCppVectorAndEmitsIniCorrectly()
    {
        // Cross-language parity vector (must match C++ hoi4_tier2::RunTier2UnitTests bit-for-bit!)
        var t2 = new Tier2BreakingConfig
        {
            Enabled = true,
            ChecksumGuard = true,
            DynamicAiSleep = true,
            AiSleepDivisor = 4,
            AiSleepWakeDays = 14,
            AiStrategySleep = 1,
            DefinesPreset = 1,
            SupplyIntervalHours = 4
        };

        Assert.True(t2.IsAnyBreakingActive);
        Assert.Equal("ai_sleep=1;ai_sleep_div=4;ai_sleep_wake=14;ai_strat=1;defines=1;supply_interval=4;", t2.BuildCanonicalString());
        Assert.Equal(0xC6E50A7Au, t2.ComputeConfigHash());
        Assert.Equal("C6E50A7A", t2.ComputeConfigHashHex());

        // Disabled master switch must yield hash 0 and vanilla INI
        var disabled = t2 with { Enabled = false };
        Assert.False(disabled.IsAnyBreakingActive);
        Assert.Equal("00000000", disabled.ComputeConfigHashHex());

        // Unused ai_sleep params must not change hash when DynamicAiSleep=false
        var noSleepA = t2 with { DynamicAiSleep = false, AiSleepDivisor = 2, AiSleepWakeDays = 7 };
        var noSleepB = t2 with { DynamicAiSleep = false, AiSleepDivisor = 8, AiSleepWakeDays = 30 };
        Assert.Equal(noSleepA.ComputeConfigHash(), noSleepB.ComputeConfigHash());
        Assert.NotEqual(0u, noSleepA.ComputeConfigHash());

        // Virtual AI Strategy alone activates breaking mode & unique hash
        var stratOnly = new Tier2BreakingConfig { Enabled = true, AiStrategySleep = 1 };
        Assert.True(stratOnly.IsAnyBreakingActive);
        Assert.NotEqual(0u, stratOnly.ComputeConfigHash());
        Assert.NotEqual(stratOnly.ComputeConfigHash(), (stratOnly with { AiStrategySleep = 2 }).ComputeConfigHash());

        var gen = new IniGenerator();
        var composed = LaunchProfile.Compose(LaunchProfile.GetById(PresetIds.MpStandard), false, false, t2);
        var ini = gen.GenerateActiveIni(composed, zstdPayloadOverride: false);
        Assert.Contains("[tier2_breaking]", ini);
        Assert.Contains("tier2_enabled = 1", ini);
        Assert.Contains("tier2_checksum_guard = 1", ini);
        Assert.Contains("tier2_dynamic_ai_sleep = 1", ini);
        Assert.Contains("tier2_ai_sleep_divisor = 4", ini);
        Assert.Contains("tier2_ai_sleep_wake_days = 14", ini);
        Assert.Contains("tier2_ai_strategy_sleep = 1", ini);
        Assert.Contains("tier2_defines_preset = 1", ini);
        Assert.Contains("tier2_supply_interval_hours = 4", ini);

        // Vanilla Clean MUST force tier2_enabled = 0 even if Tier2 config is passed
        var cleanWithT2 = LaunchProfile.Compose(LaunchProfile.GetById(PresetIds.VanillaClean), false, false, t2);
        var cleanIni = gen.GenerateActiveIni(cleanWithT2);
        Assert.Contains("tier2_enabled = 0", cleanIni);
        Assert.Contains("tier2_ai_strategy_sleep = 0", cleanIni);
        Assert.Contains("tier2_defines_preset = 0", cleanIni);
        Assert.Contains("tier2_supply_interval_hours = 1", cleanIni);
    }
}
