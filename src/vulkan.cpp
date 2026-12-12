#include "polaris/vulkan.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vulkan/vulkan.hpp>

namespace polaris {
namespace {
struct Params {
    std::int32_t width, height, radius;
};
class VulkanMatcher final : public Matcher {
    vk::UniqueInstance instance;
    vk::PhysicalDevice gpu;
    std::uint32_t family = 0;
    vk::UniqueDevice device;
    vk::UniqueDescriptorSetLayout set_layout;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline pipeline;
    vk::UniqueCommandPool commands;

  public:
    explicit VulkanMatcher(const std::string &path) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        std::streamoff len = file.tellg();
        if (len < 20 || len % 4 || len > 16 * 1024 * 1024)
            throw std::runtime_error("invalid SPIR-V file");
        std::vector<std::uint32_t> code(static_cast<std::size_t>(len) / 4);
        if (!file.seekg(0).read(reinterpret_cast<char *>(code.data()), len) ||
            code.front() != 0x07230203)
            throw std::runtime_error("cannot read SPIR-V");
        instance = vk::createInstanceUnique(vk::InstanceCreateInfo{});
        for (auto candidate : instance->enumeratePhysicalDevices()) {
            auto families = candidate.getQueueFamilyProperties();
            for (std::uint32_t i = 0; i < families.size(); ++i) {
                if (families[i].queueFlags & vk::QueueFlagBits::eCompute) {
                    if (!gpu || candidate.getProperties().vendorID == 0x1002) {
                        gpu = candidate;
                        family = i;
                    }
                    break;
                }
            }
        }
        if (!gpu)
            throw std::runtime_error("no Vulkan compute device");
        std::cerr << "Vulkan: " << gpu.getProperties().deviceName.data() << "\n";
        float priority = 1.0f;
        vk::DeviceQueueCreateInfo queue({}, family, 1, &priority);
        device = gpu.createDeviceUnique(vk::DeviceCreateInfo({}, 1, &queue));
        auto type = vk::DescriptorType::eStorageBuffer;
        auto stage = vk::ShaderStageFlagBits::eCompute;
        vk::DescriptorSetLayoutBinding binding(0, type, 1, stage);
        set_layout = device->createDescriptorSetLayoutUnique({{}, 1, &binding});
        vk::PushConstantRange range(stage, 0, sizeof(Params));
        layout = device->createPipelineLayoutUnique({{}, 1, &*set_layout, 1, &range});
        auto module = device->createShaderModuleUnique({{}, code.size() * 4, code.data()});
        vk::PipelineShaderStageCreateInfo shader({}, stage, *module, "main");
        pipeline = device
                       ->createComputePipelineUnique(
                           {}, vk::ComputePipelineCreateInfo({}, shader, *layout))
                       .value;
        commands = device->createCommandPoolUnique({{}, family});
    }

    Field match(Size s, View a, View b, int radius) override {
        validate(s, a, b, radius);
        int n = s.pixels();
        vk::DeviceSize bytes = sizeof(std::int32_t) * (2 * n + 3 * s.blocks());
        if (bytes > gpu.getProperties().limits.maxStorageBufferRange)
            throw std::runtime_error("frame exceeds Vulkan storage buffer limit");
        // Declare memory first to keep it alive until the bound buffer is destroyed.
        vk::UniqueDeviceMemory memory;
        auto buffer =
            device->createBufferUnique({{}, bytes, vk::BufferUsageFlagBits::eStorageBuffer});
        auto req = device->getBufferMemoryRequirements(*buffer);
        auto props = gpu.getMemoryProperties();
        auto flags =
            vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;
        for (std::uint32_t i = 0; i < props.memoryTypeCount; ++i) {
            if ((req.memoryTypeBits & (1u << i)) &&
                (props.memoryTypes[i].propertyFlags & flags) == flags) {
                memory = device->allocateMemoryUnique({req.size, i});
                break;
            }
        }
        if (!memory)
            throw std::runtime_error("no host-coherent memory for reference pass");
        device->bindBufferMemory(*buffer, *memory, 0);
        auto *data = static_cast<std::int32_t *>(device->mapMemory(*memory, 0, bytes));
        for (int i = 0; i < n; ++i) {
            data[i] = a[i];
            data[n + i] = b[i];
        }
        device->unmapMemory(*memory);
        vk::DescriptorPoolSize pool_size(vk::DescriptorType::eStorageBuffer, 1);
        auto pool = device->createDescriptorPoolUnique({{}, 1, 1, &pool_size});
        auto set = device->allocateDescriptorSets({*pool, 1, &*set_layout}).front();
        vk::DescriptorBufferInfo info(*buffer, 0, bytes);
        vk::WriteDescriptorSet write(set, 0, 0, 1, pool_size.type, nullptr, &info);
        device->updateDescriptorSets(1, &write, 0, nullptr);
        auto bufs =
            device->allocateCommandBuffersUnique({*commands, vk::CommandBufferLevel::ePrimary, 1});
        auto cmd = *bufs.front();
        cmd.begin(vk::CommandBufferBeginInfo{});
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *pipeline);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *layout, 0, 1, &set, 0, nullptr);
        Params p{s.width, s.height, radius};
        cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(p), &p);
        cmd.dispatch(s.columns(), (s.height + block - 1) / block, 1);
        vk::MemoryBarrier barrier(vk::AccessFlagBits::eShaderWrite, vk::AccessFlagBits::eHostRead);
        cmd.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader,
                            vk::PipelineStageFlagBits::eHost, {}, 1, &barrier, 0, nullptr, 0,
                            nullptr);
        cmd.end();
        auto queue = device->getQueue(family, 0);
        vk::SubmitInfo submit(0, nullptr, nullptr, 1, &cmd);
        queue.submit(submit);
        queue.waitIdle();
        Field field(s.blocks());
        data = static_cast<std::int32_t *>(device->mapMemory(*memory, 0, bytes)) + 2 * n;
        for (auto &v : field) {
            v = {data[0], data[1], data[2]};
            data += 3;
        }
        device->unmapMemory(*memory);
        return field;
    }
};
} // namespace
std::unique_ptr<Matcher> make_vulkan(const std::string &path) {
    return std::make_unique<VulkanMatcher>(path);
}
} // namespace polaris
