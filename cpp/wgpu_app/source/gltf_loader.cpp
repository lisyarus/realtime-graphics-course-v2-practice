#include <gltf_loader.hpp>

#include <rapidjson/document.h>
#include <rapidjson/error/en.h>
#include <rapidjson/istreamwrapper.h>

#include <array>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

GltfModel::ComponentType parseComponentType(std::uint32_t value) {
    using ComponentType = GltfModel::ComponentType;
    auto const type = static_cast<ComponentType>(value);
    switch (type) {
    case ComponentType::Int8:
    case ComponentType::Uint8:
    case ComponentType::Int16:
    case ComponentType::Uint16:
    case ComponentType::Uint32:
    case ComponentType::Float32:
        return type;
    default:
        throw std::runtime_error("unknown glTF accessor component type: " + std::to_string(value));
    }
}

std::uint32_t attributeTypeToSize(std::string const & type) {
    if (type == "SCALAR") return 1;
    if (type == "VEC2") return 2;
    if (type == "VEC3") return 3;
    if (type == "VEC4") return 4;
    if (type == "MAT2") return 4;
    if (type == "MAT3") return 9;
    if (type == "MAT4") return 16;
    throw std::runtime_error("unknown glTF accessor type: " + type);
}

template <typename T>
void fillBuffer(std::vector<T> & values, GltfModel const & model, GltfModel::Accessor const & accessor) {
    static_assert(std::is_trivially_copyable_v<T>);

    constexpr auto componentCount = sizeof(T) / sizeof(float);
    if (accessor.componentType != GltfModel::ComponentType::Float32) {
        throw std::runtime_error("expected a glTF float accessor");
    }
    if (accessor.size != componentCount) {
        throw std::runtime_error("glTF accessor has an unexpected number of components");
    }

    auto const offset = static_cast<std::size_t>(accessor.view.offset);
    auto const byteCount = static_cast<std::size_t>(accessor.count) * sizeof(T);
    if (offset > model.buffer.size() || byteCount > model.buffer.size() - offset) {
        throw std::runtime_error("glTF accessor extends beyond its buffer");
    }
    if (byteCount > accessor.view.size) {
        throw std::runtime_error("glTF accessor extends beyond its buffer view");
    }

    values.resize(accessor.count);
    auto const * source = model.buffer.data() + offset;

    if constexpr (std::is_same_v<T, math::matrix4f>) {
        for (std::size_t i = 0; i < values.size(); ++i) {
            std::array<float, 16> elements;
            std::memcpy(elements.data(), source + i * sizeof(T), sizeof(T));

            for (std::size_t row = 0; row < 4; ++row) {
                for (std::size_t column = 0; column < 4; ++column) {
                    // glTF stores matrices in column-major order; math::matrix uses row/column indexing.
                    values[i](row, column) = elements[column * 4 + row];
                }
            }
        }
    } else {
        std::memcpy(values.data(), source, byteCount);
    }
}

}  // namespace

GltfModel loadGltf(std::filesystem::path const & path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("failed to open glTF file: " + path.string());
    }

    rapidjson::IStreamWrapper stream(input);
    rapidjson::Document document;
    document.ParseStream(stream);
    if (document.HasParseError()) {
        throw std::runtime_error("failed to parse glTF file " + path.string() + " at byte "
                                 + std::to_string(document.GetErrorOffset()) + ": "
                                 + rapidjson::GetParseError_En(document.GetParseError()));
    }

    GltfModel result;

    {
        auto const buffers = document["buffers"].GetArray();
        if (buffers.Size() != 1) {
            throw std::runtime_error("the glTF loader expects exactly one external buffer");
        }

        std::string const bufferUri = buffers[0]["uri"].GetString();
        if (bufferUri.rfind("data:", 0) == 0) {
            throw std::runtime_error("the glTF loader does not support embedded data URIs");
        }

        auto const bufferPath = path.parent_path() / bufferUri;
        auto const bufferSize = std::filesystem::file_size(bufferPath);
        result.buffer.resize(static_cast<std::size_t>(bufferSize));

        std::ifstream buffer(bufferPath, std::ios::binary);
        if (!buffer) {
            throw std::runtime_error("failed to open glTF buffer: " + bufferPath.string());
        }
        buffer.read(result.buffer.data(), static_cast<std::streamsize>(result.buffer.size()));
        if (!buffer) {
            throw std::runtime_error("failed to read glTF buffer: " + bufferPath.string());
        }
    }

    auto parseBufferView = [&](std::uint32_t index) {
        auto const & view = document["bufferViews"].GetArray()[index];
        auto const offset = view.HasMember("byteOffset") ? view["byteOffset"].GetUint() : 0U;
        return GltfModel::BufferView{offset, view["byteLength"].GetUint()};
    };

    auto parseAccessor = [&](std::uint32_t index) {
        auto const & accessor = document["accessors"].GetArray()[index];
        return GltfModel::Accessor{
            parseBufferView(accessor["bufferView"].GetUint()),
            parseComponentType(accessor["componentType"].GetUint()),
            attributeTypeToSize(accessor["type"].GetString()),
            accessor["count"].GetUint(),
        };
    };

    auto parseTexture = [&](std::uint32_t index) {
        auto const sourceIndex = document["textures"].GetArray()[index]["source"].GetUint();
        return std::string(document["images"].GetArray()[sourceIndex]["uri"].GetString());
    };

    auto parseColor = [](auto const & array) {
        return math::vector4f{
            array[0].GetFloat(),
            array[1].GetFloat(),
            array[2].GetFloat(),
            array[3].GetFloat(),
        };
    };

    for (auto const & mesh : document["meshes"].GetArray()) {
        auto & resultMesh = result.meshes.emplace_back();
        if (mesh.HasMember("name")) {
            resultMesh.name = mesh["name"].GetString();
        }

        for (auto const & primitive : mesh["primitives"].GetArray()) {
            auto & resultPrimitive = resultMesh.primitives.emplace_back();
            auto const & attributes = primitive["attributes"];

            resultPrimitive.indices = parseAccessor(primitive["indices"].GetUint());
            resultPrimitive.position = parseAccessor(attributes["POSITION"].GetUint());
            resultPrimitive.normal = parseAccessor(attributes["NORMAL"].GetUint());
            resultPrimitive.texcoord = parseAccessor(attributes["TEXCOORD_0"].GetUint());
            if (attributes.HasMember("JOINTS_0") != attributes.HasMember("WEIGHTS_0")) {
                throw std::runtime_error("glTF joint and weight attributes must occur together");
            }
            if (attributes.HasMember("JOINTS_0")) {
                resultPrimitive.joints = parseAccessor(attributes["JOINTS_0"].GetUint());
                resultPrimitive.weights = parseAccessor(attributes["WEIGHTS_0"].GetUint());
            }

            if (!primitive.HasMember("material")) {
                continue;
            }
            auto const & material = document["materials"].GetArray()[primitive["material"].GetUint()];
            resultPrimitive.material.twoSided = material.HasMember("doubleSided")
                && material["doubleSided"].GetBool();
            resultPrimitive.material.transparent = material.HasMember("alphaMode")
                && std::string(material["alphaMode"].GetString()) == "BLEND";

            if (!material.HasMember("pbrMetallicRoughness")) {
                continue;
            }
            auto const & pbr = material["pbrMetallicRoughness"];
            if (pbr.HasMember("baseColorTexture")) {
                resultPrimitive.material.texturePath = parseTexture(
                    pbr["baseColorTexture"]["index"].GetUint());
            } else if (pbr.HasMember("baseColorFactor")) {
                resultPrimitive.material.color = parseColor(pbr["baseColorFactor"].GetArray());
            }
        }
    }

    if (!document.HasMember("skins") || document["skins"].Empty()) {
        return result;
    }
    auto const skins = document["skins"].GetArray();
    if (skins.Size() != 1) {
        throw std::runtime_error("the glTF loader expects exactly one skin");
    }

    {
        auto const joints = skins[0]["joints"].GetArray();
        std::vector<math::matrix4f> inverseBindMatrices;
        fillBuffer(inverseBindMatrices, result,
                   parseAccessor(skins[0]["inverseBindMatrices"].GetUint()));
        if (inverseBindMatrices.size() != joints.Size()) {
            throw std::runtime_error("glTF skin joint and inverse bind matrix counts differ");
        }

        result.bones.resize(joints.Size());

        std::unordered_map<int, int> boneNodeToIndex;
        for (std::size_t i = 0; i < joints.Size(); ++i) {
            int const nodeId = joints[static_cast<rapidjson::SizeType>(i)].GetInt();
            boneNodeToIndex[nodeId] = static_cast<int>(i);

            auto const & node = document["nodes"].GetArray()[nodeId];
            if (node.HasMember("name")) {
                result.bones[i].name = node["name"].GetString();
            }
            result.bones[i].inverseBindMatrix = inverseBindMatrices[i];
        }

        auto const nodes = document["nodes"].GetArray();
        for (std::size_t i = 0; i < nodes.Size(); ++i) {
            auto const boneIt = boneNodeToIndex.find(static_cast<int>(i));
            if (boneIt == boneNodeToIndex.end()) {
                continue;
            }

            auto const & node = nodes[static_cast<rapidjson::SizeType>(i)];
            if (!node.HasMember("children")) {
                continue;
            }

            for (auto const & child : node["children"].GetArray()) {
                int const childId = child.GetInt();
                auto const childIt = boneNodeToIndex.find(childId);
                if (childIt != boneNodeToIndex.end()) {
                    result.bones[childIt->second].parent = boneIt->second;
                }
            }
        }

        for (std::size_t i = 0; i < result.bones.size(); ++i) {
            if (result.bones[i].parent >= static_cast<int>(i)) {
                throw std::runtime_error("glTF skin joints must be ordered parent before child");
            }
        }

        if (document.HasMember("animations")) {
            for (auto const & animation : document["animations"].GetArray()) {
                std::string name;
                if (animation.HasMember("name")) {
                    name = animation["name"].GetString();
                }
                auto const samplers = animation["samplers"].GetArray();

                GltfModel::Animation resultAnimation;
                resultAnimation.bones.resize(result.bones.size());

                for (auto const & channel : animation["channels"].GetArray()) {
                    int const nodeId = channel["target"]["node"].GetInt();
                    auto const boneIt = boneNodeToIndex.find(nodeId);
                    if (boneIt == boneNodeToIndex.end()) {
                        continue;
                    }

                    auto & bone = resultAnimation.bones[boneIt->second];
                    std::string const targetPath = channel["target"]["path"].GetString();
                    auto const & sampler = samplers[channel["sampler"].GetUint()];
                    auto const input = parseAccessor(sampler["input"].GetUint());
                    auto const output = parseAccessor(sampler["output"].GetUint());

                    if (targetPath == "translation") {
                        fillBuffer(bone.translation.timestamps, result, input);
                        fillBuffer(bone.translation.values, result, output);
                    } else if (targetPath == "rotation") {
                        fillBuffer(bone.rotation.timestamps, result, input);
                        fillBuffer(bone.rotation.values, result, output);
                    } else if (targetPath == "scale") {
                        fillBuffer(bone.scale.timestamps, result, input);
                        fillBuffer(bone.scale.values, result, output);
                    }
                }

                auto updateMaxTime = [&](std::vector<float> const & timestamps) {
                    for (float timestamp : timestamps) {
                        math::make_max(resultAnimation.maxTime, timestamp);
                    }
                };

                for (auto const & bone : resultAnimation.bones) {
                    updateMaxTime(bone.translation.timestamps);
                    updateMaxTime(bone.rotation.timestamps);
                    updateMaxTime(bone.scale.timestamps);
                }

                result.animations[name] = std::move(resultAnimation);
            }
        }
    }

    return result;
}
