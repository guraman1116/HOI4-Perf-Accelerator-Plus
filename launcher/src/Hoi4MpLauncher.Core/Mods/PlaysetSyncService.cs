using System.IO.Compression;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;

namespace Hoi4MpLauncher.Core.Mods;

public sealed class DlcLoadFile
{
    [JsonPropertyName("enabled_mods")]
    public List<string> EnabledMods { get; set; } = [];

    [JsonPropertyName("disabled_dlcs")]
    public List<string> DisabledDlcs { get; set; } = [];

    [JsonExtensionData]
    public Dictionary<string, JsonElement>? ExtensionData { get; set; }
}

public sealed record SharedModEntry(
    [property: JsonPropertyName("descriptor")] string Descriptor,
    [property: JsonPropertyName("name")] string Name,
    [property: JsonPropertyName("workshop_id")] string? WorkshopId);

public sealed class PlaysetSharePayload
{
    [JsonPropertyName("schema_version")]
    public int SchemaVersion { get; set; } = 1;

    [JsonPropertyName("exported_at")]
    public string ExportedAtUtc { get; set; } = DateTime.UtcNow.ToString("O");

    [JsonPropertyName("mods")]
    public List<SharedModEntry> Mods { get; set; } = [];
}

public sealed record MissingModInfo(
    string Descriptor,
    string Name,
    string? WorkshopId,
    string? SteamWorkshopUrl);

public sealed record PlaysetValidationResult(
    PlaysetSharePayload Payload,
    IReadOnlyList<SharedModEntry> InstalledMods,
    IReadOnlyList<MissingModInfo> MissingMods)
{
    public bool IsReadyToApply => MissingMods.Count == 0;
}

public sealed partial class PlaysetSyncService
{
    public const string ShareCodePrefix = "HOI4MP1:";
    private static readonly UTF8Encoding Utf8NoBom = new(encoderShouldEmitUTF8Identifier: false);
    private static readonly JsonSerializerOptions CompactJsonOptions = new()
    {
        WriteIndented = false,
        PropertyNameCaseInsensitive = true
    };
    private static readonly JsonSerializerOptions PrettyJsonOptions = new()
    {
        WriteIndented = true,
        PropertyNameCaseInsensitive = true
    };

    [GeneratedRegex(@"^\s*name\s*=\s*(?:""([^""]*)""|([^\r\n#]+))", RegexOptions.Multiline | RegexOptions.IgnoreCase)]
    private static partial Regex ModNameRegex();

    [GeneratedRegex(@"^\s*remote_file_id\s*=\s*(?:""([^""]*)""|(\d+))", RegexOptions.Multiline | RegexOptions.IgnoreCase)]
    private static partial Regex RemoteFileIdRegex();

    public static string GetDefaultParadoxUserDataDir()
    {
        return Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments),
            "Paradox Interactive",
            "Hearts of Iron IV");
    }

    public DlcLoadFile LoadDlcLoad(string userDataDir)
    {
        var path = Path.Combine(userDataDir, "dlc_load.json");
        if (!File.Exists(path))
            return new DlcLoadFile();

        var json = File.ReadAllText(path, Encoding.UTF8);
        return JsonSerializer.Deserialize<DlcLoadFile>(json, PrettyJsonOptions) ?? new DlcLoadFile();
    }

    public static SharedModEntry ParseModDescriptor(string modFileContent, string relativeDescriptorPath)
    {
        string normalizedDesc = relativeDescriptorPath.Replace('\\', '/');
        string name = Path.GetFileNameWithoutExtension(normalizedDesc);
        string? remoteId = null;

        if (!string.IsNullOrWhiteSpace(modFileContent))
        {
            var nameMatch = ModNameRegex().Match(modFileContent);
            if (nameMatch.Success)
            {
                var captured = nameMatch.Groups[1].Success ? nameMatch.Groups[1].Value : nameMatch.Groups[2].Value;
                if (!string.IsNullOrWhiteSpace(captured))
                    name = captured.Trim();
            }

            var idMatch = RemoteFileIdRegex().Match(modFileContent);
            if (idMatch.Success)
            {
                var captured = idMatch.Groups[1].Success ? idMatch.Groups[1].Value : idMatch.Groups[2].Value;
                if (!string.IsNullOrWhiteSpace(captured))
                    remoteId = captured.Trim();
            }
        }

        // Fallback: extract ugc_<id>.mod workshop ID if remote_file_id was omitted
        if (string.IsNullOrWhiteSpace(remoteId))
        {
            var fileName = Path.GetFileNameWithoutExtension(normalizedDesc);
            if (fileName.StartsWith("ugc_", StringComparison.OrdinalIgnoreCase) &&
                fileName.Length > 4 &&
                fileName[4..].All(char.IsDigit))
            {
                remoteId = fileName[4..];
            }
        }

        return new SharedModEntry(normalizedDesc, name, remoteId);
    }

    public PlaysetSharePayload ExportPlayset(string userDataDir)
    {
        var dlcLoad = LoadDlcLoad(userDataDir);
        var payload = new PlaysetSharePayload
        {
            SchemaVersion = 1,
            ExportedAtUtc = DateTime.UtcNow.ToString("O")
        };

        foreach (var rawDesc in dlcLoad.EnabledMods)
        {
            if (string.IsNullOrWhiteSpace(rawDesc)) continue;
            var rel = rawDesc.Replace('\\', '/');
            var fullModPath = Path.Combine(userDataDir, rel.Replace('/', Path.DirectorySeparatorChar));
            string content = File.Exists(fullModPath) ? File.ReadAllText(fullModPath, Encoding.UTF8) : string.Empty;
            payload.Mods.Add(ParseModDescriptor(content, rel));
        }

        return payload;
    }

    public static string EncodeShareCode(PlaysetSharePayload payload)
    {
        var jsonBytes = JsonSerializer.SerializeToUtf8Bytes(payload, CompactJsonOptions);
        using var ms = new MemoryStream();
        using (var deflate = new DeflateStream(ms, CompressionLevel.Optimal, leaveOpen: true))
        {
            deflate.Write(jsonBytes, 0, jsonBytes.Length);
        }
        var compressed = ms.ToArray();
        string b64Url = Convert.ToBase64String(compressed)
            .Replace('+', '-')
            .Replace('/', '_')
            .TrimEnd('=');
        return ShareCodePrefix + b64Url;
    }

    public static PlaysetSharePayload DecodeShareCode(string shareCodeOrJson)
    {
        if (string.IsNullOrWhiteSpace(shareCodeOrJson))
            throw new FormatException("共有コードが空です。");

        var trimmed = shareCodeOrJson.Trim();

        // Raw JSON fallback
        if (trimmed.StartsWith('{'))
        {
            var rawPayload = JsonSerializer.Deserialize<PlaysetSharePayload>(trimmed, CompactJsonOptions)
                ?? throw new FormatException("JSON のデシリアライズに失敗しました。");
            rawPayload.Mods ??= [];
            return rawPayload;
        }

        if (!trimmed.StartsWith(ShareCodePrefix, StringComparison.OrdinalIgnoreCase))
            throw new FormatException($"共有コードのプレフィックス '{ShareCodePrefix}' が見つかりません。");

        string b64Url = trimmed[ShareCodePrefix.Length..].Trim();
        string b64 = b64Url.Replace('-', '+').Replace('_', '/');
        int mod = b64.Length % 4;
        if (mod == 2) b64 += "==";
        else if (mod == 3) b64 += "=";
        else if (mod == 1) throw new FormatException("共有コードの Base64Url 長が不正です。");

        byte[] compressed = Convert.FromBase64String(b64);
        using var inMs = new MemoryStream(compressed);
        using var deflate = new DeflateStream(inMs, CompressionMode.Decompress);
        using var outMs = new MemoryStream();
        deflate.CopyTo(outMs);

        var payload = JsonSerializer.Deserialize<PlaysetSharePayload>(outMs.ToArray(), CompactJsonOptions)
            ?? throw new FormatException("共有コードの内容が不正です。");
        payload.Mods ??= [];
        return payload;
    }

    public PlaysetValidationResult ValidateImport(
        PlaysetSharePayload payload,
        string? workshopContentDir,
        string? userDataDir = null)
    {
        var installed = new List<SharedModEntry>();
        var missing = new List<MissingModInfo>();

        foreach (var mod in payload.Mods)
        {
            bool exists;
            if (!string.IsNullOrWhiteSpace(mod.WorkshopId))
            {
                exists = !string.IsNullOrWhiteSpace(workshopContentDir) &&
                         Directory.Exists(Path.Combine(workshopContentDir, mod.WorkshopId));
            }
            else
            {
                // Local (non-Workshop) mod: check descriptor file in userDataDir
                exists = !string.IsNullOrWhiteSpace(userDataDir) &&
                         File.Exists(Path.Combine(userDataDir, mod.Descriptor.Replace('/', Path.DirectorySeparatorChar)));
            }

            if (exists)
            {
                installed.Add(mod);
            }
            else
            {
                string? url = !string.IsNullOrWhiteSpace(mod.WorkshopId)
                    ? $"steam://url/CommunityFilePage/{mod.WorkshopId}"
                    : null;
                missing.Add(new MissingModInfo(mod.Descriptor, mod.Name, mod.WorkshopId, url));
            }
        }

        return new PlaysetValidationResult(payload, installed, missing);
    }

    public string ApplyPlayset(string userDataDir, PlaysetSharePayload payload)
    {
        Directory.CreateDirectory(userDataDir);
        var dlcLoadPath = Path.Combine(userDataDir, "dlc_load.json");
        var backupPath = dlcLoadPath + ".bak";

        DlcLoadFile model;
        if (File.Exists(dlcLoadPath))
        {
            File.Copy(dlcLoadPath, backupPath, overwrite: true);
            model = LoadDlcLoad(userDataDir);
        }
        else
        {
            model = new DlcLoadFile();
        }

        model.EnabledMods = payload.Mods
            .Select(m => m.Descriptor.Replace('\\', '/'))
            .Distinct(StringComparer.OrdinalIgnoreCase)
            .ToList();

        var json = JsonSerializer.Serialize(model, PrettyJsonOptions);
        var tmpPath = dlcLoadPath + ".tmp";
        File.WriteAllText(tmpPath, json, Utf8NoBom);
        File.Move(tmpPath, dlcLoadPath, overwrite: true);

        return backupPath;
    }
}
