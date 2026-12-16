using Wpf.Ui.Abstractions;

namespace Hoi4MpLauncher.App.Services;

public sealed class ServiceProviderPageProvider : INavigationViewPageProvider
{
    private readonly IServiceProvider _serviceProvider;

    public ServiceProviderPageProvider(IServiceProvider serviceProvider)
    {
        _serviceProvider = serviceProvider;
    }

    public object? GetPage(Type pageType) => _serviceProvider.GetService(pageType);
}
