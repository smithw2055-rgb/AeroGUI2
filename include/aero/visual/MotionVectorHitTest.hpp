#pragma once

#include "aero/visual/UnifiedMotionRuntime.hpp"
#include <array>

namespace aero {
class FontAtlas;
}

namespace aero::motion {

bool SampleMotionTextPath(const MotionDocumentView&,std::uint32_t artboard,
    ConstSpan<MotionEvaluatedNodePose>,ConstSpan<MotionMat2D>,const MotionTextPathDef&,
    std::vector<std::array<float,2>>& points);

struct MotionVectorLocalBounds {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool skinned = false;
};

// Pose and matrix arrays use artboard-local node order. Empty poses use authored properties.
std::uint32_t PickMotionVectorNode(const MotionDocumentView&, std::uint32_t artboard,
    ConstSpan<MotionEvaluatedNodePose>, ConstSpan<MotionMat2D>, float x, float y, float tolerance,
    bool listenersOnly = false, std::uint32_t activeMachineIdx = kMotionInvalidIndex,
    aero::FontAtlas* fontAtlas = nullptr);

// One bit per artboard level with masks; any number of local clips is folded into it.
inline constexpr std::uint32_t kMotionVectorStencilClipBudget = 3u;

std::uint32_t PickMotionVectorNodeWithClipBudget(const MotionDocumentView&, std::uint32_t artboard,
    ConstSpan<MotionEvaluatedNodePose>, ConstSpan<MotionMat2D>, float x, float y, float tolerance,
    bool listenersOnly, std::uint32_t activeMachineIdx, std::uint32_t clipBudget, float inheritedOpacity = 1.0f,
    aero::FontAtlas* fontAtlas = nullptr);

bool MotionVectorPointPassesMasks(const MotionDocumentView&, std::uint32_t artboard,
    ConstSpan<MotionEvaluatedNodePose>, ConstSpan<MotionMat2D>, std::uint32_t localNode, float x, float y, std::uint32_t* stencilClipsRemaining = nullptr, float* opacity = nullptr);

bool GetMotionVectorLocalBounds(const MotionDocumentView&, std::uint32_t artboard,
    ConstSpan<MotionEvaluatedNodePose>, ConstSpan<MotionMat2D>, std::uint32_t localNode,
    MotionVectorLocalBounds&, aero::FontAtlas* fontAtlas = nullptr);

} // namespace aero::motion
