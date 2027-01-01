using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;

namespace WindowIn.Models;

/// <summary>
/// 插件市场列表里的一枚插件（向导「安装内容插件」页）：目录条目 + 本机安装状态。
/// 由 <c>OnboardingViewModel.BuildMarketItems</c> 在每次刷新/安装后重建（绑定走 OneTime）。
/// </summary>
public sealed class PluginMarketItem
{
    public string Id { get; set; } = "";

    public string Name { get; set; } = "";

    public string Author { get; set; } = "";

    public string Version { get; set; } = "";

    public string VersionLabel => string.IsNullOrWhiteSpace(Version) ? "" : "v" + Version;

    public string Description { get; set; } = "";

    /// <summary>「官方」/「社区」徽标。</summary>
    public string BadgeText { get; set; } = "";

    public string MetaText { get; set; } = "";

    /// <summary>已安装时的状态行（「已安装 v1.0.0」/「已安装 v0.9.0 · 可更新到 v1.0.0」）；没装为空。</summary>
    public string StateText { get; set; } = "";

    public Visibility StateVisibility => string.IsNullOrWhiteSpace(StateText) ? Visibility.Collapsed : Visibility.Visible;

    /// <summary>安装按钮文案：安装 / 更新 / 已安装。</summary>
    public string ActionLabel { get; set; } = "安装";

    /// <summary>已安装同版本时按钮不可点。</summary>
    public bool CanInstall { get; set; } = true;

    public IReadOnlyList<string> Capabilities { get; set; } = [];

    public Visibility CapabilityVisibility => Capabilities.Count > 0 ? Visibility.Visible : Visibility.Collapsed;

    public string IconUrl { get; set; } = "";

    public bool HasIcon => !string.IsNullOrWhiteSpace(IconUrl);

    public ImageSource? IconSource
    {
        get
        {
            if (!HasIcon || !Uri.TryCreate(IconUrl, UriKind.Absolute, out Uri? uri) || uri.Scheme != Uri.UriSchemeHttps)
            {
                return null;
            }

            return new BitmapImage(uri);
        }
    }

    public Visibility IconVisibility => HasIcon ? Visibility.Visible : Visibility.Collapsed;

    public Visibility GlyphVisibility => HasIcon ? Visibility.Collapsed : Visibility.Visible;
}
