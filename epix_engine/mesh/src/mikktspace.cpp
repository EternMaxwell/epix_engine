#include <mikktspace.h>

#include <algorithm>
#include <climits>
#include <epix/mesh/mesh.hpp>
#include <new>

namespace epix::mesh {
namespace {
struct TangentGeometry {
    const std::vector<std::array<float, 3>>& positions;
    const std::vector<std::array<float, 3>>& normals;
    const std::vector<std::array<float, 2>>& uvs;
    const Indices* indices;
    std::vector<std::array<float, 4>> tangents;

    std::size_t faces() const { return (indices ? indices->len() : positions.size()) / 3; }
    std::size_t index(std::size_t offset) const {
        if (!indices) return offset;
        if (const auto* values = indices->as_u16()) return (*values)[offset];
        return (*indices->as_u32())[offset];
    }
    static TangentGeometry& from(const SMikkTSpaceContext* context) {
        return *static_cast<TangentGeometry*>(context->m_pUserData);
    }
    static std::size_t index(const SMikkTSpaceContext* context, int face, int vertex) {
        return from(context).index(static_cast<std::size_t>(face) * 3 + static_cast<std::size_t>(vertex));
    }
    static int face_count(const SMikkTSpaceContext* context) { return static_cast<int>(from(context).faces()); }
    static int vertices_per_face(const SMikkTSpaceContext*, int) { return 3; }
    static void position(const SMikkTSpaceContext* context, float output[], int face, int vertex) {
        const auto& value = from(context).positions[index(context, face, vertex)];
        std::ranges::copy(value, output);
    }
    static void normal(const SMikkTSpaceContext* context, float output[], int face, int vertex) {
        const auto& value = from(context).normals[index(context, face, vertex)];
        std::ranges::copy(value, output);
    }
    static void tex_coord(const SMikkTSpaceContext* context, float output[], int face, int vertex) {
        const auto& value = from(context).uvs[index(context, face, vertex)];
        std::ranges::copy(value, output);
    }
    static void set_tangent(
        const SMikkTSpaceContext* context, const float tangent[], float sign, int face, int vertex) {
        from(context).tangents[index(context, face, vertex)] = {tangent[0], tangent[1], tangent[2], sign};
    }
};

template <typename Values>
std::expected<std::reference_wrapper<const std::vector<typename Values::value_type>>, GenerateTangentsError>
read_attribute(const Mesh& mesh, const MeshVertexAttribute& attribute, wgpu::VertexFormat format) {
    const auto stored = mesh.try_attribute_option(attribute);
    if (!stored) return std::unexpected(stored.error());
    if (!*stored) return std::unexpected(generate_tangents_error::MissingVertexAttribute{attribute.name});
    const auto* values = stored->value().get().template get_if<Values>();
    if (!values) return std::unexpected(generate_tangents_error::InvalidVertexAttributeFormat{attribute.name, format});
    return std::cref(*values);
}
}  // namespace

std::string GenerateTangentsError::to_string() const {
    return std::visit(
        [](const auto& error) -> std::string {
            using Error = std::remove_cvref_t<decltype(error)>;
            if constexpr (std::same_as<Error, generate_tangents_error::UnsupportedTopology>) {
                return std::format("cannot generate tangents for {}", wgpu::to_string(error.topology));
            } else if constexpr (std::same_as<Error, generate_tangents_error::MissingIndices>) {
                return "missing indices";
            } else if constexpr (std::same_as<Error, generate_tangents_error::MissingVertexAttribute>) {
                return std::format("missing vertex attributes '{}'", error.name);
            } else if constexpr (std::same_as<Error, generate_tangents_error::InvalidVertexAttributeFormat>) {
                return std::format("the '{}' vertex attribute should have {} format", error.name,
                                   wgpu::to_string(error.format));
            } else if constexpr (std::same_as<Error, generate_tangents_error::MikktspaceError>) {
                return "mesh not suitable for tangent generation";
            } else {
                return "Mesh access error: " + std::string(epix::mesh::to_string(error));
            }
        },
        static_cast<const Base&>(*this));
}

namespace {
std::expected<std::vector<std::array<float, 4>>, GenerateTangentsError> generate_tangents_for_mesh(const Mesh& mesh) {
    if (mesh.primitive_topology() != wgpu::PrimitiveTopology::eTriangleList)
        return std::unexpected(generate_tangents_error::UnsupportedTopology{mesh.primitive_topology()});
    const auto positions = read_attribute<VertexAttributeValues::Float32x3>(mesh, Mesh::ATTRIBUTE_POSITION,
                                                                            wgpu::VertexFormat::eFloat32x3);
    if (!positions) return std::unexpected(positions.error());
    const auto normals =
        read_attribute<VertexAttributeValues::Float32x3>(mesh, Mesh::ATTRIBUTE_NORMAL, wgpu::VertexFormat::eFloat32x3);
    if (!normals) return std::unexpected(normals.error());
    const auto uvs =
        read_attribute<VertexAttributeValues::Float32x2>(mesh, Mesh::ATTRIBUTE_UV_0, wgpu::VertexFormat::eFloat32x2);
    if (!uvs) return std::unexpected(uvs.error());
    const auto indices = mesh.try_indices_option();
    if (!indices) return std::unexpected(indices.error());
    TangentGeometry geometry{positions->get(), normals->get(), uvs->get(), *indices ? &indices->value().get() : nullptr,
                             std::vector<std::array<float, 4>>(positions->get().size())};
    // The C ABI encodes face indices in signed ints. Reject an unrepresentable
    // input before entering it, rather than overflowing the reference's indices.
    if (geometry.faces() > static_cast<std::size_t>(INT_MAX / 4))
        throw std::length_error("MikkTSpace face count exceeds the C reference's index range");
    for (std::size_t offset = 0; offset < geometry.faces() * 3; ++offset) {
        const auto index = geometry.index(offset);
        if (index >= geometry.positions.size() || index >= geometry.normals.size() || index >= geometry.uvs.size())
            throw std::out_of_range("Tangent generation references a missing vertex attribute element");
    }
    SMikkTSpaceInterface interface{};
    interface.m_getNumFaces          = TangentGeometry::face_count;
    interface.m_getNumVerticesOfFace = TangentGeometry::vertices_per_face;
    interface.m_getPosition          = TangentGeometry::position;
    interface.m_getNormal            = TangentGeometry::normal;
    interface.m_getTexCoord          = TangentGeometry::tex_coord;
    interface.m_setTSpaceBasic       = TangentGeometry::set_tangent;
    SMikkTSpaceContext context{&interface, &geometry};
    // Bevy accepts empty input. The C reference reports false for zero faces;
    // with valid callbacks/nonempty input, false instead means allocation failed.
    if (geometry.faces() && !genTangSpaceDefault(&context)) throw std::bad_alloc{};
    // Bevy corrects MikkTSpace's handedness after all face-corner writes,
    // including unused positions (whose zero w becomes negative zero).
    for (auto& tangent : geometry.tangents) tangent[3] = -tangent[3];
    return std::move(geometry.tangents);
}
}  // namespace

std::expected<void, GenerateTangentsError> Mesh::generate_tangents() {
    auto tangents = generate_tangents_for_mesh(*this);
    if (!tangents) return std::unexpected(tangents.error());
    const auto inserted = try_insert_attribute(ATTRIBUTE_TANGENT, std::move(*tangents));
    if (!inserted) return std::unexpected(inserted.error());
    return {};
}

std::expected<Mesh, GenerateTangentsError> Mesh::with_generated_tangents() && {
    const auto result = generate_tangents();
    if (!result) return std::unexpected(result.error());
    return std::move(*this);
}
}  // namespace epix::mesh
