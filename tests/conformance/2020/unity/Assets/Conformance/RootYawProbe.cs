using UnityEngine;

namespace RadicalConformance
{
    [ConformanceProbe("humanoid-root-yaw")]
    public class RootYawProbe : Probe
    {
        public Animator actor;

        protected override void Step()
        {
            if (Frame != 0) return;
            actor.Play("Step", 0, 0);
            actor.Update(0);
            actor.Update(1);
            var d = actor.deltaPosition;
            var q = actor.deltaRotation;
            Conf.Begin("motion");
            Conf.Add("x", Conf.P(d.x));
            Conf.Add("y", Conf.P(d.y));
            Conf.Add("z", Conf.P(d.z));
            Conf.Add("qx", Conf.P(q.x));
            Conf.Add("qy", Conf.P(q.y));
            Conf.Add("qz", Conf.P(q.z));
            Conf.Add("qw", Conf.P(q.w));
            Conf.End();
            Finish();
        }
    }
}
