using UnityEngine;

namespace RadicalConformance
{
    [ConformanceProbe("sprite-atlas")]
    public class SpriteAtlasProbe : Probe
    {
        public Sprite first, second, direct;

        // The packer can choose a different page layout on a fresh import.
        static bool MatchesRect(Sprite sprite)
        {
            Texture2D texture = sprite.texture;
            if (!texture) return false;
            Rect rect = sprite.textureRect;
            Vector2[] vertices = sprite.vertices, uv = sprite.uv;
            if (vertices.Length != 4 || uv.Length != vertices.Length || rect.size != sprite.rect.size) return false;
            for (int i = 0; i < vertices.Length; ++i)
            {
                Vector2 pixel = new Vector2(uv[i].x * texture.width, uv[i].y * texture.height);
                Vector2 expected = rect.position + sprite.pivot + vertices[i] * sprite.pixelsPerUnit;
                if ((pixel - expected).sqrMagnitude > 0.0001f) return false;
            }
            return true;
        }

        protected override void Step()
        {
            Conf.Begin("atlas");
            Conf.Add("packed", Conf.B(first.packed && second.packed && !direct.packed));
            Conf.Add("shared", Conf.B(first.texture && first.texture == second.texture && first.texture != direct.texture));
            Conf.Add("wide", Conf.B(MatchesRect(first)));
            Conf.Add("tall", Conf.B(MatchesRect(second)));
            Conf.Add("direct", Conf.B(MatchesRect(direct)));
            Conf.End();
            Finish();
        }
    }
}
