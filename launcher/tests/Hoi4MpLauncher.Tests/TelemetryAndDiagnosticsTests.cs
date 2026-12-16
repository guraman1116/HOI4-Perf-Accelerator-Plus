using System.IO.Compression;
using System.Text;
using Hoi4MpLauncher.Core.Diagnostics;
using Hoi4MpLauncher.Core.Profiles;
using Hoi4MpLauncher.Core.Settings;
using Xunit;

namespace Hoi4MpLauncher.Tests;

public sealed class TelemetryAndDiagnosticsTests
{
    [Fact]
    public void TelemetryAnalyzer_DetectsNetworkCongestionAndSkipsCorruptLines()
    {
        var lines = new[]
        {
            "{corrupt json line...",
            """{"ts_ms":1000,"kind":"tick_window","profile":"mp_standard","avx2_active":true,"hours_in_window":24,"work_ms_p50":12.5,"work_ms_p95":24.0,"work_ms_max":32.0,"duty_pct_ema":28.5,"fps_actual":58.0,"lag_rescue_active":false}""",
            """{"ts_ms":2000,"kind":"mp_transfer","event":"completed","orig_bytes":24117248,"wire_bytes":13631488,"zstd_used":true,"duration_sec":8.4,"min_rtt_ms":28.5,"srtt_ms":95.0,"max_window":24,"rtt_backoffs":3,"early_retransmits":2,"backpressure_pauses":1}"""
        };

        var analyzer = new TelemetryAnalyzer();
        var summary = analyzer.AnalyzeLines(lines);

        Assert.True(summary.HasData);
        Assert.Equal(1, summary.SkippedCorruptLines);
        Assert.False(summary.CpuBottleneckDetected);
        Assert.True(summary.NetworkCongestionDetected);
        Assert.Equal(PresetIds.MpCongestedNet, summary.RecommendedPresetId);
        Assert.True(summary.ZstdReductionPct > 40.0);
        Assert.True(summary.Avx2Active);
    }

    [Fact]
    public void TelemetryAnalyzer_DetectsCpuBottleneck()
    {
        var lines = new[]
        {
            """{"ts_ms":1000,"kind":"tick_window","profile":"mp_standard","avx2_active":false,"work_ms_p50":42.0,"work_ms_p95":68.0,"work_ms_max":95.0,"duty_pct_ema":74.5,"fps_actual":22.0,"lag_rescue_active":true}""",
            """{"ts_ms":6000,"kind":"tick_window","profile":"mp_standard","avx2_active":false,"work_ms_p50":45.0,"work_ms_p95":71.0,"work_ms_max":99.0,"duty_pct_ema":78.0,"fps_actual":20.0,"lag_rescue_active":true}"""
        };

        var analyzer = new TelemetryAnalyzer();
        var summary = analyzer.AnalyzeLines(lines);

        Assert.True(summary.HasData);
        Assert.True(summary.CpuBottleneckDetected);
        Assert.False(summary.NetworkCongestionDetected);
        Assert.Equal(PresetIds.MpLowSpecRescue, summary.RecommendedPresetId);
    }

    [Fact]
    public void LogBundleService_CreatesZipWithCoreLogsIniAndLatest3OosAndCrashes()
    {
        string root = Path.Combine(Path.GetTempPath(), "hoi4_zip_test_" + Guid.NewGuid().ToString("N"));
        try
        {
            string logDir = Path.Combine(root, "logs");
            string userDir = Path.Combine(root, "docs");
            string oosDir = Path.Combine(userDir, "oos");
            string crashesDir = Path.Combine(userDir, "crashes");
            Directory.CreateDirectory(logDir);
            Directory.CreateDirectory(oosDir);
            Directory.CreateDirectory(crashesDir);

            File.WriteAllText(Path.Combine(logDir, "hoi4_perf_accel.log"), "[INIT] test\n");
            File.WriteAllText(Path.Combine(logDir, "hoi4_mp_telemetry.jsonl"), "{}\n");
            File.WriteAllText(Path.Combine(logDir, "hoi4_perf_accel_summary.txt"), "summary\n");
            File.WriteAllText(Path.Combine(logDir, "hoi4_perf_accel_days.csv"), "day,wall_ms\n");
            string activeIni = Path.Combine(root, "active.ini");
            File.WriteAllText(activeIni, "[general]\nenabled = 1\n");

            // Create 5 OOS folders with distinct timestamps -> only latest 3 must be bundled
            DateTime baseTime = new(2026, 12, 1, 0, 0, 0, DateTimeKind.Utc);
            for (int i = 1; i <= 5; i++)
            {
                string sub = Path.Combine(oosDir, $"oos_{i}");
                Directory.CreateDirectory(sub);
                File.WriteAllText(Path.Combine(sub, "error.log"), $"oos {i}");
                Directory.SetLastWriteTimeUtc(sub, baseTime.AddHours(i));

                string crashFile = Path.Combine(crashesDir, $"crash_{i}.dmp");
                File.WriteAllText(crashFile, $"crash {i}");
                File.SetLastWriteTimeUtc(crashFile, baseTime.AddHours(i));
            }

            string outZip = Path.Combine(root, "out", "diag.zip");
            var bundleSvc = new LogBundleService();
            var result = bundleSvc.CreateDiagnosticZip(new DiagnosticBundleRequest(
                LogDirectory: logDir,
                ActiveIniPath: activeIni,
                ParadoxUserDataDir: userDir,
                OutputZipPath: outZip));

            Assert.True(File.Exists(result.ZipPath));
            using var zip = ZipFile.OpenRead(result.ZipPath);
            var entryNames = zip.Entries.Select(e => e.FullName).ToHashSet(StringComparer.OrdinalIgnoreCase);

            Assert.Contains("logs/hoi4_perf_accel.log", entryNames);
            Assert.Contains("logs/hoi4_mp_telemetry.jsonl", entryNames);
            Assert.Contains("logs/hoi4_perf_accel_summary.txt", entryNames);
            Assert.Contains("logs/hoi4_perf_accel_days.csv", entryNames);
            Assert.Contains("config/active.ini", entryNames);

            Assert.Contains("oos/oos_5/error.log", entryNames);
            Assert.Contains("oos/oos_4/error.log", entryNames);
            Assert.Contains("oos/oos_3/error.log", entryNames);
            Assert.DoesNotContain("oos/oos_1/error.log", entryNames);
            Assert.DoesNotContain("oos/oos_2/error.log", entryNames);

            Assert.Contains("crashes/crash_5.dmp", entryNames);
            Assert.Contains("crashes/crash_4.dmp", entryNames);
            Assert.Contains("crashes/crash_3.dmp", entryNames);
            Assert.DoesNotContain("crashes/crash_1.dmp", entryNames);
            Assert.DoesNotContain("crashes/crash_2.dmp", entryNames);
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    public void LauncherSettingsStore_SaveAndLoad_RoundtripsSettings()
    {
        string root = Path.Combine(Path.GetTempPath(), "hoi4_settings_test_" + Guid.NewGuid().ToString("N"));
        try
        {
            var store = new LauncherSettingsStore(root);
            var orig = new LauncherSettings
            {
                ManualHoi4Directory = @"D:\Games\HOI4",
                SelectedPresetId = PresetIds.MpCongestedNet,
                ZstdPayloadEnabled = false,
                LocalDllDirectory = @"C:\Dlls",
                ManifestUrl = "https://example.test/manifest.json",
                CoreVersionTag = "v1.2.1"
            };
            store.Save(orig);

            var loaded = store.Load();
            Assert.Equal(orig.ManualHoi4Directory, loaded.ManualHoi4Directory);
            Assert.Equal(orig.SelectedPresetId, loaded.SelectedPresetId);
            Assert.False(loaded.ZstdPayloadEnabled);
            Assert.Equal(orig.LocalDllDirectory, loaded.LocalDllDirectory);
            Assert.Equal(orig.ManifestUrl, loaded.ManifestUrl);
            Assert.Equal(orig.CoreVersionTag, loaded.CoreVersionTag);
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }
}
