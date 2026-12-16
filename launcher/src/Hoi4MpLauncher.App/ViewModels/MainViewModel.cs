using System.Collections.ObjectModel;
using System.IO;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using Hoi4MpLauncher.Core.Deployment;
using Hoi4MpLauncher.Core.Detection;
using Hoi4MpLauncher.Core.Diagnostics;
using Hoi4MpLauncher.Core.Launch;
using Hoi4MpLauncher.Core.Mods;
using Hoi4MpLauncher.Core.Profiles;
using Hoi4MpLauncher.Core.Settings;

namespace Hoi4MpLauncher.App.ViewModels;

public sealed partial class PresetItemViewModel : ObservableObject
{
    public LaunchProfile Profile { get; }
    public string Id => Profile.Id;
    public string DisplayName => Profile.DisplayName;
    public string TargetAudience => Profile.TargetAudience;
    public string Description => Profile.Description;
    public bool IsCleanMode => Profile.IsCleanMode;

    [ObservableProperty]
    private bool _isRecommended;

    public PresetItemViewModel(LaunchProfile profile, bool isRecommended)
    {
        Profile = profile;
        _isRecommended = isRecommended;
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

    // UI bridge delegates wired by MainWindow
    public Func<string, bool>? ConfirmUnknownProxyOverwrite { get; set; }
    public Func<string, bool>? ConfirmAction { get; set; }
    public Func<string, string?>? BrowseFolderDialog { get; set; }
    public Action<string>? CopyToClipboardAction { get; set; }
    public Action<string>? RevealFileInExplorerAction { get; set; }

    // Header
    [ObservableProperty] private string _coreVersionTag = LauncherSettings.DefaultCoreVersionTag;
    [ObservableProperty] private string _coreShortHash = "--------";
    [ObservableProperty] private string _statusBannerText = "準備完了";

    public string HeaderCoreBadge => $"Core {CoreVersionTag}  |  #{CoreShortHash}";

    partial void OnCoreVersionTagChanged(string value) => OnPropertyChanged(nameof(HeaderCoreBadge));
    partial void OnCoreShortHashChanged(string value) => OnPropertyChanged(nameof(HeaderCoreBadge));

    // Dashboard: Hardware & Presets
    [ObservableProperty] private string _cpuSummary = "診断中...";
    [ObservableProperty] private string _ramSummary = "-";
    [ObservableProperty] private string _gpuSummary = "-";
    [ObservableProperty] private string _avx2Summary = "-";
    [ObservableProperty] private string _recommendationHeadline = string.Empty;
    [ObservableProperty] private string _syncStatusText = "未同期";
    [ObservableProperty] private PresetItemViewModel? _selectedPreset;
    [ObservableProperty] private bool _zstdPayloadEnabled = true;

    public bool IsZstdToggleEnabled => SelectedPreset is not null && !SelectedPreset.IsCleanMode;

    partial void OnSelectedPresetChanged(PresetItemViewModel? value)
    {
        OnPropertyChanged(nameof(IsZstdToggleEnabled));
        if (value is not null)
        {
            _settings.SelectedPresetId = value.Id;
            _settingsStore.Save(_settings);
        }
    }

    partial void OnZstdPayloadEnabledChanged(bool value)
    {
        _settings.ZstdPayloadEnabled = value;
        _settingsStore.Save(_settings);
    }

    public ObservableCollection<PresetItemViewModel> Presets { get; } = [];

    // Mods tab
    public ObservableCollection<SharedModEntry> CurrentMods { get; } = [];
    public ObservableCollection<MissingModInfo> MissingMods { get; } = [];
    [ObservableProperty] private string _exportedShareCode = string.Empty;
    [ObservableProperty] private string _importShareCodeInput = string.Empty;
    [ObservableProperty] private string _importStatusText = "共有コードを貼り付けて「検証」を押してください。";
    [ObservableProperty] private bool _canApplyImportedPlayset;

    // Diagnostics tab
    [ObservableProperty] private string _diagnosisHeadline = "テレメトリ未読込";
    [ObservableProperty] private string _cpuMetricsText = "-";
    [ObservableProperty] private string _networkMetricsText = "-";
    [ObservableProperty] private string _zstdMetricsText = "-";
    [ObservableProperty] private string _telemetryRecommendedPresetId = PresetIds.MpStandard;
    [ObservableProperty] private bool _hasTelemetryData;

    // Settings tab
    [ObservableProperty] private string _hoi4Directory = string.Empty;
    [ObservableProperty] private string _workshopDirectory = string.Empty;
    [ObservableProperty] private string _localDllDirectory = string.Empty;
    [ObservableProperty] private string _manifestUrl = LauncherSettings.DefaultManifestUrl;
    [ObservableProperty] private string _steamWrapSnippet = string.Empty;
    [ObservableProperty] private bool _isBusy;
    public bool IsNotBusy => !IsBusy;
    partial void OnIsBusyChanged(bool value) => OnPropertyChanged(nameof(IsNotBusy));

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
        CoreVersionTag = string.IsNullOrWhiteSpace(_settings.CoreVersionTag)
            ? LauncherSettings.DefaultCoreVersionTag
            : _settings.CoreVersionTag;
        ManifestUrl = string.IsNullOrWhiteSpace(_settings.ManifestUrl)
            ? LauncherSettings.DefaultManifestUrl
            : _settings.ManifestUrl;
        ZstdPayloadEnabled = _settings.ZstdPayloadEnabled;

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

        Presets.Clear();
        foreach (var p in LaunchProfile.BuiltInPresets)
        {
            Presets.Add(new PresetItemViewModel(p, string.Equals(p.Id, hw.RecommendedPresetId, StringComparison.OrdinalIgnoreCase)));
        }

        var initialPresetId = string.IsNullOrWhiteSpace(_settings.SelectedPresetId)
            ? hw.RecommendedPresetId
            : _settings.SelectedPresetId;
        SelectedPreset = Presets.FirstOrDefault(p => string.Equals(p.Id, initialPresetId, StringComparison.OrdinalIgnoreCase))
            ?? Presets.FirstOrDefault(p => p.Id == PresetIds.MpStandard);

        // 2. Steam / HOI4 detection
        DetectHoi4Path(_settings.ManualHoi4Directory);

        // 3. Local DLL directory & hash badge
        LocalDllDirectory = ResolveLocalDllDirectory(_settings.LocalDllDirectory) ?? string.Empty;
        RefreshCoreHashAndSyncStatus();

        // 4. Steam --wrap snippet
        var exePath = Environment.ProcessPath ?? Path.Combine(AppContext.BaseDirectory, "Hoi4MpLauncher.exe");
        SteamWrapSnippet = GameLaunchService.BuildSteamLaunchOptionSnippet(exePath);

        // 5. Initial Mod list & Telemetry
        RefreshMods();
        RefreshTelemetry();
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

    private void DetectHoi4Path(string? manualDir)
    {
        var loc = _steamLocator.Locate(manualDir);
        if (loc.IsValid && !string.IsNullOrWhiteSpace(loc.Hoi4Directory))
        {
            Hoi4Directory = loc.Hoi4Directory;
            WorkshopDirectory = loc.WorkshopDirectory ?? string.Empty;
            StatusBannerText = $"HOI4 検出完了 ({loc.DetectionSource}): {Hoi4Directory}";
        }
        else
        {
            Hoi4Directory = manualDir ?? string.Empty;
            WorkshopDirectory = string.Empty;
            StatusBannerText = "HOI4 フォルダが自動検出できませんでした。Settings タブで手動指定してください。";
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
                SyncStatusText = $"ローカル DLL 待機中 (#{CoreShortHash}) — 起動時に自動配置されます";
            }
            else
            {
                CoreShortHash = "--------";
                SyncStatusText = "未配置（Settings でローカル DLL フォルダ指定または更新取得してください）";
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
            StatusBannerText = "プリセットを選択してください。";
            return;
        }

        if (string.IsNullOrWhiteSpace(Hoi4Directory) || !File.Exists(Path.Combine(Hoi4Directory, "hoi4.exe")))
        {
            StatusBannerText = "HOI4 フォルダ (hoi4.exe) が見つかりません。Settings タブで指定してください。";
            return;
        }

        var profile = SelectedPreset.Profile;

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
                    StatusBannerText = "未知の version.dll 保護のため起動をキャンセルしました。";
                    return;
                }

                deployResult = _proxyDeployer.Deploy(Hoi4Directory, srcVer, srcPlug, forceOverwrite: true);
            }

            if (deployResult.Status != DeployStatus.Success)
            {
                StatusBannerText = deployResult.Message;
                return;
            }

            CoreShortHash = deployResult.ShortPluginHash;
            SyncStatusText = deployResult.Message;
        }
        else if (!profile.IsCleanMode && !File.Exists(Path.Combine(Hoi4Directory, "version.dll")))
        {
            StatusBannerText = "配置元の version.dll / hoi4_perf_accel.dll が見つかりません。Settings で指定してください。";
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
            StatusBannerText = profile.IsCleanMode
                ? "Vanilla Clean (mode=clean) で Steam 経由起動しました。"
                : $"{profile.DisplayName} (Zstd={(ZstdPayloadEnabled ? "ON" : "OFF")}) で Steam 経由起動しました。";
        }
        catch (Exception ex)
        {
            StatusBannerText = $"Steam 起動に失敗しました: {ex.Message}";
        }
    }

    // ==================== Mods Commands ====================

    [RelayCommand]
    private void RefreshMods()
    {
        try
        {
            var userDir = PlaysetSyncService.GetDefaultParadoxUserDataDir();
            var exported = _playsetSync.ExportPlayset(userDir);
            CurrentMods.Clear();
            foreach (var m in exported.Mods)
                CurrentMods.Add(m);
            StatusBannerText = $"現在の有効 Mod: {CurrentMods.Count} 件";
        }
        catch (Exception ex)
        {
            StatusBannerText = $"Mod 読込エラー: {ex.Message}";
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
            StatusBannerText = $"共有コードを生成しクリップボードへコピーしました ({payload.Mods.Count} Mod)。";
        }
        catch (Exception ex)
        {
            StatusBannerText = $"共有コード生成エラー: {ex.Message}";
        }
    }

    [RelayCommand]
    private void CopyShareCode()
    {
        if (string.IsNullOrWhiteSpace(ExportedShareCode)) return;
        CopyToClipboardAction?.Invoke(ExportedShareCode);
        StatusBannerText = "共有コードをコピーしました。";
    }

    [RelayCommand]
    private void ValidateShareCode()
    {
        MissingMods.Clear();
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

            CanApplyImportedPlayset = validation.IsReadyToApply;
            ImportStatusText = validation.IsReadyToApply
                ? $"検証OK: 全 {validation.InstalledMods.Count} Mod がローカルに存在します。「プレイセット適用」を押してください。"
                : $"未購読 / 未配置 Mod が {validation.MissingMods.Count} 件あります（下の一覧から Steam Workshop を開いて購読してください）。";
            StatusBannerText = ImportStatusText;
        }
        catch (Exception ex)
        {
            ImportStatusText = $"共有コード解析エラー: {ex.Message}";
            StatusBannerText = ImportStatusText;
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
            StatusBannerText = $"Workshop ページ起動失敗: {ex.Message}";
        }
    }

    [RelayCommand]
    private void ApplyImportedPlayset()
    {
        if (_lastPlaysetValidation is null || !_lastPlaysetValidation.IsReadyToApply)
        {
            StatusBannerText = "未購読 Mod を解消してから再度「検証」を実行してください。";
            return;
        }

        try
        {
            var userDir = PlaysetSyncService.GetDefaultParadoxUserDataDir();
            var bak = _playsetSync.ApplyPlayset(userDir, _lastPlaysetValidation.Payload);
            RefreshMods();
            StatusBannerText = $"dlc_load.json を適用しました（バックアップ: {Path.GetFileName(bak)}）。";
        }
        catch (Exception ex)
        {
            StatusBannerText = $"プレイセット適用エラー: {ex.Message}";
        }
    }

    // ==================== Diagnostics Commands ====================

    [RelayCommand]
    private void RefreshTelemetry()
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

        if (summary.HasData)
        {
            CpuMetricsText =
                $"プロファイル: {summary.LastProfile} / AVX2: {(summary.Avx2Active ? "有効" : "SSE2")}\n" +
                $"Tick work_ms — p50平均: {summary.AvgWorkMsP50:F1}ms / p95最大: {summary.MaxWorkMsP95:F1}ms / ピーク: {summary.PeakWorkMsMax:F1}ms\n" +
                $"Duty Cycle — 平均: {summary.AvgDutyPctEma:F1}% / 最大: {summary.MaxDutyPctEma:F1}%  |  平均FPS: {summary.AvgFpsActual:F1}  |  Lag Rescue発動: {summary.LagRescueWindows}/{summary.TickWindowCount}回";

            NetworkMetricsText = summary.TransferCount > 0
                ? $"転送回数: {summary.TransferCount}回  |  min_rtt: {summary.MinRttMs:F1}ms / 最大srtt: {summary.MaxSrttMs:F1}ms\n" +
                  $"RTTバックオフ: {summary.TotalRttBackoffs}回  |  早期選択再送: {summary.TotalEarlyRetransmits}回  |  バックプレッシャー停止: {summary.TotalBackpressurePauses}回"
                : "MP セーブ転送イベントはまだ記録されていません。";

            ZstdMetricsText = summary.LastOrigBytes > 0
                ? $"直近転送サイズ: {summary.LastOrigBytes / (1024.0 * 1024.0):F1} MB → {summary.LastWireBytes / (1024.0 * 1024.0):F1} MB " +
                  $"({(summary.LastZstdUsed ? $"-{summary.ZstdReductionPct:F1}% Zstd" : "非圧縮 / バニラ互換")})"
                : "-";
        }
        else
        {
            CpuMetricsText = "データなし";
            NetworkMetricsText = "データなし";
            ZstdMetricsText = "-";
        }
    }

    [RelayCommand]
    private void ApplyTelemetryRecommendation()
    {
        var target = Presets.FirstOrDefault(p => string.Equals(p.Id, TelemetryRecommendedPresetId, StringComparison.OrdinalIgnoreCase));
        if (target is not null)
        {
            SelectedPreset = target;
            StatusBannerText = $"診断推奨プリセット「{target.DisplayName}」を適用しました。";
        }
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
            StatusBannerText = $"診断ログ ZIP を保存しました ({result.IncludedEntries.Count} ファイル): {result.ZipPath}";
            RevealFileInExplorerAction?.Invoke(result.ZipPath);
        }
        catch (Exception ex)
        {
            StatusBannerText = $"診断 ZIP 作成エラー: {ex.Message}";
        }
    }

    // ==================== Settings Commands ====================

    [RelayCommand]
    private void AutoDetectHoi4()
    {
        _settings.ManualHoi4Directory = null;
        DetectHoi4Path(null);
        RefreshCoreHashAndSyncStatus();
        SaveCurrentSettings();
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
        }
    }

    [RelayCommand]
    private void CopyWrapOption()
    {
        CopyToClipboardAction?.Invoke(SteamWrapSnippet);
        StatusBannerText = "Steam 起動オプション (--wrap %command%) をコピーしました。";
    }

    [RelayCommand]
    private async Task CheckAndApplyUpdateAsync()
    {
        if (string.IsNullOrWhiteSpace(ManifestUrl))
        {
            StatusBannerText = "更新マニフェスト URL (manifest.json) を入力してください。";
            return;
        }

        IsBusy = true;
        try
        {
            SaveCurrentSettings();
            StatusBannerText = "更新マニフェストを確認中...";
            var check = await _releaseUpdater.CheckForUpdateAsync(ManifestUrl, CoreVersionTag);
            if (!check.Success || check.Manifest is null)
            {
                StatusBannerText = check.Message;
                return;
            }

            if (!check.UpdateAvailable)
            {
                StatusBannerText = check.Message;
                return;
            }

            string targetDir = string.IsNullOrWhiteSpace(LocalDllDirectory)
                ? Path.Combine(_settingsStore.AppDataRoot, "core")
                : LocalDllDirectory;

            StatusBannerText = $"コア DLL ({check.Manifest.ReleaseTag}) をダウンロード＆SHA-256 検証中...";
            var dl = await _releaseUpdater.UpdateCoreDllsAsync(check.Manifest, targetDir);
            if (dl.Success)
            {
                LocalDllDirectory = targetDir;
                CoreVersionTag = check.Manifest.ReleaseTag;
                SaveCurrentSettings();
                RefreshCoreHashAndSyncStatus();
            }
            StatusBannerText = dl.Message;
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
            StatusBannerText = "HOI4 フォルダが指定されていません。";
            return;
        }

        bool confirmed = ConfirmAction?.Invoke(
            $"HOI4 フォルダから管理下の version.dll / plugins\\hoi4_perf_accel.dll / launch_state.ini を削除します。\n" +
            $"（管理外の未知 version.dll は保護されます）\n\n続行しますか？") ?? false;
        if (!confirmed) return;

        var result = _proxyDeployer.Uninstall(Hoi4Directory);
        RefreshCoreHashAndSyncStatus();
        StatusBannerText = result.Message;
    }

    [RelayCommand]
    private void SaveSettings()
    {
        SaveCurrentSettings();
        DetectHoi4Path(string.IsNullOrWhiteSpace(Hoi4Directory) ? null : Hoi4Directory);
        RefreshCoreHashAndSyncStatus();
        StatusBannerText = "設定を保存しました。";
    }

    private void SaveCurrentSettings()
    {
        _settings.ManualHoi4Directory = string.IsNullOrWhiteSpace(Hoi4Directory) ? null : Hoi4Directory.Trim();
        _settings.LocalDllDirectory = string.IsNullOrWhiteSpace(LocalDllDirectory) ? null : LocalDllDirectory.Trim();
        _settings.ManifestUrl = ManifestUrl.Trim();
        _settings.CoreVersionTag = CoreVersionTag.Trim();
        _settings.ZstdPayloadEnabled = ZstdPayloadEnabled;
        if (SelectedPreset is not null)
            _settings.SelectedPresetId = SelectedPreset.Id;
        _settingsStore.Save(_settings);
    }
}
