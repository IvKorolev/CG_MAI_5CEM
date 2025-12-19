#include <cstdint>
#include <climits>
#include <cstring>
#include <vector>
#include <iostream>
#include <fstream>
#include <cmath>
#include <veekay/veekay.hpp>

#include <vulkan/vulkan_core.h>
#include <imgui.h>
#include <lodepng.h>

namespace {

constexpr uint32_t max_models = 1024;

struct Vertex {
	veekay::vec3 position;
	veekay::vec3 normal;
	veekay::vec2 uv;
	// NOTE: You can add more attributes
};

struct SceneUniforms {
	veekay::mat4 view_projection;
};

struct ModelUniforms {
	veekay::mat4 model;
	veekay::vec3 albedo_color;
	float _pad0;
	veekay::vec3 specular_color;
	float shininess;
};

struct PointLight {
    veekay::vec3 position;
    float _pad0;
    veekay::vec3 color;
    float intensity;
};

struct DirectionalLight {
    veekay::vec3 direction;
    float _pad0;
    veekay::vec3 color;
    float intensity;
};

struct LightingUniforms {
    veekay::vec3 ambient_color;
    float ambient_intensity;
    DirectionalLight directional;
    veekay::vec3 view_position;
    float _pad1;
    int num_point_lights;
    int _pad2;
    int _pad3;
    int _pad4;
};

struct ShadowUniforms {
    veekay::mat4 light_view_projection;
};

struct MaterialProperties {
    veekay::vec3 specular_color;
    float shininess;
};

struct Mesh {
	veekay::graphics::Buffer* vertex_buffer;
	veekay::graphics::Buffer* index_buffer;
	uint32_t indices;
};

struct Transform {
	veekay::vec3 position = {};
	veekay::vec3 scale = {1.0f, 1.0f, 1.0f};
	veekay::vec3 rotation = {};

	// NOTE: Model matrix (translation, rotation and scaling)
	veekay::mat4 matrix() const;
};

struct Model {
	Mesh mesh;
	Transform transform;
	veekay::vec3 albedo_color;
	MaterialProperties material;
	size_t material_index = 0;
};

struct Camera {
	constexpr static float default_fov = 60.0f;
	constexpr static float default_near_plane = 0.01f;
	constexpr static float default_far_plane = 100.0f;

	veekay::vec3 position = {};
	veekay::vec3 rotation = {};

	float fov = default_fov;
	float near_plane = default_near_plane;
	float far_plane = default_far_plane;

	// NOTE: View matrix of camera (inverse of a transform)
	veekay::mat4 view() const;

	// NOTE: View and projection composition
	veekay::mat4 view_projection(float aspect_ratio) const;
};

// NOTE: Scene objects
inline namespace {
	Camera camera{
		.position = {0.0f, 0.0f, -7.0f},
		.rotation = {0.0f, -90.0f, 0.0f}
	};

	std::vector<Model> models;

	LightingUniforms lighting_uniforms = {
		.ambient_color = {0.15f, 0.15f, 0.15f},
		.ambient_intensity = 1.0f,
		.directional = {
			.direction = {0.0f, -1.0f, 0.7f},
			.color = {1.0f, 1.0f, 1.0f},
			.intensity = 0.5f
		},
		.view_position = {0.0f, 0.0f, 0.0f},
		.num_point_lights = 0
	};

	std::vector<PointLight> point_lights = {
		{
			.position = {-2.0f, -1.0f, 0.0f},
			.color = {1.0f, 0.0f, 0.0f},
			.intensity = 8.0f
		},
		{
			.position = {2.0f, 1.5f, 0.0f},
			.color = {0.0f, 1.0f, 0.0f},
			.intensity = 8.0f
		},
		{
			.position = {0.0f, 1.5f, 2.0f},
			.color = {0.0f, 0.0f, 1.0f},
			.intensity = 8.0f
		}
	};

}

// NOTE: Vulkan objects
inline namespace {
	VkShaderModule vertex_shader_module;
	VkShaderModule fragment_shader_module;

	VkDescriptorPool descriptor_pool;
	VkDescriptorSetLayout descriptor_set_layout;
	std::vector<VkDescriptorSet> descriptor_sets;

	VkPipelineLayout pipeline_layout;
	VkPipeline pipeline;

	veekay::graphics::Buffer* scene_uniforms_buffer;
	veekay::graphics::Buffer* model_uniforms_buffer;

	veekay::graphics::Buffer* lighting_uniforms_buffer;
	veekay::graphics::Buffer* point_lights_buffer;


	Mesh plane_mesh;
	Mesh cube_mesh;
	Mesh wall_mesh;

	veekay::graphics::Texture* missing_texture;
	VkSampler missing_texture_sampler;

	std::vector<veekay::graphics::Texture*> textures;
	std::vector<VkSampler> texture_samplers;

	// Shadow mapping resources
	constexpr uint32_t SHADOW_MAP_SIZE = 4096;
	veekay::graphics::DepthTexture* shadow_map;
	VkSampler shadow_sampler;
	VkShaderModule shadow_vertex_shader;
	VkDescriptorSetLayout shadow_descriptor_layout;
	VkDescriptorSet shadow_descriptor_set;
	VkPipelineLayout shadow_pipeline_layout;
	VkPipeline shadow_pipeline;
	// Dynamic Rendering function pointers
	PFN_vkCmdBeginRenderingKHR vkCmdBeginRenderingKHR = nullptr;
	PFN_vkCmdEndRenderingKHR vkCmdEndRenderingKHR = nullptr;
	veekay::graphics::Buffer* shadow_uniforms_buffer;
}

float toRadians(float degrees) {
	return degrees * float(M_PI) / 180.0f;
}

veekay::mat4 Transform::matrix() const {
	// TODO: Scaling and rotation

	auto t = veekay::mat4::translation(position);
	auto rx = veekay::mat4::rotation({1.0f, 0.0f, 0.0f}, toRadians(rotation.x));
	auto ry = veekay::mat4::rotation({0.0f, 1.0f, 0.0f}, toRadians(rotation.y));
	auto rz = veekay::mat4::rotation({0.0f, 0.0f, 1.0f}, toRadians(rotation.z));
	auto s = veekay::mat4::scaling(scale);
	return t * ry * rx * rz * s;
}

veekay::mat4 Camera::view() const {
    veekay::vec3 front;
    front.x = cos(toRadians(rotation.y)) * cos(toRadians(rotation.x));
    front.y = sin(toRadians(rotation.x));
    front.z = sin(toRadians(rotation.y)) * cos(toRadians(rotation.x));
    front = veekay::vec3::normalized(front);

    return veekay::mat4::lookAt(position, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
}

veekay::mat4 Camera::view_projection(float aspect_ratio) const {
	auto projection = veekay::mat4::projection(fov, aspect_ratio, near_plane, far_plane);

	return view() * projection;
}

// NOTE: Loads shader byte code from file
// NOTE: Your shaders are compiled via CMake with this code too, look it up
VkShaderModule loadShaderModule(const char* path) {
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	size_t size = file.tellg();
	std::vector<uint32_t> buffer(size / sizeof(uint32_t));
	file.seekg(0);
	file.read(reinterpret_cast<char*>(buffer.data()), size);
	file.close();

	VkShaderModuleCreateInfo info{
		.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		.codeSize = size,
		.pCode = buffer.data(),
	};

	VkShaderModule result;
	if (vkCreateShaderModule(veekay::app.vk_device, &
	                         info, nullptr, &result) != VK_SUCCESS) {
		return nullptr;
	}

	return result;
}

veekay::graphics::Texture* loadTextureFromFile(VkCommandBuffer cmd, const char* filepath) {
	std::vector<unsigned char> image_data;
	unsigned width, height;

	unsigned error = lodepng::decode(image_data, width, height, filepath);

	if (error) {
		std::cerr << "Failed to load texture from " << filepath << ": "
				  << lodepng_error_text(error) << "\n";
		return nullptr;
	}
	return new veekay::graphics::Texture(cmd, width, height, VK_FORMAT_R8G8B8A8_UNORM, image_data.data());
}

VkSampler createTextureSampler(VkDevice device, VkFilter filter, VkSamplerAddressMode addressMode) {
	VkSamplerCreateInfo sampler_info{
		.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.magFilter = filter,
		.minFilter = filter,
		.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
		.addressModeU = addressMode,
		.addressModeV = addressMode,
		.addressModeW = addressMode,
		.mipLodBias = 0.0f,
		.anisotropyEnable = VK_TRUE,
		.maxAnisotropy = 16.0f,
		.minLod = 0.0f,
		.maxLod = VK_LOD_CLAMP_NONE,
	};

	VkSampler sampler;
	if (vkCreateSampler(device, &sampler_info, nullptr, &sampler) != VK_SUCCESS) {
		std::cerr << "Failed to create texture sampler\n";
		return VK_NULL_HANDLE;
	}

	return sampler;
}

void initialize(VkCommandBuffer cmd) {
	VkDevice& device = veekay::app.vk_device;
	VkPhysicalDevice& physical_device = veekay::app.vk_physical_device;

	// ЗАГРУЗКА DYNAMIC RENDERING
	vkCmdBeginRenderingKHR = reinterpret_cast<PFN_vkCmdBeginRenderingKHR>(
		vkGetDeviceProcAddr(device, "vkCmdBeginRendering")
	);
	vkCmdEndRenderingKHR = reinterpret_cast<PFN_vkCmdEndRenderingKHR>(
		vkGetDeviceProcAddr(device, "vkCmdEndRendering")
	);

	if (!vkCmdBeginRenderingKHR || !vkCmdEndRenderingKHR) {
		std::cerr << "Failed to load dynamic rendering functions!" << std::endl;
		veekay::app.running = false;
		return;
	}

	// NOTE: This texture and sampler is used when texture could not be loaded
	{
		VkSamplerCreateInfo info{
			.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
			.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		};

		if (vkCreateSampler(device, &info, nullptr, &missing_texture_sampler) != VK_SUCCESS) {
			std::cerr << "Failed to create Vulkan texture sampler\n";
			veekay::app.running = false;
			return;
		}

		uint32_t pixels[] = {
			0xff000000, 0xffff00ff,
			0xffff00ff, 0xff000000,
		};

		missing_texture = new veekay::graphics::Texture(cmd, 2, 2,
		                                                VK_FORMAT_B8G8R8A8_UNORM,
		                                                pixels);

		{
			const char* texture_paths[] = {
				"D:/ClionProjects/veekay/testbed/texture.png",
				"D:/ClionProjects/veekay/testbed/texture2.png",
				"D:/ClionProjects/veekay/testbed/texture3.png",
				"D:/ClionProjects/veekay/testbed/texture4.png"
			};

			const size_t num_materials = sizeof(texture_paths) / sizeof(texture_paths[0]);

			textures.reserve(num_materials);
			texture_samplers.reserve(num_materials);

			for (size_t i = 0; i < num_materials; ++i) {
				veekay::graphics::Texture* loaded_texture = loadTextureFromFile(cmd, texture_paths[i]);

				if (loaded_texture) {
					VkSampler sampler = createTextureSampler(
						device,
						VK_FILTER_LINEAR,
						VK_SAMPLER_ADDRESS_MODE_REPEAT
					);


					if (sampler == VK_NULL_HANDLE) {
						veekay::app.running = false;
						return;
					}

					textures.push_back(loaded_texture);
					texture_samplers.push_back(sampler);
				} else {
					std::cout << "Using missing_texture for material " << i << "\n";
					textures.push_back(missing_texture);
					texture_samplers.push_back(missing_texture_sampler);
				}
			}

			if (textures.empty()) {
				std::cout << "No textures loaded, using default material\n";
				textures.push_back(missing_texture);
				texture_samplers.push_back(missing_texture_sampler);
			}

			std::cout << "Created " << textures.size() << " materials\n";
		}

	}

	// === SHADOW MAP INITIALIZATION ===
	shadow_map = new veekay::graphics::DepthTexture(SHADOW_MAP_SIZE, SHADOW_MAP_SIZE);

	// Create shadow sampler with comparison
	VkSamplerCreateInfo shadow_sampler_info{
		.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.magFilter = VK_FILTER_LINEAR,
		.minFilter = VK_FILTER_LINEAR,
		.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
		.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
		.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
		.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
		.compareEnable = VK_TRUE,
		.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL,
		.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
	};

	if (vkCreateSampler(device, &shadow_sampler_info, nullptr, &shadow_sampler) != VK_SUCCESS) {
		std::cerr << "Failed to create shadow sampler\n";
		veekay::app.running = false;
		return;
	}

	// Load shadow shaders
	shadow_vertex_shader = loadShaderModule("./shaders/shadow.vert.spv");

	if (!shadow_vertex_shader) {
		std::cerr << "Failed to load shadow shaders\n";
		veekay::app.running = false;
		return;
	}

	// Create shadow uniform buffer
	shadow_uniforms_buffer = new veekay::graphics::Buffer(
		sizeof(ShadowUniforms),
		nullptr,
		VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
	);

	{ // NOTE: Build graphics pipeline
		vertex_shader_module = loadShaderModule("./shaders/shader.vert.spv");
		if (!vertex_shader_module) {
			std::cerr << "Failed to load Vulkan vertex shader from file\n";
			veekay::app.running = false;
			return;
		}

		fragment_shader_module = loadShaderModule("./shaders/shader.frag.spv");
		if (!fragment_shader_module) {
			std::cerr << "Failed to load Vulkan fragment shader from file\n";
			veekay::app.running = false;
			return;
		}

		VkPipelineShaderStageCreateInfo stage_infos[2];

		// NOTE: Vertex shader stage
		stage_infos[0] = VkPipelineShaderStageCreateInfo{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			.stage = VK_SHADER_STAGE_VERTEX_BIT,
			.module = vertex_shader_module,
			.pName = "main",
		};

		// NOTE: Fragment shader stage
		stage_infos[1] = VkPipelineShaderStageCreateInfo{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			.stage = VK_SHADER_STAGE_FRAGMENT_BIT,
			.module = fragment_shader_module,
			.pName = "main",
		};

		// NOTE: How many bytes does a vertex take?
		VkVertexInputBindingDescription buffer_binding{
			.binding = 0,
			.stride = sizeof(Vertex),
			.inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
		};

		// NOTE: Declare vertex attributes
		VkVertexInputAttributeDescription attributes[] = {
			{
				.location = 0, // NOTE: First attribute
				.binding = 0, // NOTE: First vertex buffer
				.format = VK_FORMAT_R32G32B32_SFLOAT, // NOTE: 3-component vector of floats
				.offset = offsetof(Vertex, position), // NOTE: Offset of "position" field in a Vertex struct
			},
			{
				.location = 1,
				.binding = 0,
				.format = VK_FORMAT_R32G32B32_SFLOAT,
				.offset = offsetof(Vertex, normal),
			},
			{
				.location = 2,
				.binding = 0,
				.format = VK_FORMAT_R32G32_SFLOAT,
				.offset = offsetof(Vertex, uv),
			},
		};

		// NOTE: Describe inputs
		VkPipelineVertexInputStateCreateInfo input_state_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
			.vertexBindingDescriptionCount = 1,
			.pVertexBindingDescriptions = &buffer_binding,
			.vertexAttributeDescriptionCount = sizeof(attributes) / sizeof(attributes[0]),
			.pVertexAttributeDescriptions = attributes,
		};

		// NOTE: Every three vertices make up a triangle,
		//       so our vertex buffer contains a "list of triangles"
		VkPipelineInputAssemblyStateCreateInfo assembly_state_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
			.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
		};

		// NOTE: Declare clockwise triangle order as front-facing
		//       Discard triangles that are facing away
		//       Fill triangles, don't draw lines instaed
		VkPipelineRasterizationStateCreateInfo raster_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
			.polygonMode = VK_POLYGON_MODE_FILL,
			.cullMode = VK_CULL_MODE_BACK_BIT,
			.frontFace = VK_FRONT_FACE_CLOCKWISE,
			.lineWidth = 1.0f,
		};

		// NOTE: Use 1 sample per pixel
		VkPipelineMultisampleStateCreateInfo sample_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
			.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
			.sampleShadingEnable = false,
			.minSampleShading = 1.0f,
		};

		VkViewport viewport{
			.x = 0.0f,
			.y = 0.0f,
			.width = static_cast<float>(veekay::app.window_width),
			.height = static_cast<float>(veekay::app.window_height),
			.minDepth = 0.0f,
			.maxDepth = 1.0f,
		};

		VkRect2D scissor{
			.offset = {0, 0},
			.extent = {veekay::app.window_width, veekay::app.window_height},
		};

		// NOTE: Let rasterizer draw on the entire window
		VkPipelineViewportStateCreateInfo viewport_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,

			.viewportCount = 1,
			.pViewports = &viewport,

			.scissorCount = 1,
			.pScissors = &scissor,
		};

		// NOTE: Let rasterizer perform depth-testing and overwrite depth values on condition pass
		VkPipelineDepthStencilStateCreateInfo depth_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
			.depthTestEnable = true,
			.depthWriteEnable = true,
			.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL,
		};

		// NOTE: Let fragment shader write all the color channels
		VkPipelineColorBlendAttachmentState attachment_info{
			.colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
			                  VK_COLOR_COMPONENT_G_BIT |
			                  VK_COLOR_COMPONENT_B_BIT |
			                  VK_COLOR_COMPONENT_A_BIT,
		};

		// NOTE: Let rasterizer just copy resulting pixels onto a buffer, don't blend
		VkPipelineColorBlendStateCreateInfo blend_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,

			.logicOpEnable = false,
			.logicOp = VK_LOGIC_OP_COPY,

			.attachmentCount = 1,
			.pAttachments = &attachment_info
		};

		{
			VkDescriptorPoolSize pools[] = {
				{
					.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
					.descriptorCount = 32,
				},
				{
					.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
					.descriptorCount = 16,
				},
				{
					.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
					.descriptorCount = 16,
				},
				{
					.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
					.descriptorCount = 32,
				}
			};
			
			VkDescriptorPoolCreateInfo info{
				.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
				.maxSets = 32,
				.poolSizeCount = sizeof(pools) / sizeof(pools[0]),
				.pPoolSizes = pools,
			};

			if (vkCreateDescriptorPool(device, &info, nullptr,
			                           &descriptor_pool) != VK_SUCCESS) {
				std::cerr << "Failed to create Vulkan descriptor pool\n";
				veekay::app.running = false;
				return;
			}
		}

		// NOTE: Descriptor set layout specification
		{
			VkDescriptorSetLayoutBinding bindings[] = {
				{
					.binding = 0,
					.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
				},
				{
					.binding = 1,
					.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
				},
				{
					.binding = 2,
					.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
				},
				{
					.binding = 3,
					.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
				},
				{
					.binding = 4,
					.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
				},
				{
					.binding = 5,
					.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
				},
				{
					.binding = 6,
					.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
					.descriptorCount = 1,
					.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
				},
			};

			VkDescriptorSetLayoutCreateInfo info{
				.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
				.bindingCount = sizeof(bindings) / sizeof(bindings[0]),
				.pBindings = bindings,
			};

			if (vkCreateDescriptorSetLayout(device, &info, nullptr,
			                                &descriptor_set_layout) != VK_SUCCESS) {
				std::cerr << "Failed to create Vulkan descriptor set layout\n";
				veekay::app.running = false;
				return;
			}
		}

		{
			const size_t num_materials = textures.size();
			descriptor_sets.resize(num_materials);

			std::vector<VkDescriptorSetLayout> layouts(num_materials, descriptor_set_layout);

			VkDescriptorSetAllocateInfo info{
				.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
				.descriptorPool = descriptor_pool,
				.descriptorSetCount = static_cast<uint32_t>(num_materials),
				.pSetLayouts = layouts.data(),
			};

			if (vkAllocateDescriptorSets(device, &info, descriptor_sets.data()) != VK_SUCCESS) {
				std::cerr << "Failed to create Vulkan descriptor sets\n";
				veekay::app.running = false;
				return;
			}
		}

		// NOTE: Declare external data sources, only push constants this time
		VkPipelineLayoutCreateInfo layout_info{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
			.setLayoutCount = 1,
			.pSetLayouts = &descriptor_set_layout,
		};

		// NOTE: Create pipeline layout
		if (vkCreatePipelineLayout(device, &layout_info,
		                           nullptr, &pipeline_layout) != VK_SUCCESS) {
			std::cerr << "Failed to create Vulkan pipeline layout\n";
			veekay::app.running = false;
			return;
		}
		
		VkGraphicsPipelineCreateInfo info{
			.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
			.stageCount = 2,
			.pStages = stage_infos,
			.pVertexInputState = &input_state_info,
			.pInputAssemblyState = &assembly_state_info,
			.pViewportState = &viewport_info,
			.pRasterizationState = &raster_info,
			.pMultisampleState = &sample_info,
			.pDepthStencilState = &depth_info,
			.pColorBlendState = &blend_info,
			.layout = pipeline_layout,
			.renderPass = veekay::app.vk_render_pass,
		};

		// NOTE: Create graphics pipeline
		if (vkCreateGraphicsPipelines(device, nullptr,
		                              1, &info, nullptr, &pipeline) != VK_SUCCESS) {
			std::cerr << "Failed to create Vulkan pipeline\n";
			veekay::app.running = false;
			return;
		}
	}

	scene_uniforms_buffer = new veekay::graphics::Buffer(
		sizeof(SceneUniforms),
		nullptr,
		VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);

	model_uniforms_buffer = new veekay::graphics::Buffer(
		max_models * veekay::graphics::Buffer::structureAlignment(sizeof(ModelUniforms)),
		nullptr,
		VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);

	lighting_uniforms_buffer = new veekay::graphics::Buffer(
	sizeof(LightingUniforms),
		nullptr,
		VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);

	point_lights_buffer = new veekay::graphics::Buffer(
		sizeof(PointLight) * 10,  // Максимум 10 точечных источников
		nullptr,
		VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);


	{
		VkDescriptorBufferInfo buffer_infos[] = {
			{
				.buffer = scene_uniforms_buffer->buffer,
				.offset = 0,
				.range = sizeof(SceneUniforms),
			},
			{
				.buffer = model_uniforms_buffer->buffer,
				.offset = 0,
				.range = sizeof(ModelUniforms),
			},
			{
				.buffer = lighting_uniforms_buffer->buffer,
				.offset = 0,
				.range = sizeof(LightingUniforms),
			},
			{
				.buffer = point_lights_buffer->buffer,
				.offset = 0,
				.range = sizeof(PointLight) * 10,
			},
		};

		for (size_t mat_idx = 0; mat_idx < descriptor_sets.size(); ++mat_idx) {
		    VkDescriptorImageInfo image_info{
		        .sampler = texture_samplers[mat_idx],
		        .imageView = textures[mat_idx]->view,
		        .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		    };

			VkDescriptorImageInfo shadow_image_info{
				.sampler = shadow_sampler,
				.imageView = shadow_map->view,
				.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
			};

			VkDescriptorBufferInfo shadow_uniform_info{
				.buffer = shadow_uniforms_buffer->buffer,
				.offset = 0,
				.range = sizeof(ShadowUniforms),
			};

		    VkWriteDescriptorSet write_infos[] = {
		        {
		            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		            .dstSet = descriptor_sets[mat_idx],
		            .dstBinding = 0,
		            .dstArrayElement = 0,
		            .descriptorCount = 1,
		            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
		            .pBufferInfo = &buffer_infos[0],
		        },
		        {
		            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		            .dstSet = descriptor_sets[mat_idx],
		            .dstBinding = 1,
		            .dstArrayElement = 0,
		            .descriptorCount = 1,
		            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
		            .pBufferInfo = &buffer_infos[1],
		        },
		        {
		            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		            .dstSet = descriptor_sets[mat_idx],
		            .dstBinding = 2,
		            .dstArrayElement = 0,
		            .descriptorCount = 1,
		            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
		            .pBufferInfo = &buffer_infos[2],
		        },
		        {
		            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		            .dstSet = descriptor_sets[mat_idx],
		            .dstBinding = 3,
		            .dstArrayElement = 0,
		            .descriptorCount = 1,
		            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		            .pBufferInfo = &buffer_infos[3],
		        },
		        {
		            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		            .dstSet = descriptor_sets[mat_idx],
		            .dstBinding = 4,
		            .dstArrayElement = 0,
		            .descriptorCount = 1,
		            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		            .pImageInfo = &image_info,
		        },
				{
					.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
					.dstSet = descriptor_sets[mat_idx],
					.dstBinding = 5,
					.descriptorCount = 1,
					.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
					.pImageInfo = &shadow_image_info,
				},
				{
					.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
					.dstSet = descriptor_sets[mat_idx],
					.dstBinding = 6,
					.descriptorCount = 1,
					.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
					.pBufferInfo = &shadow_uniform_info,
				},
		    };

		    vkUpdateDescriptorSets(device, sizeof(write_infos) / sizeof(write_infos[0]),
		        write_infos, 0, nullptr);
		}

		// SHADOW PIPELINE SETUP
		{
		    // Shadow descriptor layout
		    VkDescriptorSetLayoutBinding shadow_bindings[] = {
		        {
		            .binding = 0,
		            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
		            .descriptorCount = 1,
		            .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
		        },
		        {
		            .binding = 1,
		            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
		            .descriptorCount = 1,
		            .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
		        },
		    };

		    VkDescriptorSetLayoutCreateInfo shadow_layout_info{
		        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		        .bindingCount = 2,
		        .pBindings = shadow_bindings,
		    };

		    if (vkCreateDescriptorSetLayout(device, &shadow_layout_info, nullptr,
		                                    &shadow_descriptor_layout) != VK_SUCCESS) {
		        std::cerr << "Failed to create shadow descriptor layout\n";
		        veekay::app.running = false;
		        return;
		    }

		    // Allocate shadow descriptor set
		    VkDescriptorSetAllocateInfo shadow_alloc_info{
		        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		        .descriptorPool = descriptor_pool,
		        .descriptorSetCount = 1,
		        .pSetLayouts = &shadow_descriptor_layout,
		    };

		    if (vkAllocateDescriptorSets(device, &shadow_alloc_info, &shadow_descriptor_set) != VK_SUCCESS) {
		        std::cerr << "Failed to allocate shadow descriptor set\n";
		        veekay::app.running = false;
		        return;
		    }

		    // Update shadow descriptor set
		    VkDescriptorBufferInfo shadow_buffer_info{
		        .buffer = shadow_uniforms_buffer->buffer,
		        .offset = 0,
		        .range = sizeof(ShadowUniforms),
		    };

		    VkDescriptorBufferInfo model_buffer_info{
		        .buffer = model_uniforms_buffer->buffer,
		        .offset = 0,
		        .range = sizeof(ModelUniforms),
		    };

		    VkWriteDescriptorSet shadow_writes[] = {
		        {
		            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		            .dstSet = shadow_descriptor_set,
		            .dstBinding = 0,
		            .descriptorCount = 1,
		            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
		            .pBufferInfo = &shadow_buffer_info,
		        },
		        {
		            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		            .dstSet = shadow_descriptor_set,
		            .dstBinding = 1,
		            .descriptorCount = 1,
		            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
		            .pBufferInfo = &model_buffer_info,
		        },
		    };

		    vkUpdateDescriptorSets(device, 2, shadow_writes, 0, nullptr);

		    // Shadow pipeline layout
		    VkPipelineLayoutCreateInfo shadow_pipeline_layout_info{
		        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		        .setLayoutCount = 1,
		        .pSetLayouts = &shadow_descriptor_layout,
		    };

		    if (vkCreatePipelineLayout(device, &shadow_pipeline_layout_info, nullptr,
		                               &shadow_pipeline_layout) != VK_SUCCESS) {
		        std::cerr << "Failed to create shadow pipeline layout\n";
		        veekay::app.running = false;
		        return;
		    }

		    // Shadow pipeline
		    VkPipelineShaderStageCreateInfo shadow_stages[] = {
		        {
		            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		            .stage = VK_SHADER_STAGE_VERTEX_BIT,
		            .module = shadow_vertex_shader,
		            .pName = "main",
		        },
		    };

		    VkVertexInputBindingDescription shadow_binding{
		        .binding = 0,
		        .stride = sizeof(Vertex),
		        .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
		    };

		    VkVertexInputAttributeDescription shadow_attribute{
		        .location = 0,
		        .binding = 0,
		        .format = VK_FORMAT_R32G32B32_SFLOAT,
		        .offset = offsetof(Vertex, position),
		    };

		    VkPipelineVertexInputStateCreateInfo shadow_input_info{
		        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
		        .vertexBindingDescriptionCount = 1,
		        .pVertexBindingDescriptions = &shadow_binding,
		        .vertexAttributeDescriptionCount = 1,
		        .pVertexAttributeDescriptions = &shadow_attribute,
		    };

		    VkPipelineInputAssemblyStateCreateInfo shadow_assembly{
		        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
		        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
		    };

		    VkViewport shadow_viewport{
		        .x = 0.0f,
		        .y = 0.0f,
		        .width = static_cast<float>(SHADOW_MAP_SIZE),
		        .height = static_cast<float>(SHADOW_MAP_SIZE),
		        .minDepth = 0.0f,
		        .maxDepth = 1.0f,
		    };

		    VkRect2D shadow_scissor{
		        .offset = {0, 0},
		        .extent = {SHADOW_MAP_SIZE, SHADOW_MAP_SIZE},
		    };

		    VkPipelineViewportStateCreateInfo shadow_viewport_info{
		        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
		        .viewportCount = 1,
		        .pViewports = &shadow_viewport,
		        .scissorCount = 1,
		        .pScissors = &shadow_scissor,
		    };

		    VkPipelineRasterizationStateCreateInfo shadow_raster{
		        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
		        .polygonMode = VK_POLYGON_MODE_FILL,
		        .cullMode = VK_CULL_MODE_FRONT_BIT,
		        .frontFace = VK_FRONT_FACE_CLOCKWISE,
		        .depthBiasEnable = VK_TRUE,
		        .depthBiasConstantFactor = 1.25f,
		        .depthBiasClamp = 0.0f,
		        .depthBiasSlopeFactor = 1.75f,
		        .lineWidth = 1.0f,
		    };

		    VkPipelineMultisampleStateCreateInfo shadow_multisample{
		        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
		        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
		    };

		    VkPipelineDepthStencilStateCreateInfo shadow_depth{
		        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
		        .depthTestEnable = VK_TRUE,
		        .depthWriteEnable = VK_TRUE,
		        .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL,
		    };

		    VkPipelineColorBlendStateCreateInfo shadow_blend{
		        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
		        .attachmentCount = 0,
		    };

			//ФОРМАТ ДЛЯ DYNAMIC RENDERING
			VkPipelineRenderingCreateInfoKHR shadow_rendering_info{
				.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
				.colorAttachmentCount = 0,
				.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT,
			};

		    VkGraphicsPipelineCreateInfo shadow_pipeline_info{
		        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
		    	.pNext = &shadow_rendering_info,
		    	.stageCount = 1,
		        .pStages = shadow_stages,
		        .pVertexInputState = &shadow_input_info,
		        .pInputAssemblyState = &shadow_assembly,
		        .pViewportState = &shadow_viewport_info,
		        .pRasterizationState = &shadow_raster,
		        .pMultisampleState = &shadow_multisample,
		        .pDepthStencilState = &shadow_depth,
		        .pColorBlendState = &shadow_blend,
		        .layout = shadow_pipeline_layout,
		    };

		    if (vkCreateGraphicsPipelines(device, nullptr, 1, &shadow_pipeline_info,
		                                  nullptr, &shadow_pipeline) != VK_SUCCESS) {
		        std::cerr << "Failed to create shadow pipeline\n";
		        veekay::app.running = false;
		        return;
		    }
		}

	}

	// NOTE: Plane mesh initialization
	{
		// (v0)------(v1)
		//  |  \       |
		//  |   `--,   |
		//  |       \  |
		// (v3)------(v2)
		std::vector<Vertex> vertices = {
			{{-5.0f, 0.0f, 5.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}},
			{{5.0f, 0.0f, 5.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}},
			{{5.0f, 0.0f, -5.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}},
			{{-5.0f, 0.0f, -5.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f}},
		};

		std::vector<uint32_t> indices = {
			0, 1, 2, 2, 3, 0
		};

		plane_mesh.vertex_buffer = new veekay::graphics::Buffer(
			vertices.size() * sizeof(Vertex), vertices.data(),
			VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);

		plane_mesh.index_buffer = new veekay::graphics::Buffer(
			indices.size() * sizeof(uint32_t), indices.data(),
			VK_BUFFER_USAGE_INDEX_BUFFER_BIT);

		plane_mesh.indices = uint32_t(indices.size());
	}

	// Wall mesh
	{
		std::vector<Vertex> vertices = {
			{{-5.0f, -3.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}},  // Левый нижний
		   {{5.0f, -3.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}},   // Правый нижний
		   {{5.0f, 3.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}},    // Правый верхний
		   {{-5.0f, 3.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}}   // Левый верхний
		};

		std::vector<uint32_t> indices = {
			0, 1, 2, 2, 3, 0
		};

		wall_mesh.vertex_buffer = new veekay::graphics::Buffer(
			vertices.size() * sizeof(Vertex), vertices.data(),
			VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
		wall_mesh.index_buffer = new veekay::graphics::Buffer(
			indices.size() * sizeof(uint32_t), indices.data(),
			VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
		wall_mesh.indices = uint32_t(indices.size());
	}

	// NOTE: Cube mesh initialization
	{
		std::vector<Vertex> vertices = {
			{{-0.5f, -0.5f, -0.5f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}},
			{{+0.5f, -0.5f, -0.5f}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}},
			{{+0.5f, +0.5f, -0.5f}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}},
			{{-0.5f, +0.5f, -0.5f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}},

			{{+0.5f, -0.5f, -0.5f}, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}},
			{{+0.5f, -0.5f, +0.5f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}},
			{{+0.5f, +0.5f, +0.5f}, {-1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}},
			{{+0.5f, +0.5f, -0.5f}, {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}},

			{{+0.5f, -0.5f, +0.5f}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f}},
			{{-0.5f, -0.5f, +0.5f}, {0.0f, 0.0f, -1.0f}, {1.0f, 0.0f}},
			{{-0.5f, +0.5f, +0.5f}, {0.0f, 0.0f, -1.0f}, {1.0f, 1.0f}},
			{{+0.5f, +0.5f, +0.5f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f}},

			{{-0.5f, -0.5f, +0.5f}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}},
			{{-0.5f, -0.5f, -0.5f}, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}},
			{{-0.5f, +0.5f, -0.5f}, {1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}},
			{{-0.5f, +0.5f, +0.5f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}},

			{{-0.5f, -0.5f, +0.5f}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f}},
			{{+0.5f, -0.5f, +0.5f}, {0.0f, -1.0f, 0.0f}, {1.0f, 0.0f}},
			{{+0.5f, -0.5f, -0.5f}, {0.0f, -1.0f, 0.0f}, {1.0f, 1.0f}},
			{{-0.5f, -0.5f, -0.5f}, {0.0f, -1.0f, 0.0f}, {0.0f, 1.0f}},

			{{-0.5f, +0.5f, -0.5f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}},
			{{+0.5f, +0.5f, -0.5f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}},
			{{+0.5f, +0.5f, +0.5f}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}},
			{{-0.5f, +0.5f, +0.5f}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f}},
		};

		std::vector<uint32_t> indices = {
			0, 1, 2, 2, 3, 0,
			4, 5, 6, 6, 7, 4,
			8, 9, 10, 10, 11, 8,
			12, 13, 14, 14, 15, 12,
			16, 17, 18, 18, 19, 16,
			20, 21, 22, 22, 23, 20,
		};

		cube_mesh.vertex_buffer = new veekay::graphics::Buffer(
			vertices.size() * sizeof(Vertex), vertices.data(),
			VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);

		cube_mesh.index_buffer = new veekay::graphics::Buffer(
			indices.size() * sizeof(uint32_t), indices.data(),
			VK_BUFFER_USAGE_INDEX_BUFFER_BIT);

		cube_mesh.indices = uint32_t(indices.size());
	}

	// NOTE: Add models to scene
	models.emplace_back(Model{
		.mesh = plane_mesh,
		.transform = Transform{
			.position = {0.0f, 3.0f, 5.0f}
		},
		.albedo_color = veekay::vec3{0.8f, 0.8f, 0.8f},
		.material = {
			.specular_color = {0.5f, 0.5f, 0.5f},
			.shininess = 32.0f
		},
		.material_index = 0
	});

	models.emplace_back(Model{
		.mesh = plane_mesh,
		.transform = Transform{
			.position = {0.0f, 3.0f, -5.0f},
			.rotation = {180.0f, 0.0f, 0.0f}
		},
		.albedo_color = veekay::vec3{0.9f, 0.9f, 0.9f},
		.material = {
			.specular_color = {0.2f, 0.2f, 0.2f},
			.shininess = 8.0f
		},
		.material_index = 1
	});

	//Back wall
	 models.emplace_back(Model{
	    .mesh = wall_mesh,
	    .transform = Transform{
	 	   .position = {0.0f, 0.0f, 10.0f},
	    },
	    .albedo_color = veekay::vec3{0.8f, 0.8f, 0.9f},
	    .material = {
	 	   .specular_color = {0.2f, 0.2f, 0.2f},
	 	   .shininess = 16.0f
	    },
	 	.material_index = 0
	 });

	// left wall
	models.emplace_back(Model{
		.mesh = wall_mesh,
		.transform = Transform{
			.position = {5.0f, 0.0f, 5.0f},
			.rotation = {0.0f, -90.0f, 0.0f}
		},
		.albedo_color = veekay::vec3{0.9f, 0.8f, 0.8f},
		.material = {
			.specular_color = {0.2f, 0.2f, 0.2f},
			.shininess = 16.0f
		},
		.material_index = 1
	});

	//right wall
	models.emplace_back(Model{
		.mesh = wall_mesh,
		.transform = Transform{
			.position = {-5.0f, 0.0f, 5.0f},
			.rotation = {0.0f, 90.0f, 0.0f}
		},
		.albedo_color = veekay::vec3{0.8f, 0.9f, 0.8f},
		.material = {
			.specular_color = {0.2f, 0.2f, 0.2f},
			.shininess = 16.0f
		},
		.material_index = 2
	});

	// floor cube
	models.emplace_back(Model{
		.mesh = cube_mesh,
		.transform = Transform{
			.position = {0.0f, 1.0f, 1.0f},
			.scale = {2.0f, 2.0f, 2.0f}
		},
		.albedo_color = veekay::vec3{0.9f, 0.9f, 0.9f},
		.material = {
			.specular_color = {0.8f, 0.8f, 0.8f},
			.shininess = 64.0f
		},
		.material_index = 3
	});

	// red lamp
	models.emplace_back(Model{
		.mesh = cube_mesh,
		.transform = Transform{
			.position = {-3.0f, -1.0f, 4.0f},
			.scale = {1.0f, 1.0f, 1.0f}
		},
		.albedo_color = veekay::vec3{1.0f, 0.2f, 0.2f},
		.material = {
			.specular_color = {1.0f, 1.0f, 1.0f},
			.shininess = 128.0f
		},
		.material_index = 0
	});

	// green lamp
	models.emplace_back(Model{
		.mesh = cube_mesh,
		.transform = Transform{
			.position = {3.0f, -2.0f, 7.0f},
			.scale = {1.0f, 1.0f, 1.0f}
		},
		.albedo_color = veekay::vec3{0.2f, 1.0f, 0.2f},
		.material = {
			.specular_color = {1.0f, 1.0f, 1.0f},
			.shininess = 128.0f
		},
		.material_index = 1
	});

	// blue lamp
	models.emplace_back(Model{
		.mesh = cube_mesh,
		.transform = Transform{
			.position = {0.0f, -1.5f, 2.0f},
			.scale = {1.0f, 1.0f, 1.0f}
		},
		.albedo_color = veekay::vec3{0.2f, 0.2f, 1.0f},
		.material = {
			.specular_color = {1.0f, 1.0f, 1.0f},
			.shininess = 128.0f
		},
		.material_index = 2
	});
}

// NOTE: Destroy resources here, do not cause leaks in your program!
void shutdown() {
	VkDevice& device = veekay::app.vk_device;

	delete point_lights_buffer;
	delete lighting_uniforms_buffer;

	for (size_t i = 0; i < textures.size(); ++i) {
		if (textures[i] != missing_texture) {
			vkDestroySampler(device, texture_samplers[i], nullptr);
			delete textures[i];
		}
	}
	textures.clear();
	texture_samplers.clear();

	vkDestroySampler(device, missing_texture_sampler, nullptr);
	delete missing_texture;

	delete cube_mesh.index_buffer;
	delete cube_mesh.vertex_buffer;

	delete plane_mesh.index_buffer;
	delete plane_mesh.vertex_buffer;

	delete wall_mesh.index_buffer;
	delete wall_mesh.vertex_buffer;

	delete model_uniforms_buffer;
	delete scene_uniforms_buffer;

	vkDestroyDescriptorSetLayout(device, descriptor_set_layout, nullptr);
	vkDestroyDescriptorPool(device, descriptor_pool, nullptr);

	vkDestroyPipeline(device, pipeline, nullptr);
	vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
	vkDestroyShaderModule(device, fragment_shader_module, nullptr);
	vkDestroyShaderModule(device, vertex_shader_module, nullptr);

	// Clean up shadow resources
	vkDestroySampler(device, shadow_sampler, nullptr);
	vkDestroyPipeline(device, shadow_pipeline, nullptr);
	vkDestroyPipelineLayout(device, shadow_pipeline_layout, nullptr);
	vkDestroyDescriptorSetLayout(device, shadow_descriptor_layout, nullptr);
	vkDestroyShaderModule(device, shadow_vertex_shader, nullptr);
	delete shadow_map;
	delete shadow_uniforms_buffer;
}

void update(double time) {
    ImGui::Begin("Lighting Controls");

    if (ImGui::CollapsingHeader("Ambient Light")) {
        ImGui::ColorEdit3("Ambient Color", &lighting_uniforms.ambient_color.x);
        ImGui::SliderFloat("Ambient Intensity", &lighting_uniforms.ambient_intensity, 0.0f, 1.0f);
    }

    if (ImGui::CollapsingHeader("Directional Light")) {
        ImGui::SliderFloat3("Direction", &lighting_uniforms.directional.direction.x, -1.0f, 1.0f);
        ImGui::ColorEdit3("Dir Color", &lighting_uniforms.directional.color.x);
        ImGui::SliderFloat("Dir Intensity", &lighting_uniforms.directional.intensity, 0.0f, 2.0f);
    }

    if (ImGui::CollapsingHeader("Point Lights")) {
        ImGui::SliderInt("Num Point Lights", &lighting_uniforms.num_point_lights, 0, 3);

        for (int i = 0; i < lighting_uniforms.num_point_lights && i < 3; ++i) {
            ImGui::PushID(i);
            std::string header = "Point Light " + std::to_string(i);
            if (ImGui::TreeNode(header.c_str())) {
                ImGui::SliderFloat3("Position", &point_lights[i].position.x, -5.0f, 5.0f);
                ImGui::ColorEdit3("Color", &point_lights[i].color.x);
                ImGui::SliderFloat("Intensity", &point_lights[i].intensity, 0.0f, 20.0f);
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
    }

    if (ImGui::CollapsingHeader("Camera")) {
        ImGui::Text("Position: %.2f, %.2f, %.2f", camera.position.x, camera.position.y, camera.position.z);
        ImGui::Text("Rotation: %.2f, %.2f", camera.rotation.x, camera.rotation.y);
    }

    ImGui::End();

    if (!ImGui::IsWindowHovered() && !ImGui::IsAnyItemActive()) {
        using namespace veekay::input;

        static bool first_mouse = true;
        static veekay::vec2 last_pos = mouse::cursorPosition();

        if (mouse::isButtonDown(mouse::Button::left)) {
            auto current_pos = mouse::cursorPosition();

            if (first_mouse) {
                last_pos = current_pos;
                first_mouse = false;
            }

            veekay::vec2 delta = current_pos - last_pos;
            last_pos = current_pos;

            float sensitivity = 0.1f;
            camera.rotation.y -= delta.x * sensitivity;
            camera.rotation.x -= delta.y * sensitivity;

            if (camera.rotation.x > 89.0f) camera.rotation.x = 89.0f;
            if (camera.rotation.x < -89.0f) camera.rotation.x = -89.0f;
        } else {
            first_mouse = true;
        }

        auto view = camera.view();

        // Вычисление векторов направления из view матрицы
        veekay::vec3 right = {view[0][0], view[1][0], view[2][0]};
        veekay::vec3 up = {view[0][1], -view[1][1], view[2][1]};
        veekay::vec3 front = {view[0][2], view[1][2], view[2][2]};

        float speed = 0.05f;
        if (keyboard::isKeyDown(keyboard::Key::w))
            camera.position += front * speed;
        if (keyboard::isKeyDown(keyboard::Key::s))
            camera.position -= front * speed;
        if (keyboard::isKeyDown(keyboard::Key::d))
            camera.position += right * speed;
        if (keyboard::isKeyDown(keyboard::Key::a))
            camera.position -= right * speed;
        if (keyboard::isKeyDown(keyboard::Key::q))
            camera.position += up * speed;
        if (keyboard::isKeyDown(keyboard::Key::z))
            camera.position -= up * speed;
    }

    lighting_uniforms.view_position = camera.position;

    float aspect_ratio = float(veekay::app.window_width) / float(veekay::app.window_height);
    SceneUniforms scene_uniforms{
        .view_projection = camera.view_projection(aspect_ratio),
    };

    std::vector<ModelUniforms> model_uniforms(models.size());
    for (size_t i = 0, n = models.size(); i < n; ++i) {
        const Model& model = models[i];
        ModelUniforms& uniforms = model_uniforms[i];
        uniforms.model = model.transform.matrix();
        uniforms.albedo_color = model.albedo_color;
        uniforms.specular_color = model.material.specular_color;
        uniforms.shininess = model.material.shininess;
    }

    *(SceneUniforms*)scene_uniforms_buffer->mapped_region = scene_uniforms;
    *(LightingUniforms*)lighting_uniforms_buffer->mapped_region = lighting_uniforms;

    for (int i = 0; i < lighting_uniforms.num_point_lights && i < 3; ++i) {
        ((PointLight*)point_lights_buffer->mapped_region)[i] = point_lights[i];
    }

    const size_t alignment =
        veekay::graphics::Buffer::structureAlignment(sizeof(ModelUniforms));
    for (size_t i = 0, n = model_uniforms.size(); i < n; ++i) {
        const ModelUniforms& uniforms = model_uniforms[i];
        char* const pointer = static_cast<char*>(model_uniforms_buffer->mapped_region) + i * alignment;
        *reinterpret_cast<ModelUniforms*>(pointer) = uniforms;
    }
}

void render(VkCommandBuffer cmd, VkFramebuffer framebuffer) {
    vkResetCommandBuffer(cmd, 0);

    VkCommandBufferBeginInfo info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    vkBeginCommandBuffer(cmd, &info);

    // SHADOW PASS
    {
        // Calculate light view-projection matrix
        veekay::vec3 light_dir = veekay::vec3::normalized(lighting_uniforms.directional.direction);
        veekay::vec3 light_pos = light_dir * -20.0f;
        veekay::vec3 light_target = {0.0f, 0.0f, 0.0f};
        veekay::mat4 light_view = veekay::mat4::lookAt(light_pos, light_target, {0.0f, 1.0f, 0.0f});

        float ortho_size = 100.0f;
        float near_plane = 0.1f;
        float far_plane = 50.0f;

        veekay::mat4 light_projection{};
        light_projection[0][0] = 1.0f / ortho_size;
        light_projection[1][1] = -1.0f / ortho_size;
        light_projection[2][2] = 1.0f / (far_plane - near_plane);
        light_projection[3][2] = -near_plane / (far_plane - near_plane);
        light_projection[3][3] = 1.0f;

        veekay::mat4 light_vp = light_view * light_projection;

        ShadowUniforms shadow_uniforms{.light_view_projection = light_vp};
        std::copy(reinterpret_cast<uint8_t*>(&shadow_uniforms),
                  reinterpret_cast<uint8_t*>(&shadow_uniforms) + sizeof(ShadowUniforms),
                  static_cast<uint8_t*>(shadow_uniforms_buffer->mapped_region));

        // ===== TRANSITION ПЕРЕД SHADOW PASS =====
    	static bool first_shadow_frame = true;

    	VkImageMemoryBarrier to_depth_attachment{
    		.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
			.srcAccessMask = first_shadow_frame ? VkAccessFlags(0) : VkAccessFlags(VK_ACCESS_SHADER_READ_BIT),
			.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
			.oldLayout = first_shadow_frame ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
			.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.image = shadow_map->image,
			.subresourceRange = {
    			.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
				.baseMipLevel = 0,
				.levelCount = 1,
				.baseArrayLayer = 0,
				.layerCount = 1,
			},
		};

    	vkCmdPipelineBarrier(
			cmd,
			first_shadow_frame ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
			0, 0, nullptr, 0, nullptr, 1, &to_depth_attachment
		);

    	first_shadow_frame = false;

        // ===== BEGIN DYNAMIC RENDERING FOR SHADOW PASS =====
        VkClearValue shadow_clear;
        shadow_clear.depthStencil = {1.0f, 0};

        VkRenderingAttachmentInfoKHR shadow_depth_attachment{
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR,
            .imageView = shadow_map->view,
            .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue = shadow_clear,
        };

        VkRenderingInfoKHR shadow_rendering_info{
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO_KHR,
            .renderArea{
                .offset = {0, 0},
                .extent = {SHADOW_MAP_SIZE, SHADOW_MAP_SIZE},
            },
            .layerCount = 1,
            .pDepthAttachment = &shadow_depth_attachment,
        };

        vkCmdBeginRenderingKHR(cmd, &shadow_rendering_info);
    	vkCmdSetDepthBias(cmd, 1.25f, 0.0f, 5.0f);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_pipeline);

        const size_t model_uniforms_alignment = veekay::graphics::Buffer::structureAlignment(sizeof(ModelUniforms));
        for (size_t i = 0; i < models.size(); ++i) {
            const Model& model = models[i];

            ModelUniforms model_uniforms{
                .model = model.transform.matrix(),
                .albedo_color = model.albedo_color,
                .specular_color = model.material.specular_color,
                .shininess = model.material.shininess,
            };

            uint32_t dynamic_offset = i * model_uniforms_alignment;
            std::copy(
                reinterpret_cast<uint8_t*>(&model_uniforms),
                reinterpret_cast<uint8_t*>(&model_uniforms) + sizeof(ModelUniforms),
                static_cast<uint8_t*>(model_uniforms_buffer->mapped_region) + dynamic_offset
            );

            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                shadow_pipeline_layout, 0, 1, &shadow_descriptor_set, 1, &dynamic_offset);

            VkDeviceSize offset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &model.mesh.vertex_buffer->buffer, &offset);
            vkCmdBindIndexBuffer(cmd, model.mesh.index_buffer->buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd, model.mesh.indices, 1, 0, 0, 0);
        }

        vkCmdEndRenderingKHR(cmd);
    }

    //TRANSITION: SHADOW MAP to SHADER READ
    VkImageMemoryBarrier shadow_to_shader_read{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = shadow_map->image,
        .subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
    };

    vkCmdPipelineBarrier(
        cmd,
        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &shadow_to_shader_read
    );

    // ===== MAIN PASS =====
    {
        VkClearValue clear_color{.color = {{0.1f, 0.1f, 0.1f, 1.0f}}};
        VkClearValue clear_depth{.depthStencil = {1.0f, 0}};
        VkClearValue clear_values[] = {clear_color, clear_depth};

        VkRenderPassBeginInfo info{
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = veekay::app.vk_render_pass,
            .framebuffer = framebuffer,
            .renderArea = {
                .extent = {veekay::app.window_width, veekay::app.window_height},
            },
            .clearValueCount = 2,
            .pClearValues = clear_values,
        };

        vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
    }

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    VkDeviceSize zero_offset = 0;
    VkBuffer current_vertex_buffer = VK_NULL_HANDLE;
    VkBuffer current_index_buffer = VK_NULL_HANDLE;
    const size_t model_uniorms_alignment = veekay::graphics::Buffer::structureAlignment(sizeof(ModelUniforms));
    size_t current_material = SIZE_MAX;

    for (size_t i = 0, n = models.size(); i < n; ++i) {
        const Model& model = models[i];
        const Mesh& mesh = model.mesh;

        if (current_vertex_buffer != mesh.vertex_buffer->buffer) {
            current_vertex_buffer = mesh.vertex_buffer->buffer;
            vkCmdBindVertexBuffers(cmd, 0, 1, &current_vertex_buffer, &zero_offset);
        }

        if (current_index_buffer != mesh.index_buffer->buffer) {
            current_index_buffer = mesh.index_buffer->buffer;
            vkCmdBindIndexBuffer(cmd, current_index_buffer, zero_offset, VK_INDEX_TYPE_UINT32);
        }

        size_t material_idx = model.material_index;
        if (material_idx >= descriptor_sets.size()) {
            material_idx = 0;
        }

        if (current_material != model.material_index) {
            current_material = model.material_index;
            uint32_t offset = i * model_uniorms_alignment;
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
                0, 1, &descriptor_sets[current_material], 1, &offset);
        }

        vkCmdDrawIndexed(cmd, mesh.indices, 1, 0, 0, 0);
    }

    vkCmdEndRenderPass(cmd);
    vkEndCommandBuffer(cmd);
}

} // namespace

int main() {
	return veekay::run({
		.init = initialize,
		.shutdown = shutdown,
		.update = update,
		.render = render,
	});
}
