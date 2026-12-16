using System.IO.Compression;

namespace Hoi4MpLauncher.Core.Diagnostics;

public sealed record DiagnosticBundleRequest(
    string LogDirectory,
    string? ActiveIniPath,
    string? ParadoxUserDataDir,
    string OutputZipPath,
    int MaxRecentOosCount = 3,
    int MaxRecentCrashCount = 3);

public sealed record DiagnosticBundleResult(
    string ZipPath,
    IReadOnlyList<string> IncludedEntries);

public sealed class LogBundleService
{
    private static readonly string[] CoreLogFiles =
    [
        "hoi4_perf_accel.log",
        "hoi4_mp_telemetry.jsonl",
        "hoi4_perf_accel_summary.txt",
        "hoi4_perf_accel_days.csv"
    ];

    public DiagnosticBundleResult CreateDiagnosticZip(DiagnosticBundleRequest request)
    {
        var outDir = Path.GetDirectoryName(request.OutputZipPath);
        if (!string.IsNullOrEmpty(outDir)) Directory.CreateDirectory(outDir);

        string tempZip = request.OutputZipPath + $".{Guid.NewGuid():N}.tmp";
        var included = new List<string>();

        try
        {
            using (var zip = ZipFile.Open(tempZip, ZipArchiveMode.Create))
            {
                // 1. Core DLL logs & telemetry
                if (!string.IsNullOrWhiteSpace(request.LogDirectory) && Directory.Exists(request.LogDirectory))
                {
                    foreach (var fileName in CoreLogFiles)
                    {
                        var full = Path.Combine(request.LogDirectory, fileName);
                        if (File.Exists(full))
                        {
                            AddFileShared(zip, full, $"logs/{fileName}");
                            included.Add($"logs/{fileName}");
                        }
                    }
                }

                // 2. Active INI
                if (!string.IsNullOrWhiteSpace(request.ActiveIniPath) && File.Exists(request.ActiveIniPath))
                {
                    AddFileShared(zip, request.ActiveIniPath, "config/active.ini");
                    included.Add("config/active.ini");
                }

                // 3. Recent OOS and Crash folders/files from Paradox user data dir
                if (!string.IsNullOrWhiteSpace(request.ParadoxUserDataDir) && Directory.Exists(request.ParadoxUserDataDir))
                {
                    AddLatestEntries(
                        zip,
                        Path.Combine(request.ParadoxUserDataDir, "oos"),
                        "oos",
                        request.MaxRecentOosCount,
                        included);

                    AddLatestEntries(
                        zip,
                        Path.Combine(request.ParadoxUserDataDir, "crashes"),
                        "crashes",
                        request.MaxRecentCrashCount,
                        included);
                }
            }

            File.Move(tempZip, request.OutputZipPath, overwrite: true);
            return new DiagnosticBundleResult(request.OutputZipPath, included);
        }
        catch
        {
            try
            {
                if (File.Exists(tempZip)) File.Delete(tempZip);
            }
            catch
            {
                // Ignore cleanup failure
            }
            throw;
        }
    }

    private static void AddLatestEntries(
        ZipArchive zip,
        string rootDir,
        string archivePrefix,
        int maxCount,
        List<string> included)
    {
        if (maxCount <= 0 || !Directory.Exists(rootDir)) return;

        var dirInfo = new DirectoryInfo(rootDir);
        var children = dirInfo.EnumerateFileSystemInfos()
            .OrderByDescending(fsi => fsi.LastWriteTimeUtc)
            .Take(maxCount);

        foreach (var child in children)
        {
            if (child is FileInfo fi)
            {
                string entryName = $"{archivePrefix}/{fi.Name}";
                AddFileShared(zip, fi.FullName, entryName);
                included.Add(entryName);
            }
            else if (child is DirectoryInfo subDir)
            {
                foreach (var nested in subDir.EnumerateFiles("*", SearchOption.AllDirectories))
                {
                    string rel = Path.GetRelativePath(rootDir, nested.FullName).Replace('\\', '/');
                    string entryName = $"{archivePrefix}/{rel}";
                    AddFileShared(zip, nested.FullName, entryName);
                    included.Add(entryName);
                }
            }
        }
    }

    private static void AddFileShared(ZipArchive zip, string sourcePath, string entryName)
    {
        var entry = zip.CreateEntry(entryName, CompressionLevel.Optimal);
        using var fs = new FileStream(sourcePath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        using var entryStream = entry.Open();
        fs.CopyTo(entryStream);
    }
}
