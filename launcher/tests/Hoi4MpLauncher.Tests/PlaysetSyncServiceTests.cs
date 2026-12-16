using System.Text;
using Hoi4MpLauncher.Core.Mods;
using Xunit;

namespace Hoi4MpLauncher.Tests;

public sealed class PlaysetSyncServiceTests
{
    [Fact]
    public void ExportEncodeDecodeValidateAndApply_EndToEndRoundtrip()
    {
        string root = Path.Combine(Path.GetTempPath(), "hoi4_playset_test_" + Guid.NewGuid().ToString("N"));
        try
        {
            string hostUserDir = Path.Combine(root, "host_docs");
            string peerUserDir = Path.Combine(root, "peer_docs");
            string peerWorkshop = Path.Combine(root, "peer_workshop");
            Directory.CreateDirectory(Path.Combine(hostUserDir, "mod"));
            Directory.CreateDirectory(peerUserDir);
            Directory.CreateDirectory(Path.Combine(peerWorkshop, "111111111")); // Only mod 1 installed on peer

            File.WriteAllText(Path.Combine(hostUserDir, "dlc_load.json"), """
            {
              "enabled_mods": [
                "mod/ugc_111111111.mod",
                "mod/ugc_222222222.mod"
              ],
              "disabled_dlcs": ["dlc/dlc001.dlc"]
            }
            """, Encoding.UTF8);

            File.WriteAllText(Path.Combine(hostUserDir, "mod", "ugc_111111111.mod"), """
            version="1.0"
            name="Player-Led Peace Conferences"
            remote_file_id="111111111"
            """, Encoding.UTF8);

            File.WriteAllText(Path.Combine(hostUserDir, "mod", "ugc_222222222.mod"), """
            name="State Transfer Tool MP"
            remote_file_id="222222222"
            """, Encoding.UTF8);

            var service = new PlaysetSyncService();

            // 1. Export & encode share code
            var exported = service.ExportPlayset(hostUserDir);
            Assert.Equal(2, exported.Mods.Count);
            Assert.Equal("Player-Led Peace Conferences", exported.Mods[0].Name);
            Assert.Equal("111111111", exported.Mods[0].WorkshopId);

            string shareCode = PlaysetSyncService.EncodeShareCode(exported);
            Assert.StartsWith(PlaysetSyncService.ShareCodePrefix, shareCode);

            // 2. Decode roundtrip
            var decoded = PlaysetSyncService.DecodeShareCode(shareCode);
            Assert.Equal(2, decoded.Mods.Count);
            Assert.Equal("222222222", decoded.Mods[1].WorkshopId);

            // 3. Raw JSON fallback also decodes
            string rawJson = """{"schema_version":1,"mods":[{"descriptor":"mod/ugc_111111111.mod","name":"Mod1","workshop_id":"111111111"}]}""";
            var decodedRaw = PlaysetSyncService.DecodeShareCode(rawJson);
            Assert.Single(decodedRaw.Mods);

            // 4. Validate on peer -> detects missing mod 222222222 with Steam Workshop URL
            var val1 = service.ValidateImport(decoded, peerWorkshop, peerUserDir);
            Assert.False(val1.IsReadyToApply);
            Assert.Single(val1.InstalledMods);
            Assert.Single(val1.MissingMods);
            Assert.Equal("222222222", val1.MissingMods[0].WorkshopId);
            Assert.Equal("steam://url/CommunityFilePage/222222222", val1.MissingMods[0].SteamWorkshopUrl);

            // 5. After subscribing to mod 2, validation passes and ApplyPlayset writes .bak + preserves disabled_dlcs
            Directory.CreateDirectory(Path.Combine(peerWorkshop, "222222222"));
            var val2 = service.ValidateImport(decoded, peerWorkshop, peerUserDir);
            Assert.True(val2.IsReadyToApply);

            File.WriteAllText(Path.Combine(peerUserDir, "dlc_load.json"), """
            {
              "enabled_mods": ["mod/old.mod"],
              "disabled_dlcs": ["dlc/my_disabled.dlc"]
            }
            """, Encoding.UTF8);

            string bakPath = service.ApplyPlayset(peerUserDir, val2.Payload);
            Assert.True(File.Exists(bakPath));
            Assert.Contains("mod/old.mod", File.ReadAllText(bakPath));

            var applied = service.LoadDlcLoad(peerUserDir);
            Assert.Equal(["mod/ugc_111111111.mod", "mod/ugc_222222222.mod"], applied.EnabledMods);
            Assert.Equal(["dlc/my_disabled.dlc"], applied.DisabledDlcs);
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }
}
