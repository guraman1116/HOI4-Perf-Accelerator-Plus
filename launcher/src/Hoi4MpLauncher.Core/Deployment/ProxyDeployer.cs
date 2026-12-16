using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace Hoi4MpLauncher.Core.Deployment;

public enum DeployStatus
{
    Success,
    UnknownProxyConflict,
    SourceFileMissing,
    Failed
}

public sealed record DeployResult(
    DeployStatus Status,
    string Message,
    bool VersionDllUpdated = false,
    bool PluginDllUpdated = false,
    string? VersionDllSha256 = null,
    string? PluginDllSha256 = null,
    string? ExistingProxySha256 = null)
{
    public string ShortPluginHash => ProxyDeployer.ShortHash(PluginDllSha256);
    public string ShortVersionHash => ProxyDeployer.ShortHash(VersionDllSha256);
}

public sealed record UninstallResult(
    bool Success,
    bool RemovedVersionDll,
    bool RemovedPluginDll,
    bool RemovedLaunchState,
    bool UnknownProxyPreserved,
    string Message);

public sealed class ProxyDeployer
{
    public const string OfficialV120VersionDllSha256 =
        "8A450EEE6CC76A43848689F18A22ABFDFCCC53D0BD2F5AA7CFE6E2122E1784F0";

    private static readonly UTF8Encoding Utf8NoBom = new(encoderShouldEmitUTF8Identifier: false);
    private readonly string _managedHistoryPath;

    public ProxyDeployer(string? managedHistoryPath = null)
    {
        _managedHistoryPath = string.IsNullOrWhiteSpace(managedHistoryPath)
            ? Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "Hoi4MpLauncher",
                "managed_proxy_hashes.json")
            : managedHistoryPath;
    }

    public static string ComputeSha256Hex(string filePath)
    {
        using var fs = new FileStream(filePath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        var hash = SHA256.HashData(fs);
        return Convert.ToHexString(hash);
    }

    public static string ShortHash(string? sha256Hex)
    {
        if (string.IsNullOrWhiteSpace(sha256Hex)) return "--------";
        return sha256Hex.Length >= 8 ? sha256Hex[..8].ToUpperInvariant() : sha256Hex.ToUpperInvariant();
    }

    public DeployResult Deploy(
        string hoi4Dir,
        string sourceVersionDllPath,
        string sourcePluginDllPath,
        bool forceOverwrite = false,
        IEnumerable<string>? additionalKnownHashes = null)
    {
        if (string.IsNullOrWhiteSpace(hoi4Dir) || !Directory.Exists(hoi4Dir))
            return new DeployResult(DeployStatus.Failed, $"HOI4 フォルダが存在しません: {hoi4Dir}");
        if (!File.Exists(sourceVersionDllPath))
            return new DeployResult(DeployStatus.SourceFileMissing, $"配置元の version.dll が見つかりません: {sourceVersionDllPath}");
        if (!File.Exists(sourcePluginDllPath))
            return new DeployResult(DeployStatus.SourceFileMissing, $"配置元の hoi4_perf_accel.dll が見つかりません: {sourcePluginDllPath}");

        try
        {
            string srcVersionHash = ComputeSha256Hex(sourceVersionDllPath);
            string srcPluginHash = ComputeSha256Hex(sourcePluginDllPath);

            string destVersionPath = Path.Combine(hoi4Dir, "version.dll");
            string pluginsDir = Path.Combine(hoi4Dir, "plugins");
            string destPluginPath = Path.Combine(pluginsDir, "hoi4_perf_accel.dll");

            var knownHashes = BuildKnownHashSet(srcVersionHash, additionalKnownHashes);

            if (File.Exists(destVersionPath))
            {
                string existingHash = ComputeSha256Hex(destVersionPath);
                if (!knownHashes.Contains(existingHash) && !forceOverwrite)
                {
                    return new DeployResult(
                        Status: DeployStatus.UnknownProxyConflict,
                        Message: $"既存の version.dll は管理外のファイルです (SHA-256: {ShortHash(existingHash)})。上書き確認が必要です。",
                        VersionDllSha256: srcVersionHash,
                        PluginDllSha256: srcPluginHash,
                        ExistingProxySha256: existingHash);
                }
            }

            Directory.CreateDirectory(pluginsDir);

            bool versionUpdated = CopyAtomicIfChanged(sourceVersionDllPath, destVersionPath, srcVersionHash);
            bool pluginUpdated = CopyAtomicIfChanged(sourcePluginDllPath, destPluginPath, srcPluginHash);

            RecordManagedHash(srcVersionHash);

            string msg = (versionUpdated || pluginUpdated)
                ? $"DLL 同期完了 (version={(versionUpdated ? "更新" : "最新")}, plugin={(pluginUpdated ? "更新" : "最新")} #{ShortHash(srcPluginHash)})"
                : $"DLL はすでに最新です (#{ShortHash(srcPluginHash)})";

            return new DeployResult(
                Status: DeployStatus.Success,
                Message: msg,
                VersionDllUpdated: versionUpdated,
                PluginDllUpdated: pluginUpdated,
                VersionDllSha256: srcVersionHash,
                PluginDllSha256: srcPluginHash);
        }
        catch (Exception ex)
        {
            return new DeployResult(DeployStatus.Failed, $"DLL 配置に失敗しました: {ex.Message}");
        }
    }

    public UninstallResult Uninstall(
        string hoi4Dir,
        bool forceDeleteUnknownProxy = false,
        IEnumerable<string>? additionalKnownHashes = null)
    {
        if (string.IsNullOrWhiteSpace(hoi4Dir) || !Directory.Exists(hoi4Dir))
        {
            return new UninstallResult(false, false, false, false, false, $"HOI4 フォルダが存在しません: {hoi4Dir}");
        }

        try
        {
            bool removedVersion = false;
            bool removedPlugin = false;
            bool removedLaunchState = false;
            bool unknownPreserved = false;

            string versionPath = Path.Combine(hoi4Dir, "version.dll");
            string pluginPath = Path.Combine(hoi4Dir, "plugins", "hoi4_perf_accel.dll");
            string launchStatePath = Path.Combine(hoi4Dir, "plugins", "launch_state.ini");

            if (File.Exists(versionPath))
            {
                var knownHashes = BuildKnownHashSet(null, additionalKnownHashes);
                string existingHash = ComputeSha256Hex(versionPath);
                if (knownHashes.Contains(existingHash) || forceDeleteUnknownProxy)
                {
                    File.Delete(versionPath);
                    removedVersion = true;
                }
                else
                {
                    unknownPreserved = true;
                }
            }

            if (File.Exists(pluginPath))
            {
                File.Delete(pluginPath);
                removedPlugin = true;
            }

            if (File.Exists(launchStatePath))
            {
                File.Delete(launchStatePath);
                removedLaunchState = true;
            }

            string summary = unknownPreserved
                ? "管理下プラグインを削除しました（未知の version.dll は保護のため残しました）。"
                : "クリーンアンインストール完了（管理下ファイルを削除しました）。";

            return new UninstallResult(true, removedVersion, removedPlugin, removedLaunchState, unknownPreserved, summary);
        }
        catch (Exception ex)
        {
            return new UninstallResult(false, false, false, false, false, $"アンインストールに失敗しました: {ex.Message}");
        }
    }

    public IReadOnlySet<string> LoadManagedHashes()
    {
        var result = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        try
        {
            if (File.Exists(_managedHistoryPath))
            {
                var json = File.ReadAllText(_managedHistoryPath, Encoding.UTF8);
                var list = JsonSerializer.Deserialize<List<string>>(json);
                if (list is not null)
                {
                    foreach (var h in list)
                    {
                        if (!string.IsNullOrWhiteSpace(h))
                            result.Add(h.Trim().ToUpperInvariant());
                    }
                }
            }
        }
        catch
        {
            // Ignore malformed history
        }

        return result;
    }

    private HashSet<string> BuildKnownHashSet(string? sourceVersionHash, IEnumerable<string>? additionalKnownHashes)
    {
        var set = new HashSet<string>(LoadManagedHashes(), StringComparer.OrdinalIgnoreCase)
        {
            OfficialV120VersionDllSha256
        };
        if (!string.IsNullOrWhiteSpace(sourceVersionHash))
            set.Add(sourceVersionHash.Trim().ToUpperInvariant());
        if (additionalKnownHashes is not null)
        {
            foreach (var h in additionalKnownHashes)
            {
                if (!string.IsNullOrWhiteSpace(h))
                    set.Add(h.Trim().ToUpperInvariant());
            }
        }
        return set;
    }

    private void RecordManagedHash(string sha256Hex)
    {
        var set = new HashSet<string>(LoadManagedHashes(), StringComparer.OrdinalIgnoreCase)
        {
            sha256Hex.Trim().ToUpperInvariant()
        };

        var dir = Path.GetDirectoryName(_managedHistoryPath);
        if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);

        var json = JsonSerializer.Serialize(set.OrderBy(x => x).ToList(), new JsonSerializerOptions { WriteIndented = true });
        var tmp = _managedHistoryPath + ".tmp";
        File.WriteAllText(tmp, json, Utf8NoBom);
        File.Move(tmp, _managedHistoryPath, overwrite: true);
    }

    private static bool CopyAtomicIfChanged(string sourcePath, string destPath, string sourceHash)
    {
        if (File.Exists(destPath))
        {
            var destHash = ComputeSha256Hex(destPath);
            if (string.Equals(destHash, sourceHash, StringComparison.OrdinalIgnoreCase))
            {
                return false;
            }
        }

        string tempPath = destPath + $".{Guid.NewGuid():N}.tmp";
        try
        {
            File.Copy(sourcePath, tempPath, overwrite: true);
            File.Move(tempPath, destPath, overwrite: true);
            return true;
        }
        catch
        {
            try
            {
                if (File.Exists(tempPath)) File.Delete(tempPath);
            }
            catch
            {
                // Ignore cleanup error
            }
            throw;
        }
    }
}
