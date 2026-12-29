using UnityEditor;
using UnityEditor.U2D;
using UnityEngine;

namespace RadicalConformance
{
    static class SpriteAtlasSetup
    {
        static Sprite Make(string name, int width, int height)
        {
            return ParticleSpriteAlignSetup.MakePngSprite(name + ".png", width, height, 0, 0, width, height,
                SpriteMeshType.FullRect, new Vector2(0.5f, 0.5f));
        }

        [ProbeSetup]
        static void Setup(SpriteAtlasProbe probe)
        {
            EditorSettings.spritePackerMode = SpritePackerMode.SpriteAtlasV2;
            probe.first = Make("AtlasWide", 64, 32);
            probe.second = Make("AtlasTall", 32, 64);
            probe.direct = Make("OutsideAtlas", 32, 32);
            var atlas = new SpriteAtlasAsset();
            atlas.Add(new Object[] { probe.first, probe.second });
            string path = ConformanceBuild.Gen + "/Probe.spriteatlasv2";
            SpriteAtlasAsset.Save(atlas, path);
            AssetDatabase.ImportAsset(path);
            var importer = (SpriteAtlasImporter)AssetImporter.GetAtPath(path);
            var settings = importer.packingSettings;
            settings.enableRotation = false;
            settings.enableTightPacking = false;
            importer.packingSettings = settings;
            importer.includeInBuild = true;
            importer.SaveAndReimport();
        }
    }
}
