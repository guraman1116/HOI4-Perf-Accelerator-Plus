using System.Diagnostics;
using System.Windows;
using Hoi4MpLauncher.App.ViewModels;
using Hoi4MpLauncher.App.Views.Pages;
using Microsoft.Win32;
using Wpf.Ui.Abstractions;
using Wpf.Ui.Appearance;
using Wpf.Ui.Controls;

namespace Hoi4MpLauncher.App;

public partial class MainWindow : FluentWindow
{
    private bool _initialNavigated;

    public MainWindow(MainViewModel viewModel, INavigationViewPageProvider pageProvider)
    {
        InitializeComponent();
        DataContext = viewModel;

        SystemThemeWatcher.Watch(this, WindowBackdropType.Mica, updateAccents: true);
        RootNavigation.SetPageProviderService(pageProvider);

        Loaded += (_, _) =>
        {
            if (!_initialNavigated)
            {
                _initialNavigated = true;
                RootNavigation.Navigate(typeof(HomePage));
            }
        };

        viewModel.ConfirmUnknownProxyOverwrite = msg =>
            System.Windows.MessageBox.Show(this, msg, "未知の version.dll を検出", System.Windows.MessageBoxButton.YesNo, MessageBoxImage.Warning)
            == System.Windows.MessageBoxResult.Yes;

        viewModel.ConfirmAction = msg =>
            System.Windows.MessageBox.Show(this, msg, "確認", System.Windows.MessageBoxButton.YesNo, MessageBoxImage.Question)
            == System.Windows.MessageBoxResult.Yes;

        viewModel.BrowseFolderDialog = title =>
        {
            var dlg = new OpenFolderDialog { Title = title };
            return dlg.ShowDialog(this) == true ? dlg.FolderName : null;
        };

        viewModel.CopyToClipboardAction = text =>
        {
            try
            {
                Clipboard.SetText(text);
            }
            catch
            {
                // Clipboard can be transiently locked by other apps
            }
        };

        viewModel.RevealFileInExplorerAction = path =>
        {
            try
            {
                Process.Start(new ProcessStartInfo
                {
                    FileName = "explorer.exe",
                    Arguments = $"/select,\"{path}\"",
                    UseShellExecute = true
                });
            }
            catch
            {
                // Ignore explorer launch errors
            }
        };
    }

    private void ModCountButton_Click(object sender, RoutedEventArgs e)
    {
        RootNavigation.Navigate(typeof(ModsPage));
    }
}
