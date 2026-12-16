using System.Diagnostics;
using System.Windows;
using Hoi4MpLauncher.App.ViewModels;
using Microsoft.Win32;

namespace Hoi4MpLauncher.App;

public partial class MainWindow : Window
{
    public MainWindow(MainViewModel viewModel)
    {
        InitializeComponent();
        DataContext = viewModel;

        viewModel.ConfirmUnknownProxyOverwrite = msg =>
            MessageBox.Show(this, msg, "未知の version.dll を検出", MessageBoxButton.YesNo, MessageBoxImage.Warning)
            == MessageBoxResult.Yes;

        viewModel.ConfirmAction = msg =>
            MessageBox.Show(this, msg, "確認", MessageBoxButton.YesNo, MessageBoxImage.Question)
            == MessageBoxResult.Yes;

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
}
