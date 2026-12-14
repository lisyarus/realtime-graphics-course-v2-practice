#pragma once

#include <math/aliases.hpp>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

struct GltfModel {
    struct BufferView {
        std::uint32_t offset = 0;
        std::uint32_t size = 0;
    };

    enum class ComponentType : std::uint32_t {
        Int8 = 5120,
        Uint8 = 5121,
        Int16 = 5122,
        Uint16 = 5123,
        Uint32 = 5125,
        Float32 = 5126,
    };

    struct Accessor {
        BufferView view;
        ComponentType componentType;
        std::uint32_t size = 0;
        std::uint32_t count = 0;
    };

    struct Material {
        bool twoSided = false;
        bool transparent = false;
        std::optional<std::string> texturePath;
        std::optional<math::vector4f> color;
    };

    struct Bone {
        int parent = -1;
        std::string name;
        math::matrix4f inverseBindMatrix;
    };

    template <typename T>
    struct Spline {
        std::vector<float> timestamps;
        std::vector<T> values;

        T operator()(float time) const;
    };

    struct BoneAnimation {
        Spline<math::vector3f> translation;
        Spline<math::quaternionf> rotation;
        Spline<math::vector3f> scale;
    };

    struct Animation {
        std::vector<BoneAnimation> bones;
        float maxTime = 0.0f;
    };

    struct Primitive {
        Material material;

        Accessor indices;

        Accessor position;
        Accessor normal;
        Accessor texcoord;
        std::optional<Accessor> joints;
        std::optional<Accessor> weights;
    };

    struct Mesh {
        std::string name;
        std::vector<Primitive> primitives;
    };

    std::vector<char> buffer;
    std::vector<Mesh> meshes;
    std::vector<Bone> bones;
    std::unordered_map<std::string, Animation> animations;
};

GltfModel loadGltf(std::filesystem::path const & path);

template <>
inline math::vector3f GltfModel::Spline<math::vector3f>::operator()(float time) const {
    assert(!values.empty());
    assert(timestamps.size() == values.size());

    auto const it = std::lower_bound(timestamps.begin(), timestamps.end(), time);
    if (it == timestamps.begin()) {
        return values.front();
    }
    if (it == timestamps.end()) {
        return values.back();
    }

    auto const index = static_cast<std::size_t>(it - timestamps.begin());
    float const t = (time - timestamps[index - 1]) / (timestamps[index] - timestamps[index - 1]);
    return math::lerp(values[index - 1], values[index], t);
}

template <>
inline math::quaternionf GltfModel::Spline<math::quaternionf>::operator()(float time) const {
    assert(!values.empty());
    assert(timestamps.size() == values.size());

    auto const it = std::lower_bound(timestamps.begin(), timestamps.end(), time);
    if (it == timestamps.begin()) {
        return values.front();
    }
    if (it == timestamps.end()) {
        return values.back();
    }

    auto const index = static_cast<std::size_t>(it - timestamps.begin());
    float const t = (time - timestamps[index - 1]) / (timestamps[index] - timestamps[index - 1]);
    return math::slerp(values[index - 1], values[index], t);
}
