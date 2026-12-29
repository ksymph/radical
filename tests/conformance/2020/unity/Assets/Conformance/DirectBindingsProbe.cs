using System.Collections.Generic;
using UnityEngine;

namespace RadicalConformance
{
    [ConformanceProbe("direct-bindings")]
    public class DirectBindingsProbe : Probe
    {
        public Sprite sprite;

        protected override void Step()
        {
            if (Frame != 0) return;
            Rect area = Screen.safeArea;
            Conf.Begin("screen");
            Conf.Add("origin", Conf.V(area.position));
            Conf.Add("full", Conf.B(area.width == Screen.width && area.height == Screen.height));
            Conf.End();

            var points = new List<Vector2>(1) { new Vector2(99, 99) };
            for (int i = 1; i >= 0; --i)
            {
                Conf.Begin("polygon");
                Conf.Add("index", i);
                Conf.Add("count", sprite.GetPhysicsShape(i, points));
                Conf.Add("size", points.Count);
                for (int j = 0; j < points.Count; ++j) Conf.Add("p" + j, Conf.V(points[j]));
                Conf.End();
            }
            Finish();
        }
    }
}
