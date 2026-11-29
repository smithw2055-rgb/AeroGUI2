#if defined(_CPPRTTI) || defined(__GXX_RTTI)
#error "m6_game_integration_tests.cpp MUST compile with RTTI disabled (/GR- / -fno-rtti)"
#endif

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "aero/bridge/UiDataBus.hpp"
#include "aero/c_api.h"
#include "aero/drawing/Geometry.hpp"
#include "aero/render/SoftwareRenderDevice.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/runtime/AeroExecutionDomains.hpp"
#include "aero/visual/IView.hpp"
#include "aero/visual/VisualAnimationEngine.hpp"
#include "aero/visual/VisualInputRouter.hpp"
#include "aero/visual/VisualTree.hpp"

#if defined(AERO_HAS_GAMEPACK_BRIDGE)
#include "aero/bridge/GamePackBridge.hpp"
#include "realscript/AbiGovernance.h"
#include "realscript/game/GameProductization.h"
#include "realscript/game/GameScripting.h"
#include "realscript/game/GameplayScripting.h"
#endif

#if defined(AERO_HAS_REALSCRIPT_MODHOST)
#include "aero/bridge/GamePackModHost.hpp"
#endif

namespace {

#define M6_CHECK(cond)                                                                             \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "[M6_FAIL] " << __FILE__ << ":" << __LINE__ << " (" << #cond << ")\n";    \
            return false;                                                                          \
        }                                                                                          \
    } while (false)

bool TestVisualInputRouterAndMultiTouch() {
    aero::VisualWorld w;
    const auto root = w.CreateNode(aero::VisualKind::Box);
    const auto bgContainer = w.CreateNode(aero::VisualKind::Box);
    const auto btn = w.CreateNode(aero::VisualKind::Box);
    const auto hitNoBg = w.CreateNode(aero::VisualKind::Box);
    const auto textBox = w.CreateNode(aero::VisualKind::Box);

    w.SetRoot(root);
    w.SetSize(root, 800.0f, 600.0f);
    w.SetLayoutMode(root, aero::LayoutMode::Canvas, 0.0f, 0.0f, 0, 0);
    w.SetInteractiveFlags(root, true, false, false);

    w.AddChild(root, bgContainer);
    w.SetCanvasOffsets(bgContainer, 0.0f, 0.0f, 0.0f, 0.0f);
    w.SetSize(bgContainer, 800.0f, 600.0f);
    w.SetLayoutMode(bgContainer, aero::LayoutMode::Canvas, 0.0f, 0.0f, 0, 0);
    w.SetInteractiveFlags(bgContainer, true, false, false);

    w.AddChild(bgContainer, btn);
    w.SetCanvasOffsets(btn, 40.0f, 40.0f, 0.0f, 0.0f);
    w.SetSize(btn, 120.0f, 48.0f);
    w.SetBoxStyle(btn, 0xFF2563EBu, 0u, 0, 0, 0, 0, 0, 0, 0, 0);
    w.SetInteractiveFlags(btn, true, true, true);
    w.SetCursor(btn, aero::CursorKind::Hand);

    // Preserve microkernel_tests.cpp behavior: bgRgba == 0 with isHitTestVisible == true MUST hit!
    w.AddChild(root, hitNoBg);
    w.SetCanvasOffsets(hitNoBg, 220.0f, 40.0f, 0.0f, 0.0f);
    w.SetSize(hitNoBg, 80.0f, 48.0f);
    w.SetInteractiveFlags(hitNoBg, true, true, true);

    w.AddChild(root, textBox);
    w.SetCanvasOffsets(textBox, 350.0f, 40.0f, 0.0f, 0.0f);
    w.SetSize(textBox, 160.0f, 40.0f);
    w.SetInteractiveFlags(textBox, true, true, true);
    w.SetCursor(textBox, aero::CursorKind::IBeam);
    w.SetTextInputNode(textBox, true);

    w.UpdateLayout(800.0f, 600.0f);

    aero::VisualInputRouter router(&w);

    // 1. Transparent empty space pass-through
    const auto miss = router.DispatchPointerDown(aero::Point{10.0f, 500.0f}, aero::PointerButton::Left);
    M6_CHECK(!miss.consumed);
    M6_CHECK(miss.cursor == aero::CursorKind::Arrow);
    M6_CHECK(!router.WantsMouseCapture());

    // 2. Hit button -> consumed == true, Hand cursor, WantsMouseCapture == true
    const auto hitBtn = router.DispatchPointerMove(aero::Point{80.0f, 60.0f});
    M6_CHECK(hitBtn.consumed);
    M6_CHECK(hitBtn.cursor == aero::CursorKind::Hand);
    M6_CHECK(router.WantsMouseCapture());

    // 3. bgRgba == 0 hit-test node preserved
    const auto hitZeroBg = router.DispatchPointerDown(aero::Point{250.0f, 60.0f}, aero::PointerButton::Left);
    M6_CHECK(hitZeroBg.consumed);
    M6_CHECK(router.FocusedNode() == hitNoBg);

    // 4. Text input focus intercepts WASD even without scriptDispatcher_
    M6_CHECK(!router.HasTextInputFocus());
    const auto clickTb = router.DispatchPointerDown(aero::Point{400.0f, 60.0f}, aero::PointerButton::Left);
    M6_CHECK(clickTb.consumed && clickTb.cursor == aero::CursorKind::IBeam);
    M6_CHECK(router.HasTextInputFocus());
    router.SyncImeCaretRect(aero::Rect{350.0f, 40.0f, 2.0f, 16.0f}, true);
    M6_CHECK(router.HasTextInputFocus());
    M6_CHECK(router.DispatchKey(aero::KeyCode::W, true).consumed);
    M6_CHECK(router.DispatchKey(aero::KeyCode::A, true).consumed);
    M6_CHECK(router.DispatchKey(aero::KeyCode::S, true).consumed);
    M6_CHECK(router.DispatchKey(aero::KeyCode::D, true).consumed);
    (void)router.DispatchPointerUp(aero::Point{400.0f, 60.0f}, aero::PointerButton::Left);
    (void)router.DispatchPointerMove(aero::Point{10.0f, 500.0f});

    // Moving focus from TextBox to a non-text button MUST clear imeActive_ and HasTextInputFocus()
    M6_CHECK(router.SetFocus(btn));
    M6_CHECK(!router.HasTextInputFocus());
    M6_CHECK(!router.DispatchKey(aero::KeyCode::W, true).consumed);
    // Re-activating IME and clearing focus to invalid node also clears HasTextInputFocus()
    M6_CHECK(router.SetFocus(textBox));
    router.SyncImeCaretRect(aero::Rect{350.0f, 40.0f, 2.0f, 16.0f}, true);
    M6_CHECK(router.HasTextInputFocus());
    M6_CHECK(router.SetFocus(aero::VisualNodeId{}));
    M6_CHECK(!router.HasTextInputFocus());

    // 5. Multi-touch 10-finger isolation + 11th overflow graceful rejection
    aero::VisualWorld touchW;
    const auto tRoot = touchW.CreateNode(aero::VisualKind::Box);
    touchW.SetRoot(tRoot);
    touchW.SetSize(tRoot, 1000.0f, 200.0f);
    touchW.SetLayoutMode(tRoot, aero::LayoutMode::Canvas, 0.0f, 0.0f, 0, 0);
    touchW.SetInteractiveFlags(tRoot, true, false, false);
    std::array<aero::VisualNodeId, 10> pads{};
    for (std::size_t i = 0u; i < 10u; ++i) {
        pads[i] = touchW.CreateNode(aero::VisualKind::Box);
        touchW.AddChild(tRoot, pads[i]);
        touchW.SetCanvasOffsets(pads[i], static_cast<float>(i) * 90.0f, 20.0f, 0.0f, 0.0f);
        touchW.SetSize(pads[i], 80.0f, 80.0f);
        touchW.SetInteractiveFlags(pads[i], true, true, true);
    }
    touchW.UpdateLayout(1000.0f, 200.0f);

    aero::VisualInputRouter touchRouter(&touchW);
    for (std::uint32_t pid = 1u; pid <= 10u; ++pid) {
        const float px = static_cast<float>(pid - 1u) * 90.0f + 40.0f;
        const auto downRes = touchRouter.DispatchPointerDown(
            aero::Point{px, 50.0f}, aero::PointerButton::Left, aero::KeyMod_None, pid);
        M6_CHECK(downRes.consumed);
        touchRouter.SetPointerCaptureFor(pid, pads[pid - 1u]);
    }
    for (std::uint32_t pid = 1u; pid <= 10u; ++pid) {
        M6_CHECK(touchRouter.CapturedNode(pid) == pads[pid - 1u]);
        M6_CHECK(touchRouter.HoveredNode(pid) == pads[pid - 1u]);
    }
    // 11th overflow pointer rejected cleanly without corrupting slots 1..10
    const auto overflowRes = touchRouter.DispatchPointerDown(
        aero::Point{40.0f, 50.0f}, aero::PointerButton::Left, aero::KeyMod_None, 99u);
    M6_CHECK(!overflowRes.consumed);
    for (std::uint32_t pid = 1u; pid <= 10u; ++pid) {
        M6_CHECK(touchRouter.CapturedNode(pid) == pads[pid - 1u]);
    }
    // Releasing finger 3 leaves other fingers intact and frees a slot
    const auto up3 = touchRouter.DispatchPointerUp(
        aero::Point{220.0f, 50.0f}, aero::PointerButton::Left, aero::KeyMod_None, 3u);
    M6_CHECK(up3.consumed);
    M6_CHECK(!touchRouter.CapturedNode(3u).IsValid());
    M6_CHECK(touchRouter.CapturedNode(1u) == pads[0]);
    M6_CHECK(touchRouter.CapturedNode(10u) == pads[9]);

    const auto reused = touchRouter.DispatchPointerDown(
        aero::Point{220.0f, 50.0f}, aero::PointerButton::Left, aero::KeyMod_None, 99u);
    M6_CHECK(reused.consumed);

    // 6. >10 consecutive missed touch pointerIds without PointerUp must NOT exhaust the 10-slot table
    aero::VisualInputRouter missRouter(&touchW);
    for (std::uint32_t pid = 500u; pid < 516u; ++pid) {
        const auto missTouch = missRouter.DispatchPointerDown(
            aero::Point{950.0f, 180.0f}, aero::PointerButton::Left, aero::KeyMod_None, pid);
        M6_CHECK(!missTouch.consumed);
    }
    const auto validAfterMisses = missRouter.DispatchPointerDown(
        aero::Point{40.0f, 50.0f}, aero::PointerButton::Left, aero::KeyMod_None, 999u);
    M6_CHECK(validAfterMisses.consumed);
    return true;
}

bool TestGamepadXYFocusAndScroll() {
    aero::VisualWorld w;
    const auto root = w.CreateNode(aero::VisualKind::Box);
    const auto btnA = w.CreateNode(aero::VisualKind::Box);
    const auto btnB = w.CreateNode(aero::VisualKind::Box);
    const auto btnC = w.CreateNode(aero::VisualKind::Box);
    const auto scrollVp = w.CreateNode(aero::VisualKind::Box);
    const auto scrollContent = w.CreateNode(aero::VisualKind::Box);

    w.SetRoot(root);
    w.SetSize(root, 640.0f, 480.0f);
    w.SetLayoutMode(root, aero::LayoutMode::Canvas, 0.0f, 0.0f, 0, 0);
    w.SetInteractiveFlags(root, true, false, false);

    w.AddChild(root, btnA);
    w.SetCanvasOffsets(btnA, 40.0f, 40.0f, 0.0f, 0.0f);
    w.SetSize(btnA, 100.0f, 40.0f);
    w.SetInteractiveFlags(btnA, true, true, true);

    w.AddChild(root, btnB);
    w.SetCanvasOffsets(btnB, 220.0f, 40.0f, 0.0f, 0.0f);
    w.SetSize(btnB, 100.0f, 40.0f);
    w.SetInteractiveFlags(btnB, true, true, true);

    w.AddChild(root, btnC);
    w.SetCanvasOffsets(btnC, 40.0f, 140.0f, 0.0f, 0.0f);
    w.SetSize(btnC, 100.0f, 40.0f);
    w.SetInteractiveFlags(btnC, true, true, true);

    // Explicit XYFocus override: A -> Down jumps to B instead of spatially-below C!
    w.SetXYFocusTarget(btnA, aero::FocusDirection::Down, btnB);

    w.AddChild(root, scrollVp);
    w.SetCanvasOffsets(scrollVp, 40.0f, 220.0f, 0.0f, 0.0f);
    w.SetSize(scrollVp, 300.0f, 120.0f);
    w.SetLayoutMode(scrollVp, aero::LayoutMode::ScrollViewport, 0.0f, 0.0f, 1, 0);
    w.SetClipToBounds(scrollVp, true);
    w.AddChild(scrollVp, scrollContent);
    w.SetSize(scrollContent, 280.0f, 480.0f);

    w.UpdateLayout(640.0f, 480.0f);

    aero::VisualInputRouter router(&w);
    M6_CHECK(router.SetFocus(btnA));
    M6_CHECK(router.DispatchGamepadButton(aero::GamepadButton::DPadDown, true).consumed);
    M6_CHECK(router.FocusedNode() == btnB);

    // Spatial fallback: B -> Left returns to A, A -> Right goes to B
    M6_CHECK(router.DispatchGamepadButton(aero::GamepadButton::DPadLeft, true).consumed);
    M6_CHECK(router.FocusedNode() == btnA);

    // Left stick navigation (+Y is Up, -Y is Down, +X is Right)
    M6_CHECK(router.DispatchGamepadAxes(0.9f, 0.0f, 0.0f, 0.0f, 0.016f).consumed);
    M6_CHECK(router.FocusedNode() == btnB);

    // Right stick smooth scrolling on ScrollViewport (-rightY scrolls down)
    const float yBefore = w.GetNode(scrollVp)->layout.scrollOffsetY;
    M6_CHECK(router.DispatchGamepadAxes(0.0f, 0.0f, 0.0f, -0.8f, 0.1f).consumed);
    const float yAfter = w.GetNode(scrollVp)->layout.scrollOffsetY;
    M6_CHECK(yAfter > yBefore);
    return true;
}

bool TestIViewWorldRayUv() {
    auto sw = std::make_shared<aero::SoftwareRenderDevice>();
    aero::ViewConfig cfg{};
    cfg.device = sw;
    cfg.viewportWidth = 400u;
    cfg.viewportHeight = 200u;
    auto view = aero::CreateView(cfg);
    M6_CHECK(view != nullptr);

    aero::VisualWorld& w = view->World();
    const auto root = w.CreateNode(aero::VisualKind::Box);
    const auto btn = w.CreateNode(aero::VisualKind::Box);
    w.SetRoot(root);
    w.SetSize(root, 400.0f, 200.0f);
    w.SetLayoutMode(root, aero::LayoutMode::Canvas, 0.0f, 0.0f, 0, 0);
    w.SetInteractiveFlags(root, true, false, false);

    w.AddChild(root, btn);
    w.SetCanvasOffsets(btn, 150.0f, 75.0f, 0.0f, 0.0f);
    w.SetSize(btn, 100.0f, 50.0f);
    w.SetBoxStyle(btn, 0xFF3B82F6u, 0u, 0, 0, 0, 0, 0, 0, 0, 0);
    w.SetInteractiveFlags(btn, true, true, true);
    w.SetCursor(btn, aero::CursorKind::Hand);

    int downHits = 0;
    int upHits = 0;
    view->InputRouter().SetScriptEventDispatcher(
        [&](aero::VisualNodeId nid, aero::VisualCallbackFlags flag, const aero::NativeInputEvent&) -> bool {
            if (nid == btn && flag == aero::VisualCallback_PointerDown) { ++downHits; return true; }
            if (nid == btn && flag == aero::VisualCallback_PointerUp) { ++upHits; return true; }
            return false;
        });

    view->Update(0.016);

    // Out-of-range and NaN UVs rejected cleanly
    M6_CHECK(!view->InjectWorldRayUv(-0.01f, 0.5f).consumed);
    M6_CHECK(!view->InjectWorldRayUv(1.01f, 0.5f).consumed);
    M6_CHECK(!view->InjectWorldRayUv(std::numeric_limits<float>::quiet_NaN(), 0.5f).consumed);
    M6_CHECK(!view->InjectWorldRayUv(0.05f, 0.05f).consumed); // transparent miss

    // Center UV (0.5, 0.5) hits btn at (200, 100)
    const auto down = view->InjectWorldRayUv(0.5f, 0.5f, aero::PointerButton::Left, true);
    M6_CHECK(down.consumed && down.cursor == aero::CursorKind::Hand);
    const auto up = view->InjectWorldRayUv(0.5f, 0.5f, aero::PointerButton::Left, false);
    M6_CHECK(up.consumed);
    M6_CHECK(downHits == 1 && upHits == 1);

    // OOB release must clear rayButtonStates_ mask and dispatch PointerUp so subsequent press works
    const auto p1Down1 = view->InjectWorldRayUv(0.5f, 0.5f, aero::PointerButton::Left, true, 0u, 1u, true);
    M6_CHECK(p1Down1.consumed);
    M6_CHECK(downHits == 2);
    const auto p1OobUp = view->InjectWorldRayUv(1.5f, 0.5f, aero::PointerButton::Left, false, 0u, 1u, true);
    M6_CHECK(!p1OobUp.consumed);
    M6_CHECK(upHits == 2);
    const auto p1Down2 = view->InjectWorldRayUv(0.5f, 0.5f, aero::PointerButton::Left, true, 0u, 1u, false);
    M6_CHECK(p1Down2.consumed);
    M6_CHECK(downHits == 3);
    const auto p1NanUp = view->InjectWorldRayUv(
        std::numeric_limits<float>::quiet_NaN(), 0.5f, aero::PointerButton::Left, false, 0u, 1u, false);
    M6_CHECK(!p1NanUp.consumed);
    M6_CHECK(upHits == 3);

    // >10 sequential ray pointer IDs recycle slots without evicting active slots
    for (std::uint32_t pid = 10u; pid < 25u; ++pid) {
        M6_CHECK(view->InjectWorldRayUv(0.5f, 0.5f, aero::PointerButton::Left, true, 0u, pid, false).consumed);
        M6_CHECK(view->InjectWorldRayUv(0.5f, 0.5f, aero::PointerButton::Left, false, 0u, pid, false).consumed);
    }
    M6_CHECK(downHits == 18 && upHits == 18);

    // Clear pointerId=0 hover slot before testing 10 simultaneous non-zero ray pointer IDs
    (void)view->InjectWorldRayUv(0.05f, 0.05f);

    // >10 simultaneous held ray pointers: 11th is rejected cleanly without evicting slot 0 (pid=100)
    for (std::uint32_t pid = 100u; pid < 110u; ++pid) {
        M6_CHECK(view->InjectWorldRayUv(0.5f, 0.5f, aero::PointerButton::Left, true, 0u, pid, false).consumed);
    }
    M6_CHECK(downHits == 28);
    M6_CHECK(!view->InjectWorldRayUv(0.5f, 0.5f, aero::PointerButton::Left, true, 0u, 110u, false).consumed);
    M6_CHECK(downHits == 28);
    // Slot 0 (pid=100) was NOT evicted and still releases properly
    M6_CHECK(view->InjectWorldRayUv(0.5f, 0.5f, aero::PointerButton::Left, false, 0u, 100u, false).consumed);
    M6_CHECK(upHits == 19);
    for (std::uint32_t pid = 101u; pid < 110u; ++pid) {
        M6_CHECK(view->InjectWorldRayUv(0.5f, 0.5f, aero::PointerButton::Left, false, 0u, pid, false).consumed);
    }
    M6_CHECK(upHits == 28);
    return true;
}

bool TestUiDataBus() {
    aero::UiDataBus bus;
    M6_CHECK(bus.DefineSlot(1u, "b", aero::UiDataSlotKind::Bool) == aero::UiBusResult::Ok);
    M6_CHECK(bus.DefineSlot(2u, "v3", aero::UiDataSlotKind::Vec3) == aero::UiBusResult::Ok);
    M6_CHECK(bus.DefineSlot(3u, "s", aero::UiDataSlotKind::Utf8String, 64u) == aero::UiBusResult::Ok);

    struct PodState {
        std::int32_t score;
        float speed;
    };
    M6_CHECK(bus.DefineSlot(4u, "pod", aero::UiDataSlotKind::StructBytes, sizeof(PodState), 0xABCu) == aero::UiBusResult::Ok);

    M6_CHECK(bus.PushBool(1u, true) == aero::UiBusResult::Ok);
    M6_CHECK(bus.PushVec3(2u, 1.0f, 2.0f, 3.0f) == aero::UiBusResult::Ok);
    M6_CHECK(bus.PushString(3u, "\xFF\xFE") == aero::UiBusResult::InvalidUtf8);
    M6_CHECK(bus.PushString(3u, "AeroUnit") == aero::UiBusResult::Ok);
    M6_CHECK(bus.Push(4u, PodState{500, 12.5f}, 0xABCu) == aero::UiBusResult::Ok);

    bool bOut = false;
    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    std::string sOut;
    PodState pOut{};
    std::uint64_t rev = 0u;
    M6_CHECK(bus.ReadBool(1u, bOut) == aero::UiBusResult::Ok && bOut);
    M6_CHECK(bus.ReadVec3(2u, vx, vy, vz) == aero::UiBusResult::Ok && vx == 1.0f && vy == 2.0f && vz == 3.0f);
    M6_CHECK(bus.ReadString(3u, sOut) == aero::UiBusResult::Ok && sOut == "AeroUnit");
    M6_CHECK(bus.Read(4u, pOut, &rev, 0xABCu) == aero::UiBusResult::Ok && pOut.score == 500 && rev == 1u);
    return true;
}

#if defined(AERO_HAS_GAMEPACK_BRIDGE)
std::shared_ptr<const realscript::runtime::ProgramImage> BuildBridgeTestProgram(std::int64_t initialHp) {
    using namespace realscript;
    bytecode::Module mod;
    mod.name = "GameM6";
    mod.version = bytecode::Version{};

    {
        bytecode::Function fn;
        fn.symbolId = semantic::stableTypeId("GameM6::HeroStats.Compute");
        fn.accessibility = semantic::Accessibility::Public;
        fn.name = "HeroStats.Compute";
        fn.returnType = semantic::PrimitiveType::Int;
        fn.registerTypes = {semantic::PrimitiveType::Int};
        fn.registerTypeIds = {0u};

        bytecode::BasicBlock bb;
        bb.id = 0;
        bytecode::Instruction c0;
        c0.opcode = bytecode::Opcode::ConstantInt;
        c0.result = 0;
        c0.integerImmediate = initialHp;
        bb.instructions = {c0};
        bb.terminator.kind = bytecode::TerminatorKind::ReturnValue;
        bb.terminator.value = 0;
        fn.blocks.push_back(std::move(bb));
        mod.functions.push_back(std::move(fn));
    }

    {
        semantic::TypeSymbol comp;
        comp.id = semantic::stableTypeId("GameM6::HeroStats");
        comp.kind = semantic::TypeKind::Class;
        comp.accessibility = semantic::Accessibility::Public;
        comp.moduleName = "GameM6";
        comp.name = "HeroStats";

        semantic::FieldSymbol hpField;
        hpField.name = "hp";
        hpField.accessibility = semantic::Accessibility::Public;
        hpField.declaringTypeId = comp.id;
        hpField.declaringTypeName = "GameM6::HeroStats";
        hpField.type = semantic::PrimitiveType::Int;
        hpField.index = 0;
        comp.fields.push_back(hpField);

        semantic::FunctionSymbol computeSym;
        computeSym.id = semantic::stableTypeId("GameM6::HeroStats.Compute");
        computeSym.name = "Compute";
        computeSym.moduleName = "GameM6";
        computeSym.ownerTypeId = comp.id;
        computeSym.ownerTypeName = "HeroStats";
        computeSym.accessibility = semantic::Accessibility::Public;
        computeSym.returnType = semantic::PrimitiveType::Int;
        computeSym.returnTypeName = "int";
        computeSym.method = true;
        computeSym.staticMethod = true;
        comp.methods.push_back(computeSym);

        semantic::FunctionSymbol ctorSym;
        ctorSym.id = semantic::stableTypeId("GameM6::HeroStats..ctor");
        ctorSym.name = ".ctor";
        ctorSym.moduleName = "GameM6";
        ctorSym.ownerTypeId = comp.id;
        ctorSym.ownerTypeName = "HeroStats";
        ctorSym.accessibility = semantic::Accessibility::Public;
        ctorSym.returnType = semantic::PrimitiveType::Void;
        ctorSym.constructor = true;
        ctorSym.method = true;
        semantic::VariableSymbol selfParam;
        selfParam.name = "this";
        selfParam.type = semantic::PrimitiveType::Object;
        selfParam.typeName = "GameM6::HeroStats";
        selfParam.parameter = true;
        ctorSym.parameters.push_back(selfParam);
        comp.constructors.push_back(ctorSym);

        bytecode::Function ctorFn;
        ctorFn.symbolId = ctorSym.id;
        ctorFn.accessibility = semantic::Accessibility::Public;
        ctorFn.name = "HeroStats..ctor";
        ctorFn.returnType = semantic::PrimitiveType::Void;
        ctorFn.parameterTypes = {semantic::PrimitiveType::Object};
        ctorFn.parameterTypeIds = {comp.id};
        ctorFn.registerTypes = {semantic::PrimitiveType::Object};
        ctorFn.registerTypeIds = {comp.id};
        bytecode::BasicBlock bb;
        bb.id = 0;
        bytecode::Instruction p0;
        p0.opcode = bytecode::Opcode::LoadParameter;
        p0.result = 0;
        p0.index = 0;
        bb.instructions = {p0};
        bb.terminator.kind = bytecode::TerminatorKind::ReturnVoid;
        ctorFn.blocks.push_back(std::move(bb));
        mod.functions.push_back(std::move(ctorFn));

        mod.types.push_back(std::move(comp));
    }

    runtime::RuntimeError linkErr;
    auto linked = runtime::ProgramImage::link({std::move(mod)}, linkErr);
    if (!linked.has_value() || linkErr.code != runtime::ErrorCode::None) {
        std::cerr << "BuildBridgeTestProgram failed: " << linkErr.message << "\n";
        return nullptr;
    }
    return std::make_shared<const runtime::ProgramImage>(std::move(*linked));
}

bool TestGamePackBridgeAndRollbackInvariance() {
    using namespace realscript;
    auto img1 = BuildBridgeTestProgram(100);
    M6_CHECK(img1 != nullptr);
    auto prog1 = game::GameProgram::fromProgramImage(img1);
    game::ScriptRuntime srt(prog1);
    game::SceneScriptRuntime scene(srt);

    const auto ent = scene.spawnGenerationalEntity("Hero");
    M6_CHECK(scene.attachComponent(ent, "GameM6::HeroStats"));
    auto* comp = scene.getComponent(ent, "GameM6::HeroStats");
    M6_CHECK(comp != nullptr);
    runtime::RuntimeError err;
    M6_CHECK(scene.runtime().setMember(*comp, "hp", runtime::Value{std::int64_t{250}}, err));

    auto host = std::make_shared<game::GameplayHost>(60u);
    game::SceneGameplayDriver driver(scene, host);

    auto sw = std::make_shared<aero::SoftwareRenderDevice>();
    aero::ViewConfig vcfg{};
    vcfg.device = sw;
    vcfg.viewportWidth = 320u;
    vcfg.viewportHeight = 200u;
    auto view = aero::CreateView(vcfg);
    M6_CHECK(view != nullptr);

    aero::VisualWorld& w = view->World();
    const auto root = w.CreateNode(aero::VisualKind::Box);
    w.SetRoot(root);
    w.SetSize(root, 320.0f, 200.0f);
    w.SetLayoutMode(root, aero::LayoutMode::Canvas, 0.0f, 0.0f, 0, 0);

    // 100 Track-B markers
    constexpr std::size_t kCount = 100u;
    std::array<float, kCount> xs{};
    std::array<aero::VisualNodeId, kCount> markers{};
    for (std::size_t i = 0u; i < kCount; ++i) {
        markers[i] = w.CreateNode(aero::VisualKind::Box);
        w.AddChild(root, markers[i]);
        w.SetSize(markers[i], 16.0f, 4.0f);
        w.SetInteractiveFlags(markers[i], true, true, true);
        xs[i] = static_cast<float>(i) * 2.5f;
    }

    aero::UiDataBus bus;
    aero::GamePackBridge bridge;
    bridge.AttachUiDataBus(&bus);
    M6_CHECK(bridge.Bind(*view, scene, host));
    M6_CHECK(bridge.IsBound());

    // 1. Zero-copy cross-heap [SimState] read + UI->Sim write rejection
    const auto hpVal = bridge.ReadSimStateField(comp->reference(), 0u, &err);
    M6_CHECK(hpVal.has_value() && std::get<std::int64_t>(*hpVal) == 250);
    M6_CHECK(!view->Domains().writeObjectField(
        aero::DomainKind::UiPresentation, comp->reference(), 0u, runtime::Value{std::int64_t{999}}, &err));
    M6_CHECK(err.code == runtime::ErrorCode::CapabilityDenied);

    // 2. Track-B zero-allocation 100-entity sync
    for (std::size_t i = 0u; i < kCount; ++i) {
        M6_CHECK(bridge.BindVisualTrackB(markers[i], aero::VisualAnimProp::TranslateX, xs.data(), i, kCount));
    }
    const std::size_t simObjsBefore = scene.runtime().heap()->liveObjects();
    const std::size_t uiObjsBefore = view->Domains().uiHeap().liveObjects();
    M6_CHECK(bridge.FlushTrackB() == kCount);
    M6_CHECK(scene.runtime().heap()->liveObjects() == simObjsBefore);
    M6_CHECK(view->Domains().uiHeap().liveObjects() == uiObjsBefore);

    // 3. Rollback invariance across 300 frames of UI animation, hover, focus, & Track-B updates
    const auto snap0 = game::captureRollbackFrame(scene, *host, err);
    M6_CHECK(snap0.has_value());

    (void)view->AnimationEngine().StartFloat(
        markers[0], aero::VisualAnimProp::Opacity, 0.2f, 1.0f, 1.0f);
    for (int f = 0; f < 300; ++f) {
        xs[f % kCount] += 0.25f;
        (void)view->InjectPointerMove(static_cast<float>(f % 200), 10.0f);
        if (f % 30 == 0) {
            (void)view->InjectGamepadButton(aero::GamepadButton::DPadRight, true);
        }
        view->Update(1.0 / 60.0);
    }

    const auto snap1 = game::captureRollbackFrame(scene, *host, err);
    M6_CHECK(snap1.has_value());
    M6_CHECK(snap0->frameHash == snap1->frameHash);

    // 4. Deterministic [SimCommand] -> GameplayHost::publish on GameTick
    int uiCmdHits = 0;
    const auto subId = host->subscribe("ui.fire", ent, "OnFire", 0);
    M6_CHECK(subId != 0u);
    (void)uiCmdHits;
    aero::SimCommandEnvelope cmd{};
    cmd.commandTypeId = 777u;
    cmd.targetObject = comp->reference();
    cmd.payload.push_back(runtime::Value{std::int64_t{42}});
    M6_CHECK(bridge.RegisterSimCommandTopic(777u, "ui.fire"));
    view->Domains().enqueueSimCommand(std::move(cmd));
    M6_CHECK(bridge.CommandStats().forwardedCount == 1u);

    // Before GameTick, pending event is in GameplayHost (not executed yet)
    const auto stepRes = driver.step();
    M6_CHECK(stepRes.eventsConsumed >= 1u);

    // 5. AssetGuidRegistry & ABI preflight + hotReload
    const auto g = bridge.GuidRegistry().registerAssetPath("ui/hud.arbc");
    const auto resolved = bridge.ResolveResourceUri("guid://" + g.toString());
    M6_CHECK(resolved.has_value() && *resolved == "ui/hud.arbc");

    const std::vector<std::vector<std::uint8_t>> badModules{{0x00u, 0x01u, 0x02u, 0x03u}};
    const auto abiRep = bridge.PreflightBytecode(badModules);
    M6_CHECK(!abiRep.canLoad());

    auto img2 = BuildBridgeTestProgram(500);
    auto prog2 = game::GameProgram::fromProgramImage(img2);
    const auto reloadRep = bridge.HotReloadScene(prog2);
    M6_CHECK(reloadRep.succeeded);

#if defined(AERO_HAS_REALSCRIPT_MODHOST)
    const auto snapPreMod = game::captureRollbackFrame(scene, *host, err);
    M6_CHECK(snapPreMod.has_value());
    realscript::plugin::ModHost modHost;
    aero::ConfigureUiModSandbox(modHost, &bridge);

    // Forbidden import check
    realscript::plugin::ModPackage badPkg{};
    badPkg.manifest.id = "bad.sim.mod";
    badPkg.manifest.entryModule = "BadSimMod";
    badPkg.sources.push_back(realscript::compiler::SourceFile{
        "BadSimMod.rs",
        "module BadSimMod;\nimport RealScript.Game;\npublic int Ping() { return 1; }\n"});
    const auto badLoad = modHost.loadMods({badPkg});
    M6_CHECK(!badLoad.succeeded);

    // Valid UI mod calling UiMod_Log (void return -> std::nullopt, emits UiDataBus event 1001)
    realscript::plugin::ModPackage goodPkg{};
    goodPkg.manifest.id = "ui.hud.log_mod";
    goodPkg.manifest.entryModule = "UiHudLogMod";
    goodPkg.sources.push_back(realscript::compiler::SourceFile{
        "UiHudLogMod.rs",
        "module UiHudLogMod;\n"
        "import Aero.UiModAmbient;\n"
        "public int RunLog() {\n"
        "    UiMod_Log(\"hello mod\");\n"
        "    return 42;\n"
        "}\n"});
    const auto goodLoad = modHost.loadMods({goodPkg});
    if (!goodLoad.succeeded) {
        for (const auto& kv : goodLoad.compileDiagnostics) {
            for (const auto& d : kv.second.items()) {
                std::cerr << "[M6_DIAG] compile " << kv.first << ": " << d.message << "\n";
            }
        }
        for (const auto& kv : goodLoad.linkErrors) {
            std::cerr << "[M6_DIAG] link " << kv.first << ": " << kv.second << "\n";
        }
    }
    M6_CHECK(goodLoad.succeeded);
    const auto modRes = modHost.invokeModEndpoint("ui.hud.log_mod", "RunLog");
    if (!modRes.succeeded) {
        std::cerr << "[M6_DIAG] invokeModEndpoint failed status=" << static_cast<int>(modRes.status)
                  << " msg=" << modRes.message << " rtErr=" << modRes.runtimeError.message << "\n";
    }
    M6_CHECK(modRes.succeeded);
    M6_CHECK(std::holds_alternative<std::int64_t>(modRes.value) && std::get<std::int64_t>(modRes.value) == 42);
    aero::UiBusEvent modEv{};
    bool sawModEvent = false;
    while (bus.PollEvent(modEv)) {
        if (modEv.eventId == 1001u && std::string_view(modEv.name.data()) == "ui.mod.log") {
            sawModEvent = true;
        }
    }
    M6_CHECK(sawModEvent);

    // Null bus guard: UiMod_Log succeeds without crashing when bridge/bus is nullptr
    realscript::plugin::ModHost modHostNoBus;
    aero::ConfigureUiModSandbox(modHostNoBus, nullptr);
    const auto noBusLoad = modHostNoBus.loadMods({goodPkg});
    M6_CHECK(noBusLoad.succeeded);
    const auto noBusRes = modHostNoBus.invokeModEndpoint("ui.hud.log_mod", "RunLog");
    M6_CHECK(noBusRes.succeeded);

    const auto snapPostMod = game::captureRollbackFrame(scene, *host, err);
    M6_CHECK(snapPostMod.has_value() && snapPostMod->frameHash == snapPreMod->frameHash);
#endif

    bridge.Unbind();

    // Lifecycle safety: IView destroyed before GamePackBridge without explicit Unbind()
    {
        aero::GamePackBridge outlivedBridge;
        {
            auto tempView = aero::CreateView(vcfg);
            M6_CHECK(tempView != nullptr);
            M6_CHECK(outlivedBridge.Bind(*tempView, scene, host));
            M6_CHECK(outlivedBridge.IsBound());
        }
        M6_CHECK(!outlivedBridge.IsBound());
        M6_CHECK(outlivedBridge.BoundView() == nullptr);
    }
    return true;
}
#endif

} // namespace

int main() {
    if (!TestVisualInputRouterAndMultiTouch()) return 1;
    if (!TestGamepadXYFocusAndScroll()) return 1;
    if (!TestIViewWorldRayUv()) return 1;
    if (!TestUiDataBus()) return 1;
#if defined(AERO_HAS_GAMEPACK_BRIDGE)
    if (!TestGamePackBridgeAndRollbackInvariance()) return 1;
#endif
    std::cout << "[PASS] m6_game_integration_tests\n";
    return 0;
}
