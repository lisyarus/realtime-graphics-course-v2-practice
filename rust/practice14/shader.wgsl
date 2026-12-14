struct CameraUniforms {
    viewProjection: mat4x4f,
}

struct LightsUniforms {
    lightDirection: vec3f,
}

struct Immediates {
    model: mat4x4f,
}

struct VertexIn {
    @location(0) position: vec3f,
    @location(1) normal: vec3f,
    @location(2) texcoord: vec2f,
}

struct VertexOut {
    @builtin(position) clipPosition: vec4f,
    @location(0) normal: vec3f,
    @location(1) texcoord: vec2f,
}

@group(0) @binding(0) var<uniform> camera: CameraUniforms;
@group(0) @binding(1) var<uniform> lights: LightsUniforms;
@group(1) @binding(0) var albedoTexture: texture_2d<f32>;
@group(1) @binding(1) var linearSampler: sampler;
var<immediate> immediates: Immediates;

@vertex
fn vertexMain(in: VertexIn) -> VertexOut {
    return VertexOut(
        camera.viewProjection * immediates.model * vec4f(in.position, 1.0),
        (immediates.model * vec4f(in.normal, 0.0)).xyz,
        in.texcoord
    );
}

@fragment
fn fragmentMain(in: VertexOut) -> @location(0) vec4f {
    let albedoColor = textureSample(albedoTexture, linearSampler, in.texcoord);
    let ambient = 0.4;
    let diffuse = max(0.0, dot(normalize(in.normal), lights.lightDirection));
    return vec4f(albedoColor.rgb * (ambient + diffuse), 1.0);
}
