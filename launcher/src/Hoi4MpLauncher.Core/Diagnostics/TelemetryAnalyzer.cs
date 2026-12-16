using System.Text;
using System.Text.Json;
using Hoi4MpLauncher.Core.Profiles;

namespace Hoi4MpLauncher.Core.Diagnostics;

public sealed record TelemetrySummary(
    bool HasData,
    int TickWindowCount,
    int TransferCount,
    int SkippedCorruptLines,
    string LastProfile,
    bool Avx2Active,
    double AvgWorkMsP50,
    double MaxWorkMsP95,
    double PeakWorkMsMax,
    double AvgDutyPctEma,
    double MaxDutyPctEma,
    double AvgFpsActual,
    int LagRescueWindows,
    long LastOrigBytes,
    long LastWireBytes,
    bool LastZstdUsed,
    double ZstdReductionPct,
    double MinRttMs,
    double MaxSrttMs,
    int TotalRttBackoffs,
    int TotalEarlyRetransmits,
    int TotalBackpressurePauses,
    bool CpuBottleneckDetected,
    bool NetworkCongestionDetected,
    string RecommendedPresetId,
    string DiagnosisHeadline);

public sealed class TelemetryAnalyzer
{
    public TelemetrySummary AnalyzeFile(string jsonlPath)
    {
        if (string.IsNullOrWhiteSpace(jsonlPath) || !File.Exists(jsonlPath))
        {
            return EmptySummary();
        }

        var lines = new List<string>();
        using (var fs = new FileStream(jsonlPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
        using (var sr = new StreamReader(fs, Encoding.UTF8))
        {
            while (sr.ReadLine() is { } line)
            {
                lines.Add(line);
            }
        }

        return AnalyzeLines(lines);
    }

    public TelemetrySummary AnalyzeLines(IEnumerable<string> lines)
    {
        int tickCount = 0;
        int transferCount = 0;
        int skipped = 0;

        string lastProfile = "default";
        bool avx2Active = false;
        double sumWorkP50 = 0;
        double maxWorkP95 = 0;
        double peakWorkMax = 0;
        double sumDuty = 0;
        double maxDuty = 0;
        double sumFps = 0;
        int lagRescueWindows = 0;

        long lastOrigBytes = 0;
        long lastWireBytes = 0;
        bool lastZstdUsed = false;
        double minRtt = double.MaxValue;
        double maxSrtt = 0;
        int totalRttBackoffs = 0;
        int totalEarlyRetx = 0;
        int totalBackpressure = 0;

        foreach (var rawLine in lines)
        {
            if (string.IsNullOrWhiteSpace(rawLine)) continue;
            try
            {
                using var doc = JsonDocument.Parse(rawLine);
                var root = doc.RootElement;
                if (root.ValueKind != JsonValueKind.Object)
                {
                    skipped++;
                    continue;
                }

                string kind = GetString(root, "kind");
                if (string.Equals(kind, "tick_window", StringComparison.OrdinalIgnoreCase))
                {
                    tickCount++;
                    var prof = GetString(root, "profile");
                    if (!string.IsNullOrWhiteSpace(prof)) lastProfile = prof;
                    if (GetBool(root, "avx2_active")) avx2Active = true;

                    sumWorkP50 += GetDouble(root, "work_ms_p50");
                    maxWorkP95 = Math.Max(maxWorkP95, GetDouble(root, "work_ms_p95"));
                    peakWorkMax = Math.Max(peakWorkMax, GetDouble(root, "work_ms_max"));

                    double duty = GetDouble(root, "duty_pct_ema");
                    sumDuty += duty;
                    maxDuty = Math.Max(maxDuty, duty);

                    sumFps += GetDouble(root, "fps_actual");
                    if (GetBool(root, "lag_rescue_active")) lagRescueWindows++;
                }
                else if (string.Equals(kind, "mp_transfer", StringComparison.OrdinalIgnoreCase))
                {
                    transferCount++;
                    long origB = GetInt64(root, "orig_bytes");
                    long wireB = GetInt64(root, "wire_bytes");
                    if (origB > 0)
                    {
                        lastOrigBytes = origB;
                        lastWireBytes = wireB;
                        lastZstdUsed = GetBool(root, "zstd_used");
                    }

                    double rttMin = GetDouble(root, "min_rtt_ms");
                    if (rttMin > 0) minRtt = Math.Min(minRtt, rttMin);
                    maxSrtt = Math.Max(maxSrtt, GetDouble(root, "srtt_ms"));

                    totalRttBackoffs += GetInt32(root, "rtt_backoffs");
                    totalEarlyRetx += GetInt32(root, "early_retransmits");
                    totalBackpressure += GetInt32(root, "backpressure_pauses");
                }
                else
                {
                    skipped++;
                }
            }
            catch
            {
                skipped++;
            }
        }

        if (tickCount == 0 && transferCount == 0)
        {
            return EmptySummary(skipped);
        }

        double avgWorkP50 = tickCount > 0 ? sumWorkP50 / tickCount : 0;
        double avgDuty = tickCount > 0 ? sumDuty / tickCount : 0;
        double avgFps = tickCount > 0 ? sumFps / tickCount : 0;
        double resolvedMinRtt = minRtt < double.MaxValue ? minRtt : 0;
        double zstdReduction = (lastOrigBytes > 0 && lastWireBytes > 0 && lastWireBytes < lastOrigBytes)
            ? (1.0 - (double)lastWireBytes / lastOrigBytes) * 100.0
            : 0.0;

        bool cpuBottleneck = maxDuty >= 60.0 ||
                             lagRescueWindows >= 3 ||
                             (tickCount > 0 && (double)lagRescueWindows / tickCount >= 0.25);

        bool netCongested = totalRttBackoffs >= 2 ||
                            totalEarlyRetx >= 2 ||
                            (resolvedMinRtt > 0 && maxSrtt >= resolvedMinRtt * 1.5 + 30.0);

        string recommendedPreset;
        string headline;
        if (cpuBottleneck && netCongested)
        {
            recommendedPreset = PresetIds.MpLowSpecRescue;
            headline = $"CPU逼迫（最大Duty {maxDuty:F1}%）と回線混雑（バックオフ {totalRttBackoffs}回 / 早期再送 {totalEarlyRetx}回）の両方を検知 → MP Low-Spec Rescue（混雑回線プロファイル込み）を推奨";
        }
        else if (cpuBottleneck)
        {
            recommendedPreset = PresetIds.MpLowSpecRescue;
            headline = $"CPU逼迫を検知（最大Duty {maxDuty:F1}% / Lag Rescue発動 {lagRescueWindows}回）→ MP Low-Spec Rescue プリセットを推奨";
        }
        else if (netCongested)
        {
            recommendedPreset = PresetIds.MpCongestedNet;
            headline = $"CPU余裕あり・回線混雑を検知（RTTバックオフ {totalRttBackoffs}回 / 早期再送 {totalEarlyRetx}回）→ MP Congested Net プリセットを推奨";
        }
        else
        {
            recommendedPreset = PresetIds.MpStandard;
            headline = $"CPU・回線ともに良好です（平均Duty {avgDuty:F1}% / 最大SRTT {maxSrtt:F1}ms）→ MP Standard プリセットで快適です";
        }

        return new TelemetrySummary(
            HasData: true,
            TickWindowCount: tickCount,
            TransferCount: transferCount,
            SkippedCorruptLines: skipped,
            LastProfile: lastProfile,
            Avx2Active: avx2Active,
            AvgWorkMsP50: avgWorkP50,
            MaxWorkMsP95: maxWorkP95,
            PeakWorkMsMax: peakWorkMax,
            AvgDutyPctEma: avgDuty,
            MaxDutyPctEma: maxDuty,
            AvgFpsActual: avgFps,
            LagRescueWindows: lagRescueWindows,
            LastOrigBytes: lastOrigBytes,
            LastWireBytes: lastWireBytes,
            LastZstdUsed: lastZstdUsed,
            ZstdReductionPct: zstdReduction,
            MinRttMs: resolvedMinRtt,
            MaxSrttMs: maxSrtt,
            TotalRttBackoffs: totalRttBackoffs,
            TotalEarlyRetransmits: totalEarlyRetx,
            TotalBackpressurePauses: totalBackpressure,
            CpuBottleneckDetected: cpuBottleneck,
            NetworkCongestionDetected: netCongested,
            RecommendedPresetId: recommendedPreset,
            DiagnosisHeadline: headline);
    }

    private static TelemetrySummary EmptySummary(int skipped = 0) => new(
        HasData: false,
        TickWindowCount: 0,
        TransferCount: 0,
        SkippedCorruptLines: skipped,
        LastProfile: "-",
        Avx2Active: false,
        AvgWorkMsP50: 0,
        MaxWorkMsP95: 0,
        PeakWorkMsMax: 0,
        AvgDutyPctEma: 0,
        MaxDutyPctEma: 0,
        AvgFpsActual: 0,
        LagRescueWindows: 0,
        LastOrigBytes: 0,
        LastWireBytes: 0,
        LastZstdUsed: false,
        ZstdReductionPct: 0,
        MinRttMs: 0,
        MaxSrttMs: 0,
        TotalRttBackoffs: 0,
        TotalEarlyRetransmits: 0,
        TotalBackpressurePauses: 0,
        CpuBottleneckDetected: false,
        NetworkCongestionDetected: false,
        RecommendedPresetId: PresetIds.MpStandard,
        DiagnosisHeadline: "テレメトリデータがまだありません（HOI4 起動・プレイ後に再読込してください）");

    private static string GetString(JsonElement obj, string prop) =>
        obj.TryGetProperty(prop, out var el) && el.ValueKind == JsonValueKind.String ? el.GetString() ?? string.Empty : string.Empty;

    private static bool GetBool(JsonElement obj, string prop) =>
        obj.TryGetProperty(prop, out var el) && el.ValueKind == JsonValueKind.True;

    private static double GetDouble(JsonElement obj, string prop) =>
        obj.TryGetProperty(prop, out var el) && el.ValueKind == JsonValueKind.Number && el.TryGetDouble(out var d) ? d : 0.0;

    private static int GetInt32(JsonElement obj, string prop) =>
        obj.TryGetProperty(prop, out var el) && el.ValueKind == JsonValueKind.Number && el.TryGetInt32(out var v) ? v : 0;

    private static long GetInt64(JsonElement obj, string prop) =>
        obj.TryGetProperty(prop, out var el) && el.ValueKind == JsonValueKind.Number && el.TryGetInt64(out var v) ? v : 0L;
}
