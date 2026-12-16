using System.Net;
using System.Security.Cryptography;
using System.Text;
using Hoi4MpLauncher.Core.Deployment;
using Xunit;

namespace Hoi4MpLauncher.Tests;

public sealed class ReleaseUpdaterTests
{
    private sealed class StubHttpHandler(Func<HttpRequestMessage, HttpResponseMessage> responder) : HttpMessageHandler
    {
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellationToken)
            => Task.FromResult(responder(request));
    }

    [Fact]
    public async Task CheckAndDownload_ValidSha256ReplacesAtomically_MismatchPreservesOriginal()
    {
        string root = Path.Combine(Path.GetTempPath(), "hoi4_upd_test_" + Guid.NewGuid().ToString("N"));
        try
        {
            Directory.CreateDirectory(root);
            byte[] goodProxyBytes = Encoding.ASCII.GetBytes("NEW_PROXY_BINARY_PAYLOAD");
            byte[] badPluginBytes = Encoding.ASCII.GetBytes("CORRUPTED_PLUGIN_PAYLOAD");
            string goodProxySha = Convert.ToHexString(SHA256.HashData(goodProxyBytes));
            string wrongPluginSha = new string('A', 64);

            string manifestJson = $$"""
            {
              "schema_version": 1,
              "release_tag": "v1.3.0",
              "published_at": "2026-12-20T12:00:00Z",
              "min_hoi4_version": "1.20.1",
              "files": {
                "version_proxy_dll": {
                  "url": "https://example.test/version.dll",
                  "sha256": "{{goodProxySha}}"
                },
                "core_plugin_dll": {
                  "url": "https://example.test/hoi4_perf_accel.dll",
                  "sha256": "{{wrongPluginSha}}"
                }
              },
              "notes": "Test release"
            }
            """;

            using var handler = new StubHttpHandler(req =>
            {
                string url = req.RequestUri!.ToString();
                if (url.EndsWith("manifest.json"))
                    return new HttpResponseMessage(HttpStatusCode.OK) { Content = new StringContent(manifestJson, Encoding.UTF8, "application/json") };
                if (url.EndsWith("version.dll"))
                    return new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(goodProxyBytes) };
                if (url.EndsWith("hoi4_perf_accel.dll"))
                    return new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(badPluginBytes) };
                return new HttpResponseMessage(HttpStatusCode.NotFound);
            });

            using var updater = new ReleaseUpdater(handler);

            // 1. Version comparison
            var check = await updater.CheckForUpdateAsync("https://example.test/manifest.json", "v1.2.0");
            Assert.True(check.Success);
            Assert.True(check.UpdateAvailable);
            Assert.Equal("v1.3.0", check.Manifest!.ReleaseTag);
            Assert.False(ReleaseUpdater.IsNewerVersion("v1.3.0", "v1.3.0"));
            Assert.False(ReleaseUpdater.IsNewerVersion("v2.0.0", "v1.9.9"));

            // 2. Valid SHA-256 replaces destination atomically
            string proxyDest = Path.Combine(root, "version.dll");
            File.WriteAllText(proxyDest, "OLD_PROXY");
            var okRes = await updater.DownloadAndVerifyFileAsync(
                "https://example.test/version.dll", goodProxySha, proxyDest);
            Assert.True(okRes.Success);
            Assert.Equal(goodProxyBytes, File.ReadAllBytes(proxyDest));

            // 3. Mismatched SHA-256 fails, deletes temp file, and keeps existing file intact
            string pluginDest = Path.Combine(root, "hoi4_perf_accel.dll");
            File.WriteAllText(pluginDest, "EXISTING_SAFE_PLUGIN");
            var badRes = await updater.DownloadAndVerifyFileAsync(
                "https://example.test/hoi4_perf_accel.dll", wrongPluginSha, pluginDest);
            Assert.False(badRes.Success);
            Assert.Equal("EXISTING_SAFE_PLUGIN", File.ReadAllText(pluginDest));
            Assert.Empty(Directory.GetFiles(root, "*.download.tmp"));
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }
}
