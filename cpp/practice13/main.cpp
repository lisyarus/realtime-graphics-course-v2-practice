#include <wgpu_app.hpp>
#include <file_utils.hpp>
#include <gltf_loader.hpp>
#include <image_utils.hpp>
#include <math/math.hpp>

#include <webgpu.h>

#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <map>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

static std::filesystem::path const projectRoot = PROJECT_ROOT;

struct CameraUniforms
{
    math::matrix4f viewProjectionTranspose;
    math::vector3f position;
    float padding = 0.f;
};

struct LightsUniforms
{
    math::vector3f lightDirection;
    float padding = 0.f;
};

struct Immediates
{
    math::matrix4f modelTranspose;
};

struct Vertex
{
    math::vector3f position;
    math::vector3f normal;
    math::vector2f texcoord;
    math::vector4ub joints;
    math::vector4f weights;
};

struct Model
{
    WGPUBuffer vertexBuffer;
    WGPUBuffer indexBuffer;
    WGPUIndexFormat indexFormat;
    std::uint32_t indexCount;
    bool transparent;
    WGPUBindGroup textureBindGroup;
};

WGPUShaderModule createShaderModule(WGPUDevice device, std::filesystem::path const & path) {
    auto const source = loadFile(path);

    WGPUShaderSourceWGSL shaderSourceWGSL = WGPU_SHADER_SOURCE_WGSL_INIT;
    shaderSourceWGSL.code = {source.data(), source.size()};

    WGPUShaderModuleDescriptor shaderModuleDescriptor = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    shaderModuleDescriptor.nextInChain = &shaderSourceWGSL.chain;

    return wgpuDeviceCreateShaderModule(device, &shaderModuleDescriptor);
}

WGPUBuffer createBuffer(WGPUDevice device, std::size_t size, WGPUBufferUsage usage) {
    WGPUBufferDescriptor bufferDescriptor = WGPU_BUFFER_DESCRIPTOR_INIT;
    bufferDescriptor.size = size;
    bufferDescriptor.usage = usage | WGPUBufferUsage_CopyDst;
    return wgpuDeviceCreateBuffer(device, &bufferDescriptor);
}

template <typename T>
WGPUBuffer loadBuffer(WGPUDevice device, WGPUQueue queue, std::vector<T> const & data, WGPUBufferUsage usage) {
    WGPUBuffer buffer = createBuffer(device, data.size() * sizeof(T), usage);
    wgpuQueueWriteBuffer(queue, buffer, 0, data.data(), data.size() * sizeof(T));
    return buffer;
}

WGPUBindGroupLayout createUniformBindGroupLayout(WGPUDevice device) {
    WGPUBindGroupLayoutEntry layoutEntries[2] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    layoutEntries[0].binding = 0;
    layoutEntries[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    layoutEntries[0].buffer.type = WGPUBufferBindingType_Uniform;
    layoutEntries[1].binding = 1;
    layoutEntries[1].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    layoutEntries[1].buffer.type = WGPUBufferBindingType_Uniform;

    WGPUBindGroupLayoutDescriptor bindGroupLayoutDescriptor = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bindGroupLayoutDescriptor.entries = layoutEntries;
    bindGroupLayoutDescriptor.entryCount = std::size(layoutEntries);

    return wgpuDeviceCreateBindGroupLayout(device, &bindGroupLayoutDescriptor);
}

WGPUBindGroup createUniformBindGroup(WGPUDevice device, WGPUBindGroupLayout bindGroupLayout,
        WGPUBuffer cameraUniformBuffer, WGPUBuffer lightsUniformBuffer) {
    WGPUBindGroupEntry entries[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    entries[0].binding = 0;
    entries[0].buffer = cameraUniformBuffer;
    entries[0].size = WGPU_WHOLE_SIZE;
    entries[1].binding = 1;
    entries[1].buffer = lightsUniformBuffer;
    entries[1].size = WGPU_WHOLE_SIZE;

    WGPUBindGroupDescriptor bindGroupDescriptor = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bindGroupDescriptor.layout = bindGroupLayout;
    bindGroupDescriptor.entries = entries;
    bindGroupDescriptor.entryCount = std::size(entries);

    return wgpuDeviceCreateBindGroup(device, &bindGroupDescriptor);
}

WGPUBindGroupLayout createTextureBindGroupLayout(WGPUDevice device) {
    WGPUBindGroupLayoutEntry entries[2] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    entries[0].binding = 0;
    entries[0].visibility = WGPUShaderStage_Fragment;
    entries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[0].texture.sampleType = WGPUTextureSampleType_Float;
    entries[1].binding = 1;
    entries[1].visibility = WGPUShaderStage_Fragment;
    entries[1].sampler.type = WGPUSamplerBindingType_Filtering;

    WGPUBindGroupLayoutDescriptor descriptor = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    descriptor.entries = entries;
    descriptor.entryCount = std::size(entries);
    return wgpuDeviceCreateBindGroupLayout(device, &descriptor);
}

WGPUBindGroup createTextureBindGroup(WGPUDevice device, WGPUBindGroupLayout bindGroupLayout,
        WGPUTextureView textureView, WGPUSampler sampler) {
    WGPUBindGroupEntry entries[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    entries[0].binding = 0;
    entries[0].textureView = textureView;
    entries[1].binding = 1;
    entries[1].sampler = sampler;

    WGPUBindGroupDescriptor descriptor = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    descriptor.layout = bindGroupLayout;
    descriptor.entries = entries;
    descriptor.entryCount = std::size(entries);
    return wgpuDeviceCreateBindGroup(device, &descriptor);
}

WGPUTexture loadTexture(WGPUDevice device, WGPUQueue queue, std::filesystem::path const & path) {
    Image image = loadImage(path);
    if (!image.pixels)
        throw std::runtime_error("failed to load texture: " + path.string());

    WGPUTextureDescriptor textureDescriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
    textureDescriptor.usage = WGPUTextureUsage_CopyDst | WGPUTextureUsage_TextureBinding;
    textureDescriptor.dimension = WGPUTextureDimension_2D;
    textureDescriptor.size = {image.width, image.height, 1};
    textureDescriptor.format = WGPUTextureFormat_RGBA8Unorm;
    WGPUTexture texture = wgpuDeviceCreateTexture(device, &textureDescriptor);

    WGPUTexelCopyTextureInfo texelCopy {
        .texture = texture,
        .mipLevel = 0,
        .origin = {0, 0, 0},
        .aspect = WGPUTextureAspect_All,
    };
    WGPUTexelCopyBufferLayout bufferLayout {
        .offset = 0,
        .bytesPerRow = image.width * 4,
        .rowsPerImage = image.height,
    };
    WGPUExtent3D writeSize{image.width, image.height, 1};
    wgpuQueueWriteTexture(queue, &texelCopy, image.pixels.get(), image.width * image.height * 4, &bufferLayout, &writeSize);

    return texture;
}

WGPUIndexFormat indexFormat(GltfModel::Accessor const & accessor) {
    switch (accessor.componentType) {
    case GltfModel::ComponentType::Uint16: return WGPUIndexFormat_Uint16;
    case GltfModel::ComponentType::Uint32: return WGPUIndexFormat_Uint32;
    default: throw std::runtime_error("unsupported glTF index format");
    }
}

Model createModel(WGPUDevice device, WGPUQueue queue, GltfModel const & inputModel,
        GltfModel::Primitive const & primitive, WGPUBindGroup textureBindGroup) {
    using ComponentType = GltfModel::ComponentType;
    std::vector<Vertex> vertices(primitive.position.count);
    auto copyAttribute = [&](GltfModel::Accessor const & accessor, auto member,
            ComponentType componentType, std::uint32_t componentCount) {
        assert(accessor.componentType == componentType && accessor.size == componentCount);
        assert(accessor.count == vertices.size());
        std::size_t const elementSize = sizeof(vertices[0].*member);
        assert(vertices.size() * elementSize <= accessor.view.size);
        assert(std::size_t(accessor.view.offset) + accessor.view.size <= inputModel.buffer.size());

        auto const * source = inputModel.buffer.data() + accessor.view.offset;
        for (auto & vertex : vertices) {
            std::memcpy(&(vertex.*member), source, elementSize);
            source += elementSize;
        }
    };

    copyAttribute(primitive.position, &Vertex::position, ComponentType::Float32, 3);
    copyAttribute(primitive.normal, &Vertex::normal, ComponentType::Float32, 3);
    copyAttribute(primitive.texcoord, &Vertex::texcoord, ComponentType::Float32, 2);
    copyAttribute(primitive.joints.value(), &Vertex::joints, ComponentType::Uint8, 4);
    copyAttribute(primitive.weights.value(), &Vertex::weights, ComponentType::Float32, 4);

    auto const & indices = primitive.indices;
    WGPUIndexFormat const format = indexFormat(indices);
    std::size_t const indexSize = format == WGPUIndexFormat_Uint16 ? sizeof(std::uint16_t) : sizeof(std::uint32_t);
    std::size_t const indexBytes = indices.count * indexSize;
    assert(indices.size == 1);
    assert(indexBytes <= indices.view.size);
    assert(std::size_t(indices.view.offset) + indexBytes <= inputModel.buffer.size());
    // Queue writes must be a multiple of four bytes, even for an odd number of 16-bit indices.
    std::vector<char> indexData((indexBytes + 3) / 4 * 4);
    std::memcpy(indexData.data(), inputModel.buffer.data() + indices.view.offset, indexBytes);

    return {
        .vertexBuffer = loadBuffer(device, queue, vertices, WGPUBufferUsage_Vertex),
        .indexBuffer = loadBuffer(device, queue, indexData, WGPUBufferUsage_Index),
        .indexFormat = format,
        .indexCount = indices.count,
        .transparent = primitive.material.transparent,
        .textureBindGroup = textureBindGroup,
    };
}

WGPURenderPipeline createPipeline(WGPUDevice device, WGPUShaderModule shaderModule, WGPUTextureFormat surfaceFormat,
        WGPUBindGroupLayout uniformBindGroupLayout, WGPUBindGroupLayout textureBindGroupLayout, bool transparent) {
    WGPUBindGroupLayout bindGroupLayouts[] = {uniformBindGroupLayout, textureBindGroupLayout};
    WGPUPipelineLayoutDescriptor pipelineLayoutDescriptor = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pipelineLayoutDescriptor.bindGroupLayouts = bindGroupLayouts;
    pipelineLayoutDescriptor.bindGroupLayoutCount = std::size(bindGroupLayouts);
    pipelineLayoutDescriptor.immediateSize = sizeof(Immediates);
    WGPUPipelineLayout pipelineLayout = wgpuDeviceCreatePipelineLayout(device, &pipelineLayoutDescriptor);

    WGPUVertexAttribute attributes[5] = {
        WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT,
        WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT,
    };
    attributes[0].offset = offsetof(Vertex, position);
    attributes[0].shaderLocation = 0;
    attributes[0].format = WGPUVertexFormat_Float32x3;
    attributes[1].offset = offsetof(Vertex, normal);
    attributes[1].shaderLocation = 1;
    attributes[1].format = WGPUVertexFormat_Float32x3;
    attributes[2].offset = offsetof(Vertex, texcoord);
    attributes[2].shaderLocation = 2;
    attributes[2].format = WGPUVertexFormat_Float32x2;
    attributes[3].offset = offsetof(Vertex, joints);
    attributes[3].shaderLocation = 3;
    attributes[3].format = WGPUVertexFormat_Uint8x4;
    attributes[4].offset = offsetof(Vertex, weights);
    attributes[4].shaderLocation = 4;
    attributes[4].format = WGPUVertexFormat_Float32x4;

    WGPUVertexBufferLayout vertexBufferLayout = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    vertexBufferLayout.arrayStride = sizeof(Vertex);
    vertexBufferLayout.attributeCount = std::size(attributes);
    vertexBufferLayout.attributes = attributes;
    vertexBufferLayout.stepMode = WGPUVertexStepMode_Vertex;

    WGPUBlendState blendState = WGPU_BLEND_STATE_INIT;
    blendState.color.operation = WGPUBlendOperation_Add;
    blendState.color.srcFactor = WGPUBlendFactor_SrcAlpha;
    blendState.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
    blendState.alpha = blendState.color;

    WGPUColorTargetState colorTargetState = WGPU_COLOR_TARGET_STATE_INIT;
    colorTargetState.format = surfaceFormat;
    colorTargetState.writeMask = WGPUColorWriteMask_All;
    if (transparent)
        colorTargetState.blend = &blendState;

    WGPUFragmentState fragmentState = WGPU_FRAGMENT_STATE_INIT;
    fragmentState.module = shaderModule;
    fragmentState.entryPoint = {"fragmentMain", WGPU_STRLEN};
    fragmentState.targetCount = 1;
    fragmentState.targets = &colorTargetState;

    WGPUDepthStencilState depthStencilState = WGPU_DEPTH_STENCIL_STATE_INIT;
    depthStencilState.format = WGPUTextureFormat_Depth24Plus;
    depthStencilState.depthWriteEnabled = transparent ? WGPUOptionalBool_False : WGPUOptionalBool_True;
    depthStencilState.depthCompare = WGPUCompareFunction_Less;

    WGPURenderPipelineDescriptor renderPipelineDescriptor = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    renderPipelineDescriptor.layout = pipelineLayout;
    renderPipelineDescriptor.vertex.module = shaderModule;
    renderPipelineDescriptor.vertex.entryPoint = {"vertexMain", WGPU_STRLEN};
    renderPipelineDescriptor.vertex.buffers = &vertexBufferLayout;
    renderPipelineDescriptor.vertex.bufferCount = 1;
    renderPipelineDescriptor.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    renderPipelineDescriptor.primitive.cullMode = WGPUCullMode_None;
    renderPipelineDescriptor.fragment = &fragmentState;
    renderPipelineDescriptor.depthStencil = &depthStencilState;

    WGPURenderPipeline renderPipeline = wgpuDeviceCreateRenderPipeline(device, &renderPipelineDescriptor);
    wgpuPipelineLayoutRelease(pipelineLayout);
    return renderPipeline;
}

int main() try {
    WgpuApp app("Practice13", 1280, 720, false);

    WGPUBindGroupLayout uniformBindGroupLayout = createUniformBindGroupLayout(app.device());
    WGPUBindGroupLayout textureBindGroupLayout = createTextureBindGroupLayout(app.device());
    WGPUShaderModule shaderModule = createShaderModule(app.device(), projectRoot / "shader.wgsl");
    WGPURenderPipeline opaquePipeline = createPipeline(app.device(), shaderModule, app.surfaceFormat(),
        uniformBindGroupLayout, textureBindGroupLayout, false);
    WGPURenderPipeline transparentPipeline = createPipeline(app.device(), shaderModule, app.surfaceFormat(),
        uniformBindGroupLayout, textureBindGroupLayout, true);

    WGPUBuffer cameraUniformBuffer = createBuffer(app.device(), sizeof(CameraUniforms), WGPUBufferUsage_Uniform);
    WGPUBuffer lightsUniformBuffer = createBuffer(app.device(), sizeof(LightsUniforms), WGPUBufferUsage_Uniform);
    WGPUBindGroup uniformBindGroup = createUniformBindGroup(app.device(), uniformBindGroupLayout, cameraUniformBuffer, lightsUniformBuffer);

    LightsUniforms const lightsUniforms {
        .lightDirection = math::normalized(math::vector3f{1.f, 2.f, 3.f}),
    };
    wgpuQueueWriteBuffer(app.queue(), lightsUniformBuffer, 0, &lightsUniforms, sizeof(lightsUniforms));

    WGPUSamplerDescriptor samplerDescriptor = WGPU_SAMPLER_DESCRIPTOR_INIT;
    samplerDescriptor.addressModeU = WGPUAddressMode_Repeat;
    samplerDescriptor.addressModeV = WGPUAddressMode_Repeat;
    samplerDescriptor.addressModeW = WGPUAddressMode_Repeat;
    samplerDescriptor.magFilter = WGPUFilterMode_Linear;
    samplerDescriptor.minFilter = WGPUFilterMode_Linear;
    WGPUSampler linearSampler = wgpuDeviceCreateSampler(app.device(), &samplerDescriptor);

    auto const modelPath = projectRoot / "vampire/vampire.gltf";
    auto const inputModel = loadGltf(modelPath);

    std::map<std::string, WGPUBindGroup> textureBindGroups;
    for (auto const & mesh : inputModel.meshes) {
        for (auto const & primitive : mesh.primitives) {
            if (!primitive.material.texturePath) continue;

            auto const & path = *primitive.material.texturePath;
            if (textureBindGroups.contains(path)) continue;

            WGPUTexture texture = loadTexture(app.device(), app.queue(), modelPath.parent_path() / path);
            WGPUTextureView textureView = wgpuTextureCreateView(texture, nullptr);
            textureBindGroups[path] = createTextureBindGroup(app.device(), textureBindGroupLayout, textureView, linearSampler);
            wgpuTextureViewRelease(textureView);
            wgpuTextureRelease(texture);
        }
    }

    std::vector<Model> models;
    for (auto const & mesh : inputModel.meshes) {
        for (auto const & primitive : mesh.primitives) {
            if (!primitive.material.texturePath) continue;

            models.push_back(createModel(app.device(), app.queue(), inputModel, primitive,
                textureBindGroups.at(*primitive.material.texturePath)));
        }
    }

    WGPUTexture depthBuffer = nullptr;
    WGPUTextureView depthBufferView = nullptr;

    auto lastFrameStart = std::chrono::high_resolution_clock::now();
    float time = 0.f;
    float viewAngle = 0.f;
    float cameraDistance = 1.5f;
    float cameraRotation = 0.f;
    float cameraHeight = 1.f;
    bool paused = false;
    std::unordered_set<SDL_Keycode> keydown;

    bool running = true;
    while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            switch (event.type) {
            case SDL_EVENT_QUIT:
                running = false;
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                app.resize(event.window.data1, event.window.data2);
                break;
            case SDL_EVENT_KEY_DOWN:
                if (keydown.insert(event.key.key).second && event.key.key == SDLK_SPACE) {
                    paused = !paused;
                }
                break;
            case SDL_EVENT_KEY_UP:
                keydown.erase(event.key.key);
                break;
            }
        }

        if (!running)
            break;

        std::optional<WGPUSurfaceTexture> surfaceTexture = app.beginFrame();
        if (!surfaceTexture)
            continue;

        if (!depthBuffer || wgpuTextureGetWidth(depthBuffer) != app.width() || wgpuTextureGetHeight(depthBuffer) != app.height()) {
            if (depthBufferView) wgpuTextureViewRelease(depthBufferView);
            if (depthBuffer) wgpuTextureRelease(depthBuffer);

            WGPUTextureDescriptor depthBufferDescriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
            depthBufferDescriptor.usage = WGPUTextureUsage_RenderAttachment;
            depthBufferDescriptor.dimension = WGPUTextureDimension_2D;
            depthBufferDescriptor.size = {(std::uint32_t)app.width(), (std::uint32_t)app.height(), 1};
            depthBufferDescriptor.format = WGPUTextureFormat_Depth24Plus;
            depthBuffer = wgpuDeviceCreateTexture(app.device(), &depthBufferDescriptor);

            WGPUTextureViewDescriptor depthBufferViewDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
            depthBufferViewDescriptor.format = WGPUTextureFormat_Depth24Plus;
            depthBufferViewDescriptor.dimension = WGPUTextureViewDimension_2D;
            depthBufferViewDescriptor.mipLevelCount = 1;
            depthBufferViewDescriptor.arrayLayerCount = 1;
            depthBufferViewDescriptor.aspect = WGPUTextureAspect_DepthOnly;
            depthBufferView = wgpuTextureCreateView(depthBuffer, &depthBufferViewDescriptor);
        }

        auto const now = std::chrono::high_resolution_clock::now();
        float const dt = std::chrono::duration<float>(now - lastFrameStart).count();
        lastFrameStart = now;
        if (!paused)
            time += dt;

        if (keydown.contains(SDLK_UP)) cameraDistance -= 3.f * dt;
        if (keydown.contains(SDLK_DOWN)) cameraDistance += 3.f * dt;
        if (keydown.contains(SDLK_A)) cameraRotation -= 2.f * dt;
        if (keydown.contains(SDLK_D)) cameraRotation += 2.f * dt;
        if (keydown.contains(SDLK_W)) viewAngle += 2.f * dt;
        if (keydown.contains(SDLK_S)) viewAngle -= 2.f * dt;

        math::matrix4f const view = math::translation(math::vector{0.f, 0.f, - cameraDistance})
            * math::rotation_yz(viewAngle)
            * math::rotation_xz(cameraRotation)
            * math::translation(math::vector{0.f, -cameraHeight, 0.f});
        math::matrix4f const projection = math::perspective(std::numbers::pi_v<float> / 2.f,
            app.width() * 1.f / app.height(), 0.1f, 100.f);
        math::matrix4f const inverseView = math::inverse(view).value();
        CameraUniforms const cameraUniforms {
            .viewProjectionTranspose = math::transpose(projection * view),
            .position = math::head<3>(inverseView * math::vector{0.f, 0.f, 0.f, 1.f}),
        };
        wgpuQueueWriteBuffer(app.queue(), cameraUniformBuffer, 0, &cameraUniforms, sizeof(cameraUniforms));

        WGPUTextureView targetView = wgpuTextureCreateView(surfaceTexture->texture, nullptr);
        WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(app.device(), nullptr);

        WGPURenderPassColorAttachment colorAttachment = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        colorAttachment.view = targetView;
        colorAttachment.loadOp = WGPULoadOp_Clear;
        colorAttachment.storeOp = WGPUStoreOp_Store;
        colorAttachment.clearValue = {0.8, 0.8, 1.0, 0.0};

        WGPURenderPassDepthStencilAttachment depthStencilAttachment = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
        depthStencilAttachment.view = depthBufferView;
        depthStencilAttachment.depthLoadOp = WGPULoadOp_Clear;
        depthStencilAttachment.depthStoreOp = WGPUStoreOp_Discard;
        depthStencilAttachment.depthClearValue = 1.f;
        depthStencilAttachment.depthReadOnly = WGPU_FALSE;

        WGPURenderPassDescriptor renderPassDescriptor = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        renderPassDescriptor.colorAttachmentCount = 1;
        renderPassDescriptor.colorAttachments = &colorAttachment;
        renderPassDescriptor.depthStencilAttachment = &depthStencilAttachment;
        WGPURenderPassEncoder renderPass = wgpuCommandEncoderBeginRenderPass(encoder, &renderPassDescriptor);

        wgpuRenderPassEncoderSetBindGroup(renderPass, 0, uniformBindGroup, 0, nullptr);
        Immediates const immediates {
            .modelTranspose = math::matrix4f::identity(),
        };
        auto drawModels = [&](bool transparent) {
            wgpuRenderPassEncoderSetPipeline(renderPass, transparent ? transparentPipeline : opaquePipeline);
            wgpuRenderPassEncoderSetImmediates(renderPass, 0, &immediates, sizeof(immediates));
            for (auto const & model : models) {
                if (model.transparent != transparent) continue;

                wgpuRenderPassEncoderSetBindGroup(renderPass, 1, model.textureBindGroup, 0, nullptr);
                wgpuRenderPassEncoderSetVertexBuffer(renderPass, 0, model.vertexBuffer, 0, WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderSetIndexBuffer(renderPass, model.indexBuffer, model.indexFormat, 0, WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderDrawIndexed(renderPass, model.indexCount, 1, 0, 0, 0);
            }
        };
        drawModels(false);
        drawModels(true);

        wgpuRenderPassEncoderEnd(renderPass);
        wgpuRenderPassEncoderRelease(renderPass);

        WGPUCommandBuffer commandBuffer = wgpuCommandEncoderFinish(encoder, nullptr);
        wgpuCommandEncoderRelease(encoder);

        wgpuQueueSubmit(app.queue(), 1, &commandBuffer);
        wgpuCommandBufferRelease(commandBuffer);
        wgpuSurfacePresent(app.surface());

        wgpuTextureViewRelease(targetView);
        wgpuTextureRelease(surfaceTexture->texture);
    }

    if (depthBufferView) wgpuTextureViewRelease(depthBufferView);
    if (depthBuffer) wgpuTextureRelease(depthBuffer);
    wgpuRenderPipelineRelease(opaquePipeline);
    wgpuRenderPipelineRelease(transparentPipeline);
    for (auto const & [path, bindGroup] : textureBindGroups)
        wgpuBindGroupRelease(bindGroup);
    for (auto const & model : models) {
        wgpuBufferRelease(model.vertexBuffer);
        wgpuBufferRelease(model.indexBuffer);
    }
    wgpuSamplerRelease(linearSampler);
    wgpuBindGroupRelease(uniformBindGroup);
    wgpuBufferRelease(cameraUniformBuffer);
    wgpuBufferRelease(lightsUniformBuffer);
    wgpuShaderModuleRelease(shaderModule);
    wgpuBindGroupLayoutRelease(textureBindGroupLayout);
    wgpuBindGroupLayoutRelease(uniformBindGroupLayout);
} catch (const std::exception & e) {
    std::cerr << "error: " << e.what() << std::endl;
    return EXIT_FAILURE;
}
