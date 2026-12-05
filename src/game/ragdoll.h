// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "net/protocol.h"

#include <string>

class TESObjectREFR;

namespace game
{
    const void* ModelOf(TESObjectREFR* ref);
    bool ReadRagdollPose(TESObjectREFR* actor, net::NpcPose& out);
    bool ApplyRagdollPose(TESObjectREFR* actor, const net::NpcPose& pose, bool rest = false);
    void BlendRagdollPose(const net::NpcPose& a, const net::NpcPose& b, float t, net::NpcPose& out);
    void* FindBone(TESObjectREFR* actor, const char* bone);
    int HideDoubledLimbPieces(TESObjectREFR* actor);
#ifdef NVCOOP_LAB
    std::string AllBonesText(TESObjectREFR* actor);   // tests: "name=x,y,z;" for every Bip01 bone
    std::string LimbPiecesText(TESObjectREFR* actor);   // tests: severed-limb pieces in its 3D, counted by name
    std::string BodyNodesText(TESObjectREFR* actor);   // tests: every node with a physics body, with its parents
    int ShoveBody(TESObjectREFR* actor, float x, float y, float z);   // tests: an impulse on every ragdoll body
#endif
    void RotateLocal(void* node, int axis, float angle);
    bool BoneWorldPos(TESObjectREFR* actor, const char* bone, float* xyz);
    void RestBodies(TESObjectREFR* ref);
    float RagdollPoseChange(const net::NpcPose& a, const net::NpcPose& b);
}
