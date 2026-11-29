#include <epix/render/vertex_buffer_layout.hpp>

namespace epix::render {

void RawVertexBufferLayout::append_format(wgpu::VertexFormat format, std::uint32_t shader_location) {
    attributes.push_back(VertexBufferAttribute{
        .offset          = array_stride,
        .format          = format,
        .shader_location = shader_location,
    });
    array_stride += vertex_format_size(format);
}

}  // namespace epix::render
