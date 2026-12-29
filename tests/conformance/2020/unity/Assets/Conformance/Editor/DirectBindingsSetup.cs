using UnityEditor;
using UnityEngine;
using static RadicalConformance.ConformanceBuild;

namespace RadicalConformance
{
    static class DirectBindingsSetup
    {
        [ProbeSetup]
        static void Setup(DirectBindingsProbe probe)
        {
            var texture = new Texture2D(16, 16);
            Save(texture, "ShapeTexture.asset");
            var sprite = Sprite.Create(texture, new Rect(0, 0, 16, 16), new Vector2(0.5f, 0.5f), 2);
            // OverridePhysicsShape only changes the live sprite. Author the polygons in the saved asset.
            var data = new SerializedObject(sprite);
            var shapes = data.FindProperty("m_PhysicsShape");
            var polygons = new[]
            {
                new[] { new Vector2(-3, 0), new Vector2(-1, 1), new Vector2(-1, -1) },
                new[] { new Vector2(1, 0), new Vector2(1, 2), new Vector2(3, 2), new Vector2(3, 0) }
            };
            shapes.arraySize = polygons.Length;
            for (int i = 0; i < polygons.Length; ++i)
            {
                var points = shapes.GetArrayElementAtIndex(i);
                points.arraySize = polygons[i].Length;
                for (int j = 0; j < points.arraySize; ++j)
                    points.GetArrayElementAtIndex(j).vector2Value = polygons[i][j];
            }
            data.ApplyModifiedPropertiesWithoutUndo();
            Save(sprite, "ShapeSprite.asset");
            probe.sprite = sprite;
        }
    }
}
