using UnityEditor.SceneManagement;
using UnityEngine;

namespace RadicalConformance
{
    static class SceneClockSetup
    {
        [ConformanceScene]
        static string Make()
        {
            var scene = EditorSceneManager.NewScene(NewSceneSetup.EmptyScene, NewSceneMode.Single);
            var clock = new GameObject("Clock");
            clock.AddComponent<SceneClockLog>();
            clock.AddComponent<SceneClockListener>().enabled = false;
            var inactive = new GameObject("Inactive");
            inactive.SetActive(false);
            inactive.AddComponent<SceneClockListener>();
            string path = ConformanceBuild.Gen + "/SceneClock.unity";
            EditorSceneManager.SaveScene(scene, path);
            return path;
        }
    }
}
