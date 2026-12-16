using System.Diagnostics;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Media3D;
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

    private void RootNavigation_PreviewMouseWheel(object sender, MouseWheelEventArgs e)
    {
        if (e.Handled || e.Delta == 0)
            return;

        // Let open ComboBox dropdown popups handle their own scrolling.
        if (Mouse.Captured is DependencyObject captured &&
            FindAncestor<ComboBox>(captured) is { IsDropDownOpen: true })
            return;

        var origin = e.OriginalSource as DependencyObject;

        // 1. Prefer the nearest genuinely scrollable ScrollViewer under the cursor
        //    (e.g., Mods list, Missing Mods list, or the page's own ScrollViewer).
        ScrollViewer? targetSv = FindScrollableAncestor(origin);

        // 2. If cursor is anywhere inside the active page's content area (including margins,
        //    CardExpander, closed ComboBoxes, ListBoxes with disabled scroll, or empty gaps),
        //    fall back to the active Page's primary scrollable ScrollViewer.
        if (targetSv is null)
        {
            var contentPresenter = FindVisualDescendant<NavigationViewContentPresenter>(RootNavigation);
            if (contentPresenter is not null && IsPointInsideElement(contentPresenter, e.GetPosition(contentPresenter), marginX: 24.0, marginY: 16.0))
            {
                var activePage = FindVisualDescendant<Page>(contentPresenter);
                if (activePage is not null)
                {
                    targetSv = FindScrollableDescendant(activePage);
                }
            }
        }

        if (targetSv is null)
            return;

        double lines = SystemParameters.WheelScrollLines > 0 ? SystemParameters.WheelScrollLines : 3;
        double step = targetSv.CanContentScroll ? lines : lines * 16.0;
        double deltaOffset = -(e.Delta / 120.0) * step;
        double nextOffset = Math.Clamp(targetSv.VerticalOffset + deltaOffset, 0.0, targetSv.ScrollableHeight);

        targetSv.ScrollToVerticalOffset(nextOffset);
        e.Handled = true;
    }

    private static bool IsScrollable(ScrollViewer sv) =>
        sv.IsVisible &&
        sv.VerticalScrollBarVisibility != ScrollBarVisibility.Disabled &&
        sv.ScrollableHeight > 0.5;

    private static bool IsPointInsideElement(FrameworkElement element, Point pt, double marginX = 0.0, double marginY = 0.0) =>
        pt.X >= -marginX && pt.Y >= -marginY &&
        pt.X <= element.ActualWidth + marginX && pt.Y <= element.ActualHeight + marginY;

    private static DependencyObject? GetParentObject(DependencyObject child)
    {
        if (child is ContentElement ce)
            return ContentOperations.GetParent(ce) ?? LogicalTreeHelper.GetParent(ce);

        if (child is Visual || child is Visual3D)
            return VisualTreeHelper.GetParent(child) ?? LogicalTreeHelper.GetParent(child);

        return LogicalTreeHelper.GetParent(child);
    }

    private static T? FindAncestor<T>(DependencyObject? current) where T : DependencyObject
    {
        while (current is not null)
        {
            if (current is T match)
                return match;
            current = GetParentObject(current);
        }
        return null;
    }

    private static ScrollViewer? FindScrollableAncestor(DependencyObject? current)
    {
        while (current is not null)
        {
            if (current is ScrollViewer sv && IsScrollable(sv))
                return sv;
            current = GetParentObject(current);
        }
        return null;
    }

    private static T? FindVisualDescendant<T>(DependencyObject root) where T : DependencyObject
    {
        int count = VisualTreeHelper.GetChildrenCount(root);
        for (int i = 0; i < count; i++)
        {
            var child = VisualTreeHelper.GetChild(root, i);
            if (child is T match)
                return match;
            var nested = FindVisualDescendant<T>(child);
            if (nested is not null)
                return nested;
        }
        return null;
    }

    private static ScrollViewer? FindScrollableDescendant(DependencyObject root)
    {
        int count = VisualTreeHelper.GetChildrenCount(root);
        for (int i = 0; i < count; i++)
        {
            var child = VisualTreeHelper.GetChild(root, i);
            if (child is ScrollViewer sv && IsScrollable(sv))
                return sv;
            var nested = FindScrollableDescendant(child);
            if (nested is not null)
                return nested;
        }
        return null;
    }
}
