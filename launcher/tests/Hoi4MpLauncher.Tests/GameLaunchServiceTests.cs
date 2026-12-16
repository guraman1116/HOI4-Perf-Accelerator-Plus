using Hoi4MpLauncher.Core.Launch;
using Hoi4MpLauncher.Core.Profiles;
using Xunit;

namespace Hoi4MpLauncher.Tests;

public sealed class GameLaunchServiceTests
{
    private sealed class FakeProcessRunner : IProcessRunner
    {
        public string? LastShellUri { get; private set; }
        public string? LastFileName { get; private set; }
        public IReadOnlyList<string>? LastArgs { get; private set; }
        public IReadOnlyDictionary<string, string>? LastEnv { get; private set; }
        public int NextExitCode { get; set; } = 0;

        public void StartShellUri(string uri) => LastShellUri = uri;

        public int RunChildProcess(
            string fileName,
            IReadOnlyList<string> arguments,
            IReadOnlyDictionary<string, string> environmentOverrides)
        {
            LastFileName = fileName;
            LastArgs = arguments;
            LastEnv = environmentOverrides;
            return NextExitCode;
        }
    }

    [Fact]
    public void LaunchViaSteamUri_OpensHoi4SteamUri()
    {
        var fake = new FakeProcessRunner();
        var svc = new GameLaunchService(fake);

        svc.LaunchViaSteamUri();
        Assert.Equal("steam://rungameid/394360", fake.LastShellUri);
    }

    [Fact]
    public void RunWrappedCommand_InjectsEnvVarsAndReturnsExitCode()
    {
        var fake = new FakeProcessRunner { NextExitCode = 42 };
        var svc = new GameLaunchService(fake);

        var profile = LaunchProfile.GetById(PresetIds.MpLowSpecRescue);
        int rc = svc.RunWrappedCommand(
            [@"D:\SteamLibrary\hoi4.exe", "-debug", "--nolauncher"],
            profile,
            @"C:\Data\profiles\active.ini",
            @"C:\Data\logs\latest");

        Assert.Equal(42, rc);
        Assert.Equal(@"D:\SteamLibrary\hoi4.exe", fake.LastFileName);
        Assert.Equal(["-debug", "--nolauncher"], fake.LastArgs);
        Assert.NotNull(fake.LastEnv);
        Assert.Equal("accel", fake.LastEnv!["HOI4_MP_MODE"]);
        Assert.Equal(@"C:\Data\profiles\active.ini", fake.LastEnv["HOI4_MP_CONFIG_PATH"]);
        Assert.Equal(@"C:\Data\logs\latest", fake.LastEnv["HOI4_MP_LOG_DIR"]);
        Assert.Equal("mp_low_spec_rescue", fake.LastEnv["HOI4_MP_PROFILE_NAME"]);
    }

    [Fact]
    public void RunWrappedCommand_VanillaCleanSetsCleanModeEnv()
    {
        var fake = new FakeProcessRunner { NextExitCode = 0 };
        var svc = new GameLaunchService(fake);

        int rc = svc.RunWrappedCommand(
            [@"D:\SteamLibrary\hoi4.exe"],
            LaunchProfile.GetById(PresetIds.VanillaClean),
            @"C:\Data\profiles\active.ini",
            @"C:\Data\logs\latest");

        Assert.Equal(0, rc);
        Assert.Equal("clean", fake.LastEnv!["HOI4_MP_MODE"]);
        Assert.Equal("vanilla_clean", fake.LastEnv["HOI4_MP_PROFILE_NAME"]);
    }
}
