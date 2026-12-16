using System.Windows.Controls;
using Hoi4MpLauncher.App.ViewModels;

namespace Hoi4MpLauncher.App.Views.Pages;

public partial class DiagnosticsPage : Page
{
    public DiagnosticsPage(MainViewModel viewModel)
    {
        InitializeComponent();
        DataContext = viewModel;
    }
}
