#version 450

layout (location = 0) in vec3 v_position;

layout (binding = 0, std140) uniform ShadowUniforms {
    mat4 light_view_projection;
};

layout (binding = 1, std140) uniform ModelUniforms {
    mat4 model;
    vec3 albedo_color;
    float _pad0;
    vec3 specular_color;
    float shininess;
};

void main() {
    gl_Position = light_view_projection * model * vec4(v_position, 1.0);
}
