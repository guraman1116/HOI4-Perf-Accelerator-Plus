using System.IO;
using System.Windows;
using Hoi4MpLauncher.App.Services;
using Hoi4MpLauncher.App.ViewModels;
using Hoi4MpLauncher.App.Views.Pages;
using Hoi4MpLauncher.Core.Deployment;
using Hoi4MpLauncher.Core.Detection;
using Hoi4MpLauncher.Core.Diagnostics;
using Hoi4MpLauncher.Core.Launch;
using Hoi4MpLauncher.Core.Mods;
using Hoi4MpLauncher.Core.Profiles;
using Hoi4MpLauncher.Core.Settings;
using Microsoft.Extensions.DependencyInjection;
using Wpf.Ui.Abstractions;
using Wpf.Ui.Appearance;

namespace Hoi4MpLauncher.App;

public partial class App : Application
{
    private ServiceProvider? _services;

    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);

        var services = new ServiceCollection();
        ConfigureServices(services);
        _services = services.BuildServiceProvider();

        // Handle Steam launch option wrapper mode: "Hoi4MpLauncher.exe" --wrap %command%
        int wrapIndex = Array.FindIndex(e.Args, a => string.Equals(a, "--wrap", StringComparison.OrdinalIgnoreCase));
        if (wrapIndex >= 0)
        {
            ShutdownMode = ShutdownMode.OnExplicitShutdown;
            int exitCode = RunWrapMode(e.Args.Skip(wrapIndex + 1).ToList());
            Shutdown(exitCode);
            return;
        }

        // Sync initial theme and accent color with Windows OS settings before showing window
        ApplicationThemeManager.ApplySystemTheme();

        var mainWindow = _services.GetRequiredService<MainWindow>();
        MainWindow = mainWindow;
        mainWindow.Show();
    }

    protected override void OnExit(ExitEventArgs e)
    {
        _services?.Dispose();
        base.OnExit(e);
    }

    private static void ConfigureServices(IServiceCollection services)
    {
        services.AddSingleton<LauncherSettingsStore>();
        services.AddSingleton<SteamPathLocator>();
        services.AddSingleton<HardwareInspector>();
        services.AddSingleton<IniGenerator>();
        services.AddSingleton(sp =>
        {
            var store = sp.GetRequiredService<LauncherSettingsStore>();
            return new ProxyDeployer(store.ManagedHistoryPath);
        });
        services.AddSingleton<ReleaseUpdater>();
        services.AddSingleton<PlaysetSyncService>();
        services.AddSingleton<GameLaunchService>();
        services.AddSingleton<TelemetryAnalyzer>();
        services.AddSingleton<LogBundleService>();

        services.AddSingleton<MainViewModel>();
        services.AddSingleton<INavigationViewPageProvider, ServiceProviderPageProvider>();
        services.AddSingleton<HomePage>();
        services.AddSingleton<ModsPage>();
        services.AddSingleton<DiagnosticsPage>();
        services.AddSingleton<SettingsPage>();
        services.AddSingleton<MainWindow>();
    }

    private int RunWrapMode(IReadOnlyList<string> wrappedArgs)
    {
        if (_services is null || wrappedArgs.Count == 0)
            return 1;

        try
        {
            var store = _services.GetRequiredService<LauncherSettingsStore>();
            var settings = store.Load();
            bool lowSpec = settings.LowSpecRescueEnabled ||
                           string.Equals(settings.SelectedPresetId, PresetIds.MpLowSpecRescue, StringComparison.OrdinalIgnoreCase);
            bool netStable = settings.NetworkStabilizeEnabled ||
                             string.Equals(settings.SelectedPresetId, PresetIds.MpCongestedNet, StringComparison.OrdinalIgnoreCase);
            var baseProfile = string.Equals(settings.SelectedPresetId, PresetIds.VanillaClean, StringComparison.OrdinalIgnoreCase)
                ? LaunchProfile.GetById(PresetIds.VanillaClean)
                : LaunchProfile.GetById(PresetIds.MpStandard);
            var profile = LaunchProfile.Compose(baseProfile, lowSpec, netStable, settings.ToTier2Config());

            var locator = _services.GetRequiredService<SteamPathLocator>();
            var loc = locator.Locate(settings.ManualHoi4Directory);

            var iniGen = _services.GetRequiredService<IniGenerator>();
            var deployer = _services.GetRequiredService<ProxyDeployer>();
            var launchService = _services.GetRequiredService<GameLaunchService>();

            if (loc.IsValid && !string.IsNullOrWhiteSpace(loc.Hoi4Directory))
            {
                // Deploy managed DLLs silently if available and no unknown proxy conflict
                var dllDir = MainViewModel.ResolveLocalDllDirectory(settings.LocalDllDirectory);
                if (!string.IsNullOrWhiteSpace(dllDir))
                {
                    var srcVer = Path.Combine(dllDir, "version.dll");
                    var srcPlug = Path.Combine(dllDir, "hoi4_perf_accel.dll");
                    if (File.Exists(srcVer) && File.Exists(srcPlug))
                    {
                        deployer.Deploy(loc.Hoi4Directory, srcVer, srcPlug, forceOverwrite: false);
                    }
                }

                var launchStatePath = Path.Combine(loc.Hoi4Directory, "plugins", "launch_state.ini");
                iniGen.WriteConfigurationFiles(
                    profile,
                    store.ActiveIniPath,
                    launchStatePath,
                    store.LatestLogDirectory,
                    zstdPayloadOverride: settings.ZstdPayloadEnabled,
                    overrides: settings.CustomOverrides);
            }
            else
            {
                // Still generate active.ini so HOI4_MP_CONFIG_PATH points to a valid file
                var fallbackLaunchState = Path.Combine(store.ProfilesDirectory, "launch_state.ini");
                iniGen.WriteConfigurationFiles(
                    profile,
                    store.ActiveIniPath,
                    fallbackLaunchState,
                    store.LatestLogDirectory,
                    zstdPayloadOverride: settings.ZstdPayloadEnabled,
                    overrides: settings.CustomOverrides);
            }

            return launchService.RunWrappedCommand(
                wrappedArgs,
                profile,
                store.ActiveIniPath,
                store.LatestLogDirectory);
        }
        catch
        {
            return 1;
        }
    }
}
