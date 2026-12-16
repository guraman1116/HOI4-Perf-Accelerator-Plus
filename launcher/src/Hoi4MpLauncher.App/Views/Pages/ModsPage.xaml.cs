using System.Windows.Controls;
using Hoi4MpLauncher.App.ViewModels;

namespace Hoi4MpLauncher.App.Views.Pages;

public partial class ModsPage : Page
{
    public ModsPage(MainViewModel viewModel)
    {
        InitializeComponent();
        DataContext = viewModel;
    }
}
