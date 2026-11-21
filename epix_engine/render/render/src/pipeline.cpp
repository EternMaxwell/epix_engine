#include <epix/render/pipeline.hpp>

namespace epix::render {

namespace {
template <typename T>
bool chain_equal(const T& lhs, const T& rhs) {
    // The wrapper has no value-level comparison for an arbitrary native chain
    // node. Shared/copied wrapper chains retain the same node; independently
    // allocated extension nodes are treated conservatively as different.
    return lhs.nextInChain.getNext() == rhs.nextInChain.getNext();
}

bool blend_component_equal(const wgpu::BlendComponent& lhs, const wgpu::BlendComponent& rhs) {
    return lhs.operation == rhs.operation && lhs.srcFactor == rhs.srcFactor && lhs.dstFactor == rhs.dstFactor;
}

bool blend_equal(const wgpu::BlendState& lhs, const wgpu::BlendState& rhs) {
    return blend_component_equal(lhs.color, rhs.color) && blend_component_equal(lhs.alpha, rhs.alpha);
}

bool color_target_equal(const wgpu::ColorTargetState& lhs, const wgpu::ColorTargetState& rhs) {
    if (!chain_equal(lhs, rhs) || lhs.format != rhs.format || lhs.writeMask != rhs.writeMask ||
        lhs.blend.has_value() != rhs.blend.has_value()) {
        return false;
    }
    return !lhs.blend || blend_equal(*lhs.blend, *rhs.blend);
}

bool primitive_equal(const wgpu::PrimitiveState& lhs, const wgpu::PrimitiveState& rhs) {
    return chain_equal(lhs, rhs) && lhs.topology == rhs.topology && lhs.stripIndexFormat == rhs.stripIndexFormat &&
           lhs.frontFace == rhs.frontFace && lhs.cullMode == rhs.cullMode &&
           bool(lhs.unclippedDepth) == bool(rhs.unclippedDepth);
}

bool stencil_face_equal(const wgpu::StencilFaceState& lhs, const wgpu::StencilFaceState& rhs) {
    return lhs.compare == rhs.compare && lhs.failOp == rhs.failOp && lhs.depthFailOp == rhs.depthFailOp &&
           lhs.passOp == rhs.passOp;
}

bool depth_stencil_equal(const wgpu::DepthStencilState& lhs, const wgpu::DepthStencilState& rhs) {
    return chain_equal(lhs, rhs) && lhs.format == rhs.format && lhs.depthWriteEnabled == rhs.depthWriteEnabled &&
           lhs.depthCompare == rhs.depthCompare && stencil_face_equal(lhs.stencilFront, rhs.stencilFront) &&
           stencil_face_equal(lhs.stencilBack, rhs.stencilBack) && lhs.stencilReadMask == rhs.stencilReadMask &&
           lhs.stencilWriteMask == rhs.stencilWriteMask && lhs.depthBias == rhs.depthBias &&
           lhs.depthBiasSlopeScale == rhs.depthBiasSlopeScale && lhs.depthBiasClamp == rhs.depthBiasClamp;
}

bool multisample_equal(const wgpu::MultisampleState& lhs, const wgpu::MultisampleState& rhs) {
    return chain_equal(lhs, rhs) && lhs.count == rhs.count && lhs.mask == rhs.mask &&
           bool(lhs.alphaToCoverageEnabled) == bool(rhs.alphaToCoverageEnabled);
}

bool vertex_equal(const VertexState& lhs, const VertexState& rhs) {
    return lhs.shader == rhs.shader && lhs.specialization == rhs.specialization && lhs.entry_point == rhs.entry_point &&
           lhs.buffers == rhs.buffers;
}

bool fragment_equal(const FragmentState& lhs, const FragmentState& rhs) {
    if (lhs.shader != rhs.shader || lhs.specialization != rhs.specialization || lhs.entry_point != rhs.entry_point ||
        lhs.targets.size() != rhs.targets.size()) {
        return false;
    }
    for (std::size_t index = 0; index < lhs.targets.size(); ++index) {
        if (!color_target_equal(lhs.targets[index], rhs.targets[index])) return false;
    }
    return true;
}
}  // namespace

bool operator==(const RenderPipelineDescriptor& lhs, const RenderPipelineDescriptor& rhs) {
    if (lhs.label != rhs.label || lhs.layouts != rhs.layouts || lhs.push_constant_ranges != rhs.push_constant_ranges ||
        lhs.layout_policy != rhs.layout_policy || !vertex_equal(lhs.vertex, rhs.vertex) ||
        !primitive_equal(lhs.primitive, rhs.primitive) ||
        lhs.depth_stencil.has_value() != rhs.depth_stencil.has_value() ||
        !multisample_equal(lhs.multisample, rhs.multisample) || lhs.fragment.has_value() != rhs.fragment.has_value()) {
        return false;
    }
    if (lhs.depth_stencil && !depth_stencil_equal(*lhs.depth_stencil, *rhs.depth_stencil)) return false;
    return !lhs.fragment || fragment_equal(*lhs.fragment, *rhs.fragment);
}

bool operator==(const ComputePipelineDescriptor& lhs, const ComputePipelineDescriptor& rhs) {
    return lhs.label == rhs.label && lhs.layouts == rhs.layouts && lhs.layout_policy == rhs.layout_policy &&
           lhs.push_constant_ranges == rhs.push_constant_ranges && lhs.shader == rhs.shader &&
           lhs.specialization == rhs.specialization && lhs.entry_point == rhs.entry_point;
}

// One counter per id type, owned by the engine so that every image counting
// through these types shares the same sequence.
std::atomic<std::uint64_t> RenderPipelineId::counter{1};
std::atomic<std::uint64_t> ComputePipelineId::counter{1};

}  // namespace epix::render
