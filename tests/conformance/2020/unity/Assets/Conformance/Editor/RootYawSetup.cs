using System.Collections.Generic;
using UnityEditor;
using UnityEngine;
using static RadicalConformance.ConformanceBuild;

namespace RadicalConformance
{
    static class RootYawSetup
    {
        [ProbeSetup]
        static void Setup(RootYawProbe p)
        {
            var root = Child(p.transform, "Walker");
            var bones = new Transform[19];
            var human = new List<HumanBone>();
            void Bone(int id, int parent, float x, float y, float z = 0)
            {
                var t = Child(parent < 0 ? root.transform : bones[parent], "Joint" + id).transform;
                t.localPosition = new Vector3(x, y, z);
                bones[id] = t;
                human.Add(new HumanBone { boneName = t.name, humanName = HumanTrait.BoneName[id],
                    limit = new HumanLimit { useDefaultValues = true } });
            }
            Bone(0, -1, 0, 1);
            Bone(7, 0, 0, .2f);
            Bone(8, 7, 0, .2f);
            Bone(9, 8, 0, .15f);
            Bone(10, 9, 0, .12f);
            for (int i = 0; i < 2; ++i)
            {
                float s = i == 0 ? -1 : 1;
                Bone(1+i, 0, s*.1f, -.05f);
                Bone(3+i, 1+i, 0, -.45f, .02f);
                Bone(5+i, 3+i, 0, -.43f, -.02f);
                Bone(11+i, 8, s*.05f, .07f);
                Bone(13+i, 11+i, s*.16f, 0);
                Bone(15+i, 13+i, s*.29f, 0, -.03f);
                Bone(17+i, 15+i, s*.26f, 0, .03f);
            }
            var skeleton = new List<SkeletonBone>();
            foreach (var t in root.GetComponentsInChildren<Transform>())
                skeleton.Add(new SkeletonBone { name = t.name, position = t.localPosition,
                    rotation = t.localRotation, scale = t.localScale });
            var avatar = AvatarBuilder.BuildHumanAvatar(root, new HumanDescription {
                human = human.ToArray(), skeleton = skeleton.ToArray(), upperArmTwist = .5f,
                lowerArmTwist = .5f, upperLegTwist = .5f, lowerLegTwist = .5f,
                armStretch = .05f, legStretch = .05f });
            if (!avatar.isValid || !avatar.isHuman) throw new System.Exception("Invalid probe avatar");
            Save(avatar, "RootYaw.asset");
            var controller = NewController("RootYaw.controller");
            var clip = new AnimationClip { name = "Step" };
            void Curve(string name, float start, float end)
            {
                clip.SetCurve("", typeof(Animator), name, AnimationCurve.Linear(0, start, 1, end));
            }
            Curve("RootT.x", 0, 0);
            Curve("RootT.y", 1, 1);
            Curve("RootT.z", 0, 1);
            // Start pitched forward. End with a turn and a roll.
            Curve("RootQ.x", .28f, .168f);
            Curve("RootQ.y", 0, .576f);
            Curve("RootQ.z", 0, .224f);
            Curve("RootQ.w", .96f, .768f);
            var settings = AnimationUtility.GetAnimationClipSettings(clip);
            settings.loopBlendPositionY = true;
            settings.loopBlendOrientation = settings.loopBlendPositionXZ = false;
            AnimationUtility.SetAnimationClipSettings(clip, settings);
            AssetDatabase.AddObjectToAsset(clip, controller);
            var sm = controller.layers[0].stateMachine;
            sm.defaultState = sm.AddState("Step");
            sm.defaultState.motion = clip;
            p.actor = root.AddComponent<Animator>();
            p.actor.avatar = avatar;
            p.actor.runtimeAnimatorController = controller;
            p.actor.applyRootMotion = true;
            p.actor.cullingMode = AnimatorCullingMode.AlwaysAnimate;
        }
    }
}
