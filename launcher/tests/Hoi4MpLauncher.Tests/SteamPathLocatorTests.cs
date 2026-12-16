using Hoi4MpLauncher.Core.Detection;
using Xunit;

namespace Hoi4MpLauncher.Tests;

public sealed class SteamPathLocatorTests
{
    [Fact]
    public void ParseLibraryFoldersVdf_ModernNestedFormat_ExtractsPathsAndApps()
    {
        const string vdf = """
        // Modern Steam libraryfolders.vdf
        "libraryfolders"
        {
            "0"
            {
                "path"      "C:\\Program Files (x86)\\Steam"
                "label"     ""
                "apps"
                {
                    "228980"    "12345"
                }
            }
            "1"
            {
                "path"      "D:\\SteamLibrary"
                "apps"
                {
                    "394360"    "6543210"
                    "236850"    "987654"
                }
            }
        }
        """;

        var entries = SteamPathLocator.ParseLibraryFoldersVdf(vdf);
        Assert.Equal(2, entries.Count);
        Assert.Equal(@"C:\Program Files (x86)\Steam", entries[0].LibraryPath);
        Assert.DoesNotContain("394360", entries[0].AppIds);

        Assert.Equal(@"D:\SteamLibrary", entries[1].LibraryPath);
        Assert.Contains("394360", entries[1].AppIds);
        Assert.Contains("236850", entries[1].AppIds);
    }

    [Fact]
    public void ParseLibraryFoldersVdf_LegacyFlatFormat_ExtractsNumericEntriesOnly()
    {
        const string vdf = """
        "LibraryFolders"
        {
            "TimeNextStatsReport"   "1700000000"
            "ContentStatsID"        "-1234567890"
            "1"                     "D:\\SteamGames"
            "2"                     "E:/ExtraSteam"
        }
        """;

        var entries = SteamPathLocator.ParseLibraryFoldersVdf(vdf);
        Assert.Equal(2, entries.Count);
        Assert.Equal(@"D:\SteamGames", entries[0].LibraryPath);
        Assert.Equal(@"E:\ExtraSteam", entries[1].LibraryPath);
    }

    [Fact]
    public void Locate_ManualHoi4Directory_ValidatesExeAndDerivesWorkshopPath()
    {
        string root = Path.Combine(Path.GetTempPath(), "hoi4_loc_test_" + Guid.NewGuid().ToString("N"));
        try
        {
            string hoi4Dir = Path.Combine(root, "steamapps", "common", "Hearts of Iron IV");
            Directory.CreateDirectory(hoi4Dir);
            File.WriteAllBytes(Path.Combine(hoi4Dir, "hoi4.exe"), [0x4D, 0x5A]);

            var locator = new SteamPathLocator();
            var res = locator.Locate(hoi4Dir);

            Assert.True(res.IsValid);
            Assert.Equal("Manual", res.DetectionSource);
            Assert.Equal(Path.GetFullPath(hoi4Dir), res.Hoi4Directory);
            Assert.Equal(
                Path.GetFullPath(Path.Combine(root, "steamapps", "workshop", "content", "394360")),
                res.WorkshopDirectory);
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }
}
