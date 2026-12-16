using System.Text;
using System.Text.Json;
using Hoi4MpLauncher.Core.Profiles;

namespace Hoi4MpLauncher.Core.Settings;

public sealed class LauncherSettings
{
    public const string DefaultManifestUrl =
        "https://github.com/guraman1116/HOI4-Perf-Accelerator-Plus/releases/latest/download/manifest.json";
    public const string DefaultCoreVersionTag = "v1.0.5";

    public string? ManualHoi4Directory { get; set; }
    public string SelectedPresetId { get; set; } = PresetIds.MpStandard;
    public bool LowSpecRescueEnabled { get; set; } = false;
    public bool NetworkStabilizeEnabled { get; set; } = false;
    public bool ZstdPayloadEnabled { get; set; } = true;

    // Tier 2 Breaking Logic & Compatibility Options (master OFF by default)
    public bool Tier2Enabled { get; set; } = false;
    public bool Tier2ChecksumGuard { get; set; } = true;
    public bool Tier2DynamicAiSleep { get; set; } = true;
    public int Tier2AiSleepDivisor { get; set; } = 4;
    public int Tier2AiSleepWakeDays { get; set; } = 14;
    public int Tier2AiStrategySleep { get; set; } = 1;
    public int Tier2DefinesPreset { get; set; } = 1;
    public int Tier2SupplyIntervalHours { get; set; } = 4;

    public Tier2BreakingConfig ToTier2Config() => new Tier2BreakingConfig
    {
        Enabled = Tier2Enabled,
        ChecksumGuard = Tier2ChecksumGuard,
        DynamicAiSleep = Tier2DynamicAiSleep,
        AiSleepDivisor = Tier2AiSleepDivisor,
        AiSleepWakeDays = Tier2AiSleepWakeDays,
        AiStrategySleep = Tier2AiStrategySleep,
        DefinesPreset = Tier2DefinesPreset,
        SupplyIntervalHours = Tier2SupplyIntervalHours
    }.Normalize();
    public string? LocalDllDirectory { get; set; }
    public string ManifestUrl { get; set; } = DefaultManifestUrl;
    public string CoreVersionTag { get; set; } = DefaultCoreVersionTag;
    public Dictionary<string, Dictionary<string, string>> CustomOverrides { get; set; } =
        new(StringComparer.OrdinalIgnoreCase);
}

public sealed class LauncherSettingsStore
{
    private static readonly UTF8Encoding Utf8NoBom = new(encoderShouldEmitUTF8Identifier: false);
    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        WriteIndented = true,
        PropertyNameCaseInsensitive = true
    };

    public string AppDataRoot { get; }
    public string SettingsFilePath { get; }
    public string ProfilesDirectory => Path.Combine(AppDataRoot, "profiles");
    public string ActiveIniPath => Path.Combine(ProfilesDirectory, "active.ini");
    public string LatestLogDirectory => Path.Combine(AppDataRoot, "logs", "latest");
    public string ManagedHistoryPath => Path.Combine(AppDataRoot, "managed_proxy_hashes.json");

    public LauncherSettingsStore(string? customAppDataRoot = null)
    {
        AppDataRoot = string.IsNullOrWhiteSpace(customAppDataRoot)
            ? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Hoi4MpLauncher")
            : customAppDataRoot;
        SettingsFilePath = Path.Combine(AppDataRoot, "settings.json");
    }

    public LauncherSettings Load()
    {
        try
        {
            if (File.Exists(SettingsFilePath))
            {
                var json = File.ReadAllText(SettingsFilePath, Encoding.UTF8);
                var loaded = JsonSerializer.Deserialize<LauncherSettings>(json, JsonOptions);
                if (loaded is not null)
                {
                    loaded.CustomOverrides ??= new Dictionary<string, Dictionary<string, string>>(StringComparer.OrdinalIgnoreCase);
                    return loaded;
                }
            }
        }
        catch
        {
            // Return default settings if file is corrupted
        }

        return new LauncherSettings();
    }

    public void Save(LauncherSettings settings)
    {
        Directory.CreateDirectory(AppDataRoot);
        var json = JsonSerializer.Serialize(settings, JsonOptions);
        var tmp = SettingsFilePath + ".tmp";
        File.WriteAllText(tmp, json, Utf8NoBom);
        File.Move(tmp, SettingsFilePath, overwrite: true);
    }
}
