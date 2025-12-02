#version 450

layout (location = 0) in vec3 f_position;
layout (location = 1) in vec3 f_normal;
layout (location = 2) in vec2 f_uv;

layout (location = 0) out vec4 final_color;

struct PointLight {
    vec3 position;
    float _pad0;
    vec3 color;
    float intensity;
};

struct DirectionalLight {
    vec3 direction;
    float _pad0;
    vec3 color;
    float intensity;
};

layout (binding = 1, std140) uniform ModelUniforms {
    mat4 model;
    vec3 albedo_color;
    float _pad0;
    vec3 specular_color;
    float shininess;
};

layout (binding = 2, std140) uniform LightingUniforms {
    vec3 ambient_color;
    float ambient_intensity;
    DirectionalLight directional;
    vec3 view_position;
    float _pad1;
    int num_point_lights;
    int _pad2;
    int _pad3;
    int _pad4;
};

layout (binding = 3, std430) readonly buffer PointLightsBuffer {
    PointLight point_lights[];
};

layout (binding = 4) uniform sampler2D albedo_texture;

// Функция расчета освещения по модели Блинн-Фонга
vec3 calculateBlinnPhong(vec3 light_dir, vec3 light_color, float light_intensity,
                          vec3 normal, vec3 view_dir, vec3 diffuse_color,
                          vec3 spec_color, float shine) {
    // Диффузная составляющая
    float diff = max(dot(normal, light_dir), 0.0);
    vec3 diffuse = diff * light_color * diffuse_color * light_intensity;

    // Specular составляющая (Blinn-Phong)
    vec3 halfway_dir = normalize(light_dir + view_dir);
    float spec = pow(max(dot(normal, halfway_dir), 0.0), shine);
    vec3 specular = spec * light_color * spec_color * light_intensity;

    return diffuse + specular;
}

void main() {
    vec3 normal = normalize(f_normal);
    vec3 view_dir = normalize(view_position - f_position);

    // НОВОЕ: сэмплируем текстуру
    vec3 texture_color = texture(albedo_texture, f_uv).rgb;
    vec3 base_color = texture_color * albedo_color;

        // Рассеянное освещение (Ambient)
    vec3 ambient = ambient_color * ambient_intensity * base_color;

    // Направленное освещение (Directional)
    vec3 dir_light_dir = normalize(-directional.direction);
    vec3 directional_result = calculateBlinnPhong(
        dir_light_dir,
        directional.color,
        directional.intensity,
        normal,
        view_dir,
        base_color,
        specular_color,
        shininess
    );

    // Точечные источники света (Point Lights) с затуханием по закону обратных квадратов
    vec3 point_lights_result = vec3(0.0);
    for (int i = 0; i < num_point_lights; ++i) {
        vec3 light_vec = point_lights[i].position - f_position;
        float distance = length(light_vec);
        vec3 point_light_dir = normalize(light_vec);

        // Затухание по закону обратных квадратов: I = I0 / (distance^2)
        float attenuation = point_lights[i].intensity / (distance * distance);

        vec3 point_result = calculateBlinnPhong(
            point_light_dir,
            point_lights[i].color,
            attenuation,
            normal,
            view_dir,
            base_color,
            specular_color,
            shininess
        );

        point_lights_result += point_result;
    }

    // Итоговый цвет
    vec3 result = ambient + directional_result + point_lights_result;

    final_color = vec4(result, 1.0);
}
