using System.IO.Compression;
using System.Net;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;
using WindowIn.Contracts;

namespace WindowIn;

/// <summary>
/// 插件市场目录里的一条（<c>registry.json</c> / <c>tagged.json</c> 的 <c>plugins</c> 数组项）。
/// 字段口径见 <c>WindowIn-community/WindowIn-plugin</c> 仓的 README。
/// </summary>
public sealed class PluginCatalogEntry
{
    public string Id { get; set; } = "";

    public string Name { get; set; } = "";

    public string? Author { get; set; }

    public string Kind { get; set; } = "";

    public string Version { get; set; } = "";

    /// <summary>插件仓 <c>owner/name</c>；下载地址必须指向它的 Release。</summary>
    public string Repo { get; set; } = "";

    public string? Asset { get; set; }

    /// <summary>GitHub Release 资产直链（<c>https://github.com/&lt;owner&gt;/&lt;repo&gt;/releases/download/…</c>）。</summary>
    public string? Url { get; set; }

    /// <summary>
    /// 可选的资产 API 地址（<c>https://api.github.com/repos/&lt;owner&gt;/&lt;repo&gt;/releases/assets/&lt;id&gt;</c>）。
    /// 私有仓的插件匿名下载会 404：有 GitHub 令牌时走这条地址（<c>Accept: application/octet-stream</c>）。
    /// </summary>
    public string? ApiUrl { get; set; }

    /// <summary>插件包 sha256（十六进制小写）；有值就下载后校验。</summary>
    public string? Sha256 { get; set; }

    public long Size { get; set; }

    /// <summary>插件声明的契约版本（<see cref="DouyinPluginContract.Version"/>）；null 视为 1。</summary>
    public int? Contract { get; set; }

    public string[]? Capabilities { get; set; }

    public string? Icon { get; set; }

    /// <summary>按语言的简介（<c>zh</c> / <c>en</c>）。</summary>
    public Dictionary<string, string>? Summary { get; set; }

    public int Stars { get; set; }

    /// <summary>true = GitHub topic 自动发现（社区插件）；false = registry.json 人工收录（官方）。</summary>
    public bool Community { get; set; }

    /// <summary>取中文简介，没有就英文，再没有空串。</summary>
    [JsonIgnore]
    public string SummaryText
    {
        get
        {
            if (Summary is null)
            {
                return "";
            }

            if (Summary.TryGetValue("zh", out string? zh) && !string.IsNullOrWhiteSpace(zh))
            {
                return zh;
            }

            return Summary.TryGetValue("en", out string? en) ? en ?? "" : "";
        }
    }
}

/// <summary>目录文件（registry.json / tagged.json）的外形：<c>{ version: 1, generated, plugins: [...] }</c>。</summary>
internal sealed class PluginCatalogFile
{
    public int Version { get; set; }

    public string? Generated { get; set; }

    public List<PluginCatalogEntry>? Plugins { get; set; }
}

/// <summary>插件市场目录 JSON 的源生成上下文（AOT/裁剪安全）。</summary>
[JsonSerializable(typeof(PluginCatalogFile))]
[JsonSourceGenerationOptions(
    PropertyNameCaseInsensitive = true,
    ReadCommentHandling = JsonCommentHandling.Skip,
    AllowTrailingCommas = true)]
internal sealed partial class PluginCatalogJsonContext : JsonSerializerContext;

/// <summary>
/// 插件市场目录客户端：读目录仓（<c>WindowIn-community/WindowIn-plugin</c>）的 <c>registry.json</c>（人工收录）与
/// <c>tagged.json</c>（GitHub topic <c>windowin-plugin</c> 自动发现），合并过滤后给界面列出来；
/// 安装 = 下载 Release 里的插件 zip → 校 sha256 → 校 manifest → 走 <see cref="PluginHost.InstallAndSwitchAsync"/>。
///
/// 读取顺序：环境变量 <c>WINDOWIN_PLUGIN_CATALOG</c>（一个目录 JSON 地址；<c>off</c> = 不联网）→
/// raw.githubusercontent.com → jsDelivr 国内镜像；<c>tagged.json</c> 的 <c>generated</c> 超过 48 小时视为过期。
/// 条目过滤：id/kind/repo 合法、下载地址是同一 repo 的 GitHub Release 资产、契约版本等于
/// <see cref="DouyinPluginContract.Version"/>（缺省按 1）、sha256 有值必须是 64 位十六进制。
/// </summary>
public static partial class PluginCatalog
{
    /// <summary>目录覆盖环境变量：一个 JSON 地址（放最前），或 <c>off</c> 不联网。</summary>
    public const string EnvCatalog = "WINDOWIN_PLUGIN_CATALOG";

    public const string RegistryUrl = "https://raw.githubusercontent.com/WindowIn-community/WindowIn-plugin/main/registry.json";

    public const string TaggedUrl = "https://raw.githubusercontent.com/WindowIn-community/WindowIn-plugin/dist/tagged.json";

    public const string RegistryMirrorUrl = "https://cdn.jsdelivr.net/gh/WindowIn-community/WindowIn-plugin@main/registry.json";

    public const string TaggedMirrorUrl = "https://cdn.jsdelivr.net/gh/WindowIn-community/WindowIn-plugin@dist/tagged.json";

    private static readonly TimeSpan MaxAge = TimeSpan.FromHours(48);

    private static readonly TimeSpan RequestTimeout = TimeSpan.FromSeconds(12);

    private static readonly Lazy<HttpClient> HttpLazy = new(static () =>
    {
        var handler = new HttpClientHandler { AutomaticDecompression = DecompressionMethods.All };
        return new HttpClient(handler) { Timeout = Timeout.InfiniteTimeSpan };
    });

    private static HttpClient Http => HttpLazy.Value;

    [GeneratedRegex("^[a-z0-9][a-z0-9._-]{1,63}$")]
    private static partial Regex IdPattern();

    [GeneratedRegex("^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$")]
    private static partial Regex RepoPattern();

    [GeneratedRegex("^https://github\\.com/([^/]+)/([^/]+)/releases/download/")]
    private static partial Regex ReleaseUrlPattern();

    [GeneratedRegex("^https://api\\.github\\.com/repos/([^/]+)/([^/]+)/releases/assets/\\d+$")]
    private static partial Regex AssetApiUrlPattern();

    [GeneratedRegex("^[0-9a-fA-F]{64}$")]
    private static partial Regex Sha256Pattern();

    /// <summary>
    /// 拉取并合并插件目录。网络失败/目录过期不抛异常，返回能拿到的那部分（全拿不到就是空列表）；
    /// 调用方用 <see cref="LoadAsync"/> 的结果为空来显示「暂时拉不到目录」。
    /// </summary>
    public static async Task<IReadOnlyList<PluginCatalogEntry>> LoadAsync(CancellationToken ct = default)
    {
        string? env = Environment.GetEnvironmentVariable(EnvCatalog)?.Trim();
        if (string.Equals(env, "off", StringComparison.OrdinalIgnoreCase))
        {
            return [];
        }

        var merged = new List<PluginCatalogEntry>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        void Merge(List<PluginCatalogEntry>? items)
        {
            if (items is null)
            {
                return;
            }

            foreach (PluginCatalogEntry entry in items)
            {
                if (IsUsable(entry) && seen.Add(entry.Id))
                {
                    merged.Add(entry);
                }
            }
        }

        if (!string.IsNullOrWhiteSpace(env) && Uri.TryCreate(env, UriKind.Absolute, out Uri? custom)
            && (custom.Scheme == Uri.UriSchemeHttps || custom.Scheme == Uri.UriSchemeHttp))
        {
            Merge(await FetchFirstAsync([custom.ToString()], requireFresh: false, ct).ConfigureAwait(false));
        }

        // registry（人工收录）→ tagged（自动发现）；每个先 raw 再 jsDelivr 镜像
        Merge(await FetchFirstAsync([RegistryUrl, RegistryMirrorUrl], requireFresh: false, ct).ConfigureAwait(false));
        Merge(await FetchFirstAsync([TaggedUrl, TaggedMirrorUrl], requireFresh: true, ct).ConfigureAwait(false));
        return merged;
    }

    /// <summary>
    /// 从目录条目安装插件并热切换：下载 zip → 校 sha256（有值才校）→ 校 manifest 的 id/版本与条目一致 →
    /// <see cref="PluginHost.InstallAndSwitchAsync"/>。失败抛 <see cref="InvalidOperationException"/>（人话原因）。
    /// </summary>
    public static async Task<BackendPluginStatus> InstallAsync(PluginCatalogEntry entry, CancellationToken ct = default)
    {
        if (!IsUsable(entry))
        {
            throw new InvalidOperationException("插件目录条目无效，或与当前宿主版本不兼容。");
        }

        string dir = Path.Combine(Path.GetTempPath(), "WindowIn-plugin-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        try
        {
            string zip = Path.Combine(dir, string.IsNullOrWhiteSpace(entry.Asset) ? entry.Id + ".zip" : Path.GetFileName(entry.Asset));
            using (var timeout = CancellationTokenSource.CreateLinkedTokenSource(ct))
            {
                timeout.CancelAfter(TimeSpan.FromMinutes(3));
                // 私有仓的插件（官方 WinDouYin.Douyin 就是）：有 GitHub 令牌就走资产 API（匿名直链会 404）
                string? token = Environment.GetEnvironmentVariable("WINDOWIN_GITHUB_TOKEN")?.Trim();
                if (string.IsNullOrEmpty(token))
                {
                    token = Environment.GetEnvironmentVariable("GITHUB_TOKEN")?.Trim();
                }

                bool useApi = !string.IsNullOrEmpty(token) && !string.IsNullOrWhiteSpace(entry.ApiUrl);
                using var request = new HttpRequestMessage(HttpMethod.Get, useApi ? entry.ApiUrl : entry.Url);
                request.Headers.UserAgent.ParseAdd("WindowIn");
                if (useApi)
                {
                    request.Headers.Authorization = new System.Net.Http.Headers.AuthenticationHeaderValue("Bearer", token);
                    request.Headers.Accept.ParseAdd("application/octet-stream");
                }

                using HttpResponseMessage resp = await Http
                    .SendAsync(request, HttpCompletionOption.ResponseHeadersRead, timeout.Token)
                    .ConfigureAwait(false);
                if (!resp.IsSuccessStatusCode)
                {
                    throw new InvalidOperationException(
                        $"下载插件失败：HTTP {(int)resp.StatusCode}（私有仓的插件需要当前账号有访问权限）。");
                }

                await using Stream stream = await resp.Content.ReadAsStreamAsync(timeout.Token).ConfigureAwait(false);
                await using FileStream file = File.Create(zip);
                await stream.CopyToAsync(file, timeout.Token).ConfigureAwait(false);
            }

            if (!string.IsNullOrWhiteSpace(entry.Sha256))
            {
                byte[] bytes = await File.ReadAllBytesAsync(zip, ct).ConfigureAwait(false);
                string hash = Convert.ToHexString(SHA256.HashData(bytes));
                if (!string.Equals(hash, entry.Sha256, StringComparison.OrdinalIgnoreCase))
                {
                    throw new InvalidOperationException("插件包校验和不匹配，已中止安装。");
                }
            }

            string extract = Path.Combine(dir, "extract");
            Directory.CreateDirectory(extract);
            try
            {
                ZipFile.ExtractToDirectory(zip, extract, overwriteFiles: true);
            }
            catch (Exception ex)
            {
                throw new InvalidOperationException("解压插件包失败：" + ex.Message);
            }

            string pluginDir = FindPluginDir(extract)
                ?? throw new InvalidOperationException("插件包里没找到 plugin.json（要放在压缩包根目录或一层子文件夹里）。");
            if (!PluginHost.TryReadManifest(pluginDir, out PluginManifest? manifest, out string error) || manifest is null)
            {
                throw new InvalidOperationException("插件包无效：" + error);
            }

            if (!string.Equals(manifest.Id, entry.Id, StringComparison.OrdinalIgnoreCase))
            {
                throw new InvalidOperationException($"插件包里的 id（{manifest.Id}）与目录条目（{entry.Id}）不一致。");
            }

            if (!string.Equals(manifest.Version, entry.Version, StringComparison.OrdinalIgnoreCase))
            {
                throw new InvalidOperationException($"插件包里的版本（{manifest.Version}）与目录条目（{entry.Version}）不一致。");
            }

            return await PluginHost.InstallAndSwitchAsync(pluginDir, null, ct).ConfigureAwait(false);
        }
        finally
        {
            try
            {
                Directory.Delete(dir, recursive: true);
            }
            catch
            {
                // 临时目录清不掉不影响安装结果
            }
        }
    }

    private static async Task<List<PluginCatalogEntry>?> FetchFirstAsync(
        string[] urls, bool requireFresh, CancellationToken ct)
    {
        foreach (string url in urls)
        {
            List<PluginCatalogEntry>? items = await FetchFileAsync(url, requireFresh, ct).ConfigureAwait(false);
            if (items is not null)
            {
                return items;
            }
        }

        return null;
    }

    private static async Task<List<PluginCatalogEntry>?> FetchFileAsync(string url, bool requireFresh, CancellationToken ct)
    {
        try
        {
            using var timeout = CancellationTokenSource.CreateLinkedTokenSource(ct);
            timeout.CancelAfter(RequestTimeout);
            using HttpResponseMessage resp = await Http.GetAsync(url, timeout.Token).ConfigureAwait(false);
            if (!resp.IsSuccessStatusCode)
            {
                return null;
            }

            await using Stream stream = await resp.Content.ReadAsStreamAsync(timeout.Token).ConfigureAwait(false);
            PluginCatalogFile? file = await JsonSerializer
                .DeserializeAsync(stream, PluginCatalogJsonContext.Default.PluginCatalogFile, timeout.Token)
                .ConfigureAwait(false);
            if (file is null || file.Version != 1 || file.Plugins is null)
            {
                return null;
            }

            if (requireFresh)
            {
                if (string.IsNullOrWhiteSpace(file.Generated)
                    || !DateTimeOffset.TryParse(file.Generated, out DateTimeOffset at)
                    || DateTimeOffset.UtcNow - at > MaxAge)
                {
                    return null;
                }
            }

            return file.Plugins;
        }
        catch
        {
            return null;
        }
    }

    private static bool IsUsable(PluginCatalogEntry entry)
    {
        if (string.IsNullOrWhiteSpace(entry.Id) || !IdPattern().IsMatch(entry.Id))
        {
            return false;
        }

        if (!string.Equals(entry.Kind, PluginHost.BackendKind, StringComparison.Ordinal))
        {
            return false;
        }

        if (string.IsNullOrWhiteSpace(entry.Name) || string.IsNullOrWhiteSpace(entry.Version))
        {
            return false;
        }

        if (string.IsNullOrWhiteSpace(entry.Repo) || !RepoPattern().IsMatch(entry.Repo))
        {
            return false;
        }

        if (string.IsNullOrWhiteSpace(entry.Url))
        {
            return false;
        }

        Match m = ReleaseUrlPattern().Match(entry.Url);
        if (!m.Success
            || !string.Equals($"{m.Groups[1].Value}/{m.Groups[2].Value}", entry.Repo, StringComparison.OrdinalIgnoreCase))
        {
            return false;
        }

        if (!string.IsNullOrWhiteSpace(entry.ApiUrl))
        {
            Match api = AssetApiUrlPattern().Match(entry.ApiUrl);
            if (!api.Success
                || !string.Equals($"{api.Groups[1].Value}/{api.Groups[2].Value}", entry.Repo, StringComparison.OrdinalIgnoreCase))
            {
                return false;
            }
        }

        int contract = entry.Contract ?? 1;
        if (contract != DouyinPluginContract.Version)
        {
            return false;
        }

        return string.IsNullOrWhiteSpace(entry.Sha256) || Sha256Pattern().IsMatch(entry.Sha256);
    }

    /// <summary>zip 解出来的目录里找 plugin.json：根目录或唯一一层子目录（与 PluginHost 的规则一致）。</summary>
    private static string? FindPluginDir(string root)
    {
        if (File.Exists(Path.Combine(root, PluginHost.ManifestFileName)))
        {
            return root;
        }

        foreach (string sub in Directory.GetDirectories(root))
        {
            if (File.Exists(Path.Combine(sub, PluginHost.ManifestFileName)))
            {
                return sub;
            }
        }

        return null;
    }
}
