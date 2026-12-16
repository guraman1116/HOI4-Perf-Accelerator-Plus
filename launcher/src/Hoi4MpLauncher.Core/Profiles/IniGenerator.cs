using System.Globalization;
using System.Text;

namespace Hoi4MpLauncher.Core.Profiles;

public sealed class IniGenerator
{
    private static readonly UTF8Encoding Utf8NoBom = new(encoderShouldEmitUTF8Identifier: false);

    private static readonly string[] SimAccelKeys =
    [
        "modifier_getvalue_accel",
        "array_insert_memmove",
        "varmap_find_accel",
        "supply_heap_floyd_sift",
        "strategic_air_invert",
        "sparse_remove_o1",
        "varmap_write_fastpath",
        "leaf_assert_bypass",
        "frustum_cull_simd",
        "script_const_fastpath",
        "rel_can_trade_hoist",
        "gauss_score_closedform",
        "supply_helpers_accel",
        "tree48_clear_iterative",
        "supply_motor_simd",
        "sound_fade_leaf",
        "unit_supply_shadow_scan",
        "varmap_clear_sso",
        "fixed_sqrt_tls_memo",
        "supply_memo_fastpath",
        "arr4_resize_sse2",
        "missing_ref_copy_fix",
        "heap8_sift_and_tag_eq",
        "supply_dijkstra_engine",
        "naval_astar_engine",
        "main_spike_leaves",
        "state_astar_engine",
        "overlord_stack_accel",
        "supply_motor_bsearch",
        "airbase_fused_update",
        "state_trade_hash_sync",
        "sort16_fill16_simd",
        "airbase_state_supply_sweep",
        "hash_and_mp_accel",
        "formula_micro_jit",
        "bool_trigger_micro_jit",
        "parallel_render_sort",
        "token_seqlock_and_hashed_str",
        "peace_and_area_accel",
        "resource_leaves_and_workers",
        "script_varmap_weather_frustum",
        "trade_naval_rail_frontline",
        "stutter_and_worker_opts",
        "varmap_inline_fast",
        "state_path_opt",
        "naval_path_opt",
        "state_trade_opt",
        "prod_and_arena_opt",
        "trade_bitmatrix_opt",
        "tree48_empty_fast",
        "supply_lambda_batch",
        "supply_score_accum_opt",
        "naval_path_memo_opt",
        "map_distance_lut_opt",
        "scriptval_micro_opts",
        "can_produce_inline_opt",
        "mod_add_batch_opt",
        "crt_memcmp_sse2_opt",
        "sim_leaf_fastpaths",
        "air_score_and_wings_opt"
    ];

    public string GenerateActiveIni(
        LaunchProfile profile,
        bool? zstdPayloadOverride = null,
        IReadOnlyDictionary<string, Dictionary<string, string>>? overrides = null)
    {
        bool zstdEnabled = zstdPayloadOverride ?? profile.MpZstdPayload;
        if (profile.IsCleanMode) zstdEnabled = false;
        var t2 = profile.IsCleanMode ? Tier2BreakingConfig.Disabled : profile.Tier2.Normalize();

        var sections = new List<(string Name, List<(string Key, string Value)> Entries)>
        {
            ("general",
            [
                ("enabled", profile.IsCleanMode ? "0" : "1"),
                ("log_bench", "1"),
                ("auto_exit_hours", "0"),
                ("body_contract_mode", "1")
            ]),
            ("memory",
            [
                ("mimalloc_slab", "1")
            ]),
            ("loading",
            [
                ("startup_vfs_cache", "1"),
                ("startup_seq_read_hint", "1"),
                ("startup_findfirst_accel", "1"),
                ("shader_disk_cache", "1"),
                ("shader_lookup_cache", "1"),
                ("texture_neg_cache", "1"),
                ("physfs_adaptive_buffer", "1"),
                ("buffered_file_logger", "1"),
                ("startup_prefetch", "1")
            ]),
            ("saving",
            [
                ("async_save_spool", "1")
            ]),
            ("mp_transfer",
            [
                ("mp_transfer_accel", Bool01(profile.MpTransferAccel)),
                ("mp_congestion_profile", IntStr(profile.MpCongestionProfile)),
                ("mp_init_in_flight_chunks", IntStr(profile.MpInitInFlightChunks)),
                ("mp_max_in_flight_chunks", IntStr(profile.MpMaxInFlightChunks)),
                ("mp_init_burst_chunks", IntStr(profile.MpInitBurstChunks)),
                ("mp_min_in_flight_chunks", IntStr(profile.MpMinInFlightChunks)),
                ("mp_immediate_ack_refill", Bool01(profile.MpImmediateAckRefill)),
                ("mp_bbr_pacing", Bool01(profile.MpBbrPacing)),
                ("mp_rtt_backoff_enable", Bool01(profile.MpRttBackoffEnable)),
                ("mp_rtt_inflate_ratio_pct", IntStr(profile.MpRttInflateRatioPct)),
                ("mp_rtt_inflate_margin_ms", IntStr(profile.MpRttInflateMarginMs)),
                ("mp_per_chunk_rto_enable", Bool01(profile.MpPerChunkRtoEnable)),
                ("mp_per_chunk_rto_min_sec", DoubleStr(profile.MpPerChunkRtoMinSec)),
                ("mp_per_chunk_rto_max_sec", DoubleStr(profile.MpPerChunkRtoMaxSec)),
                ("mp_retransmit_timeout_sec", IntStr(profile.MpRetransmitTimeoutSec)),
                ("mp_zstd_payload", Bool01(zstdEnabled)),
                ("mp_zstd_level", IntStr(profile.MpZstdLevel))
            ]),
            ("compression",
            [
                ("zlib_ng_bridge", "1"),
                ("deflate_level_cap", "0")
            ]),
            ("threadpool",
            [
                ("task_wait_backoff", "1"),
                ("worker_scout_yield", "1"),
                ("worker_spin_hold_us", "0"),
                ("normal_worker_cap", "0"),
                ("low_worker_cap", "0"),
                ("pin_hybrid_cores", "1"),
                ("lpt_static_shadow_steal", "1"),
                ("anti_bg_throttle", "1"),
                ("worker_wake_n_fix", "1"),
                ("worker_wake_storm_fix", "1"),
                ("worker_wake_cascade", "1")
            ]),
            ("frame_governor",
            [
                ("fg_speed5_decouple", Bool01(profile.FgSpeed5Decouple)),
                ("fg_speed5_render_ms", IntStr(profile.FgSpeed5RenderMs)),
                ("fg_idle_grace_ms", IntStr(profile.FgIdleGraceMs)),
                ("bg_render_interval_ms", IntStr(profile.BgRenderIntervalMs)),
                ("startup_skip_vsync", Bool01(profile.StartupSkipVsync)),
                ("mp_all_speed_governor", Bool01(profile.MpAllSpeedGovernor)),
                ("mp_target_render_ms", IntStr(profile.MpTargetRenderMs)),
                ("mp_interactive_render_ms", IntStr(profile.MpInteractiveRenderMs)),
                ("mp_input_hold_ms", IntStr(profile.MpInputHoldMs)),
                ("mp_lag_rescue_enable", Bool01(profile.MpLagRescueEnable)),
                ("mp_lag_rescue_duty_pct", IntStr(profile.MpLagRescueDutyPct)),
                ("mp_lag_rescue_max_render_ms", IntStr(profile.MpLagRescueMaxRenderMs)),
                ("entity_anim_interval_ms", IntStr(profile.EntityAnimIntervalMs)),
                ("mp_govern_when_paused", Bool01(profile.MpGovernWhenPaused))
            ]),
            ("sim_accel", SimAccelKeys.Select(k => (k, "1")).ToList()),
            ("tier2_breaking",
            [
                ("tier2_enabled", Bool01(t2.Enabled && t2.IsAnyBreakingActive)),
                ("tier2_checksum_guard", Bool01(t2.ChecksumGuard)),
                ("tier2_dynamic_ai_sleep", Bool01(t2.Enabled && t2.DynamicAiSleep)),
                ("tier2_ai_sleep_divisor", IntStr(t2.AiSleepDivisor)),
                ("tier2_ai_sleep_wake_days", IntStr(t2.AiSleepWakeDays)),
                ("tier2_ai_strategy_sleep", IntStr(t2.Enabled ? t2.AiStrategySleep : 0)),
                ("tier2_defines_preset", IntStr(t2.Enabled ? t2.DefinesPreset : 0)),
                ("tier2_supply_interval_hours", IntStr(t2.Enabled ? t2.SupplyIntervalHours : 1))
            ])
        };

        if (overrides is not null)
        {
            foreach (var (secName, kvMap) in overrides)
            {
                if (string.IsNullOrWhiteSpace(secName) || kvMap is null) continue;
                var secIdx = sections.FindIndex(s => string.Equals(s.Name, secName, StringComparison.OrdinalIgnoreCase));
                List<(string Key, string Value)> targetList;
                if (secIdx >= 0)
                {
                    targetList = sections[secIdx].Entries;
                }
                else
                {
                    targetList = [];
                    sections.Add((secName.Trim(), targetList));
                }

                foreach (var (key, value) in kvMap)
                {
                    if (string.IsNullOrWhiteSpace(key)) continue;
                    var existingIdx = targetList.FindIndex(e => string.Equals(e.Key, key, StringComparison.OrdinalIgnoreCase));
                    if (existingIdx >= 0)
                        targetList[existingIdx] = (targetList[existingIdx].Key, value);
                    else
                        targetList.Add((key.Trim(), value));
                }
            }
        }

        var sb = new StringBuilder(4096);
        sb.AppendLine($"; Generated by Hoi4MpLauncher (profile={profile.Id})");
        foreach (var (name, entries) in sections)
        {
            sb.Append('[').Append(name).AppendLine("]");
            foreach (var (key, value) in entries)
            {
                sb.Append(key).Append(" = ").AppendLine(value);
            }
            sb.AppendLine();
        }
        return sb.ToString();
    }

    public string GenerateLaunchStateIni(LaunchProfile profile, string activeIniPath, string logDir)
    {
        var sb = new StringBuilder(512);
        sb.AppendLine("[launch]");
        sb.AppendLine("; Managed by Hoi4MpLauncher (read by version.dll & hoi4_perf_accel.dll)");
        sb.Append("mode = ").AppendLine(profile.IsCleanMode ? "clean" : "accel");
        sb.Append("config_path = ").AppendLine(profile.IsCleanMode ? string.Empty : activeIniPath);
        sb.Append("log_dir = ").AppendLine(profile.IsCleanMode ? string.Empty : logDir);
        sb.Append("profile_name = ").AppendLine(profile.Id);
        return sb.ToString();
    }

    public void WriteConfigurationFiles(
        LaunchProfile profile,
        string activeIniPath,
        string launchStateIniPath,
        string logDir,
        bool? zstdPayloadOverride = null,
        IReadOnlyDictionary<string, Dictionary<string, string>>? overrides = null)
    {
        var activeDir = Path.GetDirectoryName(activeIniPath);
        if (!string.IsNullOrEmpty(activeDir)) Directory.CreateDirectory(activeDir);

        var launchDir = Path.GetDirectoryName(launchStateIniPath);
        if (!string.IsNullOrEmpty(launchDir)) Directory.CreateDirectory(launchDir);

        if (!profile.IsCleanMode && !string.IsNullOrWhiteSpace(logDir))
        {
            Directory.CreateDirectory(logDir);
        }

        var activeContent = GenerateActiveIni(profile, zstdPayloadOverride, overrides);
        var launchContent = GenerateLaunchStateIni(profile, activeIniPath, logDir);

        File.WriteAllText(activeIniPath, activeContent, Utf8NoBom);
        File.WriteAllText(launchStateIniPath, launchContent, Utf8NoBom);
    }

    private static string Bool01(bool value) => value ? "1" : "0";
    private static string IntStr(int value) => value.ToString(CultureInfo.InvariantCulture);
    private static string DoubleStr(double value) => value.ToString("0.0", CultureInfo.InvariantCulture);
}
