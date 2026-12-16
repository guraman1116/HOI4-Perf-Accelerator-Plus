using System.Text;
using Hoi4MpLauncher.Core.Deployment;
using Xunit;

namespace Hoi4MpLauncher.Tests;

public sealed class ProxyDeployerTests
{
    [Fact]
    public void Deploy_FreshAndDifferentialAndConflictProtectionAndUninstall()
    {
        string root = Path.Combine(Path.GetTempPath(), "hoi4_deploy_test_" + Guid.NewGuid().ToString("N"));
        try
        {
            string hoi4Dir = Path.Combine(root, "hoi4");
            string srcDir = Path.Combine(root, "src");
            string historyPath = Path.Combine(root, "managed_hashes.json");
            Directory.CreateDirectory(hoi4Dir);
            Directory.CreateDirectory(srcDir);

            string srcVer = Path.Combine(srcDir, "version.dll");
            string srcPlug = Path.Combine(srcDir, "hoi4_perf_accel.dll");
            File.WriteAllText(srcVer, "MANAGED_VERSION_PROXY_V1", Encoding.ASCII);
            File.WriteAllText(srcPlug, "MANAGED_CORE_PLUGIN_V1", Encoding.ASCII);

            var deployer = new ProxyDeployer(historyPath);

            // 1. Place an unknown third-party version.dll -> must refuse overwrite without force
            string destVer = Path.Combine(hoi4Dir, "version.dll");
            File.WriteAllText(destVer, "UNKNOWN_THIRD_PARTY_PROXY", Encoding.ASCII);
            string unknownHash = ProxyDeployer.ComputeSha256Hex(destVer);

            var conflict = deployer.Deploy(hoi4Dir, srcVer, srcPlug, forceOverwrite: false);
            Assert.Equal(DeployStatus.UnknownProxyConflict, conflict.Status);
            Assert.Equal(unknownHash, conflict.ExistingProxySha256);
            Assert.Equal("UNKNOWN_THIRD_PARTY_PROXY", File.ReadAllText(destVer));

            // 2. Uninstall must NOT delete unknown version.dll
            var uninstProtected = deployer.Uninstall(hoi4Dir);
            Assert.True(uninstProtected.Success);
            Assert.False(uninstProtected.RemovedVersionDll);
            Assert.True(uninstProtected.UnknownProxyPreserved);
            Assert.True(File.Exists(destVer));

            // 3. Explicit forceOverwrite succeeds and deploys both DLLs
            var forced = deployer.Deploy(hoi4Dir, srcVer, srcPlug, forceOverwrite: true);
            Assert.Equal(DeployStatus.Success, forced.Status);
            Assert.True(forced.VersionDllUpdated);
            Assert.True(forced.PluginDllUpdated);
            Assert.Equal(8, forced.ShortPluginHash.Length);

            // 4. Second deploy with identical files skips copying (differential)
            var second = deployer.Deploy(hoi4Dir, srcVer, srcPlug, forceOverwrite: false);
            Assert.Equal(DeployStatus.Success, second.Status);
            Assert.False(second.VersionDllUpdated);
            Assert.False(second.PluginDllUpdated);

            // 5. Upgrading to a newer version.dll succeeds without force because previous hash is in managed history
            File.WriteAllText(srcVer, "MANAGED_VERSION_PROXY_V2", Encoding.ASCII);
            var upgraded = deployer.Deploy(hoi4Dir, srcVer, srcPlug, forceOverwrite: false);
            Assert.Equal(DeployStatus.Success, upgraded.Status);
            Assert.True(upgraded.VersionDllUpdated);
            Assert.False(upgraded.PluginDllUpdated);

            // 6. Uninstall removes managed version.dll, plugin dll, and launch_state.ini
            string launchStatePath = Path.Combine(hoi4Dir, "plugins", "launch_state.ini");
            File.WriteAllText(launchStatePath, "[launch]\nmode=accel\n");

            var uninst = deployer.Uninstall(hoi4Dir);
            Assert.True(uninst.Success);
            Assert.True(uninst.RemovedVersionDll);
            Assert.True(uninst.RemovedPluginDll);
            Assert.True(uninst.RemovedLaunchState);
            Assert.False(uninst.UnknownProxyPreserved);
            Assert.False(File.Exists(destVer));
            Assert.False(File.Exists(Path.Combine(hoi4Dir, "plugins", "hoi4_perf_accel.dll")));
            Assert.False(File.Exists(launchStatePath));
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }
}
