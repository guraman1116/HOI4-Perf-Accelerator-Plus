namespace Hoi4MpLauncher.Core.Profiles;

public static class PresetIds
{
    public const string VanillaClean = "vanilla_clean";
    public const string MpStandard = "mp_standard";
    public const string MpLowSpecRescue = "mp_low_spec_rescue";
    public const string MpCongestedNet = "mp_congested_net";
}

public sealed record LaunchProfile
{
    public required string Id { get; init; }
    public required string DisplayName { get; init; }
    public required string TargetAudience { get; init; }
    public required string Description { get; init; }
    public bool IsCleanMode { get; init; }

    // [frame_governor]
    public bool FgSpeed5Decouple { get; init; } = true;
    public int FgSpeed5RenderMs { get; init; } = 16;
    public int FgIdleGraceMs { get; init; } = 0;
    public int BgRenderIntervalMs { get; init; } = 250;
    public bool StartupSkipVsync { get; init; } = true;

    // Frame Governor v2 (MP-Aware)
    public bool MpAllSpeedGovernor { get; init; } = true;
    public int MpTargetRenderMs { get; init; } = 16;
    public int MpInteractiveRenderMs { get; init; } = 16;
    public int MpInputHoldMs { get; init; } = 250;
    public bool MpLagRescueEnable { get; init; } = true;
    public int MpLagRescueDutyPct { get; init; } = 60;
    public int MpLagRescueMaxRenderMs { get; init; } = 50;
    public int EntityAnimIntervalMs { get; init; } = 0;
    public bool MpGovernWhenPaused { get; init; } = false;

    // [mp_transfer]
    public bool MpTransferAccel { get; init; } = true;
    public int MpCongestionProfile { get; init; } = 0; // 0 = standard, 1 = congested_safe
    public int MpInitInFlightChunks { get; init; } = 16;
    public int MpMaxInFlightChunks { get; init; } = 32;
    public int MpInitBurstChunks { get; init; } = 8;
    public int MpMinInFlightChunks { get; init; } = 8;
    public bool MpImmediateAckRefill { get; init; } = true;
    public bool MpBbrPacing { get; init; } = true;
    public bool MpRttBackoffEnable { get; init; } = true;
    public int MpRttInflateRatioPct { get; init; } = 160;
    public int MpRttInflateMarginMs { get; init; } = 40;
    public bool MpPerChunkRtoEnable { get; init; } = true;
    public double MpPerChunkRtoMinSec { get; init; } = 2.5;
    public double MpPerChunkRtoMaxSec { get; init; } = 8.0;
    public int MpRetransmitTimeoutSec { get; init; } = 10;
    public bool MpZstdPayload { get; init; } = true;
    public int MpZstdLevel { get; init; } = 3;

    // [tier2_breaking] (all OFF by default = 100% vanilla bit-exact)
    public Tier2BreakingConfig Tier2 { get; init; } = Tier2BreakingConfig.Disabled;

    public static IReadOnlyList<LaunchProfile> BuiltInPresets { get; } =
    [
        new LaunchProfile
        {
            Id = PresetIds.VanillaClean,
            DisplayName = "Vanilla Clean（野良MP・完全無効）",
            TargetAudience = "野良マルチ・バニラ切り分け",
            Description = "launch_state.ini に mode = clean を出力し、プラグイン DLL を一切ロードしません。",
            IsCleanMode = true,
            MpZstdPayload = false
        },
        new LaunchProfile
        {
            Id = PresetIds.MpStandard,
            DisplayName = "MP Standard（標準マルチ）",
            TargetAudience = "標準〜高スペックPC・安定回線",
            Description = "60fps 維持 + Duty 60% 超過時のみ自動デグレード。標準マルチ向けバランス設定。",
            IsCleanMode = false,
            MpAllSpeedGovernor = true,
            MpTargetRenderMs = 16,
            MpInteractiveRenderMs = 16,
            MpInputHoldMs = 250,
            MpLagRescueEnable = true,
            MpLagRescueDutyPct = 60,
            MpLagRescueMaxRenderMs = 50,
            EntityAnimIntervalMs = 0,
            MpGovernWhenPaused = false,
            MpCongestionProfile = 0,
            MpInitInFlightChunks = 16,
            MpMaxInFlightChunks = 32,
            MpInitBurstChunks = 8,
            MpMinInFlightChunks = 8,
            MpRttBackoffEnable = true,
            MpRttInflateRatioPct = 160,
            MpRttInflateMarginMs = 40,
            MpPerChunkRtoEnable = true,
            MpPerChunkRtoMinSec = 2.5,
            MpPerChunkRtoMaxSec = 8.0,
            MpRetransmitTimeoutSec = 10,
            MpZstdPayload = true,
            MpZstdLevel = 3
        },
        new LaunchProfile
        {
            Id = PresetIds.MpLowSpecRescue,
            DisplayName = "MP Low-Spec Rescue（相手側PC救済）",
            TargetAudience = "ノートPC・ミドル以下・Lag-Behind対策",
            Description = "非操作時 30fps・入力時即 60fps 復帰 + Duty 45% から段階救済。遅延・追従落ちを防止。",
            IsCleanMode = false,
            MpAllSpeedGovernor = true,
            MpTargetRenderMs = 33,
            MpInteractiveRenderMs = 16,
            MpInputHoldMs = 250,
            MpLagRescueEnable = true,
            MpLagRescueDutyPct = 45,
            MpLagRescueMaxRenderMs = 66,
            EntityAnimIntervalMs = 0,
            MpGovernWhenPaused = false,
            MpCongestionProfile = 1,
            MpInitInFlightChunks = 8,
            MpMaxInFlightChunks = 24,
            MpInitBurstChunks = 4,
            MpMinInFlightChunks = 4,
            MpRttBackoffEnable = true,
            MpRttInflateRatioPct = 150,
            MpRttInflateMarginMs = 30,
            MpPerChunkRtoEnable = true,
            MpPerChunkRtoMinSec = 2.5,
            MpPerChunkRtoMaxSec = 8.0,
            MpRetransmitTimeoutSec = 10,
            MpZstdPayload = true,
            MpZstdLevel = 3
        },
        new LaunchProfile
        {
            Id = PresetIds.MpCongestedNet,
            DisplayName = "MP Congested Net（混雑回線・安定重視）",
            TargetAudience = "マンション共有・Wi-Fi・高ジッター回線",
            Description = "描画は Standard 相当。低バースト・早期選択再送・RTT バックオフ強化 + Zstd Level 5。",
            IsCleanMode = false,
            MpAllSpeedGovernor = true,
            MpTargetRenderMs = 16,
            MpInteractiveRenderMs = 16,
            MpInputHoldMs = 250,
            MpLagRescueEnable = true,
            MpLagRescueDutyPct = 60,
            MpLagRescueMaxRenderMs = 50,
            EntityAnimIntervalMs = 0,
            MpGovernWhenPaused = false,
            MpCongestionProfile = 1,
            MpInitInFlightChunks = 8,
            MpMaxInFlightChunks = 20,
            MpInitBurstChunks = 4,
            MpMinInFlightChunks = 4,
            MpRttBackoffEnable = true,
            MpRttInflateRatioPct = 140,
            MpRttInflateMarginMs = 25,
            MpPerChunkRtoEnable = true,
            MpPerChunkRtoMinSec = 2.5,
            MpPerChunkRtoMaxSec = 8.0,
            MpRetransmitTimeoutSec = 10,
            MpZstdPayload = true,
            MpZstdLevel = 5
        }
    ];

    public static LaunchProfile GetById(string? id)
    {
        return BuiltInPresets.FirstOrDefault(p => string.Equals(p.Id, id, StringComparison.OrdinalIgnoreCase))
            ?? BuiltInPresets.First(p => p.Id == PresetIds.MpStandard);
    }

    public static LaunchProfile Compose(
        LaunchProfile baseProfile,
        bool lowSpecRescue,
        bool networkStabilize,
        Tier2BreakingConfig? tier2 = null)
    {
        if (baseProfile.IsCleanMode)
            return baseProfile with { Tier2 = Tier2BreakingConfig.Disabled };

        var result = baseProfile;

        if (lowSpecRescue)
        {
            result = result with
            {
                MpAllSpeedGovernor = true,
                MpTargetRenderMs = 33,
                MpInteractiveRenderMs = 16,
                MpInputHoldMs = 250,
                MpLagRescueEnable = true,
                MpLagRescueDutyPct = 45,
                MpLagRescueMaxRenderMs = 66,
                EntityAnimIntervalMs = 0,
                MpGovernWhenPaused = false
            };
        }

        if (networkStabilize)
        {
            result = result with
            {
                MpCongestionProfile = 1,
                MpInitInFlightChunks = 8,
                MpMaxInFlightChunks = 20,
                MpInitBurstChunks = 4,
                MpMinInFlightChunks = 4,
                MpRttBackoffEnable = true,
                MpRttInflateRatioPct = 140,
                MpRttInflateMarginMs = 25,
                MpPerChunkRtoEnable = true,
                MpPerChunkRtoMinSec = 2.5,
                MpPerChunkRtoMaxSec = 8.0,
                MpRetransmitTimeoutSec = 10,
                MpZstdLevel = 5
            };
        }

        string effectiveId = (lowSpecRescue, networkStabilize) switch
        {
            (true, true) => "mp_low_spec_congested",
            (true, false) => PresetIds.MpLowSpecRescue,
            (false, true) => PresetIds.MpCongestedNet,
            _ => baseProfile.Id
        };

        return result with
        {
            Id = effectiveId,
            Tier2 = tier2?.Normalize() ?? Tier2BreakingConfig.Disabled
        };
    }
}
