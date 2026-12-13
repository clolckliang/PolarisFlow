#include "polaris/vulkan.hpp"
#include "sad_spv.hpp"
#include "warp_spv.hpp"
#include "merge_spv.hpp"
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <vulkan/vulkan.hpp>

namespace polaris {
namespace {
    struct Params {
        std::int32_t width, height, radiusOrPhase, stride, pelOrCount;
        std::int32_t frameBase, fieldBase;
    };
    struct MergeParams {
        std::int32_t width, height, frameBase, fieldBase, fieldWords, coarseFieldBase,
            coarseFieldWords, coarseCols, coarseRows, scale, limit, points, minAverage, block;
    };
    int mergePointsEnv() {
        int value = 4;
#ifdef _MSC_VER
        char buffer[16]{};
        size_t required = 0;
        if (getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_EXP_MERGE_POINTS") == 0 &&
            required)
            value = std::atoi(buffer);
#else
        if (const char *env = std::getenv("POLARISFLOW_EXP_MERGE_POINTS"))
            value = std::atoi(env);
#endif
        return value >= 4 ? 4 : 1;
    }
    int mergeMinAverageEnv() {
        int value = 0;
#ifdef _MSC_VER
        char buffer[16]{};
        size_t required = 0;
        if (getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_EXP_MERGE_MIN") == 0 &&
            required)
            value = std::atoi(buffer);
#else
        if (const char *env = std::getenv("POLARISFLOW_EXP_MERGE_MIN"))
            value = std::atoi(env);
#endif
        return std::max(0, value);
    }

class VulkanMatcher final : public Matcher {
    vk::UniqueInstance instance;
    vk::PhysicalDevice gpu;
    std::uint32_t family = 0;
    vk::UniqueDevice device;
    vk::UniqueDescriptorSetLayout set_layout;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline search, synthesis, merge;
    vk::UniqueCommandPool commands;

    // Compute runs on device-local memory. Uploads and readbacks use separate host
    // buffers: reads must come from cached memory, otherwise every byte of output is
    // an uncached read from a write-combined mapping.
    struct Workspace {
        vk::UniqueDeviceMemory frameMemory;
        vk::UniqueBuffer frame;
        vk::UniqueDeviceMemory uploadMemory;
        vk::UniqueBuffer upload;
        vk::UniqueDeviceMemory readbackMemory;
        vk::UniqueBuffer readback;
        vk::UniqueDescriptorPool pool;
        vk::DescriptorSet set;
        vk::DeviceSize frameBytes = 0;
        vk::DeviceSize uploadBytes = 0;
        vk::DeviceSize readbackBytes = 0;
        Byte *uploadPtr = nullptr;
        Byte *readbackPtr = nullptr;
    };
    std::unique_ptr<Workspace> storage;
    // Frames stay on the device between the pair estimate and its renders.
    const Byte *residentFirst = nullptr;
    const Byte *residentSecond = nullptr;
    int residentWidth = -1;
    int residentHeight = -1;
    int residentBytes = -1;
    vk::UniqueCommandBuffer command;
    vk::UniqueFence complete;

    static std::optional<std::uint32_t>
    memoryType(const vk::PhysicalDeviceMemoryProperties &props, std::uint32_t bits,
               vk::MemoryPropertyFlags want) {
        for (std::uint32_t i = 0; i < props.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want)
                return i;
        return std::nullopt;
    }

    struct HostBuffer {
        vk::UniqueDeviceMemory memory;
        vk::UniqueBuffer buffer;
        Byte *mapped = nullptr;
        vk::DeviceSize bytes = 0;
        bool cached = false;
    };
    HostBuffer makeHost(const vk::PhysicalDeviceMemoryProperties &props, vk::DeviceSize bytes,
                        vk::MemoryPropertyFlags cached) {
        HostBuffer out;
        out.buffer = device->createBufferUnique(
            {vk::BufferCreateInfo({}, bytes,
                                  vk::BufferUsageFlagBits::eTransferSrc |
                                      vk::BufferUsageFlagBits::eTransferDst)});
        auto req = device->getBufferMemoryRequirements(*out.buffer);
        auto coherent = vk::MemoryPropertyFlagBits::eHostVisible |
                        vk::MemoryPropertyFlagBits::eHostCoherent;
        auto type = memoryType(props, req.memoryTypeBits, coherent | cached);
        if (!type)
            type = memoryType(props, req.memoryTypeBits, coherent);
        if (!type)
            throw std::runtime_error("no coherent host-visible memory");
        out.memory = device->allocateMemoryUnique({req.size, *type});
        device->bindBufferMemory(*out.buffer, *out.memory, 0);
        out.mapped = static_cast<Byte *>(device->mapMemory(*out.memory, 0, bytes));
        out.bytes = bytes;
        out.cached = (props.memoryTypes[*type].propertyFlags &
                      vk::MemoryPropertyFlagBits::eHostCached) != vk::MemoryPropertyFlags{};
        return out;
    }

    bool reserve(vk::DeviceSize frameBytes, vk::DeviceSize uploadBytes,
                 vk::DeviceSize readbackBytes) {
        if (storage && storage->frameBytes >= frameBytes &&
            storage->uploadBytes >= uploadBytes && storage->readbackBytes >= readbackBytes)
            return false;
        // Buffers only grow: a later pass can ask for less than the current capacity.
        if (storage) {
            frameBytes = std::max(frameBytes, storage->frameBytes);
            uploadBytes = std::max(uploadBytes, storage->uploadBytes);
            readbackBytes = std::max(readbackBytes, storage->readbackBytes);
        }
        frameBytes = std::max<vk::DeviceSize>(frameBytes, 4);
        uploadBytes = std::max<vk::DeviceSize>(uploadBytes, 4);
        readbackBytes = std::max<vk::DeviceSize>(readbackBytes, 4);
        if (frameBytes > gpu.getProperties().limits.maxStorageBufferRange)
            throw std::runtime_error("frame exceeds Vulkan storage buffer limit");
        auto next = std::make_unique<Workspace>();
        auto props = gpu.getMemoryProperties();
        next->frame = device->createBufferUnique({vk::BufferCreateInfo(
            {}, frameBytes, vk::BufferUsageFlagBits::eStorageBuffer |
                                vk::BufferUsageFlagBits::eTransferSrc |
                                vk::BufferUsageFlagBits::eTransferDst)});
        auto frameReq = device->getBufferMemoryRequirements(*next->frame);
        auto local = memoryType(props, frameReq.memoryTypeBits,
                                vk::MemoryPropertyFlagBits::eDeviceLocal);
        if (!local)
            throw std::runtime_error("no device-local Vulkan memory");
        next->frameMemory = device->allocateMemoryUnique({frameReq.size, *local});
        device->bindBufferMemory(*next->frame, *next->frameMemory, 0);

        auto upload = makeHost(props, uploadBytes, {});
        auto readback = makeHost(props, readbackBytes, vk::MemoryPropertyFlagBits::eHostCached);
        if (!readback.cached)
            std::cerr << "Vulkan: no HOST_CACHED readback memory; frame readback may be slow\n";
        next->uploadMemory = std::move(upload.memory);
        next->upload = std::move(upload.buffer);
        next->uploadPtr = upload.mapped;
        next->readbackMemory = std::move(readback.memory);
        next->readback = std::move(readback.buffer);
        next->readbackPtr = readback.mapped;

        vk::DescriptorPoolSize poolSize(vk::DescriptorType::eStorageBuffer, 1);
        next->pool = device->createDescriptorPoolUnique({{}, 1, 1, &poolSize});
        next->set = device->allocateDescriptorSets({*next->pool, 1, &*set_layout}).front();
        vk::DescriptorBufferInfo info(*next->frame, 0, frameBytes);
        vk::WriteDescriptorSet write(next->set, 0, 0, 1, poolSize.type, nullptr, &info);
        device->updateDescriptorSets(1, &write, 0, nullptr);

        next->frameBytes = frameBytes;
        next->uploadBytes = uploadBytes;
        next->readbackBytes = readbackBytes;
        if (storage) {
            device->unmapMemory(*storage->uploadMemory);
            device->unmapMemory(*storage->readbackMemory);
        }
        storage = std::move(next);
        residentFirst = residentSecond = nullptr;
        residentWidth = residentHeight = -1;
        residentBytes = -1;
        return true;
    }

    static int pitch(Size s) { return (s.bytes() + 3) & ~3; }

    // One submit per pass: staged upload, compute, staged readback, single fence wait.
    void run(vk::Pipeline pipeline, Params p, unsigned x, unsigned y, unsigned z,
             vk::DeviceSize uploadOffset, vk::DeviceSize uploadBytes,
             vk::DeviceSize downloadOffset, vk::DeviceSize downloadBytes) {
        auto cmd = *command;
        cmd.reset();
        cmd.begin(vk::CommandBufferBeginInfo{});
        if (uploadBytes) {
            vk::MemoryBarrier host(vk::AccessFlagBits::eHostWrite,
                                   vk::AccessFlagBits::eTransferRead);
            cmd.pipelineBarrier(vk::PipelineStageFlagBits::eHost,
                                vk::PipelineStageFlagBits::eTransfer, {}, 1, &host, 0, nullptr,
                                0, nullptr);
            vk::BufferCopy region(0, uploadOffset, uploadBytes);
            cmd.copyBuffer(*storage->upload, *storage->frame, 1, &region);
            vk::MemoryBarrier barrier(vk::AccessFlagBits::eTransferWrite,
                                      vk::AccessFlagBits::eShaderRead);
            cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                                vk::PipelineStageFlagBits::eComputeShader, {}, 1, &barrier, 0,
                                nullptr, 0, nullptr);
        }
        if (pipeline) {
            cmd.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
            cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *layout, 0, 1, &storage->set,
                                   0, nullptr);
            cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(p), &p);
            cmd.dispatch(x, y, z);
            vk::MemoryBarrier barrier(vk::AccessFlagBits::eShaderWrite,
                                      vk::AccessFlagBits::eTransferRead);
            cmd.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader,
                                vk::PipelineStageFlagBits::eTransfer, {}, 1, &barrier, 0, nullptr,
                                0, nullptr);
        }
        if (downloadBytes) {
            vk::BufferCopy region(downloadOffset, 0, downloadBytes);
            cmd.copyBuffer(*storage->frame, *storage->readback, 1, &region);
            vk::MemoryBarrier host(vk::AccessFlagBits::eTransferWrite,
                                   vk::AccessFlagBits::eHostRead);
            cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                                vk::PipelineStageFlagBits::eHost, {}, 1, &host, 0, nullptr, 0,
                                nullptr);
        }
        cmd.end();
        auto queue = device->getQueue(family, 0);
        vk::SubmitInfo submit(0, nullptr, nullptr, 1, &cmd);
        device->resetFences(*complete);
        queue.submit(submit, *complete);
        if (device->waitForFences(*complete, true, UINT64_MAX) != vk::Result::eSuccess)
            throw std::runtime_error("Vulkan compute pass did not finish");
    }

    void uploadFrames(Size s, View a, View b) {
        const auto stride = vk::DeviceSize(pitch(s));
        reserve(2 * stride, 2 * stride, 0);
        std::memcpy(storage->uploadPtr, a.data(), s.bytes());
        std::memcpy(storage->uploadPtr + stride, b.data(), s.bytes());
        run({}, {}, 0, 0, 0, 0, 2 * stride, 0, 0);
        residentFirst = a.data();
        residentSecond = b.data();
        residentWidth = s.width;
        residentHeight = s.height;
        residentBytes = s.bytes();
    }
    bool resident(Size s, View a, View b) const {
        return residentFirst == a.data() && residentSecond == b.data() &&
               residentWidth == s.width && residentHeight == s.height &&
               residentBytes == s.bytes();
    }

    Frame warp(Size s, View a, View b, Search grid, int phase,
               std::span<const Projected> cells) override {
        static_assert(sizeof(Projected) == 3 * sizeof(std::int32_t));
        const auto bytes = vk::DeviceSize(s.bytes()), stride = vk::DeviceSize(pitch(s));
        const std::size_t cellsBytes = cells.size_bytes();
        // The synthesis shader runs 64 invocations and 64 output words per workgroup.
        const int groups = int((stride / 4 + 63) / 64);
        const int cols = std::min(1024, groups);
        // The frames are normally already resident; re-upload only if a pyramid level
        // or a workspace growth displaced them.
        if (reserve(2 * stride + cellsBytes + stride, cellsBytes, stride) ||
            !resident(s, a, b))
            uploadFrames(s, a, b);
        std::memcpy(storage->uploadPtr, cells.data(), cellsBytes);
        run(*synthesis, {s.width, s.height, phase, grid.stride, int(cells.size())}, cols,
            (groups + cols - 1) / cols, 1, 2 * stride, cellsBytes, 2 * stride + cellsBytes,
            stride);
        return Frame(storage->readbackPtr, storage->readbackPtr + bytes);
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
        vk::PushConstantRange range(stage, 0, 128);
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
        merge = create(merge_spv);
        commands = device->createCommandPoolUnique(
            {vk::CommandPoolCreateFlagBits::eResetCommandBuffer, family});
        auto bufs =
            device->allocateCommandBuffersUnique({*commands, vk::CommandBufferLevel::ePrimary, 1});
        command = std::move(bufs.front());
        complete = device->createFenceUnique({});
    }
    ~VulkanMatcher() override {
        if (storage) {
            device->unmapMemory(*storage->uploadMemory);
            device->unmapMemory(*storage->readbackMemory);
        }
    }
    bool estimateMulti(Size s, View a, View b, Search fine,
                       std::span<const Matcher::CoarseInput> coarse, int limit, Fields &fineFields,
                       std::vector<Fields> &coarseFields) override {
        validate(s, a, b, fine);
        struct Level {
            Size size;
            Search grid;
            vk::DeviceSize stride;
            std::size_t fieldBytes;
            vk::DeviceSize frameOffset;
            std::size_t readbackOffset;
            int scale = 0;
        };
        std::vector<Level> levels;
        auto addLevel = [&](Size size, Search grid, int scale) {
            levels.push_back({size, grid, vk::DeviceSize(pitch(size)),
                              std::size_t(grid.count(size)) * sizeof(Motion), 0, 0, scale});
        };
        addLevel(s, fine, 0);
        for (const auto &input : coarse)
            addLevel(input.size, input.grid, input.scale);

        vk::DeviceSize frameBytes = 0, uploadBytes = 0;
        std::size_t readbackBytes = 0;
        for (auto &level : levels) {
            level.frameOffset = frameBytes;
            level.readbackOffset = readbackBytes;
            frameBytes += 2 * level.stride + 2 * level.fieldBytes;
            readbackBytes += 2 * level.fieldBytes;
        }
        // The upload mirror must keep the same gaps as the frame layout: the
        // per-level frame offsets include the field regions.
        uploadBytes = frameBytes;
        reserve(frameBytes, uploadBytes, readbackBytes);

        std::vector<std::pair<View, View>> sources;
        sources.push_back({a, b});
        for (const auto &input : coarse)
            sources.push_back({input.first, input.second});
        for (std::size_t i = 0; i < levels.size(); ++i) {
            const auto offset = levels[i].frameOffset;
            std::memcpy(storage->uploadPtr + offset, sources[i].first.data(),
                        std::size_t(sources[i].first.size()));
            std::memcpy(storage->uploadPtr + offset + levels[i].stride,
                        sources[i].second.data(), std::size_t(sources[i].second.size()));
        }

        auto cmd = *command;
        cmd.reset();
        cmd.begin(vk::CommandBufferBeginInfo{});
        vk::MemoryBarrier host(vk::AccessFlagBits::eHostWrite, vk::AccessFlagBits::eTransferRead);
        cmd.pipelineBarrier(vk::PipelineStageFlagBits::eHost, vk::PipelineStageFlagBits::eTransfer, {}, 1, &host, 0, nullptr, 0, nullptr);
        vk::BufferCopy uploadRegion(0, 0, uploadBytes);
        cmd.copyBuffer(*storage->upload, *storage->frame, 1, &uploadRegion);
        vk::MemoryBarrier transfer(vk::AccessFlagBits::eTransferWrite, vk::AccessFlagBits::eShaderRead);
        cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eComputeShader, {}, 1, &transfer, 0, nullptr, 0, nullptr);
        for (const auto &level : levels) {
            Params p{level.size.width, level.size.height, level.grid.radius, level.grid.stride,
                     level.grid.pel, int(level.frameOffset / 4),
                     int((level.frameOffset + 2 * level.stride) / 4)};
            cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *search);
            cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *layout, 0, 1,
                                   &storage->set, 0, nullptr);
            cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(p), &p);
            cmd.dispatch(level.grid.columns(level.size), level.grid.rows(level.size), 2);
            vk::MemoryBarrier shader(vk::AccessFlagBits::eShaderWrite, vk::AccessFlagBits::eShaderRead);
            cmd.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader, vk::PipelineStageFlagBits::eComputeShader, {}, 1, &shader, 0, nullptr, 0,
                                nullptr);
        }
        // Merge each coarse level into the fine field on the GPU, in the same
        // order as the CPU path (scale 2 before scale 4).
        Search coarseGrid{4, 4, 2};
        const int fineBlocks = (s.width + 7) / 8 * ((s.height + 7) / 8);
        const unsigned mergeGroups = unsigned((fineBlocks + 63) / 64);
        for (std::size_t i = 1; i < levels.size(); ++i) {
            const auto &level = levels[i];
            MergeParams mp{};
            mp.width = s.width;
            mp.height = s.height;
            mp.frameBase = int(levels[0].frameOffset / 4);
            mp.fieldBase = int((levels[0].frameOffset + 2 * levels[0].stride) / 4);
            mp.fieldWords = int(levels[0].fieldBytes / 4);
            mp.coarseFieldBase = int((level.frameOffset + 2 * level.stride) / 4);
            mp.coarseFieldWords = int(level.fieldBytes / 4);
            mp.coarseCols = coarseGrid.columns(level.size);
            mp.coarseRows = coarseGrid.rows(level.size);
            mp.scale = level.scale;
            mp.limit = limit;
            mp.points = mergePointsEnv();
            mp.minAverage = mergeMinAverageEnv();
            mp.block = 8;
            cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *merge);
            cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *layout, 0, 1,
                                   &storage->set, 0, nullptr);
            cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(mp), &mp);
            cmd.dispatch(mergeGroups, 1, 2);
            vk::MemoryBarrier shader(vk::AccessFlagBits::eShaderWrite,
                                     vk::AccessFlagBits::eShaderRead);
            cmd.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader,
                                vk::PipelineStageFlagBits::eComputeShader, {}, 1, &shader, 0,
                                nullptr, 0, nullptr);
        }
        vk::MemoryBarrier readBarrier(vk::AccessFlagBits::eShaderWrite,
                                      vk::AccessFlagBits::eTransferRead);
        cmd.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader,
                            vk::PipelineStageFlagBits::eTransfer, {}, 1, &readBarrier, 0, nullptr,
                            0, nullptr);
        vk::BufferCopy fineCopy(levels[0].frameOffset + 2 * levels[0].stride, 0,
                                vk::DeviceSize(2 * levels[0].fieldBytes));
        cmd.copyBuffer(*storage->frame, *storage->readback, 1, &fineCopy);
        vk::MemoryBarrier download(vk::AccessFlagBits::eTransferWrite, vk::AccessFlagBits::eHostRead);
        cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eHost, {}, 1, &download, 0, nullptr, 0, nullptr);
        cmd.end();
        auto queue = device->getQueue(family, 0);
        vk::SubmitInfo submit(0, nullptr, nullptr, 1, &cmd);
        device->resetFences(*complete);
        queue.submit(submit, *complete);
        if (device->waitForFences(*complete, true, UINT64_MAX) != vk::Result::eSuccess)
            throw std::runtime_error("Vulkan compute pass did not finish");

        auto load = [&](std::size_t index) {
            const auto &level = levels[index];
            Fields fields{Field(level.grid.count(level.size)),
                          Field(level.grid.count(level.size))};
            std::memcpy(fields.forward.data(), storage->readbackPtr + level.readbackOffset,
                        std::size_t(level.fieldBytes));
            std::memcpy(fields.reverse.data(),
                        storage->readbackPtr + level.readbackOffset + level.fieldBytes,
                        std::size_t(level.fieldBytes));
            return fields;
        };
        fineFields = load(0);
        coarseFields.clear();
        residentFirst = a.data();
        residentSecond = b.data();
        residentWidth = s.width;
        residentHeight = s.height;
        residentBytes = s.bytes();
        return true;
    }
    Fields estimate(Size s, View a, View b, Search grid) override {
        validate(s, a, b, grid);
        static_assert(sizeof(Motion) == 3 * sizeof(std::int32_t));
        const auto stride = vk::DeviceSize(pitch(s));
        const std::size_t count = grid.count(s);
        const std::size_t fieldBytes = count * sizeof(Motion);
        // Reserve the synthesis layout as well: the first render must not resize the
        // workspace, or the resident pair would be uploaded a second time.
        reserve(3 * stride + fieldBytes, std::max(2 * stride, vk::DeviceSize(fieldBytes)),
                std::max(2 * fieldBytes, stride));
        std::memcpy(storage->uploadPtr, a.data(), s.bytes());
        std::memcpy(storage->uploadPtr + stride, b.data(), s.bytes());
        const int words = int((s.bytes() + 3) / 4);
        run(*search, {s.width, s.height, grid.radius, grid.stride, grid.pel, 0, 2 * words},
            grid.columns(s), grid.rows(s), 2, 0, 2 * stride, 2 * stride, 2 * fieldBytes);
        auto data = storage->readbackPtr;
        Fields fields{Field(count), Field(count)};
        std::memcpy(fields.forward.data(), data, fieldBytes);
        std::memcpy(fields.reverse.data(), data + fieldBytes, fieldBytes);
        residentFirst = a.data();
        residentSecond = b.data();
        residentWidth = s.width;
        residentHeight = s.height;
        residentBytes = s.bytes();
        return fields;
    }
};
} // namespace
std::unique_ptr<Matcher> make_vulkan() {
    return std::make_unique<VulkanMatcher>();
}
} // namespace polaris
