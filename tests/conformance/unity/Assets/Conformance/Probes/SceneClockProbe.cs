using System.Collections;
using UnityEngine;
using UnityEngine.SceneManagement;

namespace RadicalConformance
{
    [ConformanceProbe("scene-clock")]
    public class SceneClockProbe : Probe
    {
        public override int Frames { get { return 8; } }

        // Unity varies the order across GameObjects. Report this receiver from the scene event instead.
        public static int PersistentCalls;

        IEnumerator OnLevelWasLoaded(int index)
        {
            if (Frame < 0) Conf.Line("unexpected startup message");
            if (index != SceneManager.GetActiveScene().buildIndex) Conf.Line("wrong build index");
            PersistentCalls++;
            yield return null;
            Conf.Line("persistent resumed");
        }

        void OnLevelWasLoaded() { Conf.Line("persistent no args"); }

        protected override void Step()
        {
            if (Frame == 1)
            {
                transform.SetParent(null, false);
                DontDestroyOnLoad(gameObject);
                DontDestroyOnLoad(Runner.Instance.gameObject);
                if (Conf.Case == "paused") Time.timeScale = 0;
                SceneManager.LoadScene("SceneClock", Conf.Case == "additive"
                    ? LoadSceneMode.Additive : LoadSceneMode.Single);
            }
            if (SceneClockLog.Updated) Finish();
        }
    }
}
