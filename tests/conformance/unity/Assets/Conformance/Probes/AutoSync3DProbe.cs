using UnityEngine;

namespace RadicalConformance
{
    [ConformanceProbe("physics3d-auto-sync")]
    public class AutoSync3DProbe : Probe
    {
        static string Hits(Vector3 point)
        {
            return Conf.B(Physics.Raycast(point + Vector3.up * 3, Vector3.down, 6));
        }

        static void Check(Transform parent)
        {
            Vector3 origin = parent.position;
            Vector3 next = origin + 3 * Vector3.right;
            Physics.autoSyncTransforms = false;
            Physics.SyncTransforms();
            parent.position = next;
            Conf.Line(parent.name + " off " + Hits(origin) + Hits(next));
            Physics.autoSyncTransforms = true;
            Conf.Line("enabled " + Hits(origin) + Hits(next));
            var child = parent.GetChild(0);
            child.localPosition = Vector3.right;
            parent.localRotation = Quaternion.AngleAxis(90, Vector3.up);
            parent.localScale = new Vector3(2, 1, 1);
            var moved = next - 2 * Vector3.forward;
            Conf.Line("hierarchy " + Hits(next) + Hits(moved) + Hits(moved - 0.8f * Vector3.forward));
            // Disabling before a query leaves the edit pending.
            parent.position = origin;
            Physics.autoSyncTransforms = false;
            Conf.Line("disabled " + Hits(moved) + Hits(moved - 3 * Vector3.right));
            Physics.SyncTransforms();
            Conf.Line("explicit " + Hits(moved) + Hits(moved - 3 * Vector3.right));

            var body = parent.GetComponent<Rigidbody>();
            if (!body) return;
            parent.position = next;
            parent.localRotation = Quaternion.identity;
            Conf.Line("body off " + Conf.P(body.position.x) + " " + Conf.P(body.rotation.y));
            Physics.autoSyncTransforms = true;
            float rotation = body.rotation.y;
            Physics.autoSyncTransforms = false;
            Conf.Line("rotation read " + Conf.P(rotation) + " " + Conf.P(body.position.x) + " " +
                      Hits(next + 2 * Vector3.right));
            parent.position = origin;
            Physics.autoSyncTransforms = true;
            float position = body.position.x;
            Physics.autoSyncTransforms = false;
            Conf.Line("position read " + Conf.P(position) + " " + Hits(origin + 2 * Vector3.right));
        }

        static string LayerHits(Vector3 point)
        {
            string hits = "";
            for (int layer = 8; layer <= 11; ++layer)
                hits += Conf.B(Physics.Raycast(point + Vector3.up * 3, Vector3.down, 6, 1 << layer));
            return hits;
        }

        static void CheckLayers()
        {
            var root = new GameObject("Compound");
            root.transform.position = Vector3.forward * 100;
            root.layer = 8;
            root.AddComponent<Rigidbody>().isKinematic = true;
            root.AddComponent<BoxCollider>();
            var child = new GameObject("Attached");
            child.transform.SetParent(root.transform, false);
            child.transform.localPosition = Vector3.right * 3;
            child.layer = 9;
            child.AddComponent<SphereCollider>();
            var nested = new GameObject("Nested");
            nested.transform.SetParent(child.transform, false);
            nested.transform.localPosition = Vector3.right * 3;
            nested.layer = 10;
            nested.AddComponent<Rigidbody>().isKinematic = true;
            nested.AddComponent<BoxCollider>();
            Physics.autoSyncTransforms = true;
            Physics.SyncTransforms();
            root.layer = 11;
            Conf.Line("root layer " + LayerHits(root.transform.position) + " " + LayerHits(child.transform.position)
                      + " " + LayerHits(nested.transform.position));
            child.layer = 8;
            Conf.Line("child layer " + LayerHits(root.transform.position) + " " + LayerHits(child.transform.position)
                      + " " + LayerHits(nested.transform.position));

            Physics.autoSyncTransforms = false;
            var a = new GameObject("First");
            var b = new GameObject("Second");
            var before = Vector3.forward * 110;
            a.transform.position = before + Vector3.left * 3;
            b.transform.position = before;
            a.layer = b.layer = 8;
            a.AddComponent<CharacterController>();
            b.AddComponent<CharacterController>();
            Physics.SyncTransforms();
            b.transform.position = before + Vector3.right * 3;
            a.layer = 9;
            Conf.Line("controller layer " + LayerHits(a.transform.position) + " " + LayerHits(before)
                      + " " + LayerHits(b.transform.position));
        }

        protected override void Step()
        {
            if (Frame != 0) return;
            bool saved = Physics.autoSyncTransforms;
            Conf.Line("initial " + Conf.B(saved));
            for (int i = 0; i < transform.childCount; i++) Check(transform.GetChild(i));
            CheckLayers();
            Physics.autoSyncTransforms = saved;
            Finish();
        }
    }
}
