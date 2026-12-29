using UnityEngine;

namespace RadicalConformance
{
    public class SceneClockListener : MonoBehaviour
    {
        void OnLevelWasLoaded(int index)
        {
            Conf.Line(gameObject.name + " enabled=" + Conf.B(enabled) + " index=" + Conf.B(index == gameObject.scene.buildIndex));
        }
    }
}
