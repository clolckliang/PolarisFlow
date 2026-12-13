#include "polaris/vulkan.hpp"
#include "sad_spv.hpp"
#include "warp_spv.hpp"
#include <algorithm>
#include <bit>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vulkan/vulkan.hpp>

namespace polaris {
namespace {
struct Params {
    std::int32_t width, height, radiusOrPhase, stride, pelOrCount;
};
class VulkanMatcher final : public Matcher {
    vk::UniqueInstance instance;
    vk::PhysicalDevice gpu;
    std::uint32_t family = 0;
    vk::UniqueDevice device;
    vk::UniqueDescriptorSetLayout set_layout;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline search, synthesis;
    vk::UniqueCommandPool commands;

    struct Workspace {
        vk::UniqueDeviceMemory memory;
        vk::UniqueBuffer buffer;
        vk::UniqueDescriptorPool pool;
        vk::DescriptorSet set;
        vk::DeviceSize capacity = 0;
        Byte *mapped = nullptr;
    };
    std::unique_ptr<Workspace> storage;
    vk::UniqueCommandBuffer command;
    vk::UniqueFence complete;

    void reserve(vk::DeviceSize bytes) {
        if (storage && storage->capacity >= bytes)
            return;
        if (bytes > gpu.getProperties().limits.maxStorageBufferRange)
            throw std::runtime_error("frame exceeds Vulkan storage buffer limit");
        auto next = std::make_unique<Workspace>();
        next->buffer =
            device->createBufferUnique({{}, bytes, vk::BufferUsageFlagBits::eStorageBuffer});
        auto req = device->getBufferMemoryRequirements(*next->buffer);
        auto props = gpu.getMemoryProperties();
        auto flags =
            vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;
        for (std::uint32_t i = 0; i < props.memoryTypeCount; ++i) {
            if ((req.memoryTypeBits & (1u << i)) &&
                (props.memoryTypes[i].propertyFlags & flags) == flags) {
                next->memory = device->allocateMemoryUnique({req.size, i});
                break;
            }
        }
        if (!next->memory)
            throw std::runtime_error("no coherent host-visible memory");
        device->bindBufferMemory(*next->buffer, *next->memory, 0);
        vk::DescriptorPoolSize poolSize(vk::DescriptorType::eStorageBuffer, 1);
        next->pool = device->createDescriptorPoolUnique({{}, 1, 1, &poolSize});
        next->set = device->allocateDescriptorSets({*next->pool, 1, &*set_layout}).front();
        vk::DescriptorBufferInfo info(*next->buffer, 0, bytes);
        vk::WriteDescriptorSet write(next->set, 0, 0, 1, poolSize.type, nullptr, &info);
        device->updateDescriptorSets(1, &write, 0, nullptr);
        next->mapped = static_cast<Byte *>(device->mapMemory(*next->memory, 0, bytes));
        next->capacity = bytes;
        if (storage)
            device->unmapMemory(*storage->memory);
        storage = std::move(next);
    }

    void dispatch(vk::Pipeline pipeline, Params p, unsigned x, unsigned y, unsigned z) {
        auto cmd = *command;
        cmd.reset();
        cmd.begin(vk::CommandBufferBeginInfo{});
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *layout, 0, 1, &storage->set, 0,
                               nullptr);
        cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(p), &p);
        cmd.dispatch(x, y, z);
        vk::MemoryBarrier barrier(vk::AccessFlagBits::eShaderWrite, vk::AccessFlagBits::eHostRead);
        cmd.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader,
                            vk::PipelineStageFlagBits::eHost, {}, 1, &barrier, 0, nullptr, 0,
                            nullptr);
        cmd.end();
        auto queue = device->getQueue(family, 0);
        vk::SubmitInfo submit(0, nullptr, nullptr, 1, &cmd);
        device->resetFences(*complete);
        queue.submit(submit, *complete);
        if (device->waitForFences(*complete, true, UINT64_MAX) != vk::Result::eSuccess)
            throw std::runtime_error("Vulkan compute pass did not finish");
    }

    Frame warp(Size s, View a, View b, Search grid, int phase,
               std::span<const Projected> cells) override {
        static_assert(sizeof(Projected) == 3 * sizeof(std::int32_t));
        const int bytes = s.bytes(), aligned = (bytes + 3) & ~3;
        const int groups = (aligned / 4 + 63) / 64;
        const int cols = std::min(1024, groups);
        reserve(3 * aligned + cells.size_bytes());
        auto data = storage->mapped;
        std::memcpy(data, a.data(), bytes);
        std::memcpy(data + aligned, b.data(), bytes);
        std::memcpy(data + 2 * aligned, cells.data(), cells.size_bytes());
        dispatch(*synthesis, {s.width, s.height, phase, grid.stride, int(cells.size())}, cols,
                 (groups + cols - 1) / cols, 1);
        auto start = data + 2 * aligned + cells.size_bytes();
        return Frame(start, start + bytes);
    }

  public:
    VulkanMatcher() {
        static_assert(std::endian::native == std::endian::little);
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
        auto create = [&](const auto &code) {
            auto module = device->createShaderModuleUnique({{}, sizeof(code), code});
            vk::PipelineShaderStageCreateInfo shader({}, stage, *module, "main");
            return device
                ->createComputePipelineUnique({},
                                              vk::ComputePipelineCreateInfo({}, shader, *layout))
                .value;
        };
        search = create(sad_spv);
        synthesis = create(warp_spv);
        commands = device->createCommandPoolUnique(
            {vk::CommandPoolCreateFlagBits::eResetCommandBuffer, family});
        auto bufs =
            device->allocateCommandBuffersUnique({*commands, vk::CommandBufferLevel::ePrimary, 1});
        command = std::move(bufs.front());
        complete = device->createFenceUnique({});
    }
    ~VulkanMatcher() override {
        if (storage)
            device->unmapMemory(*storage->memory);
    }
    Fields estimate(Size s, View a, View b, Search grid) override {
        validate(s, a, b, grid);
        static_assert(sizeof(Motion) == 3 * sizeof(std::int32_t));
        const int n = s.pixels();
        const std::size_t count = grid.count(s);
        const std::size_t fieldBytes = count * sizeof(Motion);
        reserve(2 * n + 2 * fieldBytes);
        auto data = storage->mapped;
        std::memcpy(data, a.data(), n);
        std::memcpy(data + n, b.data(), n);
        dispatch(*search, {s.width, s.height, grid.radius, grid.stride, grid.pel}, grid.columns(s),
                 grid.rows(s), 2);
        Fields fields{Field(count), Field(count)};
        std::memcpy(fields.forward.data(), data + 2 * n, fieldBytes);
        std::memcpy(fields.reverse.data(), data + 2 * n + fieldBytes, fieldBytes);
        return fields;
    }
};
} // namespace
std::unique_ptr<Matcher> make_vulkan() {
    return std::make_unique<VulkanMatcher>();
}
} // namespace polaris
