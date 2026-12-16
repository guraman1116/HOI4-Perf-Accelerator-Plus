using System.Diagnostics;
using Hoi4MpLauncher.Core.Profiles;

namespace Hoi4MpLauncher.Core.Launch;

public interface IProcessRunner
{
    void StartShellUri(string uri);
    int RunChildProcess(
        string fileName,
        IReadOnlyList<string> arguments,
        IReadOnlyDictionary<string, string> environmentOverrides);
}

public sealed class SystemProcessRunner : IProcessRunner
{
    public void StartShellUri(string uri)
    {
        Process.Start(new ProcessStartInfo
        {
            FileName = uri,
            UseShellExecute = true
        });
    }

    public int RunChildProcess(
        string fileName,
        IReadOnlyList<string> arguments,
        IReadOnlyDictionary<string, string> environmentOverrides)
    {
        var psi = new ProcessStartInfo
        {
            FileName = fileName,
            UseShellExecute = false
        };

        foreach (var arg in arguments)
        {
            psi.ArgumentList.Add(arg);
        }

        foreach (var (key, value) in environmentOverrides)
        {
            psi.Environment[key] = value;
        }

        using var proc = Process.Start(psi)
            ?? throw new InvalidOperationException($"プロセスの起動に失敗しました: {fileName}");
        proc.WaitForExit();
        return proc.ExitCode;
    }
}

public sealed class GameLaunchService
{
    public const string SteamLaunchUri = "steam://rungameid/394360";

    private readonly IProcessRunner _runner;

    public GameLaunchService(IProcessRunner? runner = null)
    {
        _runner = runner ?? new SystemProcessRunner();
    }

    public void LaunchViaSteamUri()
    {
        _runner.StartShellUri(SteamLaunchUri);
    }

    public void OpenUrl(string url)
    {
        if (!string.IsNullOrWhiteSpace(url))
        {
            _runner.StartShellUri(url);
        }
    }

    public static Dictionary<string, string> BuildWrapperEnvironment(
        LaunchProfile profile,
        string activeIniPath,
        string logDir)
    {
        return new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
        {
            ["HOI4_MP_MODE"] = profile.IsCleanMode ? "clean" : "accel",
            ["HOI4_MP_CONFIG_PATH"] = profile.IsCleanMode ? string.Empty : activeIniPath,
            ["HOI4_MP_LOG_DIR"] = profile.IsCleanMode ? string.Empty : logDir,
            ["HOI4_MP_PROFILE_NAME"] = profile.Id
        };
    }

    public int RunWrappedCommand(
        IReadOnlyList<string> wrappedCommandArgs,
        LaunchProfile profile,
        string activeIniPath,
        string logDir)
    {
        if (wrappedCommandArgs is null || wrappedCommandArgs.Count == 0 || string.IsNullOrWhiteSpace(wrappedCommandArgs[0]))
        {
            throw new ArgumentException("--wrap の後に実行コマンドが必要です。", nameof(wrappedCommandArgs));
        }

        var env = BuildWrapperEnvironment(profile, activeIniPath, logDir);
        string fileName = wrappedCommandArgs[0];
        var args = wrappedCommandArgs.Count > 1
            ? wrappedCommandArgs.Skip(1).ToList()
            : (IReadOnlyList<string>)Array.Empty<string>();

        return _runner.RunChildProcess(fileName, args, env);
    }

    public static string BuildSteamLaunchOptionSnippet(string launcherExePath)
    {
        return $"\"{launcherExePath}\" --wrap %command%";
    }
}
