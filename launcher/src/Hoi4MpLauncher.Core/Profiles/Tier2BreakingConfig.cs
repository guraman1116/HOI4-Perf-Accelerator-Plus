using System.Globalization;
using System.Text;

namespace Hoi4MpLauncher.Core.Profiles;

/// <summary>
/// Tier 2 breaking / vanilla-incompatible simulation options.
/// Canonical hash computation is bit-for-bit identical to C++ hoi4_tier2::ComputeTier2ConfigHash().
/// </summary>
public sealed record Tier2BreakingConfig
{
    public static Tier2BreakingConfig Disabled { get; } = new();

    public bool Enabled { get; init; } = false;
    public bool ChecksumGuard { get; init; } = true;
    public bool DynamicAiSleep { get; init; } = false;
    public int AiSleepDivisor { get; init; } = 4;
    public int AiSleepWakeDays { get; init; } = 14;
    public int AiStrategySleep { get; init; } = 0; // 0 = off, 1 = peaceful minors military/unit sleep (domestic normal), 2 = + low-tension peace majors unit freeze
    public int DefinesPreset { get; init; } = 0; // 0 = off, 1 = balanced, 2 = aggressive
    public int SupplyIntervalHours { get; init; } = 1; // 1 = vanilla, 2..24

    public Tier2BreakingConfig Normalize() => this with
    {
        AiSleepDivisor = Math.Clamp(AiSleepDivisor, 2, 16),
        AiSleepWakeDays = Math.Clamp(AiSleepWakeDays, 0, 90),
        AiStrategySleep = Math.Clamp(AiStrategySleep, 0, 2),
        DefinesPreset = Math.Clamp(DefinesPreset, 0, 2),
        SupplyIntervalHours = Math.Clamp(SupplyIntervalHours, 1, 24)
    };

    public bool IsAnyBreakingActive
    {
        get
        {
            if (!Enabled) return false;
            var n = Normalize();
            return n.DynamicAiSleep || n.AiStrategySleep > 0 || n.DefinesPreset > 0 || n.SupplyIntervalHours > 1;
        }
    }

    public string BuildCanonicalString()
    {
        var n = Normalize();
        if (!n.IsAnyBreakingActive)
            return string.Empty;

        int effDiv = n.DynamicAiSleep ? n.AiSleepDivisor : 0;
        int effWake = n.DynamicAiSleep ? n.AiSleepWakeDays : 0;
        return string.Create(
            CultureInfo.InvariantCulture,
            $"ai_sleep={(n.DynamicAiSleep ? 1 : 0)};ai_sleep_div={effDiv};ai_sleep_wake={effWake};ai_strat={n.AiStrategySleep};defines={n.DefinesPreset};supply_interval={n.SupplyIntervalHours};");
    }

    public uint ComputeConfigHash()
    {
        string canonical = BuildCanonicalString();
        if (canonical.Length == 0)
            return 0u;

        const ulong fnvOffset = 14695981039346656037UL;
        const ulong fnvPrime = 1099511628211UL;
        ulong h = fnvOffset;
        byte[] bytes = Encoding.ASCII.GetBytes(canonical);
        foreach (byte b in bytes)
        {
            h ^= b;
            h *= fnvPrime;
        }

        uint folded = (uint)(h ^ (h >> 32));
        return folded != 0u ? folded : 1u;
    }

    public string ComputeConfigHashHex() => ComputeConfigHash().ToString("X8", CultureInfo.InvariantCulture);
}
