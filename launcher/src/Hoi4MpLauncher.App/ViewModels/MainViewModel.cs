using System.Collections.ObjectModel;
using System.Globalization;
using System.IO;
using System.Text;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using Hoi4MpLauncher.Core.Deployment;
using Hoi4MpLauncher.Core.Detection;
using Hoi4MpLauncher.Core.Diagnostics;
using Hoi4MpLauncher.Core.Launch;
using Hoi4MpLauncher.Core.Mods;
using Hoi4MpLauncher.Core.Profiles;
using Hoi4MpLauncher.Core.Settings;
using Wpf.Ui.Controls;

namespace Hoi4MpLauncher.App.ViewModels;

public sealed record OptionChoice<T>(T Value, string Label);

public sealed partial class PresetItemViewModel : ObservableObject
{
    public LaunchProfile Profile { get; }
    public string Id => Profile.Id;
    public string DisplayName => Profile.DisplayName;
    public string ShortDisplayName { get; }
    public string TargetAudience => Profile.TargetAudience;
    public string Description => Profile.Description;
    public bool IsCleanMode => Profile.IsCleanMode;
    public string TooltipText { get; }

    [ObservableProperty]
    private bool _isRecommended;

    public PresetItemViewModel(LaunchProfile profile, bool isRecommended)
    {
        Profile = profile;
        _isRecommended = isRecommended;
        bool isJapanese = CultureInfo.CurrentUICulture.TwoLetterISOLanguageName.Equals("ja", StringComparison.OrdinalIgnoreCase);
        ShortDisplayName = ResolveLocalizedName(profile, isJapanese);
        string generalTarget = ResolveGeneralTargetAudience(profile);
        TooltipText = $"{ShortDisplayName}\n対象: {generalTarget}\n{profile.Description}";
    }

    private static string ResolveLocalizedName(LaunchProfile profile, bool isJapanese)
    {
        if (isJapanese)
        {
            return profile.Id switch
            {
                PresetIds.VanillaClean => "完全バニラ",
                PresetIds.MpStandard => "マルチ標準",
                PresetIds.MpLowSpecRescue => "マルチ低スペック",
                PresetIds.MpCongestedNet => "マルチ回線安定",
                _ => ExtractShortName(profile.DisplayName)
            };
        }

        return profile.Id switch
        {
            PresetIds.VanillaClean => "Vanilla Clean",
            PresetIds.MpStandard => "MP Standard",
            PresetIds.MpLowSpecRescue => "MP Low-Spec",
            PresetIds.MpCongestedNet => "MP Congested Net",
            _ => ExtractShortName(profile.DisplayName)
        };
    }

    private static string ResolveGeneralTargetAudience(LaunchProfile profile) => profile.Id switch
    {
        PresetIds.VanillaClean => "バニラ互換・動作確認向け",
        PresetIds.MpStandard => "標準〜高スペック・安定回線向け",
        PresetIds.MpLowSpecRescue => "低〜中スペック・処理負荷軽減向け",
        PresetIds.MpCongestedNet => "回線不安定・高遅延向け",
        _ => profile.TargetAudience
    };

    private static string ExtractShortName(string displayName)
    {
        int idx = displayName.IndexOfAny(['（', '(']);
        return idx > 0 ? displayName[..idx].Trim() : displayName;
    }
}

public sealed partial class MainViewModel : ObservableObject
{
    private readonly LauncherSettingsStore _settingsStore;
    private readonly SteamPathLocator _steamLocator;
    private readonly HardwareInspector _hardwareInspector;
    private readonly IniGenerator _iniGenerator;
    private readonly ProxyDeployer _proxyDeployer;
    private readonly ReleaseUpdater _releaseUpdater;
    private readonly PlaysetSyncService _playsetSync;
    private readonly GameLaunchService _gameLaunch;
    private readonly TelemetryAnalyzer _telemetryAnalyzer;
    private readonly LogBundleService _logBundleService;

    private LauncherSettings _settings;
    private PlaysetValidationResult? _lastPlaysetValidation;
    private CancellationTokenSource? _notificationCts;
    private bool _isInitializing;

    // UI bridge delegates wired by MainWindow
    public Func<string, bool>? ConfirmUnknownProxyOverwrite { get; set; }
    public Func<string, bool>? ConfirmAction { get; set; }
    public Func<string, string?>? BrowseFolderDialog { get; set; }
    public Action<string>? CopyToClipboardAction { get; set; }
    public Action<string>? RevealFileInExplorerAction { get; set; }

    // Core version & status
    [ObservableProperty] private string _coreVersionTag = LauncherSettings.DefaultCoreVersionTag;
    [ObservableProperty] private string _coreShortHash = "--------";
    [ObservableProperty] private string _statusBannerText = "準備完了";

    public string HeaderCoreBadge => $"Core {CoreVersionTag}  |  #{CoreShortHash}";

    partial void OnCoreVersionTagChanged(string value)
    {
        OnPropertyChanged(nameof(HeaderCoreBadge));
        OnPropertyChanged(nameof(VersionTooltipText));
        OnPropertyChanged(nameof(UpdateTooltipText));
    }

    partial void OnCoreShortHashChanged(string value)
    {
        OnPropertyChanged(nameof(HeaderCoreBadge));
        OnPropertyChanged(nameof(VersionTooltipText));
        OnPropertyChanged(nameof(UpdateTooltipText));
    }

    partial void OnStatusBannerTextChanged(string value)
    {
        OnPropertyChanged(nameof(VersionTooltipText));
    }

    // Transient InfoBar notification (only shown on user actions / warnings / errors)
    [ObservableProperty] private bool _isNotificationOpen;
    [ObservableProperty] private string _notificationMessage = string.Empty;
    [ObservableProperty] private InfoBarSeverity _notificationSeverity = InfoBarSeverity.Informational;

    // Dashboard: Hardware & Presets
    [ObservableProperty] private string _cpuSummary = "診断中...";
    [ObservableProperty] private string _ramSummary = "-";
    [ObservableProperty] private string _gpuSummary = "-";
    [ObservableProperty] private string _avx2Summary = "-";
    [ObservableProperty] private string _recommendationHeadline = string.Empty;
    [ObservableProperty] private string _syncStatusText = "未同期";
    [ObservableProperty] private PresetItemViewModel? _selectedPreset;
    [ObservableProperty] private bool _lowSpecRescueEnabled;
    [ObservableProperty] private bool _networkStabilizeEnabled;
    [ObservableProperty] private bool _zstdPayloadEnabled = true;
    [ObservableProperty] private bool _isLowSpecRecommended;

    // Tier 2 Breaking Logic & Compatibility Options (all OFF by default)
    [ObservableProperty] private bool _tier2Enabled;
    [ObservableProperty] private bool _tier2ChecksumGuard = true;
    [ObservableProperty] private bool _tier2DynamicAiSleep = true;
    [ObservableProperty] private int _tier2AiSleepDivisor = 4;
    [ObservableProperty] private int _tier2AiSleepWakeDays = 14;
    [ObservableProperty] private int _tier2AiStrategySleep = 1;
    [ObservableProperty] private int _tier2DefinesPreset = 1;
    [ObservableProperty] private int _tier2SupplyIntervalHours = 4;

    public IReadOnlyList<OptionChoice<int>> AiSleepDivisorChoices { get; } =
    [
        new(2, "1/2 (軽め)"),
        new(4, "1/4 (推奨)"),
        new(6, "1/6 (強め)"),
        new(8, "1/8 (最大)")
    ];

    public IReadOnlyList<OptionChoice<int>> AiStrategySleepChoices { get; } =
    [
        new(0, "OFF (バニラ)"),
        new(1, "平和小国の軍事停止 (推奨)"),
        new(2, "+ 平時大国の移動抑制")
    ];

    public IReadOnlyList<OptionChoice<int>> DefinesPresetChoices { get; } =
    [
        new(0, "OFF (バニラ)"),
        new(1, "バランス (推奨)"),
        new(2, "積極的 (高速重視)")
    ];

    public IReadOnlyList<OptionChoice<int>> SupplyIntervalChoices { get; } =
    [
        new(1, "1時間 (バニラ)"),
        new(2, "2時間"),
        new(4, "4時間 (推奨)"),
        new(6, "6時間"),
        new(12, "12時間")
    ];

    public bool IsAccelOptionsEnabled => SelectedPreset is not null && !SelectedPreset.IsCleanMode;
    public bool IsZstdToggleEnabled => IsAccelOptionsEnabled;
    public bool IsTier2SubOptionsEnabled => IsAccelOptionsEnabled && Tier2Enabled;
    public bool IsTier2AiSleepSubEnabled => IsTier2SubOptionsEnabled && Tier2DynamicAiSleep;

    public Tier2BreakingConfig CurrentTier2Config => IsAccelOptionsEnabled
        ? new Tier2BreakingConfig
        {
            Enabled = Tier2Enabled,
            ChecksumGuard = Tier2ChecksumGuard,
            DynamicAiSleep = Tier2DynamicAiSleep,
            AiSleepDivisor = Tier2AiSleepDivisor,
            AiSleepWakeDays = Tier2AiSleepWakeDays,
            AiStrategySleep = Tier2AiStrategySleep,
            DefinesPreset = Tier2DefinesPreset,
            SupplyIntervalHours = Tier2SupplyIntervalHours
        }.Normalize()
        : Tier2BreakingConfig.Disabled;

    public bool IsTier2Active => CurrentTier2Config.IsAnyBreakingActive;
    public string Tier2ConfigHashHex => CurrentTier2Config.ComputeConfigHashHex();
    public string Tier2BadgeText => IsTier2Active
        ? $"ON · #{Tier2ConfigHashHex}"
        : "OFF (バニラ互換)";

    partial void OnSyncStatusTextChanged(string value) => OnPropertyChanged(nameof(VersionTooltipText));

    partial void OnSelectedPresetChanged(PresetItemViewModel? value)
    {
        OnPropertyChanged(nameof(IsAccelOptionsEnabled));
        OnPropertyChanged(nameof(IsZstdToggleEnabled));
        OnPropertyChanged(nameof(IsTier2SubOptionsEnabled));
        OnPropertyChanged(nameof(IsTier2AiSleepSubEnabled));
        OnPropertyChanged(nameof(LaunchTooltipText));
        NotifyCompatibilityPropertiesChanged();
        if (!_isInitializing && value is not null)
        {
            _settings.SelectedPresetId = value.Id;
            _settingsStore.Save(_settings);
        }
    }

    partial void OnLowSpecRescueEnabledChanged(bool value)
    {
        OnPropertyChanged(nameof(LaunchTooltipText));
        NotifyCompatibilityPropertiesChanged();
        if (!_isInitializing)
        {
            _settings.LowSpecRescueEnabled = value;
            _settingsStore.Save(_settings);
        }
    }

    partial void OnNetworkStabilizeEnabledChanged(bool value)
    {
        OnPropertyChanged(nameof(LaunchTooltipText));
        NotifyCompatibilityPropertiesChanged();
        if (!_isInitializing)
        {
            _settings.NetworkStabilizeEnabled = value;
            _settingsStore.Save(_settings);
        }
    }

    partial void OnZstdPayloadEnabledChanged(bool value)
    {
        OnPropertyChanged(nameof(LaunchTooltipText));
        NotifyCompatibilityPropertiesChanged();
        if (!_isInitializing)
        {
            _settings.ZstdPayloadEnabled = value;
            _settingsStore.Save(_settings);
        }
    }

    partial void OnTier2EnabledChanged(bool value) => HandleTier2Changed(() => _settings.Tier2Enabled = value);
    partial void OnTier2ChecksumGuardChanged(bool value) => HandleTier2Changed(() => _settings.Tier2ChecksumGuard = value);
    partial void OnTier2DynamicAiSleepChanged(bool value) => HandleTier2Changed(() => _settings.Tier2DynamicAiSleep = value);
    partial void OnTier2AiSleepDivisorChanged(int value) => HandleTier2Changed(() => _settings.Tier2AiSleepDivisor = value);
    partial void OnTier2AiSleepWakeDaysChanged(int value) => HandleTier2Changed(() => _settings.Tier2AiSleepWakeDays = value);
    partial void OnTier2AiStrategySleepChanged(int value) => HandleTier2Changed(() => _settings.Tier2AiStrategySleep = value);
    partial void OnTier2DefinesPresetChanged(int value) => HandleTier2Changed(() => _settings.Tier2DefinesPreset = value);
    partial void OnTier2SupplyIntervalHoursChanged(int value) => HandleTier2Changed(() => _settings.Tier2SupplyIntervalHours = value);

    private void HandleTier2Changed(Action applyToSettings)
    {
        OnPropertyChanged(nameof(IsTier2SubOptionsEnabled));
        OnPropertyChanged(nameof(IsTier2AiSleepSubEnabled));
        OnPropertyChanged(nameof(LaunchTooltipText));
        NotifyCompatibilityPropertiesChanged();
        if (!_isInitializing)
        {
            applyToSettings();
            _settingsStore.Save(_settings);
        }
    }

    public ObservableCollection<PresetItemViewModel> Presets { get; } = [];

    // Mods tab
    public ObservableCollection<SharedModEntry> CurrentMods { get; } = [];
    public ObservableCollection<MissingModInfo> MissingMods { get; } = [];
    [ObservableProperty] private string _exportedShareCode = string.Empty;
    [ObservableProperty] private string _importShareCodeInput = string.Empty;
    [ObservableProperty] private string _importStatusText = string.Empty;
    [ObservableProperty] private bool _canApplyImportedPlayset;

    public string ModCountLabel => CurrentMods.Count == 1 ? "1 Mod" : $"{CurrentMods.Count} Mods";
    public bool HasMods => CurrentMods.Count > 0;
    public bool HasNoMods => CurrentMods.Count == 0;
    public bool HasMissingMods => MissingMods.Count > 0;
    public bool HasImportStatus => !string.IsNullOrWhiteSpace(ImportStatusText);

    partial void OnImportStatusTextChanged(string value) => OnPropertyChanged(nameof(HasImportStatus));

    // Diagnostics tab
    [ObservableProperty] private string _diagnosisHeadline = "テレメトリ未読込";
    [ObservableProperty] private string _cpuMetricsText = "データなし";
    [ObservableProperty] private string _networkMetricsText = "データなし";
    [ObservableProperty] private string _zstdMetricsText = "-";
    [ObservableProperty] private string _cpuMetricCompact = "データなし";
    [ObservableProperty] private string _networkMetricCompact = "データなし";
    [ObservableProperty] private string _zstdMetricCompact = "-";
    [ObservableProperty] private string _telemetryRecommendedPresetId = PresetIds.MpStandard;
    [ObservableProperty] private bool _hasTelemetryData;
    private bool _telemetryCpuBottleneck;
    private bool _telemetryNetworkCongestion;

    // Settings tab
    [ObservableProperty] private string _hoi4Directory = string.Empty;
    [ObservableProperty] private string _workshopDirectory = string.Empty;
    [ObservableProperty] private string _localDllDirectory = string.Empty;
    [ObservableProperty] private string _manifestUrl = LauncherSettings.DefaultManifestUrl;
    [ObservableProperty] private string _steamWrapSnippet = string.Empty;
    [ObservableProperty] private bool _isBusy;
    public bool IsNotBusy => !IsBusy;

    partial void OnIsBusyChanged(bool value) => OnPropertyChanged(nameof(IsNotBusy));
    partial void OnHoi4DirectoryChanged(string value) => OnPropertyChanged(nameof(VersionTooltipText));
    partial void OnSteamWrapSnippetChanged(string value) => OnPropertyChanged(nameof(WrapTooltipText));

    // Hover-only detailed ToolTips
    public string HardwareTooltipText =>
        $"ハードウェア自動診断\n" +
        $"CPU: {CpuSummary} ({Avx2Summary})\n" +
        $"RAM: {RamSummary}\n" +
        $"GPU: {GpuSummary}\n" +
        $"{RecommendationHeadline}";

    public string VersionTooltipText
    {
        get
        {
            var hoi4Text = string.IsNullOrWhiteSpace(Hoi4Directory) ? "未設定" : Hoi4Directory;
            return $"Core: {CoreVersionTag} (#{CoreShortHash})\n" +
                   $"DLL: {SyncStatusText}\n" +
                   $"HOI4: {hoi4Text}\n" +
                   $"状態: {StatusBannerText}";
        }
    }

    public string ModsTooltipText
    {
        get
        {
            if (CurrentMods.Count == 0)
                return "有効な Mod はありません（クリックして Mod 画面へ）";

            var sb = new StringBuilder();
            sb.AppendLine($"有効な Mod ({CurrentMods.Count} 件) — クリックして開く");
            int limit = Math.Min(CurrentMods.Count, 12);
            for (int i = 0; i < limit; i++)
            {
                sb.Append("・").Append(CurrentMods[i].Name);
                if (i < limit - 1 || CurrentMods.Count > limit)
                    sb.AppendLine();
            }
            if (CurrentMods.Count > limit)
            {
                sb.Append($"…他 {CurrentMods.Count - limit} 件");
            }
            return sb.ToString();
        }
    }

    public bool IsVanillaMpCompatible =>
        SelectedPreset is null || SelectedPreset.IsCleanMode || (!ZstdPayloadEnabled && !IsTier2Active);
    public bool IsVanillaMpIncompatible => !IsVanillaMpCompatible;
    public string VanillaCompatibilityLabel => IsVanillaMpCompatible
        ? "バニラMP互換"
        : (IsTier2Active ? $"バニラ非互換 · T2 #{Tier2ConfigHashHex}" : "バニラMP非互換");

    public string VanillaCompatibilityTooltipText
    {
        get
        {
            var presetName = SelectedPreset?.ShortDisplayName ?? "未選択";
            bool isClean = SelectedPreset?.IsCleanMode == true;

            string statusLine;
            string presetDetail;
            string zstdDetail;
            string tier2Detail;

            if (isClean)
            {
                statusLine = "完全バニラとの MP 互換性: 互換（完全バニラ）";
                presetDetail = $"プリセット: {presetName}（DLL 未ロード / mode=clean）";
                zstdDetail = "セーブ転送 Zstd 圧縮: 無効";
                tier2Detail = "破壊的最適化 (Tier 2): 無効";
            }
            else if (IsVanillaMpCompatible)
            {
                statusLine = "完全バニラとの MP 互換性: 互換";
                presetDetail = $"プリセット: {BuildActiveOptionSummary(presetName)}（プロトコル互換）";
                zstdDetail = "セーブ転送 Zstd 圧縮: OFF（未導入プレイヤーと接続可能）";
                tier2Detail = "破壊的最適化 (Tier 2): OFF（100% バニラチェックサム）";
            }
            else
            {
                statusLine = "完全バニラとの MP 互換性: 非互換（参加者全員の同一設定が必要）";
                presetDetail = $"プリセット: {BuildActiveOptionSummary(presetName)}（加速有効）";
                zstdDetail = ZstdPayloadEnabled
                    ? "セーブ転送 Zstd 圧縮: ON（未導入プレイヤー不可）"
                    : "セーブ転送 Zstd 圧縮: OFF";
                tier2Detail = IsTier2Active
                    ? $"破壊的最適化 (Tier 2): ON (#{Tier2ConfigHashHex} / ガード={(Tier2ChecksumGuard ? "ON" : "OFF")})"
                    : "破壊的最適化 (Tier 2): OFF";
            }

            string modDetail = CurrentMods.Count > 0
                ? $"有効な Mod: {CurrentMods.Count} 件（Mod 構成は参加者間で一致が必要）"
                : "有効な Mod: 0 件";

            return $"{statusLine}\n・{presetDetail}\n・{zstdDetail}\n・{tier2Detail}\n・{modDetail}";
        }
    }

    public string LaunchTooltipText
    {
        get
        {
            var presetName = SelectedPreset?.ShortDisplayName ?? "未選択";
            if (SelectedPreset?.IsCleanMode == true)
            {
                return $"Steam 経由で HOI4 を起動\nプリセット: {presetName}\nオプション: 無効（完全バニラ）";
            }

            string t2Line = IsTier2Active
                ? $"破壊的最適化: ON (#{Tier2ConfigHashHex} / AI Sleep={(Tier2DynamicAiSleep ? $"1/{Tier2AiSleepDivisor}" : "OFF")} / 仮想Strategy={Tier2AiStrategySleep} / Defines={Tier2DefinesPreset} / 補給={Tier2SupplyIntervalHours}h)"
                : "破壊的最適化: OFF";

            return $"Steam 経由で HOI4 を起動\n" +
                   $"プリセット: {presetName}\n" +
                   $"処理負荷軽減: {(LowSpecRescueEnabled ? "ON" : "OFF")} / 回線安定化: {(NetworkStabilizeEnabled ? "ON" : "OFF")}\n" +
                   $"セーブ転送 Zstd 圧縮: {(ZstdPayloadEnabled ? "ON" : "OFF")}\n" +
                   t2Line;
        }
    }

    public string Tier2MasterTooltipText =>
        "ゲームロジック・バニラ互換性を変える高効果な軽量化オプション群を有効化します。\nマルチプレイでは参加者全員のハッシュ (#XXXXXXXX) を一致させる必要があります。";

    public string Tier2ChecksumGuardTooltipText =>
        "有効な破壊的設定のハッシュを仮想 Defines (zz_hpa_tier2.lua / CHECKSUM_SALT) へ自動混入します。\n設定ズレがある参加者をマルチロビーの時点で確実に弾き、プレイ途中の OOS を防ぎます。";

    public string Tier2AiSleepTooltipText =>
        "非主要国かつ平時の AI 小国を、世界全体の戦争状況に応じて動的に間引き実行します（100% 決定論的）。\n主要国・人間プレイヤー・交戦国は常時 100% 実行され、参戦した瞬間に即座に通常復帰します（終戦後 14 日間の復帰猶予付き）。";

    public string Tier2AiStrategyTooltipText =>
        "仮想 AI Strategy (common/ai_strategy/zz_hpa_tier2_ai_sleep.txt) をメモリ上から注入します。\n工場建設・研究・NF・貿易などの内政は通常通り動かしつつ、平和な小国の部隊移動・前線再配置・駐屯・師団スパムを停止します（開戦と同時に即解除）。\n「+ 平時大国の移動抑制」では世界緊張度 25% 未満の平時大国の部隊移動も抑制します。";

    public string Tier2DefinesTooltipText =>
        "実ファイルを書き換えずメモリ上で Defines を上書きし、AI の師団スパム上限・小規模レンドリース・遠征軍・AI再評価間隔・MPラグ減速猶予を最適化します。";

    public string Tier2SupplyTooltipText =>
        "補給システム (UpdateSupply) の増分更新を N 時間おきに決定論的間引きします。\nフル再計算や領土変更・平和会議直後は自動的に即時更新されます。";

    public string LowSpecTooltipText =>
        "非操作時の描画を 30fps に抑えつつ入力時は即 60fps 復帰し、CPU 負荷上昇時（Duty 45%〜）に段階的な救済と 3D アニメ間引きを行います。\n低〜中スペック環境・処理落ち対策向け。";

    public string NetworkStabilizeTooltipText =>
        "転送開始時のバーストと同時チャンク数を抑え、RTT 上昇時の早期バックオフとチャンク別早期再送を強化します（Zstd 有効時は圧縮レベル 5）。\n回線不安定・高遅延環境向け。";

    public string ZstdTooltipText =>
        "MP セーブ転送データを透過 Zstd 圧縮します。\n未導入プレイヤーと遊ぶ場合は OFF にしてください。";

    private string BuildActiveOptionSummary(string presetName)
    {
        var opts = new List<string>(2);
        if (LowSpecRescueEnabled) opts.Add("処理負荷軽減");
        if (NetworkStabilizeEnabled) opts.Add("回線安定化");
        return opts.Count > 0 ? $"{presetName} + {string.Join(" / ", opts)}" : presetName;
    }

    public string WrapTooltipText =>
        $"Steam のプロパティ → 起動オプション に貼り付けると、Steam の「プレイ」ボタンから直接起動できます。\n\n{SteamWrapSnippet}";

    public string UpdateTooltipText =>
        $"現在のバージョン: {CoreVersionTag} (#{CoreShortHash})\n展開すると manifest.json URL を編集できます。";

    public MainViewModel(
        LauncherSettingsStore settingsStore,
        SteamPathLocator steamLocator,
        HardwareInspector hardwareInspector,
        IniGenerator iniGenerator,
        ProxyDeployer proxyDeployer,
        ReleaseUpdater releaseUpdater,
        PlaysetSyncService playsetSync,
        GameLaunchService gameLaunch,
        TelemetryAnalyzer telemetryAnalyzer,
        LogBundleService logBundleService)
    {
        _settingsStore = settingsStore;
        _steamLocator = steamLocator;
        _hardwareInspector = hardwareInspector;
        _iniGenerator = iniGenerator;
        _proxyDeployer = proxyDeployer;
        _releaseUpdater = releaseUpdater;
        _playsetSync = playsetSync;
        _gameLaunch = gameLaunch;
        _telemetryAnalyzer = telemetryAnalyzer;
        _logBundleService = logBundleService;

        _settings = _settingsStore.Load();
        InitializeState();
    }

    private void InitializeState()
    {
        _isInitializing = true;
        try
        {
            CoreVersionTag = string.IsNullOrWhiteSpace(_settings.CoreVersionTag)
                ? LauncherSettings.DefaultCoreVersionTag
                : _settings.CoreVersionTag;
            ManifestUrl = string.IsNullOrWhiteSpace(_settings.ManifestUrl)
                ? LauncherSettings.DefaultManifestUrl
                : _settings.ManifestUrl;
            ZstdPayloadEnabled = _settings.ZstdPayloadEnabled;
            Tier2Enabled = _settings.Tier2Enabled;
            Tier2ChecksumGuard = _settings.Tier2ChecksumGuard;
            Tier2DynamicAiSleep = _settings.Tier2DynamicAiSleep;
            Tier2AiSleepDivisor = _settings.Tier2AiSleepDivisor;
            Tier2AiSleepWakeDays = _settings.Tier2AiSleepWakeDays;
            Tier2AiStrategySleep = _settings.Tier2AiStrategySleep;
            Tier2DefinesPreset = _settings.Tier2DefinesPreset;
            Tier2SupplyIntervalHours = _settings.Tier2SupplyIntervalHours;

            // 1. Hardware diagnosis
            var hw = _hardwareInspector.Inspect();
            var hybridText = hw.IsHybridCpu ? $"Hybrid ({hw.PerfCoreCount}P+{hw.EffCoreCount}E)" : "Uniform";
            CpuSummary = $"{hw.PhysicalCores}C / {hw.LogicalCores}T ({hybridText})";
            RamSummary = hw.TotalRamMb > 0 ? $"{hw.TotalRamMb / 1024.0:F1} GB" : "不明";
            GpuSummary = hw.GpuVramMb > 0
                ? $"{hw.GpuName} ({hw.GpuVramMb / 1024.0:F1} GB{(hw.IsIntegratedGpuOnly ? " / iGPU" : string.Empty)})"
                : hw.GpuName;
            Avx2Summary = hw.Avx2Supported ? "AVX2 対応" : "SSE2 フォールバック";
            RecommendationHeadline = hw.RecommendationReason;
            OnPropertyChanged(nameof(HardwareTooltipText));

            IsLowSpecRecommended = string.Equals(hw.RecommendedPresetId, PresetIds.MpLowSpecRescue, StringComparison.OrdinalIgnoreCase);

            // Base presets only (Low-Spec Rescue & Network Stabilize are composable toggles under MP Standard)
            Presets.Clear();
            Presets.Add(new PresetItemViewModel(LaunchProfile.GetById(PresetIds.VanillaClean), isRecommended: false));
            Presets.Add(new PresetItemViewModel(LaunchProfile.GetById(PresetIds.MpStandard), isRecommended: true));

            // Migrate legacy 4-preset settings cleanly
            bool migratedLowSpec = _settings.LowSpecRescueEnabled ||
                                   string.Equals(_settings.SelectedPresetId, PresetIds.MpLowSpecRescue, StringComparison.OrdinalIgnoreCase);
            bool migratedNetStable = _settings.NetworkStabilizeEnabled ||
                                     string.Equals(_settings.SelectedPresetId, PresetIds.MpCongestedNet, StringComparison.OrdinalIgnoreCase);
            LowSpecRescueEnabled = migratedLowSpec;
            NetworkStabilizeEnabled = migratedNetStable;

            var initialPresetId = string.Equals(_settings.SelectedPresetId, PresetIds.VanillaClean, StringComparison.OrdinalIgnoreCase)
                ? PresetIds.VanillaClean
                : PresetIds.MpStandard;
            SelectedPreset = Presets.FirstOrDefault(p => string.Equals(p.Id, initialPresetId, StringComparison.OrdinalIgnoreCase))
                ?? Presets.FirstOrDefault(p => p.Id == PresetIds.MpStandard);

            // 2. Steam / HOI4 detection
            DetectHoi4Path(_settings.ManualHoi4Directory, showWarningIfMissing: true);

            // 3. Local DLL directory & hash badge
            LocalDllDirectory = ResolveLocalDllDirectory(_settings.LocalDllDirectory) ?? string.Empty;
            RefreshCoreHashAndSyncStatus();

            // 4. Steam --wrap snippet
            var exePath = Environment.ProcessPath ?? Path.Combine(AppContext.BaseDirectory, "Hoi4MpLauncher.exe");
            SteamWrapSnippet = GameLaunchService.BuildSteamLaunchOptionSnippet(exePath);

            // 5. Initial Mod list & Telemetry (silent)
            RefreshModsCore(notifyUser: false);
            RefreshTelemetryCore(notifyUser: false);
        }
        finally
        {
            _isInitializing = false;
        }
    }

    private void Notify(string message, InfoBarSeverity severity = InfoBarSeverity.Informational, bool autoClose = true)
    {
        StatusBannerText = message;
        NotificationMessage = message;
        NotificationSeverity = severity;
        IsNotificationOpen = true;

        _notificationCts?.Cancel();
        _notificationCts?.Dispose();
        _notificationCts = null;

        if (autoClose && severity is InfoBarSeverity.Informational or InfoBarSeverity.Success)
        {
            var cts = new CancellationTokenSource();
            _notificationCts = cts;
            _ = AutoDismissNotificationAsync(cts);
        }
    }

    private async Task AutoDismissNotificationAsync(CancellationTokenSource cts)
    {
        try
        {
            await Task.Delay(4000, cts.Token);
            if (!cts.IsCancellationRequested)
            {
                IsNotificationOpen = false;
            }
        }
        catch (TaskCanceledException)
        {
            // Superseded by a newer notification
        }
    }

    private void NotifyCompatibilityPropertiesChanged()
    {
        OnPropertyChanged(nameof(CurrentTier2Config));
        OnPropertyChanged(nameof(IsTier2Active));
        OnPropertyChanged(nameof(Tier2ConfigHashHex));
        OnPropertyChanged(nameof(Tier2BadgeText));
        OnPropertyChanged(nameof(IsVanillaMpCompatible));
        OnPropertyChanged(nameof(IsVanillaMpIncompatible));
        OnPropertyChanged(nameof(VanillaCompatibilityLabel));
        OnPropertyChanged(nameof(VanillaCompatibilityTooltipText));
    }

    private void NotifyModPropertiesChanged()
    {
        OnPropertyChanged(nameof(ModCountLabel));
        OnPropertyChanged(nameof(HasMods));
        OnPropertyChanged(nameof(HasNoMods));
        OnPropertyChanged(nameof(ModsTooltipText));
        OnPropertyChanged(nameof(VanillaCompatibilityTooltipText));
    }

    public static string? ResolveLocalDllDirectory(string? configuredDir)
    {
        var candidates = new List<string>();
        if (!string.IsNullOrWhiteSpace(configuredDir))
            candidates.Add(configuredDir);

        string baseDir = AppContext.BaseDirectory;
        candidates.Add(baseDir);
        candidates.Add(Path.Combine(baseDir, "core"));

        // Dev convenience: walk up looking for src/build containing version.dll & hoi4_perf_accel.dll
        var dir = new DirectoryInfo(baseDir);
        for (int i = 0; i < 7 && dir is not null; i++)
        {
            candidates.Add(Path.Combine(dir.FullName, "src", "build"));
            dir = dir.Parent;
        }

        foreach (var c in candidates)
        {
            if (Directory.Exists(c) &&
                File.Exists(Path.Combine(c, "version.dll")) &&
                File.Exists(Path.Combine(c, "hoi4_perf_accel.dll")))
            {
                return Path.GetFullPath(c);
            }
        }

        return !string.IsNullOrWhiteSpace(configuredDir) ? configuredDir : baseDir;
    }

    private void DetectHoi4Path(string? manualDir, bool showWarningIfMissing = false)
    {
        var loc = _steamLocator.Locate(manualDir);
        if (loc.IsValid && !string.IsNullOrWhiteSpace(loc.Hoi4Directory))
        {
            Hoi4Directory = loc.Hoi4Directory;
            WorkshopDirectory = loc.WorkshopDirectory ?? string.Empty;
            StatusBannerText = $"HOI4 検出完了 ({loc.DetectionSource})";
        }
        else
        {
            Hoi4Directory = manualDir ?? string.Empty;
            WorkshopDirectory = string.Empty;
            const string missingMsg = "HOI4 フォルダが自動検出できませんでした。設定画面で指定してください。";
            StatusBannerText = missingMsg;
            if (showWarningIfMissing)
            {
                Notify(missingMsg, InfoBarSeverity.Warning, autoClose: false);
            }
        }
    }

    private void RefreshCoreHashAndSyncStatus()
    {
        string? deployedPlugin = !string.IsNullOrWhiteSpace(Hoi4Directory)
            ? Path.Combine(Hoi4Directory, "plugins", "hoi4_perf_accel.dll")
            : null;
        string? localPlugin = !string.IsNullOrWhiteSpace(LocalDllDirectory)
            ? Path.Combine(LocalDllDirectory, "hoi4_perf_accel.dll")
            : null;

        try
        {
            if (deployedPlugin is not null && File.Exists(deployedPlugin))
            {
                var h = ProxyDeployer.ComputeSha256Hex(deployedPlugin);
                CoreShortHash = ProxyDeployer.ShortHash(h);
                SyncStatusText = $"配置済み (#{CoreShortHash})";
            }
            else if (localPlugin is not null && File.Exists(localPlugin))
            {
                var h = ProxyDeployer.ComputeSha256Hex(localPlugin);
                CoreShortHash = ProxyDeployer.ShortHash(h);
                SyncStatusText = $"ローカル DLL 待機中 (#{CoreShortHash}) — 起動時に自動配置";
            }
            else
            {
                CoreShortHash = "--------";
                SyncStatusText = "未配置（設定でローカル DLL フォルダ指定または更新取得）";
            }
        }
        catch
        {
            CoreShortHash = "--------";
            SyncStatusText = "ハッシュ計算エラー";
        }
    }

    // ==================== Dashboard Commands ====================

    [RelayCommand]
    private void LaunchGame()
    {
        if (SelectedPreset is null)
        {
            Notify("プリセットを選択してください。", InfoBarSeverity.Warning);
            return;
        }

        if (string.IsNullOrWhiteSpace(Hoi4Directory) || !File.Exists(Path.Combine(Hoi4Directory, "hoi4.exe")))
        {
            Notify("HOI4 フォルダ (hoi4.exe) が見つかりません。設定画面で指定してください。", InfoBarSeverity.Error, autoClose: false);
            return;
        }

        var profile = LaunchProfile.Compose(
            SelectedPreset.Profile,
            LowSpecRescueEnabled,
            NetworkStabilizeEnabled,
            CurrentTier2Config);

        // Deploy managed proxy & plugin DLLs if source DLLs are present
        string srcVer = Path.Combine(LocalDllDirectory, "version.dll");
        string srcPlug = Path.Combine(LocalDllDirectory, "hoi4_perf_accel.dll");
        if (File.Exists(srcVer) && File.Exists(srcPlug))
        {
            var deployResult = _proxyDeployer.Deploy(Hoi4Directory, srcVer, srcPlug, forceOverwrite: false);
            if (deployResult.Status == DeployStatus.UnknownProxyConflict)
            {
                var msg =
                    $"HOI4 フォルダに管理外の version.dll が存在します。\n\n" +
                    $"既存ファイル SHA-256: {deployResult.ExistingProxySha256}\n\n" +
                    $"上書きして管理型プロキシを配置しますか？（キャンセルすると起動を中止します）";
                bool confirmed = ConfirmUnknownProxyOverwrite?.Invoke(msg) ?? false;
                if (!confirmed)
                {
                    Notify("未知の version.dll 保護のため起動をキャンセルしました。", InfoBarSeverity.Warning);
                    return;
                }

                deployResult = _proxyDeployer.Deploy(Hoi4Directory, srcVer, srcPlug, forceOverwrite: true);
            }

            if (deployResult.Status != DeployStatus.Success)
            {
                Notify(deployResult.Message, InfoBarSeverity.Error, autoClose: false);
                return;
            }

            CoreShortHash = deployResult.ShortPluginHash;
            SyncStatusText = deployResult.Message;
        }
        else if (!profile.IsCleanMode && !File.Exists(Path.Combine(Hoi4Directory, "version.dll")))
        {
            Notify("配置元の version.dll / hoi4_perf_accel.dll が見つかりません。設定画面で指定してください。", InfoBarSeverity.Error, autoClose: false);
            return;
        }

        // Write active.ini and <HOI4_DIR>\plugins\launch_state.ini
        string launchStatePath = Path.Combine(Hoi4Directory, "plugins", "launch_state.ini");
        _iniGenerator.WriteConfigurationFiles(
            profile,
            _settingsStore.ActiveIniPath,
            launchStatePath,
            _settingsStore.LatestLogDirectory,
            zstdPayloadOverride: ZstdPayloadEnabled,
            overrides: _settings.CustomOverrides);

        SaveCurrentSettings();

        try
        {
            _gameLaunch.LaunchViaSteamUri();
            Notify(
                profile.IsCleanMode
                    ? $"{SelectedPreset.ShortDisplayName} で Steam 経由起動しました。"
                    : $"{BuildActiveOptionSummary(SelectedPreset.ShortDisplayName)} (Zstd={(ZstdPayloadEnabled ? "ON" : "OFF")}) で起動しました。",
                InfoBarSeverity.Success);
        }
        catch (Exception ex)
        {
            Notify($"Steam 起動に失敗しました: {ex.Message}", InfoBarSeverity.Error, autoClose: false);
        }
    }

    // ==================== Mods Commands ====================

    [RelayCommand]
    private void RefreshMods() => RefreshModsCore(notifyUser: true);

    private void RefreshModsCore(bool notifyUser)
    {
        try
        {
            var userDir = PlaysetSyncService.GetDefaultParadoxUserDataDir();
            var exported = _playsetSync.ExportPlayset(userDir);
            CurrentMods.Clear();
            foreach (var m in exported.Mods)
                CurrentMods.Add(m);
            NotifyModPropertiesChanged();

            if (notifyUser)
            {
                Notify($"有効な Mod を再読込しました ({CurrentMods.Count} 件)。", InfoBarSeverity.Informational);
            }
        }
        catch (Exception ex)
        {
            NotifyModPropertiesChanged();
            if (notifyUser)
            {
                Notify($"Mod 読込エラー: {ex.Message}", InfoBarSeverity.Error, autoClose: false);
            }
            else
            {
                StatusBannerText = $"Mod 読込エラー: {ex.Message}";
            }
        }
    }

    [RelayCommand]
    private void GenerateShareCode()
    {
        try
        {
            var userDir = PlaysetSyncService.GetDefaultParadoxUserDataDir();
            var payload = _playsetSync.ExportPlayset(userDir);
            ExportedShareCode = PlaysetSyncService.EncodeShareCode(payload);
            CopyToClipboardAction?.Invoke(ExportedShareCode);
            Notify($"共有コードをコピーしました ({payload.Mods.Count} Mod)。", InfoBarSeverity.Success);
        }
        catch (Exception ex)
        {
            Notify($"共有コード生成エラー: {ex.Message}", InfoBarSeverity.Error, autoClose: false);
        }
    }

    [RelayCommand]
    private void CopyShareCode()
    {
        if (string.IsNullOrWhiteSpace(ExportedShareCode)) return;
        CopyToClipboardAction?.Invoke(ExportedShareCode);
        Notify("共有コードをコピーしました。", InfoBarSeverity.Success);
    }

    [RelayCommand]
    private void ValidateShareCode()
    {
        MissingMods.Clear();
        OnPropertyChanged(nameof(HasMissingMods));
        CanApplyImportedPlayset = false;
        _lastPlaysetValidation = null;

        try
        {
            var payload = PlaysetSyncService.DecodeShareCode(ImportShareCodeInput);
            var userDir = PlaysetSyncService.GetDefaultParadoxUserDataDir();
            var validation = _playsetSync.ValidateImport(payload, WorkshopDirectory, userDir);
            _lastPlaysetValidation = validation;

            foreach (var m in validation.MissingMods)
                MissingMods.Add(m);
            OnPropertyChanged(nameof(HasMissingMods));

            CanApplyImportedPlayset = validation.IsReadyToApply;
            ImportStatusText = validation.IsReadyToApply
                ? $"検証OK: 全 {validation.InstalledMods.Count} Mod が揃っています。"
                : $"未購読 / 未配置 Mod が {validation.MissingMods.Count} 件あります。";

            Notify(
                ImportStatusText,
                validation.IsReadyToApply ? InfoBarSeverity.Success : InfoBarSeverity.Warning,
                autoClose: validation.IsReadyToApply);
        }
        catch (Exception ex)
        {
            ImportStatusText = $"共有コード解析エラー: {ex.Message}";
            Notify(ImportStatusText, InfoBarSeverity.Error, autoClose: false);
        }
    }

    [RelayCommand]
    private void OpenWorkshopPage(MissingModInfo? mod)
    {
        if (mod is null || string.IsNullOrWhiteSpace(mod.SteamWorkshopUrl)) return;
        try
        {
            _gameLaunch.OpenUrl(mod.SteamWorkshopUrl);
        }
        catch (Exception ex)
        {
            Notify($"Workshop ページ起動失敗: {ex.Message}", InfoBarSeverity.Error, autoClose: false);
        }
    }

    [RelayCommand]
    private void ApplyImportedPlayset()
    {
        if (_lastPlaysetValidation is null || !_lastPlaysetValidation.IsReadyToApply)
        {
            Notify("未購読 Mod を解消してから再度「検証」を実行してください。", InfoBarSeverity.Warning);
            return;
        }

        try
        {
            var userDir = PlaysetSyncService.GetDefaultParadoxUserDataDir();
            var bak = _playsetSync.ApplyPlayset(userDir, _lastPlaysetValidation.Payload);
            RefreshModsCore(notifyUser: false);
            Notify($"プレイセットを適用しました（バックアップ: {Path.GetFileName(bak)}）。", InfoBarSeverity.Success);
        }
        catch (Exception ex)
        {
            Notify($"プレイセット適用エラー: {ex.Message}", InfoBarSeverity.Error, autoClose: false);
        }
    }

    // ==================== Diagnostics Commands ====================

    [RelayCommand]
    private void RefreshTelemetry() => RefreshTelemetryCore(notifyUser: true);

    private void RefreshTelemetryCore(bool notifyUser)
    {
        string telemetryPath = Path.Combine(_settingsStore.LatestLogDirectory, "hoi4_mp_telemetry.jsonl");
        if (!File.Exists(telemetryPath) && !string.IsNullOrWhiteSpace(Hoi4Directory))
        {
            var fallback = Path.Combine(Hoi4Directory, "plugins", "hoi4_mp_telemetry.jsonl");
            if (File.Exists(fallback)) telemetryPath = fallback;
        }

        var summary = _telemetryAnalyzer.AnalyzeFile(telemetryPath);
        HasTelemetryData = summary.HasData;
        DiagnosisHeadline = summary.DiagnosisHeadline;
        TelemetryRecommendedPresetId = summary.RecommendedPresetId;
        _telemetryCpuBottleneck = summary.CpuBottleneckDetected;
        _telemetryNetworkCongestion = summary.NetworkCongestionDetected;

        if (summary.HasData)
        {
            CpuMetricCompact = $"p50 {summary.AvgWorkMsP50:F1} ms · {summary.AvgFpsActual:F1} FPS";
            CpuMetricsText =
                $"プロファイル: {summary.LastProfile} / AVX2: {(summary.Avx2Active ? "有効" : "SSE2")}\n" +
                $"Tick work_ms — p50平均: {summary.AvgWorkMsP50:F1}ms / p95最大: {summary.MaxWorkMsP95:F1}ms / ピーク: {summary.PeakWorkMsMax:F1}ms\n" +
                $"Duty Cycle — 平均: {summary.AvgDutyPctEma:F1}% / 最大: {summary.MaxDutyPctEma:F1}%  |  平均FPS: {summary.AvgFpsActual:F1}  |  Lag Rescue発動: {summary.LagRescueWindows}/{summary.TickWindowCount}回";

            NetworkMetricCompact = summary.TransferCount > 0
                ? $"{summary.TransferCount} 回 · min {summary.MinRttMs:F1} ms"
                : "記録なし";
            NetworkMetricsText = summary.TransferCount > 0
                ? $"転送回数: {summary.TransferCount}回  |  min_rtt: {summary.MinRttMs:F1}ms / 最大srtt: {summary.MaxSrttMs:F1}ms\n" +
                  $"RTTバックオフ: {summary.TotalRttBackoffs}回  |  早期選択再送: {summary.TotalEarlyRetransmits}回  |  バックプレッシャー停止: {summary.TotalBackpressurePauses}回"
                : "MP セーブ転送イベントはまだ記録されていません。";

            ZstdMetricCompact = summary.LastOrigBytes > 0
                ? (summary.LastZstdUsed
                    ? $"-{summary.ZstdReductionPct:F1}% ({summary.LastWireBytes / (1024.0 * 1024.0):F1} MB)"
                    : $"非圧縮 ({summary.LastWireBytes / (1024.0 * 1024.0):F1} MB)")
                : "-";
            ZstdMetricsText = summary.LastOrigBytes > 0
                ? $"直近転送サイズ: {summary.LastOrigBytes / (1024.0 * 1024.0):F1} MB → {summary.LastWireBytes / (1024.0 * 1024.0):F1} MB " +
                  $"({(summary.LastZstdUsed ? $"-{summary.ZstdReductionPct:F1}% Zstd" : "非圧縮 / バニラ互換")})"
                : "データなし";
        }
        else
        {
            CpuMetricCompact = "データなし";
            NetworkMetricCompact = "データなし";
            ZstdMetricCompact = "-";
            CpuMetricsText = "データなし";
            NetworkMetricsText = "データなし";
            ZstdMetricsText = "データなし";
        }

        if (notifyUser)
        {
            Notify(summary.HasData ? "テレメトリを再読込しました。" : "テレメトリファイルが見つかりません。", InfoBarSeverity.Informational);
        }
    }

    [RelayCommand]
    private void ApplyTelemetryRecommendation()
    {
        var standard = Presets.FirstOrDefault(p => p.Id == PresetIds.MpStandard);
        if (standard is null) return;

        SelectedPreset = standard;

        bool enableLowSpec = _telemetryCpuBottleneck ||
                             string.Equals(TelemetryRecommendedPresetId, PresetIds.MpLowSpecRescue, StringComparison.OrdinalIgnoreCase);
        bool enableNetStable = _telemetryNetworkCongestion ||
                               string.Equals(TelemetryRecommendedPresetId, PresetIds.MpCongestedNet, StringComparison.OrdinalIgnoreCase);

        if (enableLowSpec) LowSpecRescueEnabled = true;
        if (enableNetStable) NetworkStabilizeEnabled = true;

        Notify($"推奨設定（{BuildActiveOptionSummary(standard.ShortDisplayName)}）を適用しました。", InfoBarSeverity.Success);
    }

    [RelayCommand]
    private void ExportDiagnosticZip()
    {
        try
        {
            string bundleDir = Path.Combine(_settingsStore.AppDataRoot, "bundles");
            string zipPath = Path.Combine(bundleDir, $"hoi4_diag_{DateTime.Now:yyyyMMdd_HHmmss}.zip");

            string logDir = _settingsStore.LatestLogDirectory;
            if (!Directory.Exists(logDir) && !string.IsNullOrWhiteSpace(Hoi4Directory))
            {
                logDir = Path.Combine(Hoi4Directory, "plugins");
            }

            var req = new DiagnosticBundleRequest(
                LogDirectory: logDir,
                ActiveIniPath: _settingsStore.ActiveIniPath,
                ParadoxUserDataDir: PlaysetSyncService.GetDefaultParadoxUserDataDir(),
                OutputZipPath: zipPath);

            var result = _logBundleService.CreateDiagnosticZip(req);
            Notify($"診断 ZIP を保存しました ({result.IncludedEntries.Count} ファイル)。", InfoBarSeverity.Success);
            RevealFileInExplorerAction?.Invoke(result.ZipPath);
        }
        catch (Exception ex)
        {
            Notify($"診断 ZIP 作成エラー: {ex.Message}", InfoBarSeverity.Error, autoClose: false);
        }
    }

    // ==================== Settings Commands ====================

    [RelayCommand]
    private void AutoDetectHoi4()
    {
        _settings.ManualHoi4Directory = null;
        DetectHoi4Path(null, showWarningIfMissing: true);
        RefreshCoreHashAndSyncStatus();
        SaveCurrentSettings();
        if (!string.IsNullOrWhiteSpace(Hoi4Directory))
        {
            Notify($"HOI4 フォルダを検出しました: {Hoi4Directory}", InfoBarSeverity.Success);
        }
    }

    [RelayCommand]
    private void BrowseHoi4Directory()
    {
        var picked = BrowseFolderDialog?.Invoke("HOI4 インストールフォルダ (hoi4.exe があるフォルダ) を選択");
        if (!string.IsNullOrWhiteSpace(picked))
        {
            Hoi4Directory = picked;
            _settings.ManualHoi4Directory = picked;
            DetectHoi4Path(picked);
            RefreshCoreHashAndSyncStatus();
            SaveCurrentSettings();
            Notify("HOI4 フォルダを更新しました。", InfoBarSeverity.Success);
        }
    }

    [RelayCommand]
    private void BrowseLocalDllDirectory()
    {
        var picked = BrowseFolderDialog?.Invoke("version.dll / hoi4_perf_accel.dll の配置元フォルダを選択");
        if (!string.IsNullOrWhiteSpace(picked))
        {
            LocalDllDirectory = picked;
            _settings.LocalDllDirectory = picked;
            RefreshCoreHashAndSyncStatus();
            SaveCurrentSettings();
            Notify("ローカル DLL フォルダを更新しました。", InfoBarSeverity.Success);
        }
    }

    [RelayCommand]
    private void CopyWrapOption()
    {
        CopyToClipboardAction?.Invoke(SteamWrapSnippet);
        Notify("Steam 起動オプション (--wrap %command%) をコピーしました。", InfoBarSeverity.Success);
    }

    [RelayCommand]
    private async Task CheckAndApplyUpdateAsync()
    {
        if (string.IsNullOrWhiteSpace(ManifestUrl))
        {
            Notify("更新マニフェスト URL (manifest.json) を入力してください。", InfoBarSeverity.Warning);
            return;
        }

        IsBusy = true;
        try
        {
            SaveCurrentSettings();
            Notify("更新マニフェストを確認中...", InfoBarSeverity.Informational, autoClose: false);
            var check = await _releaseUpdater.CheckForUpdateAsync(ManifestUrl, CoreVersionTag);
            if (!check.Success || check.Manifest is null)
            {
                Notify(check.Message, InfoBarSeverity.Error, autoClose: false);
                return;
            }

            if (!check.UpdateAvailable)
            {
                Notify(check.Message, InfoBarSeverity.Informational);
                return;
            }

            string targetDir = string.IsNullOrWhiteSpace(LocalDllDirectory)
                ? Path.Combine(_settingsStore.AppDataRoot, "core")
                : LocalDllDirectory;

            Notify($"コア DLL ({check.Manifest.ReleaseTag}) をダウンロード＆検証中...", InfoBarSeverity.Informational, autoClose: false);
            var dl = await _releaseUpdater.UpdateCoreDllsAsync(check.Manifest, targetDir);
            if (dl.Success)
            {
                LocalDllDirectory = targetDir;
                CoreVersionTag = check.Manifest.ReleaseTag;
                SaveCurrentSettings();
                RefreshCoreHashAndSyncStatus();
                Notify(dl.Message, InfoBarSeverity.Success);
            }
            else
            {
                Notify(dl.Message, InfoBarSeverity.Error, autoClose: false);
            }
        }
        finally
        {
            IsBusy = false;
        }
    }

    [RelayCommand]
    private void UninstallProxy()
    {
        if (string.IsNullOrWhiteSpace(Hoi4Directory) || !Directory.Exists(Hoi4Directory))
        {
            Notify("HOI4 フォルダが指定されていません。", InfoBarSeverity.Warning);
            return;
        }

        bool confirmed = ConfirmAction?.Invoke(
            $"HOI4 フォルダから管理下の version.dll / plugins\\hoi4_perf_accel.dll / launch_state.ini を削除します。\n" +
            $"（管理外の未知 version.dll は保護されます）\n\n続行しますか？") ?? false;
        if (!confirmed) return;

        var result = _proxyDeployer.Uninstall(Hoi4Directory);
        RefreshCoreHashAndSyncStatus();
        Notify(result.Message, InfoBarSeverity.Success);
    }

    [RelayCommand]
    private void SaveSettings()
    {
        SaveCurrentSettings();
        DetectHoi4Path(string.IsNullOrWhiteSpace(Hoi4Directory) ? null : Hoi4Directory);
        RefreshCoreHashAndSyncStatus();
        Notify("設定を保存しました。", InfoBarSeverity.Success);
    }

    [RelayCommand]
    private void CopyTier2Hash()
    {
        string text = IsTier2Active ? $"T2 #{Tier2ConfigHashHex}" : "T2 OFF";
        CopyToClipboardAction?.Invoke(text);
        Notify($"破壊的設定ハッシュ ({text}) をコピーしました。", InfoBarSeverity.Success);
    }

    private void SaveCurrentSettings()
    {
        _settings.ManualHoi4Directory = string.IsNullOrWhiteSpace(Hoi4Directory) ? null : Hoi4Directory.Trim();
        _settings.LocalDllDirectory = string.IsNullOrWhiteSpace(LocalDllDirectory) ? null : LocalDllDirectory.Trim();
        _settings.ManifestUrl = ManifestUrl.Trim();
        _settings.CoreVersionTag = CoreVersionTag.Trim();
        _settings.LowSpecRescueEnabled = LowSpecRescueEnabled;
        _settings.NetworkStabilizeEnabled = NetworkStabilizeEnabled;
        _settings.ZstdPayloadEnabled = ZstdPayloadEnabled;
        _settings.Tier2Enabled = Tier2Enabled;
        _settings.Tier2ChecksumGuard = Tier2ChecksumGuard;
        _settings.Tier2DynamicAiSleep = Tier2DynamicAiSleep;
        _settings.Tier2AiSleepDivisor = Tier2AiSleepDivisor;
        _settings.Tier2AiSleepWakeDays = Tier2AiSleepWakeDays;
        _settings.Tier2AiStrategySleep = Tier2AiStrategySleep;
        _settings.Tier2DefinesPreset = Tier2DefinesPreset;
        _settings.Tier2SupplyIntervalHours = Tier2SupplyIntervalHours;
        if (SelectedPreset is not null)
            _settings.SelectedPresetId = SelectedPreset.Id;
        _settingsStore.Save(_settings);
    }
}
