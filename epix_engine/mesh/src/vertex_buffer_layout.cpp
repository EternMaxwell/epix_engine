#include <epix/mesh/mesh.hpp>

namespace epix::mesh {
void VertexBufferLayout::append_format(wgpu::VertexFormat format, std::uint32_t shader_location) {
    attributes.push_back(VertexAttribute{
        .offset          = array_stride,
        .format          = format,
        .shader_location = shader_location,
    });
    array_stride += vertex_format_size(format);
}
}  // namespace epix::mesh
