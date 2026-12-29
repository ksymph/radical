using UnityEngine;

namespace RadicalConformance
{
    [ConformanceProbe("physics2d-pose")]
    public class Physics2DPoseProbe : Probe
    {
        const float Dt = 0.02f;

        static Rigidbody2D Body(Vector2 p)
        {
            var go = new GameObject("Body");
            go.transform.position = p;
            var body = go.AddComponent<Rigidbody2D>();
            body.gravityScale = 0f;
            go.AddComponent<CircleCollider2D>().radius = 0.1f;
            return body;
        }

        static void Record(string phase, Rigidbody2D body, bool vertical)
        {
            Vector3 t = body.transform.position;
            Vector2 p = body.position;
            Conf.Begin(phase);
            Conf.Add("transform", Conf.F(vertical ? t.y : t.x));
            Conf.Add("body", Conf.F(vertical ? p.y : p.x));
            Conf.Add("awake", Conf.B(body.IsAwake()));
            Conf.End();
        }

        // Move both ends perpendicular to the spring, keeping its length constant.
        static void Sample(float start, float end, float lane, bool vertical)
        {
            Conf.Begin("sample");
            Conf.Add("axis", vertical ? "y" : "x");
            Conf.Add("start", Conf.F(start));
            Conf.End();
            var a = Body(vertical ? new Vector2(lane, start) : new Vector2(start, lane));
            var b = Body(a.position + (vertical ? Vector2.right : Vector2.up));
            var joint = a.gameObject.AddComponent<SpringJoint2D>();
            joint.connectedBody = b;
            joint.autoConfigureDistance = false;
            joint.distance = 1f;
            joint.frequency = 4f;
            joint.dampingRatio = 0.5f;

            Vector2 axis = vertical ? Vector2.up : Vector2.right;
            a.linearVelocity = b.linearVelocity = axis * ((end - start) / Dt);
            Physics2D.Simulate(Dt);
            Record("moved", a, vertical);
            a.linearVelocity = b.linearVelocity = Vector2.zero;

            // Round both idle bodies to the nearest hundredth between simulation steps.
            foreach (var body in new[] { a, b })
            {
                Vector3 p = body.transform.position;
                p.x = Mathf.Round(p.x * 100f) / 100f;
                p.y = Mathf.Round(p.y * 100f) / 100f;
                body.transform.position = p;
            }
            Physics2D.SyncTransforms();
            Record("rounded", a, vertical);
            Physics2D.Simulate(Dt);
            Record("stepped", a, vertical);

            a.Sleep();
            b.Sleep();
            Record("sleep", a, vertical);
            a.transform.position += (Vector3)(axis * (end - start));
            Physics2D.SyncTransforms();
            Record("sleepingEdit", a, vertical);
        }

        protected override void Step()
        {
            if (Frame != 0) return;
            Physics2D.simulationMode = SimulationMode2D.Script;
            Physics2D.autoSyncTransforms = false;
            Sample(3.24f, 3.23999667f, 10f, false);
            Sample(-0.75f, -0.750001073f, 20f, true);
            Sample(-5.72f, -5.7200036f, 30f, false);
            Sample(1000f, 1000.001f, 40f, false);
            Sample(32768f, 32768.00390625f, 50f, false);
            Finish();
        }
    }
}
