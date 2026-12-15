// Per-placement child runtimes are owned by their parent slot. Copying the asset
// document does not share inputs, clocks, spring states or transition history.
void UnifiedMotionRuntime::DiscoverNestedArtboards(InstanceSlot& parent) {
    parent.nestedArtboards.clear();
    if (!parent.doc || !parent.doc->Valid() || parent.nestedDepth >= 5u) return;
    const auto& doc=parent.doc->View();
    if (parent.artboardIdx>=doc.artboards.size()) return;
    const auto& ab=doc.artboards[parent.artboardIdx];
    const auto nodes=doc.nodes.subspan(ab.nodesRange.offset,ab.nodesRange.count);
    for (std::uint32_t i=0;i<nodes.size();++i) {
        const auto& node=nodes[i];
        if (node.kind!=MotionNodeKind::NestedArtboard || node.targetArtboardIdx>=doc.artboards.size() ||
            node.targetArtboardIdx==parent.artboardIdx ||
            std::find(parent.nestedAncestors.begin(),parent.nestedAncestors.begin()+parent.nestedDepth,
                node.targetArtboardIdx)!=parent.nestedAncestors.begin()+parent.nestedDepth) continue;
        const auto& childArtboard=doc.artboards[node.targetArtboardIdx];
        NestedArtboardSlot rec{};
        rec.placement=i;
        rec.artboard=node.targetArtboardIdx;
        const auto children=doc.u32Indices.subspan(node.childrenRange.offset,node.childrenRange.count);
        bool useDefaultDriver=true;
        for (const auto raw:children) {
            const auto local=ResolveLocalNodeIdx(raw,ab.nodesRange.offset,static_cast<std::uint32_t>(nodes.size()),doc.artboards.size()>1u);
            if (local>=nodes.size()) continue;
            const auto& driver=nodes[local];
            if (driver.blendMode<1u || driver.blendMode>4u) continue;
            useDefaultDriver=driver.blendMode==4u;
            rec.driverNode=local;
            if (driver.blendMode==1u && driver.targetArtboardIdx<childArtboard.stateMachinesRange.count)
                rec.machine=childArtboard.stateMachinesRange.offset+driver.targetArtboardIdx;
            if (driver.blendMode==2u && driver.targetArtboardIdx<childArtboard.clipsRange.count)
                rec.clip=childArtboard.clipsRange.offset+driver.targetArtboardIdx;
            if (driver.blendMode==3u && driver.targetArtboardIdx<childArtboard.clipsRange.count) {
                rec.remapped=true;
                rec.clip=childArtboard.clipsRange.offset+driver.targetArtboardIdx;
                const auto sm=childArtboard.defaultStateMachineIdx;
                if (sm>=childArtboard.stateMachinesRange.offset &&
                    sm-childArtboard.stateMachinesRange.offset<childArtboard.stateMachinesRange.count)
                    rec.machine=sm;
            }
            break;
        }
        if (useDefaultDriver) {
            const auto sm=childArtboard.defaultStateMachineIdx;
            const auto clip=childArtboard.defaultClipIdx;
            if (sm>=childArtboard.stateMachinesRange.offset && sm-childArtboard.stateMachinesRange.offset<childArtboard.stateMachinesRange.count)
                rec.machine=sm;
            else if (clip>=childArtboard.clipsRange.offset && clip-childArtboard.clipsRange.offset<childArtboard.clipsRange.count)
                rec.clip=clip;
        }
        if (rec.machine<doc.stateMachines.size() || rec.clip<doc.clips.size())
            parent.nestedArtboards.push_back(std::move(rec));
    }
}

bool UnifiedMotionRuntime::StepNestedArtboards(InstanceSlot& parent, float stepDt) {
    bool advanced=false;
    if (parent.nestedArtboards.empty() || !parent.doc) return false;
    const auto& doc=parent.doc->View();
    const auto& ab=doc.artboards[parent.artboardIdx];
    const auto nodes=doc.nodes.subspan(ab.nodesRange.offset,ab.nodesRange.count);
    for (auto& child:parent.nestedArtboards) {
        float speed=1.0f;
        bool playing=true;
        if (child.driverNode<nodes.size()) {
            const auto& driver=nodes[child.driverNode];
            const auto* pose=child.driverNode<parent.evaluatedNodes.size()?&parent.evaluatedNodes[child.driverNode]:nullptr;
            speed=std::isfinite(driver.x) && std::fabs(driver.x)>1e-4f?std::fabs(driver.x):1.0f;
            playing=pose && pose->hasCustomScalar1Override ? pose->customScalar1>=.5f : driver.opacity>=.5f;
        }
        child.driverPlaying=playing;
        bool justCreated=false;
        if (!child.runtime) {
            auto runtime=std::make_unique<UnifiedMotionRuntime>();
            runtime->SetWakeHostCallback([this] { WakeHost(); });
            const auto handle=runtime->CreateInstance(parent.doc,child.artboard,child.machine);
            auto* slot=runtime->ResolveSlot(handle);
            if (!slot) continue;
            slot->nestedAncestors=parent.nestedAncestors;
            slot->nestedAncestors[parent.nestedDepth]=parent.artboardIdx;
            slot->nestedDepth=static_cast<std::uint8_t>(parent.nestedDepth+1u);
            // Recreate discovery after setting the depth, before any child is instantiated.
            runtime->DiscoverNestedArtboards(*slot);
            if (!child.remapped && child.clip<doc.clips.size()) {
                (void)runtime->PlayClip(handle,child.clip,0.0f);
                (void)runtime->StepDeterministic(0.0f);
            }
            child.handle=handle;
            child.runtime=std::move(runtime);
            justCreated=true;
            advanced=true;
        }
        auto* slot=child.runtime->ResolveSlot(child.handle);
        if (!slot) continue;
        if (child.remapped) {
            // Inputs belong to this placement, but its visible clip never advances
            // on the child's clock. Sample the current parent value after input evaluation.
            child.driverPlaying=false;
            const bool evaluateInputs=slot->inputsDirty;
            if (evaluateInputs) (void)child.runtime->StepDeterministic(0.0f);
            const auto& driver=nodes[child.driverNode];
            const auto* pose=child.driverNode<parent.evaluatedNodes.size()?&parent.evaluatedNodes[child.driverNode]:nullptr;
            const float raw=pose && pose->hasCustomScalar0Override ? pose->customScalar0 : driver.x;
            const float time=std::isfinite(raw)?std::clamp(raw,0.0f,1.0f):0.0f;
            if (justCreated || time!=slot->elapsedTimeSec || evaluateInputs) {
                // Keep the sampled pose and matrices identical for rendering and picking.
                EvaluateNestedArtboardPose(doc,child.artboard,3u,child.clip-doc.artboards[child.artboard].clipsRange.offset,
                    time,1.0f,true,slot->evaluatedNodes,slot->evaluatedWorldMats);
                slot->elapsedTimeSec=time;
                advanced=true;
            }
            advanced=child.runtime->StepNestedArtboards(*slot,stepDt)||advanced;
            child.runtime->ClearEvents();
            continue;
        }
        if (slot->paused==playing) (void)child.runtime->SetPaused(child.handle,!playing);
        if (std::abs(slot->speed-speed)>1e-5f) (void)child.runtime->SetSpeed(child.handle,speed);
        if (playing) advanced=child.runtime->StepDeterministic(stepDt)||advanced;
        // Child cues are not re-identified as parent cues. Retain no unconsumed cue backlog.
        child.runtime->ClearEvents();
    }
    return advanced;
}

bool UnifiedMotionRuntime::HasActiveNestedArtboards(const InstanceSlot& parent) const noexcept {
    for (const auto& child : parent.nestedArtboards) {
        if (!child.runtime) return true;
        if (child.driverPlaying && child.runtime->HasActiveMotion()) return true;
        if (child.remapped) {
            const auto* childSlot = child.runtime->ResolveSlot(child.handle);
            if (childSlot && (childSlot->inputsDirty || child.runtime->HasActiveNestedArtboards(*childSlot))) {
                return true;
            }
        }
    }
    return false;
}

UnifiedMotionRuntime::NestedArtboardInstance UnifiedMotionRuntime::GetNestedArtboardInstance(
    MotionInstanceHandle parent,std::uint32_t placementLocalIdx) const noexcept {
    const auto* slot=ResolveSlot(parent);
    if (slot) for (const auto& child:slot->nestedArtboards) {
        if (child.placement==placementLocalIdx && child.runtime && child.runtime->IsAlive(child.handle))
            return {child.runtime.get(),child.handle};
    }
    return {};
}

std::uint32_t UnifiedMotionRuntime::RegisterNestedPointerTarget(
    MotionInstanceHandle root,ConstSpan<std::uint32_t> path,std::uint32_t leaf) {
    auto* slot=ResolveSlot(root);
    if (!slot || path.empty() || path.size()>5u || leaf==kMotionInvalidIndex) return kMotionInvalidIndex;
    for (const auto& entry:slot->nestedPointerTargets) {
        if (entry.leaf==leaf && entry.depth==path.size() && std::equal(path.begin(),path.end(),entry.placements.begin()))
            return entry.token;
    }
    static std::atomic<std::uint32_t> nextToken{0x80000000u};
    auto token=nextToken.load(std::memory_order_relaxed);
    do { if (token==kMotionInvalidIndex) return kMotionInvalidIndex; }
    while (!nextToken.compare_exchange_weak(token,token+1u,std::memory_order_relaxed));
    NestedPointerTarget entry{};
    entry.depth=static_cast<std::uint8_t>(path.size());
    std::copy(path.begin(),path.end(),entry.placements.begin());
    entry.leaf=leaf;
    entry.token=token;
    slot->nestedPointerTargets.push_back(entry);
    return entry.token;
}

bool UnifiedMotionRuntime::CanDispatchPointerListeners(MotionInstanceHandle handle) const noexcept {
    const auto* slot=ResolveSlot(handle);
    return slot && !slot->paused && !slot->pendingDestroy;
}

std::uint32_t UnifiedMotionRuntime::DispatchPointerTarget(
    MotionInstanceHandle root,std::uint32_t target,std::uint8_t eventType) {
    if (target==kMotionInvalidIndex || !CanDispatchPointerListeners(root)) return 0u;
    if (!(target&0x80000000u)) return DispatchPointerListeners(root,target,eventType);
    const auto* slot=ResolveSlot(root);
    if (!slot) return 0u;
    const auto it=std::find_if(slot->nestedPointerTargets.begin(),slot->nestedPointerTargets.end(),
        [=](const auto& entry) { return entry.token==target; });
    if (it==slot->nestedPointerTargets.end()) return 0u;
    auto* runtime=this;
    auto instance=root;
    for (std::size_t i=0;i<it->depth;++i) {
        const auto child=runtime->GetNestedArtboardInstance(instance,it->placements[i]);
        if (!child.runtime || !child.runtime->CanDispatchPointerListeners(child.handle)) return 0u;
        runtime=child.runtime;
        instance=child.handle;
    }
    return runtime->DispatchPointerListeners(instance,it->leaf,eventType);
}
