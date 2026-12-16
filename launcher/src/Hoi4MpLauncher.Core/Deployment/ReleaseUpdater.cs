using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace Hoi4MpLauncher.Core.Deployment;

public sealed class ReleaseFileEntry
{
    [JsonPropertyName("url")]
    public string Url { get; set; } = string.Empty;

    [JsonPropertyName("sha256")]
    public string Sha256 { get; set; } = string.Empty;
}

public sealed class ReleaseManifest
{
    [JsonPropertyName("schema_version")]
    public int SchemaVersion { get; set; } = 1;

    [JsonPropertyName("release_tag")]
    public string ReleaseTag { get; set; } = string.Empty;

    [JsonPropertyName("published_at")]
    public string PublishedAt { get; set; } = string.Empty;

    [JsonPropertyName("min_hoi4_version")]
    public string MinHoi4Version { get; set; } = string.Empty;

    [JsonPropertyName("files")]
    public Dictionary<string, ReleaseFileEntry> Files { get; set; } = new(StringComparer.OrdinalIgnoreCase);

    [JsonPropertyName("notes")]
    public string Notes { get; set; } = string.Empty;
}

public sealed record FileUpdateResult(
    bool Success,
    string Message,
    string? ExpectedSha256 = null,
    string? ActualSha256 = null);

public sealed record UpdateCheckResult(
    bool Success,
    bool UpdateAvailable,
    ReleaseManifest? Manifest,
    string Message);

public sealed class ReleaseUpdater : IDisposable
{
    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        PropertyNameCaseInsensitive = true
    };

    private readonly HttpClient _httpClient;
    private readonly bool _ownsClient;

    public ReleaseUpdater(HttpMessageHandler? handler = null)
    {
        if (handler is not null)
        {
            _httpClient = new HttpClient(handler, disposeHandler: false);
            _ownsClient = true;
        }
        else
        {
            _httpClient = new HttpClient();
            _ownsClient = true;
        }
        _httpClient.Timeout = TimeSpan.FromSeconds(60);
        _httpClient.DefaultRequestHeaders.UserAgent.ParseAdd("Hoi4MpLauncher/1.0");
    }

    public async Task<ReleaseManifest?> FetchManifestAsync(string manifestUrl, CancellationToken ct = default)
    {
        if (string.IsNullOrWhiteSpace(manifestUrl))
            throw new ArgumentException("Manifest URL is empty.", nameof(manifestUrl));

        using var resp = await _httpClient.GetAsync(manifestUrl, ct).ConfigureAwait(false);
        resp.EnsureSuccessStatusCode();
        await using var stream = await resp.Content.ReadAsStreamAsync(ct).ConfigureAwait(false);
        return await JsonSerializer.DeserializeAsync<ReleaseManifest>(stream, JsonOptions, ct).ConfigureAwait(false);
    }

    public async Task<UpdateCheckResult> CheckForUpdateAsync(
        string manifestUrl,
        string currentVersion,
        CancellationToken ct = default)
    {
        try
        {
            var manifest = await FetchManifestAsync(manifestUrl, ct).ConfigureAwait(false);
            if (manifest is null || string.IsNullOrWhiteSpace(manifest.ReleaseTag))
            {
                return new UpdateCheckResult(false, false, null, "manifest.json の解析に失敗しました。");
            }

            bool isNewer = IsNewerVersion(currentVersion, manifest.ReleaseTag);
            string msg = isNewer
                ? $"新しいバージョンが利用可能です: {currentVersion} → {manifest.ReleaseTag}"
                : $"最新バージョンです ({currentVersion})";
            return new UpdateCheckResult(true, isNewer, manifest, msg);
        }
        catch (Exception ex)
        {
            return new UpdateCheckResult(false, false, null, $"更新確認に失敗しました: {ex.Message}");
        }
    }

    public static bool IsNewerVersion(string currentVersion, string remoteTag)
    {
        if (!TryParseSemVer(currentVersion, out var cur) || !TryParseSemVer(remoteTag, out var rem))
        {
            return !string.Equals(
                currentVersion?.Trim().TrimStart('v', 'V'),
                remoteTag?.Trim().TrimStart('v', 'V'),
                StringComparison.OrdinalIgnoreCase);
        }
        return rem > cur;
    }

    public static bool TryParseSemVer(string? raw, out Version version)
    {
        version = new Version(0, 0, 0);
        if (string.IsNullOrWhiteSpace(raw)) return false;

        var s = raw.Trim();
        if (s.StartsWith('v') || s.StartsWith('V')) s = s[1..];
        int dashIdx = s.IndexOfAny(['-', '+']);
        if (dashIdx >= 0) s = s[..dashIdx];

        if (Version.TryParse(s, out var parsed) && parsed is not null)
        {
            version = new Version(
                Math.Max(0, parsed.Major),
                Math.Max(0, parsed.Minor),
                Math.Max(0, parsed.Build),
                Math.Max(0, parsed.Revision));
            return true;
        }
        return false;
    }

    public async Task<FileUpdateResult> DownloadAndVerifyFileAsync(
        string url,
        string expectedSha256,
        string destinationPath,
        CancellationToken ct = default)
    {
        if (string.IsNullOrWhiteSpace(url))
            return new FileUpdateResult(false, "ダウンロード URL が空です。");
        if (string.IsNullOrWhiteSpace(expectedSha256))
            return new FileUpdateResult(false, "期待する SHA-256 ハッシュが空です。");

        var destDir = Path.GetDirectoryName(destinationPath);
        if (!string.IsNullOrEmpty(destDir)) Directory.CreateDirectory(destDir);

        string tempPath = destinationPath + $".{Guid.NewGuid():N}.download.tmp";
        try
        {
            using var resp = await _httpClient.GetAsync(url, HttpCompletionOption.ResponseHeadersRead, ct).ConfigureAwait(false);
            resp.EnsureSuccessStatusCode();

            string actualHash;
            await using (var httpStream = await resp.Content.ReadAsStreamAsync(ct).ConfigureAwait(false))
            await using (var fs = new FileStream(tempPath, FileMode.Create, FileAccess.Write, FileShare.None, 81920, useAsync: true))
            using (var sha = IncrementalHash.CreateHash(HashAlgorithmName.SHA256))
            {
                var buffer = new byte[81920];
                int read;
                while ((read = await httpStream.ReadAsync(buffer, ct).ConfigureAwait(false)) > 0)
                {
                    sha.AppendData(buffer, 0, read);
                    await fs.WriteAsync(buffer.AsMemory(0, read), ct).ConfigureAwait(false);
                }
                actualHash = Convert.ToHexString(sha.GetHashAndReset());
            }

            string normalizedExpected = expectedSha256.Trim().ToUpperInvariant();
            if (!string.Equals(actualHash, normalizedExpected, StringComparison.OrdinalIgnoreCase))
            {
                SafeDelete(tempPath);
                return new FileUpdateResult(
                    Success: false,
                    Message: $"SHA-256 不一致のため破棄しました (expected={ProxyDeployer.ShortHash(normalizedExpected)}, actual={ProxyDeployer.ShortHash(actualHash)})",
                    ExpectedSha256: normalizedExpected,
                    ActualSha256: actualHash);
            }

            File.Move(tempPath, destinationPath, overwrite: true);
            return new FileUpdateResult(
                Success: true,
                Message: $"検証成功・更新完了 (#{ProxyDeployer.ShortHash(actualHash)})",
                ExpectedSha256: normalizedExpected,
                ActualSha256: actualHash);
        }
        catch (Exception ex)
        {
            SafeDelete(tempPath);
            return new FileUpdateResult(false, $"ダウンロードに失敗しました: {ex.Message}");
        }
    }

    public async Task<FileUpdateResult> UpdateCoreDllsAsync(
        ReleaseManifest manifest,
        string localDllDir,
        CancellationToken ct = default)
    {
        Directory.CreateDirectory(localDllDir);

        if (manifest.Files.TryGetValue("version_proxy_dll", out var proxyEntry))
        {
            var r1 = await DownloadAndVerifyFileAsync(
                proxyEntry.Url,
                proxyEntry.Sha256,
                Path.Combine(localDllDir, "version.dll"),
                ct).ConfigureAwait(false);
            if (!r1.Success) return r1;
        }

        if (manifest.Files.TryGetValue("core_plugin_dll", out var pluginEntry))
        {
            var r2 = await DownloadAndVerifyFileAsync(
                pluginEntry.Url,
                pluginEntry.Sha256,
                Path.Combine(localDllDir, "hoi4_perf_accel.dll"),
                ct).ConfigureAwait(false);
            if (!r2.Success) return r2;
        }

        return new FileUpdateResult(true, $"コア DLL ({manifest.ReleaseTag}) のダウンロード・検証が完了しました。");
    }

    private static void SafeDelete(string path)
    {
        try
        {
            if (File.Exists(path)) File.Delete(path);
        }
        catch
        {
            // Ignore cleanup failure
        }
    }

    public void Dispose()
    {
        if (_ownsClient)
        {
            _httpClient.Dispose();
        }
    }
}
