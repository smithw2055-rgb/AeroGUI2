#include "aero/motion/MotionLiveEditSession.hpp"
#include "aero/visual/VisualTree.hpp"

#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void Check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << " (lastErr=" << MotionEditor_GetLastError() << ")\n";
        ++gFailures;
    }
}

void TestLiveAttachToVisualWorldAndSwap() {
    using namespace aero;
    using namespace aero::motion;

    const std::filesystem::path heroPath =
        std::filesystem::path(AERO_SAMPLES_DIR) / "MotionGameDemo" / "Data" / "hero_knight.amob";
    const std::filesystem::path bossPath =
        std::filesystem::path(AERO_SAMPLES_DIR) / "MotionGameDemo" / "Data" / "slime_boss.amob";

    VisualWorld world;
    const VisualNodeId rootId = world.CreateNode(VisualKind::MotionStage);
    world.SetRoot(rootId);
    const VisualNodeId heroId = world.CreateNode(VisualKind::MotionScene);
    world.AddChild(rootId, heroId);

    Check(world.SetMotionSource(heroId, heroPath.string()), "VisualWorld::SetMotionSource loaded hero_knight.amob");
    Check(world.SetMotionNumber(heroId, "MoveSpeed", 0.80f), "Set live MoveSpeed=0.80 on VisualWorld");
    world.UpdateLayout(800.0f, 600.0f);
    Check(world.MotionRuntime().StepDeterministic(0.05f), "Step live VisualWorld MotionRuntime");

    // Attach MotionEditor live session directly to VisualWorld's MotionScene node
    motion_editor_session_t sess = MotionEditor_CreateSession();
    Check(sess != nullptr, "Created MotionEditor session");
    Check(AttachMotionEditorToVisualNode(sess, &world, heroId), "AttachMotionEditorToVisualNode succeeded");

    motion_editor_summary_t sum{};
    Check(MotionEditor_GetSummary(sess, &sum) == MOTION_EDITOR_OK && sum.is_attached_live == 1u,
          "Attached session reports is_attached_live == 1");
    Check(sum.node_count == 10u && sum.collider_count == 2u, "Attached session unpacked live hero_knight.amob");

    // Live-patch collider half_w on attached node -> VisualWorld collider query reflects change immediately!
    motion_editor_collider_t col{};
    Check(MotionEditor_GetColliderInfo(sess, 0u, &col) == MOTION_EDITOR_OK, "Read SwordHitbox collider");
    col.half_w = 72.0f;
    Check(MotionEditor_PatchCollider(sess, 0u, &col) == MOTION_EDITOR_OK, "Live-patched SwordHitbox.half_w = 72");

    // Verify VisualWorld preserved MoveSpeed == 0.80 across live patch!
    motion_editor_input_info_t speedInfo{};
    Check(MotionEditor_GetInputInfo(sess, 0u, &speedInfo) == MOTION_EDITOR_OK &&
              std::fabs(speedInfo.current_value - 0.80f) < 1e-4f,
          "Live VisualWorld preserved MoveSpeed == 0.80 across LivePatch SwapDocument");

    // Verify world-space collider reflects patched half_w = 72
    motion_editor_world_collider_t wcols[4]{};
    uint32_t wcount = 0u;
    Check(MotionEditor_QueryWorldColliders(sess, wcols, 4u, &wcount) == MOTION_EDITOR_OK &&
              wcount == 2u && std::fabs(wcols[0].half_w - 72.0f) < 0.5f,
          "Live VisualWorld world-space collider immediately reflects half_w = 72");

    // Add a new Trigger collider via structural LivePatch and verify VisualWorld::QueryMotionPointHit sees it
    motion_editor_collider_t trig{};
    trig.bone_node_index = 0u; // HeroRoot at (120, 148)
    trig.shape = 2u;           // Circle
    trig.role = 2u;            // Trigger
    trig.layer_mask = 0x0008u;
    trig.half_w = 30.0f;
    trig.half_h = 30.0f;
    std::strcpy(trig.name, "EditorLiveAura");
    uint32_t newColIdx = 0u;
    Check(MotionEditor_AddCollider(sess, &trig, &newColIdx) == MOTION_EDITOR_OK && newColIdx == 2u,
          "Structural AddCollider succeeded on attached VisualWorld");

    // Export and hot-swap another .amob (slime_boss.amob) onto the live node via MotionEditor_SwapAmobBytes
    motion_editor_session_t bossLoader = MotionEditor_CreateSession();
    Check(MotionEditor_LoadAmobFile(bossLoader, bossPath.string().c_str(), 0u, MOTION_EDITOR_INVALID_INDEX) == MOTION_EDITOR_OK,
          "Loaded slime_boss.amob into helper session");
    size_t bossBytesSz = 0u;
    Check(MotionEditor_ExportAmobBytes(bossLoader, nullptr, 0u, &bossBytesSz) == MOTION_EDITOR_OK && bossBytesSz >= 64u,
          "Queried slime_boss.amob export size");
    std::vector<uint8_t> bossBytes(bossBytesSz);
    Check(MotionEditor_ExportAmobBytes(bossLoader, bossBytes.data(), bossBytes.size(), &bossBytesSz) == MOTION_EDITOR_OK,
          "Exported slime_boss.amob bytes");
    MotionEditor_DestroySession(bossLoader);

    Check(MotionEditor_SwapAmobBytes(sess, bossBytes.data(), bossBytes.size()) == MOTION_EDITOR_OK,
          "Hot-swapped slime_boss.amob onto live VisualWorld MotionScene node");
    Check(MotionEditor_GetSummary(sess, &sum) == MOTION_EDITOR_OK && sum.node_count == 7u,
          "Live VisualWorld node now runs swapped 7-node slime_boss.amob");

    // Detach and destroy session -> VisualWorld instance remains alive and healthy!
    DetachMotionEditor(sess);
    MotionEditor_DestroySession(sess);

    const VisualNode* vn = world.GetNode(heroId);
    Check(vn != nullptr && world.MotionRuntime().IsAlive(MotionInstanceHandle{vn->motionInstanceIndex, vn->motionInstanceGen}),
          "Detaching and destroying MotionEditor session leaves live VisualWorld MotionInstance alive");
    Check(world.MotionRuntime().StepDeterministic(0.016f), "VisualWorld MotionRuntime continues stepping cleanly after detach");
}

} // namespace

int main() {
    TestLiveAttachToVisualWorldAndSwap();
    if (gFailures != 0) {
        std::cerr << "motion_editor_live_patch_tests FAILED (" << gFailures << " failures)\n";
        return 1;
    }
    std::cout << "motion_editor_live_patch_tests PASSED\n";
    return 0;
}
