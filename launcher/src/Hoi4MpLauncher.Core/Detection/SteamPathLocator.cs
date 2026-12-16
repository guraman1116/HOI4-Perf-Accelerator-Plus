using Microsoft.Win32;
using System.Text;

namespace Hoi4MpLauncher.Core.Detection;

public sealed record SteamLibraryEntry(string LibraryPath, IReadOnlySet<string> AppIds);

public sealed record SteamLocationResult(
    string? SteamRoot,
    string? Hoi4Directory,
    string? Hoi4ExePath,
    string? WorkshopDirectory,
    bool IsValid,
    string DetectionSource);

public sealed class SteamPathLocator
{
    public const string Hoi4AppId = "394360";
    public const string Hoi4FolderName = "Hearts of Iron IV";

    public SteamLocationResult Locate(string? manualHoi4Directory = null)
    {
        if (!string.IsNullOrWhiteSpace(manualHoi4Directory))
        {
            var trimmed = manualHoi4Directory.Trim().Trim('"');
            var manualExe = Path.Combine(trimmed, "hoi4.exe");
            if (File.Exists(manualExe))
            {
                var workshop = DeriveWorkshopDirectoryFromHoi4Dir(trimmed);
                return new SteamLocationResult(
                    SteamRoot: FindSteamRootFromRegistry(),
                    Hoi4Directory: Path.GetFullPath(trimmed),
                    Hoi4ExePath: Path.GetFullPath(manualExe),
                    WorkshopDirectory: workshop,
                    IsValid: true,
                    DetectionSource: "Manual");
            }
        }

        var steamRoot = FindSteamRootFromRegistry();
        var candidates = new List<(string LibraryPath, bool HasHoi4AppId)>();

        if (!string.IsNullOrWhiteSpace(steamRoot))
        {
            var vdfPath = Path.Combine(steamRoot, "steamapps", "libraryfolders.vdf");
            if (File.Exists(vdfPath))
            {
                try
                {
                    var vdfText = File.ReadAllText(vdfPath, Encoding.UTF8);
                    foreach (var entry in ParseLibraryFoldersVdf(vdfText))
                    {
                        candidates.Add((entry.LibraryPath, entry.AppIds.Contains(Hoi4AppId)));
                    }
                }
                catch
                {
                    // Fall through to steamRoot check
                }
            }

            if (!candidates.Any(c => string.Equals(
                    NormalizePath(c.LibraryPath),
                    NormalizePath(steamRoot),
                    StringComparison.OrdinalIgnoreCase)))
            {
                candidates.Add((steamRoot, false));
            }
        }

        // Prefer libraries explicitly listing HOI4 appId 394360 first.
        foreach (var candidate in candidates.OrderByDescending(c => c.HasHoi4AppId))
        {
            var hoi4Dir = Path.Combine(candidate.LibraryPath, "steamapps", "common", Hoi4FolderName);
            var hoi4Exe = Path.Combine(hoi4Dir, "hoi4.exe");
            if (File.Exists(hoi4Exe))
            {
                var workshopDir = Path.Combine(candidate.LibraryPath, "steamapps", "workshop", "content", Hoi4AppId);
                return new SteamLocationResult(
                    SteamRoot: steamRoot,
                    Hoi4Directory: Path.GetFullPath(hoi4Dir),
                    Hoi4ExePath: Path.GetFullPath(hoi4Exe),
                    WorkshopDirectory: Path.GetFullPath(workshopDir),
                    IsValid: true,
                    DetectionSource: candidate.HasHoi4AppId ? "SteamVdfAppMatch" : "SteamLibraryScan");
            }
        }

        return new SteamLocationResult(
            SteamRoot: steamRoot,
            Hoi4Directory: null,
            Hoi4ExePath: null,
            WorkshopDirectory: null,
            IsValid: false,
            DetectionSource: "NotFound");
    }

    public static string? DeriveWorkshopDirectoryFromHoi4Dir(string hoi4Directory)
    {
        try
        {
            var full = Path.GetFullPath(hoi4Directory).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            var commonDir = Directory.GetParent(full);
            var steamAppsDir = commonDir?.Parent;
            if (steamAppsDir is not null &&
                string.Equals(commonDir!.Name, "common", StringComparison.OrdinalIgnoreCase) &&
                string.Equals(steamAppsDir.Name, "steamapps", StringComparison.OrdinalIgnoreCase))
            {
                return Path.Combine(steamAppsDir.FullName, "workshop", "content", Hoi4AppId);
            }
        }
        catch
        {
            // Ignore invalid paths
        }

        return null;
    }

    /// <summary>
    /// Pure parser for Steam libraryfolders.vdf supporting both legacy format ("1" "D:\\SteamLibrary")
    /// and modern nested format ("0" { "path" "..." "apps" { "394360" "..." } }).
    /// </summary>
    public static IReadOnlyList<SteamLibraryEntry> ParseLibraryFoldersVdf(string vdfContent)
    {
        if (string.IsNullOrWhiteSpace(vdfContent))
            return Array.Empty<SteamLibraryEntry>();

        var tokens = TokenizeVdf(vdfContent);
        int idx = 0;
        var results = new List<SteamLibraryEntry>();
        var seenPaths = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        static void SkipBlock(List<string> toks, ref int i)
        {
            int depth = 0;
            while (i < toks.Count)
            {
                if (toks[i] == "{") depth++;
                else if (toks[i] == "}")
                {
                    depth--;
                    if (depth <= 0)
                    {
                        i++;
                        return;
                    }
                }
                i++;
            }
        }

        while (idx < tokens.Count)
        {
            if (string.Equals(tokens[idx], "libraryfolders", StringComparison.OrdinalIgnoreCase) &&
                idx + 1 < tokens.Count && tokens[idx + 1] == "{")
            {
                idx += 2; // enter libraryfolders {
                while (idx < tokens.Count && tokens[idx] != "}")
                {
                    var key = tokens[idx++];
                    if (idx >= tokens.Count) break;

                    if (tokens[idx] == "{")
                    {
                        // Modern format: "0" { "path" "..." "apps" { "394360" "..." } }
                        idx++; // consume '{'
                        string? libPath = null;
                        var apps = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

                        while (idx < tokens.Count && tokens[idx] != "}")
                        {
                            var subKey = tokens[idx++];
                            if (idx >= tokens.Count) break;

                            if (tokens[idx] == "{")
                            {
                                if (string.Equals(subKey, "apps", StringComparison.OrdinalIgnoreCase))
                                {
                                    idx++; // consume '{'
                                    while (idx < tokens.Count && tokens[idx] != "}")
                                    {
                                        var appId = tokens[idx++];
                                        if (idx < tokens.Count && tokens[idx] != "}" && tokens[idx] != "{")
                                        {
                                            idx++; // consume size value
                                        }
                                        else if (idx < tokens.Count && tokens[idx] == "{")
                                        {
                                            SkipBlock(tokens, ref idx);
                                        }
                                        if (!string.IsNullOrWhiteSpace(appId))
                                        {
                                            apps.Add(appId);
                                        }
                                    }
                                    if (idx < tokens.Count && tokens[idx] == "}") idx++;
                                }
                                else
                                {
                                    SkipBlock(tokens, ref idx);
                                }
                            }
                            else
                            {
                                var subVal = tokens[idx++];
                                if (string.Equals(subKey, "path", StringComparison.OrdinalIgnoreCase))
                                {
                                    libPath = UnescapeVdfPath(subVal);
                                }
                            }
                        }

                        if (idx < tokens.Count && tokens[idx] == "}") idx++;

                        if (!string.IsNullOrWhiteSpace(libPath) && seenPaths.Add(NormalizePath(libPath)))
                        {
                            results.Add(new SteamLibraryEntry(libPath, apps));
                        }
                    }
                    else
                    {
                        // Legacy format: numeric key -> path string
                        var val = tokens[idx++];
                        if (int.TryParse(key, out _) && !string.IsNullOrWhiteSpace(val))
                        {
                            var unescaped = UnescapeVdfPath(val);
                            if (seenPaths.Add(NormalizePath(unescaped)))
                            {
                                results.Add(new SteamLibraryEntry(unescaped, new HashSet<string>(StringComparer.OrdinalIgnoreCase)));
                            }
                        }
                    }
                }
                break;
            }
            idx++;
        }

        return results;
    }

    private static List<string> TokenizeVdf(string text)
    {
        var tokens = new List<string>();
        int i = 0;
        int n = text.Length;
        while (i < n)
        {
            char c = text[i];
            if (char.IsWhiteSpace(c))
            {
                i++;
                continue;
            }
            if (c == '/' && i + 1 < n && text[i + 1] == '/')
            {
                i += 2;
                while (i < n && text[i] != '\n') i++;
                continue;
            }
            if (c == '{' || c == '}')
            {
                tokens.Add(c.ToString());
                i++;
                continue;
            }
            if (c == '"')
            {
                i++;
                var sb = new StringBuilder();
                while (i < n)
                {
                    if (text[i] == '\\' && i + 1 < n)
                    {
                        char next = text[i + 1];
                        if (next == '"' || next == '\\')
                        {
                            sb.Append(next);
                            i += 2;
                            continue;
                        }
                    }
                    if (text[i] == '"')
                    {
                        i++;
                        break;
                    }
                    sb.Append(text[i++]);
                }
                tokens.Add(sb.ToString());
                continue;
            }

            // Unquoted token
            int start = i;
            while (i < n && !char.IsWhiteSpace(text[i]) && text[i] != '{' && text[i] != '}' && text[i] != '"')
            {
                i++;
            }
            tokens.Add(text.Substring(start, i - start));
        }

        return tokens;
    }

    private static string UnescapeVdfPath(string raw)
    {
        return raw.Replace("\\\\", "\\").Replace('/', '\\').Trim();
    }

    private static string NormalizePath(string path)
    {
        return path.Replace('/', '\\').TrimEnd('\\');
    }

    private static string? FindSteamRootFromRegistry()
    {
        try
        {
            using var hkcu = Registry.CurrentUser.OpenSubKey(@"Software\Valve\Steam");
            var steamPath = hkcu?.GetValue("SteamPath") as string;
            if (!string.IsNullOrWhiteSpace(steamPath) && Directory.Exists(steamPath))
                return steamPath.Replace('/', '\\');

            var steamExe = hkcu?.GetValue("SteamExe") as string;
            if (!string.IsNullOrWhiteSpace(steamExe))
            {
                var dir = Path.GetDirectoryName(steamExe.Replace('/', '\\'));
                if (!string.IsNullOrWhiteSpace(dir) && Directory.Exists(dir))
                    return dir;
            }
        }
        catch
        {
            // Ignore registry errors
        }

        foreach (var subKey in new[] { @"SOFTWARE\WOW6432Node\Valve\Steam", @"SOFTWARE\Valve\Steam" })
        {
            try
            {
                using var hklm = Registry.LocalMachine.OpenSubKey(subKey);
                var installPath = hklm?.GetValue("InstallPath") as string;
                if (!string.IsNullOrWhiteSpace(installPath) && Directory.Exists(installPath))
                    return installPath.Replace('/', '\\');
            }
            catch
            {
                // Ignore registry errors
            }
        }

        const string defaultSteam = @"C:\Program Files (x86)\Steam";
        return Directory.Exists(defaultSteam) ? defaultSteam : null;
    }
}
