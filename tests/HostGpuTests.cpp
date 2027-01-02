// The host side of the emulator's GPU: the scheduler and its Vulkan submissions, stream buffers, the detiler, mapped
// ranges, the guest command processor (waits, labels, interrupts, predication, indirect buffers), libSceAgc's packet
// builders with it, VideoOut's flips and the presentation shader. Taken from ShaderRecompilerComputeTests.cpp, whose
// other checks went with the Vulkan renderer and the shader recompiler.

#include "common/alignment.h"
#include "common/debugCounters.h"
#include "common/emulatorConfig.h"
#include "common/file.h"
#include "common/logging/log.h"
#include "common/subsystems.h"
#include "common/threads.h"
#include "gpu_blit_shaders/gpu_blit_fs_triangle_spv.h"
#include "gpu_blit_shaders/gpu_video_out_overlay_spv.h"
#include "graphics/guest_gpu/command_processor/commandProcessor.h"
#include "graphics/guest_gpu/command_processor/pm4Dispatch.h"
#include "graphics/guest_gpu/gpu_defs.h"
#include "graphics/guest_gpu/gpu_format.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/guest_gpu/pm4.h"
#include "graphics/guest_gpu/tile.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/presentation/window/copyRoute.h"
#include "graphics/presentation/window/ownQueueWatch.h"
#include "graphics/presentation/window/passTimes.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/presentation/window/detours.h"
#include "graphics/presentation/window/frameGenDriver.h"
#include "graphics/presentation/window/presentQueue.h"
#include "graphics/presentation/window/presenterFrames.h"
#include "graphics/host_gpu/renderer/cache/streamBuffer.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/image/imageInfo.h"
#include "graphics/host_gpu/renderer/image/tiler.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/renderer/sync.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/presentation/videoOut.h"
#include "graphics/presentation/window/windowInternal.h"
#include "graphics/shader/shader.h"
#include "kernel/eventQueue.h"
#include "kernel/memory.h"
#include "libs/agc.h"
#include "libs/agcWords.h"
#include "libs/dialog.h"
#include "libs/errno.h"
#include "libs/hmd2.h"
#include "libs/hmd2Picture.h"
#include "loader/symbolDatabase.h"

#include <map>
#include <vulkan/vulkan_format_traits.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <numeric>
#include <ranges>
#include <semaphore>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace Libs {
void InitAgcDriver_1(Loader::SymbolDatabase *symbols);
void InitHmd2_1(Loader::SymbolDatabase *symbols);
}

namespace Libs::Graphics {

struct StreamBufferTestAccess {
  static bool NormalizeReservation(bool coherent, uint64_t atom, uint64_t &size,
                                   uint64_t &alignment) {
    return StreamBuffer::NormalizeReservation(coherent, atom, size, alignment);
  }
};

namespace {

using u32 = uint32_t;

ImageInfo MakeTilingImage(Prospero::BufferFormat format, uint32_t width,
                          uint32_t height, uint32_t levels, uint32_t depth,
                          Prospero::TileMode tile, uint64_t guest_size,
                          bool volume) {
  ImageInfo info{};
  info.guest_format = format;
  info.type =
      volume ? Prospero::ImageType::kColor3D : Prospero::ImageType::kColor2D;
  info.extent = {width, height, volume ? depth : 1u};
  info.resources = {levels, volume ? 1u : depth};
  info.data.size = guest_size;
  info.tile_mode = tile;
  info.UpdateSize();
  return info;
}

[[noreturn]] void Fail(const char *shader_name, const char *stage,
                       const std::string &message) {
  std::fprintf(stderr, "HostGpuTests: %s failed at %s: %s\n",
               shader_name, stage, message.c_str());
  std::abort();
}

void Require(const char *shader_name, const char *stage, bool value,
             const std::string &message) {
  if (!value) {
    Fail(shader_name, stage, message);
  }
}

void RequireVk(const char *shader_name, const char *stage, vk::Result result,
               const char *action) {
  if (result != vk::Result::eSuccess) {
    Fail(shader_name, stage,
         std::string(action) + " returned " + vk::to_string(result));
  }
}

void EnsureConfigInitialized() {
  static bool config_initialized = false;
  if (!config_initialized) {
    static Common::Subsystems subsystems;
    Common::InitializeThreads();
    subsystems.Initialize<Config::Lifecycle>();
    Config::ConfigOptions options;
    options.printf_direction = Config::LogDirection::Silent;
    Config::Load(options);
    subsystems.Initialize<Log::Lifecycle>();
    subsystems.Initialize<Libs::LibKernel::Memory::Lifecycle>();
    config_initialized = true;
  }
}

void CheckErrorDialogLifecycle() {
  namespace ErrorDialog = Libs::Dialog::ErrorDialog;
  namespace SystemDialog = Libs::Dialog::SystemDialog;
  struct Param {
    int32_t size = 16;
    int32_t error_code = static_cast<int32_t>(0x80550006u);
    int32_t user_id = 1;
    int32_t reserved = 0;
  } param;
  static_assert(sizeof(Param) == 16);
  constexpr int invalid_state = static_cast<int>(0x80ed0005u);
  constexpr int invalid_param = static_cast<int>(0x80ed0003u);
  static std::vector<SystemDialog::VisualState> notifications;
  notifications.clear();
  SystemDialog::SetVisibilityCallback([] {
    const auto visual = SystemDialog::GetVisualState();
    SystemDialog::HostSnapshot snapshot{};
    Require("ErrorDialog", "callback reentry",
            SystemDialog::GetHostSnapshot(&snapshot) == visual.active &&
                (ErrorDialog::ErrorDialogGetStatus() == 2) == visual.active,
            "visibility callback observed inconsistent dialog state");
    notifications.push_back(visual);
  });
  const auto initial_revision = SystemDialog::GetVisualState().revision;
  const auto check_state = [&](const char *stage, int status,
                               size_t visibility_changes) {
    const auto visual = SystemDialog::GetVisualState();
    SystemDialog::HostSnapshot snapshot{};
    Require("ErrorDialog", stage,
            ErrorDialog::ErrorDialogGetStatus() == status &&
                ErrorDialog::ErrorDialogUpdateStatus() == status &&
                visual.active == (status == 2) && !visual.background &&
                SystemDialog::GetHostSnapshot(&snapshot) == visual.active &&
                visual.revision == initial_revision + visibility_changes &&
                notifications.size() == visibility_changes &&
                (notifications.empty() ||
                 (notifications.back().active == visual.active &&
                  notifications.back().revision == visual.revision)),
            "status, host visibility, or visibility notification changed "
            "unexpectedly");
  };
  check_state("uninitialized", 0, 0);
  Require("ErrorDialog", "uninitialized operations",
          ErrorDialog::ErrorDialogTerminate() ==
                  static_cast<int>(0x80ed0001u) &&
              ErrorDialog::ErrorDialogClose() == invalid_state,
          "uninitialized dialog accepted termination or close");
  Require("ErrorDialog", "initialize",
          ErrorDialog::ErrorDialogInitialize() == 0 &&
              ErrorDialog::ErrorDialogInitialize() ==
                  static_cast<int>(0x80ed0002u),
          "initialization did not reject a second initialization");
  Param invalid = param;
  invalid.size--;
  Require("ErrorDialog", "invalid open",
          ErrorDialog::ErrorDialogOpen(nullptr) == invalid_param &&
              ErrorDialog::ErrorDialogOpen(&invalid) == invalid_param &&
              ErrorDialog::ErrorDialogClose() == invalid_state,
          "invalid parameters or close were accepted before opening");
  check_state("failed open preserves initialized state", 1, 0);
  Require("ErrorDialog", "open", ErrorDialog::ErrorDialogOpen(&param) == 0,
          "valid error dialog did not open");
  SystemDialog::HostSnapshot first{};
  Require("ErrorDialog", "copied error code",
          SystemDialog::GetHostSnapshot(&first) &&
              first.error_code == param.error_code,
          "host dialog did not expose the guest error code");
  param.error_code = static_cast<int32_t>(0x8055000au);
  for (int poll = 0; poll < 8; ++poll) {
    check_state("polling waits for acknowledgement", 2, 1);
  }
  Require(
      "ErrorDialog", "running failures",
      ErrorDialog::ErrorDialogOpen(&param) == invalid_state &&
          !SystemDialog::HostClose(first.generation + 1),
      "an invalid open or stale acknowledgement replaced the active dialog");
  SystemDialog::HostSnapshot current{};
  Require("ErrorDialog", "failed open preserves active dialog",
          SystemDialog::GetHostSnapshot(&current) &&
              current.generation == first.generation &&
              current.error_code == first.error_code,
          "active error code or generation changed after a failed open");
  check_state("failed operations preserve running state", 2, 1);
  Require("ErrorDialog", "acknowledge",
          SystemDialog::HostClose(first.generation),
          "current host acknowledgement did not finish the dialog");
  check_state("acknowledged", 3, 2);
  Require("ErrorDialog", "finished operations",
          !SystemDialog::HostClose(first.generation) &&
              ErrorDialog::ErrorDialogClose() == invalid_state &&
              ErrorDialog::ErrorDialogOpen(&invalid) == invalid_param,
          "finished dialog accepted duplicate completion or an invalid open");
  check_state("failed operations preserve finished state", 3, 2);
  Require("ErrorDialog", "reopen and stale acknowledgement",
          ErrorDialog::ErrorDialogOpen(&param) == 0 &&
              SystemDialog::GetHostSnapshot(&current) &&
              current.generation != first.generation &&
              current.error_code == param.error_code &&
              !SystemDialog::HostClose(first.generation),
          "reopened dialog accepted acknowledgement from its predecessor");
  check_state("reopened", 2, 3);
  Require("ErrorDialog", "guest close", ErrorDialog::ErrorDialogClose() == 0,
          "guest close did not finish the running dialog");
  check_state("closed", 3, 4);
  Require("ErrorDialog", "terminate running dialog",
          ErrorDialog::ErrorDialogOpen(&param) == 0 &&
              SystemDialog::GetHostSnapshot(&current) &&
              ErrorDialog::ErrorDialogTerminate() == 0 &&
              !SystemDialog::HostClose(current.generation),
          "termination failed to remove the active dialog");
  check_state("terminated", 0, 6);
  Require("ErrorDialog", "reinitialize and stale acknowledgement",
          ErrorDialog::ErrorDialogInitialize() == 0 &&
              ErrorDialog::ErrorDialogOpen(&param) == 0 &&
              !SystemDialog::HostClose(current.generation),
          "reinitialization reused an old dialog generation");
  check_state("reinitialized", 2, 7);
  Require("ErrorDialog", "final termination",
          ErrorDialog::ErrorDialogTerminate() == 0 &&
              ErrorDialog::ErrorDialogTerminate() ==
                  static_cast<int>(0x80ed0001u),
          "termination did not restore the uninitialized state");
  check_state("final state", 0, 8);
  SystemDialog::SetVisibilityCallback(nullptr);
  Require("ErrorDialog", "lifecycle without a visibility listener",
          ErrorDialog::ErrorDialogInitialize() == 0 &&
              ErrorDialog::ErrorDialogOpen(&param) == 0 &&
              ErrorDialog::ErrorDialogClose() == 0 &&
              ErrorDialog::ErrorDialogTerminate() == 0 &&
              ErrorDialog::ErrorDialogGetStatus() == 0 &&
              !SystemDialog::GetVisualState().active &&
              SystemDialog::GetVisualState().revision ==
                  initial_revision + 10 &&
              notifications.size() == 8,
          "guest lifecycle depended on a registered host visibility listener");
  std::printf("[host]    %-32s ok\n", "ErrorDialogLifecycle");
}

void CheckSigninDialogLifecycle() {
  namespace Signin = Libs::Dialog::SigninDialog;
  namespace Error = Libs::Dialog::ErrorDialog;
  namespace Host = Libs::Dialog::SystemDialog;
  struct Param {
    int32_t size = 16;
    int32_t user_id = Config::GetUserId();
    int32_t reserved[2] = {};
  } param;
  struct Result {
    int32_t result = -1;
    int32_t reserved[3] = {-1, -1, -1};
  } result;
  constexpr int not_initialized = static_cast<int>(0x81350001u);
  constexpr int already_initialized = static_cast<int>(0x81350002u);
  constexpr int invalid_param = static_cast<int>(0x81350003u);
  constexpr int invalid_state = static_cast<int>(0x81350005u);
  Require("SigninDialog", "uninitialized",
          Signin::SigninDialogOpen(&param) == not_initialized &&
              Signin::SigninDialogClose() == not_initialized &&
              Signin::SigninDialogGetResult(&result) == not_initialized,
          "uninitialized operations returned the wrong error");
  Require("SigninDialog", "initialize and close",
          Signin::SigninDialogInitialize() == 0 &&
              Signin::SigninDialogClose() == 0 &&
              Signin::SigninDialogUpdateStatus() == 3,
          "close must also succeed from INITIALIZED");
  Param invalid = param;
  invalid.reserved[0] = 1;
  Require("SigninDialog", "parameter validation",
          Signin::SigninDialogOpen(nullptr) == invalid_param &&
              Signin::SigninDialogOpen(&invalid) == invalid_param,
          "invalid parameters were accepted");
  invalid = param;
  invalid.user_id = -1;
  Require("SigninDialog", "user validation",
          Signin::SigninDialogOpen(&invalid) == static_cast<int>(0x81350007u),
          "an invalid user was accepted");
  Host::SetVisibilityCallback([] {
    const auto visual = Host::GetVisualState();
    Require("SigninDialog", "callback reentry",
            visual.background == (Signin::SigninDialogGetStatus() == 2),
            "foreground state did not follow the dialog lifetime");
  });
  Require("SigninDialog", "open", Signin::SigninDialogOpen(&param) == 0,
          "valid sign-in dialog did not open");
  Host::HostSnapshot first{};
  Require(
      "SigninDialog", "visible and backgrounded",
      Host::GetHostSnapshot(&first) && first.kind == Host::Kind::Signin &&
          Host::GetVisualState().active && Host::GetVisualState().background,
      "sign-in dialog was not visible or did not background the application");
  for (int poll = 0; poll < 8; ++poll) {
    Require(
        "SigninDialog", "polling waits for the user",
        Signin::SigninDialogUpdateStatus() == 2 &&
            Signin::SigninDialogGetStatus() == 2 &&
            Signin::SigninDialogInitialize() == already_initialized &&
            Signin::SigninDialogGetResult(&result) == invalid_state,
        "polling silently finished sign-in or lost the active initialization");
  }
  Require(
      "SigninDialog", "user cancellation",
      Host::HostClose(first.generation) &&
          Signin::SigninDialogGetResult(&result) == 0 && result.result == 1 &&
          result.reserved[0] == 0 && result.reserved[1] == 0 &&
          result.reserved[2] == 0 && !Host::GetVisualState().background &&
          !Host::GetVisualState().active && Signin::SigninDialogClose() == 0,
      "user cancellation did not finish sign-in and restore the foreground");
  const int32_t error_param[4] = {16, static_cast<int32_t>(0x80550006u), 1, 0};
  Host::HostSnapshot error{};
  Require("SigninDialog", "shared presentation generations",
          Error::ErrorDialogInitialize() == 0 &&
              Error::ErrorDialogOpen(error_param) == 0 &&
              Host::GetHostSnapshot(&error) &&
              error.kind == Host::Kind::Error &&
              error.generation != first.generation &&
              !Host::HostClose(first.generation),
          "an old sign-in action affected an error dialog");
  Host::HostSnapshot overlay{};
  Require("SigninDialog", "overlapping dialogs",
          Signin::SigninDialogOpen(&param) == 0 &&
              Host::GetHostSnapshot(&overlay) &&
              overlay.kind == Host::Kind::Signin &&
              !Host::HostClose(error.generation) &&
              Host::HostClose(overlay.generation) &&
              Host::GetHostSnapshot(&overlay) &&
              overlay.kind == Host::Kind::Error &&
              overlay.generation == error.generation &&
              !Host::GetVisualState().background &&
              Host::HostClose(error.generation) &&
              Error::ErrorDialogTerminate() == 0,
          "closing sign-in did not restore the pending error dialog");
  Host::HostSnapshot reopened{};
  Require(
      "SigninDialog", "reopen and abort",
      Signin::SigninDialogOpen(&param) == 0 &&
          Host::GetHostSnapshot(&reopened) &&
          !Host::HostClose(first.generation) &&
          !Host::HostClose(error.generation) &&
          Signin::SigninDialogTerminate() == 0 &&
          !Host::HostClose(reopened.generation) &&
          !Host::GetVisualState().active &&
          !Host::GetVisualState().background &&
          Signin::SigninDialogTerminate() == not_initialized,
      "abort did not remove the dialog or a stale host action was accepted");
  Host::SetVisibilityCallback(nullptr);
  std::printf("[host]    %-32s ok\n", "SigninDialogLifecycle");
}

class VulkanHarness {
public:
  VulkanHarness() { Init(); }
  ~VulkanHarness() { Destroy(); }

  VulkanHarness(const VulkanHarness &) = delete;
  VulkanHarness &operator=(const VulkanHarness &) = delete;

  struct Buffer {
    vk::Buffer buffer = nullptr;
    vk::DeviceMemory memory = nullptr;
    vk::DeviceSize size = 0;
    bool coherent = false;
  };

  struct Image {
    vk::Image image = nullptr;
    vk::DeviceMemory memory = nullptr;
    vk::ImageView view = nullptr;
    vk::Format format = vk::Format::eUndefined;
    vk::ImageLayout layout = vk::ImageLayout::eUndefined;
    u32 width = 0;
    u32 height = 0;
    u32 layers = 1;
    u32 mip_levels = 1;
  };

  [[nodiscard]] GraphicContext &RuntimeContext() {
    EnsureRuntimeContext();
    return m_runtime_context;
  }
  [[nodiscard]] RenderContext &RuntimeRenderer() {
    EnsureRuntimeContext();
    return Renderer();
  }

  void CheckHostImageAllocation() {
    constexpr const char *name = "HostImageAllocation";
    auto &graphics = RuntimeContext();
    VulkanImage image;
    vk::ImageCreateInfo create{};
    create.flags = vk::ImageCreateFlagBits::eMutableFormat;
    create.imageType = vk::ImageType::e2D;
    create.format = vk::Format::eR8G8B8A8Unorm;
    create.extent = {16, 8, 1};
    create.mipLevels = 3;
    create.arrayLayers = 4;
    create.samples = vk::SampleCountFlagBits::e1;
    create.tiling = vk::ImageTiling::eOptimal;
    create.usage = vk::ImageUsageFlagBits::eTransferSrc |
                   vk::ImageUsageFlagBits::eTransferDst |
                   vk::ImageUsageFlagBits::eSampled;
    create.initialLayout = vk::ImageLayout::eUndefined;

    for (uint32_t pass = 0; pass < 2; ++pass) {
      Require(name, "create", graphics.CreateImage(create, image),
              "could not allocate native image");
      Require(name, "allocation metadata",
              image.image != nullptr && image.allocation != nullptr &&
                  image.format == create.format &&
                  image.image_type == create.imageType &&
                  image.extent == create.extent &&
                  image.layers == create.arrayLayers &&
                  image.mip_levels == create.mipLevels &&
                  image.samples == static_cast<uint32_t>(create.samples) &&
                  image.usage == create.usage && image.flags == create.flags,
              "native image metadata did not follow its creation descriptor");
      Require(name, "fresh synchronization state",
              image.state.layout == create.initialLayout &&
                  image.state.access_mask == vk::AccessFlags2{} &&
                  image.state.pl_stage == vk::PipelineStageFlagBits2::eAllCommands &&
                  image.subresource_states.empty(),
              "new allocation retained synchronization state from an old image");
      VkMemoryPropertyFlags properties{};
      vmaGetAllocationMemoryProperties(graphics.allocator, image.allocation,
                                       &properties);
      Require(name, "small allocation preference",
              (properties & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0,
              "native image did not prefer available device-local memory");

      // A reused presentation image may still describe its previous recording.
      // No commands use this fixture; seed that bookkeeping before retirement.
      image.state = {vk::PipelineStageFlagBits2::eTransfer,
                     vk::AccessFlagBits2::eTransferWrite,
                     vk::ImageLayout::eTransferDstOptimal};
      image.subresource_states.assign(image.layers * image.mip_levels, image.state);
      graphics.DeleteImage(image);
      Require(name, "retirement",
              image.image == nullptr && image.allocation == nullptr,
              "retired native image retained an allocation handle");

      create.flags = vk::ImageCreateFlagBits::e2DArrayCompatible;
      create.imageType = vk::ImageType::e3D;
      create.format = vk::Format::eR32Uint;
      create.extent = {8, 4, 2};
      create.mipLevels = 2;
      create.arrayLayers = 1;
      create.usage = vk::ImageUsageFlagBits::eTransferSrc |
                     vk::ImageUsageFlagBits::eTransferDst;
    }
    std::printf("[host]    %-32s ok\n", name);
  }

  // The video-out layer shader converts PQ and linear-nit main-bus frames for an SDR swapchain.
  void CheckVideoOutHdr10ToSdr() {
    constexpr const char *name = "VideoOutHdr10ToSdr";
    const auto vertex = CompileSPV(GPU_BLIT_FS_TRIANGLE_SPV, m_device);
    const auto fragment = CompileSPV(GPU_VIDEO_OUT_OVERLAY_SPV, m_device);
    const auto sampler = CreateSampler(name);
    const vk::DescriptorSetLayoutBinding binding{0, vk::DescriptorType::eCombinedImageSampler,
                                                 1, vk::ShaderStageFlagBits::eFragment};
    vk::DescriptorSetLayoutCreateInfo descriptors{};
    descriptors.flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
    descriptors.bindingCount = 1;
    descriptors.pBindings = &binding;
    vk::DescriptorSetLayout descriptor_layout = nullptr;
    RequireVk(name, "descriptors",
              m_device.createDescriptorSetLayout(&descriptors, nullptr, &descriptor_layout),
              "vkCreateDescriptorSetLayout");
    const vk::PushConstantRange push{vk::ShaderStageFlagBits::eFragment, 0, sizeof(u32)};
    vk::PipelineLayoutCreateInfo layout_info{};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &descriptor_layout;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &push;
    vk::PipelineLayout layout = nullptr;
    RequireVk(name, "layout", m_device.createPipelineLayout(&layout_info, nullptr, &layout),
              "vkCreatePipelineLayout");
    std::array<vk::PipelineShaderStageCreateInfo, 2> stages{};
    stages[0].stage = vk::ShaderStageFlagBits::eVertex;
    stages[0].module = vertex;
    stages[0].pName = "main";
    stages[1].stage = vk::ShaderStageFlagBits::eFragment;
    stages[1].module = fragment;
    stages[1].pName = "main";
    vk::PipelineVertexInputStateCreateInfo vertex_input{};
    vk::PipelineInputAssemblyStateCreateInfo assembly{};
    assembly.topology = vk::PrimitiveTopology::eTriangleList;
    const vk::Viewport viewport{0.0f, 0.0f, 4.0f, 1.0f, 0.0f, 1.0f};
    const vk::Rect2D scissor{{0, 0}, {4, 1}};
    vk::PipelineViewportStateCreateInfo viewport_state{};
    viewport_state.viewportCount = 1;
    viewport_state.pViewports = &viewport;
    viewport_state.scissorCount = 1;
    viewport_state.pScissors = &scissor;
    vk::PipelineRasterizationStateCreateInfo rasterization{};
    rasterization.lineWidth = 1.0f;
    vk::PipelineMultisampleStateCreateInfo multisample{};
    vk::PipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask =
        vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
        vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
    vk::PipelineColorBlendStateCreateInfo blend{};
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    const auto target_format = vk::Format::eR8G8B8A8Unorm;
    vk::PipelineRenderingCreateInfo rendering_format{};
    rendering_format.colorAttachmentCount = 1;
    rendering_format.pColorAttachmentFormats = &target_format;
    vk::GraphicsPipelineCreateInfo create{};
    create.pNext = &rendering_format;
    create.stageCount = static_cast<u32>(stages.size());
    create.pStages = stages.data();
    create.pVertexInputState = &vertex_input;
    create.pInputAssemblyState = &assembly;
    create.pViewportState = &viewport_state;
    create.pRasterizationState = &rasterization;
    create.pMultisampleState = &multisample;
    create.pColorBlendState = &blend;
    create.layout = layout;
    vk::Pipeline pipeline = nullptr;
    RequireVk(name, "pipeline",
              m_device.createGraphicsPipelines(nullptr, 1, &create, nullptr, &pipeline),
              "vkCreateGraphicsPipelines");

    auto target = CreateImage2D(name, 4, 1, target_format,
                                vk::ImageUsageFlagBits::eColorAttachment, {}, 1,
                                vk::ImageLayout::eTransferSrcOptimal);
    const auto render = [&](Image &source, u32 flags) {
      vk::CommandBuffer cmd = BeginCommands(name, "draw");
      AddImageBarrier(cmd, target.image, target.layout,
                      vk::ImageLayout::eColorAttachmentOptimal,
                      vk::PipelineStageFlagBits::eTransfer,
                      vk::PipelineStageFlagBits::eColorAttachmentOutput,
                      vk::AccessFlagBits::eTransferRead,
                      vk::AccessFlagBits::eColorAttachmentWrite);
      target.layout = vk::ImageLayout::eColorAttachmentOptimal;
      vk::RenderingAttachmentInfo color{};
      color.imageView = target.view;
      color.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
      color.loadOp = vk::AttachmentLoadOp::eClear;
      color.storeOp = vk::AttachmentStoreOp::eStore;
      vk::RenderingInfo rendering{};
      rendering.renderArea.extent = scissor.extent;
      rendering.layerCount = 1;
      rendering.colorAttachmentCount = 1;
      rendering.pColorAttachments = &color;
      const vk::DescriptorImageInfo image{sampler, source.view,
                                          vk::ImageLayout::eShaderReadOnlyOptimal};
      vk::WriteDescriptorSet write{};
      write.descriptorCount = 1;
      write.descriptorType = vk::DescriptorType::eCombinedImageSampler;
      write.pImageInfo = &image;
      cmd.beginRendering(rendering);
      cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
      cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, layout, 0, 1, &write);
      cmd.pushConstants(layout, vk::ShaderStageFlagBits::eFragment, 0, sizeof(flags), &flags);
      cmd.draw(3, 1, 0, 0);
      cmd.endRendering();
      EndSubmitAndFree(name, "draw", cmd);
      return ReadImage(name, &target);
    };
    const auto pixelsMatch = [](const std::vector<u32> &actual, const std::vector<u32> &expected) {
      for (size_t i = 0; i < expected.size(); i++) {
        for (u32 shift = 0; shift < 32; shift += 8) {
          if (std::abs(static_cast<int>((actual[i] >> shift) & 0xffu) -
                       static_cast<int>((expected[i] >> shift) & 0xffu)) > 1) {
            return false;
          }
        }
      }
      return true;
    };

    // Black, 100-nit and 250-nit gray, then a color; every source alpha is zero. Flags:
    // premultiplied (1), HDR target (2), PQ source (4), linear source (8), opaque main bus (16), the former HDR to SDR (32).
    const auto pq = [](u32 r, u32 g, u32 b) { return r | (g << 10u) | (b << 20u); };
    auto pq_source = CreateImage2D(
        name, 4, 1, vk::Format::eA2B10G10R10UnormPack32, vk::ImageUsageFlagBits::eSampled,
        {pq(0, 0, 0), pq(520, 520, 520), pq(616, 616, 616), pq(560, 500, 440)}, 1,
        vk::ImageLayout::eShaderReadOnlyOptimal);
    Require(name, "PQ source",
            pixelsMatch(render(pq_source, 4u | 16u),
                        {0xff000000u, 0xffb9b9b9u, 0xfff5f5f5u, 0xff79a2f9u}),
            "PQ pixels were not converted to opaque SDR");
    Require(name, "PQ source, the former way",
            pixelsMatch(render(pq_source, 4u | 16u | 32u),
                        {0xff000000u, 0xffaaaaaau, 0xfff0f0f0u, 0xff6e95e3u}),
            "PQ pixels were not converted to opaque sRGB");
    // Shadows, 0.09, 0.50, 1.62, 5.46 nits.
    auto dark_source = CreateImage2D(
        name, 4, 1, vk::Format::eA2B10G10R10UnormPack32, vk::ImageUsageFlagBits::eSampled,
        {pq(60, 60, 60), pq(120, 120, 120), pq(180, 180, 180), pq(260, 260, 260)}, 1, vk::ImageLayout::eShaderReadOnlyOptimal);
    Require(name, "dark PQ source",
            pixelsMatch(render(dark_source, 4u | 16u),
                        {0xff070707u, 0xff111111u, 0xff1c1c1cu, 0xff313131u}),
            "dark PQ pixels do not have the levels of a gamma 2.2 screen");
    Require(name, "dark PQ source, the former way",
            pixelsMatch(render(dark_source, 4u | 16u | 32u),
                        {0xff010101u, 0xff070707u, 0xff131313u, 0xff292929u}),
            "dark PQ pixels were not converted as before");
    // Half-float nits: 0, 100, 250 and (150, 90, 40).
    auto nit_source = CreateImage2D(
        name, 4, 1, vk::Format::eR16G16B16A16Sfloat, vk::ImageUsageFlagBits::eSampled,
        {0, 0, 0x56405640u, 0x5640u, 0x5bd05bd0u, 0x5bd0u, 0x55a058b0u, 0x5100u}, 2,
        vk::ImageLayout::eShaderReadOnlyOptimal);
    Require(name, "linear source",
            pixelsMatch(render(nit_source, 4u | 8u | 16u),
                        {0xff000000u, 0xffb9b9b9u, 0xfff5f5f5u, 0xff70aaf9u}),
            "linear-nit pixels were not converted to opaque SDR");
    Require(name, "linear-nit HDR target",
            pixelsMatch(render(nit_source, 2u | 4u | 8u | 16u),
                        {0xff000000u, 0xff828282u, 0xff9a9a9au, 0xff6b7f8cu}),
            "linear-nit pixels were not converted to opaque HDR10 PQ");

    // Linear SDR with alpha 0x80.
    auto sdr_source = CreateImage2D(
        name, 4, 1, vk::Format::eR8G8B8A8Unorm, vk::ImageUsageFlagBits::eSampled,
        {0x80000000u, 0x80808080u, 0x80ffffffu, 0x804080c0u}, 1,
        vk::ImageLayout::eShaderReadOnlyOptimal);
    Require(name, "SDR linear source",
            pixelsMatch(render(sdr_source, 8u | 16u),
                        {0xff000000u, 0xffbcbcbcu, 0xffffffffu, 0xff89bce1u}),
            "SDR linear pixels were not converted to opaque sRGB");
    Require(name, "premultiplied SDR linear source",
            pixelsMatch(render(sdr_source, 1u | 8u),
                        {0x80000000u, 0x80808080u, 0x80808080u, 0x805e8080u}),
            "premultiplied linear pixels were not converted to premultiplied sRGB");
    // PQ with alpha 1/3 and color up to three times the alpha.
    auto bright_pq_source = CreateImage2D(
        name, 4, 1, vk::Format::eA2B10G10R10UnormPack32, vk::ImageUsageFlagBits::eSampled,
        {1u << 30u, pq(341, 341, 341) | 1u << 30u, pq(716, 716, 716) | 1u << 30u,
         pq(1023, 1023, 1023) | 1u << 30u}, 1, vk::ImageLayout::eShaderReadOnlyOptimal);
    Require(name, "premultiplied PQ above alpha",
            pixelsMatch(render(bright_pq_source, 1u | 4u),
                        {0x55000000u, 0x55555555u, 0x55555555u, 0x55555555u}),
            "premultiplied PQ pixels above alpha did not saturate to SDR white");

    DestroyImage(&bright_pq_source);
    DestroyImage(&dark_source);
    DestroyImage(&sdr_source);
    DestroyImage(&nit_source);
    DestroyImage(&pq_source);
    DestroyImage(&target);
    m_device.destroyPipeline(pipeline, nullptr);
    m_device.destroyPipelineLayout(layout, nullptr);
    m_device.destroyDescriptorSetLayout(descriptor_layout, nullptr);
    m_device.destroySampler(sampler, nullptr);
    m_device.destroyShaderModule(fragment, nullptr);
    m_device.destroyShaderModule(vertex, nullptr);
    std::printf("[host]    %-32s ok\n", name);
  }

  void CheckSchedulerTimeline() {
    EnsureRuntimeContext();
    CommandScheduler scheduler(Renderer(), m_runtime_context);
    scheduler.Begin();

    auto *command = &scheduler.Current();
    const auto original_handle = command->Handle();
    scheduler.Begin();
    Require("SchedulerTimeline", "guest context rebind",
            &scheduler.Current() == command &&
                command->Handle() == original_handle,
            "beginning again replaced the active command recording");
    scheduler.Finish();
    Require("SchedulerTimeline", "guest context after recording restart",
            scheduler.Active() && &scheduler.Current() == command,
            "restarting command recording replaced the command object");

    const auto first_tick = scheduler.CurrentTick();
    uint32_t completed = 0;
    scheduler.DeferOperation([owned = std::make_unique<uint32_t>(1),
                              &completed] { completed = *owned; });
    scheduler.Flush();
    scheduler.Wait(first_tick);
    Require("SchedulerTimeline", "wait boundary",
            scheduler.CurrentTick() == first_tick + 1 &&
                scheduler.IsFree(first_tick) && completed == 0,
            "timeline wait released a resource in the middle of an operation");
    scheduler.PopPendingOperations();
    Require("SchedulerTimeline", "first tick", completed == 1,
            "operation boundary did not release its deferred operation");

    const auto second_tick = scheduler.CurrentTick();
    std::atomic<bool> priority_in_callback{false};
    scheduler.DeferPriorityOperation([owned = std::make_unique<uint32_t>(2),
                                      &completed, &priority_in_callback] {
      priority_in_callback = CommandScheduler::InDeferredOperation();
      completed = *owned;
    });
    scheduler.Finish();
    scheduler.DrainPriorityOperations();
    Require("SchedulerTimeline", "finish",
            scheduler.CurrentTick() == second_tick + 1 &&
                scheduler.IsFree(second_tick) && completed == 2 &&
                priority_in_callback.load() &&
                !CommandScheduler::InDeferredOperation(),
            "scheduler completion drain lost its tick or callback context");

    const auto implicit_flush_tick = scheduler.CurrentTick();
    scheduler.DeferOperation([owned = std::make_unique<uint32_t>(3),
                              &completed] { completed = *owned; });
    scheduler.Wait(implicit_flush_tick);
    Require("SchedulerTimeline", "implicit flush",
            scheduler.CurrentTick() == implicit_flush_tick + 1 &&
                scheduler.IsFree(implicit_flush_tick) && completed == 2,
            "waiting for the current tick released a deferred resource");
    scheduler.PopPendingOperations();
    Require("SchedulerTimeline", "implicit boundary", completed == 3,
            "operation boundary did not release the implicit tick callback");

    vk::SemaphoreTypeCreateInfo timeline_type{};
    timeline_type.sType = vk::StructureType::eSemaphoreTypeCreateInfo;
    timeline_type.semaphoreType = vk::SemaphoreType::eTimeline;
    vk::SemaphoreCreateInfo timeline_create{};
    timeline_create.sType = vk::StructureType::eSemaphoreCreateInfo;
    timeline_create.pNext = &timeline_type;
    vk::Semaphore external_timeline = nullptr;
    Require("SchedulerTimeline", "external timeline create",
            m_runtime_context.device.createSemaphore(&timeline_create, nullptr,
                                                     &external_timeline) ==
                    vk::Result::eSuccess &&
                external_timeline != nullptr,
            "failed to create the external timeline semaphore");

    constexpr uint64_t external_wait_value = 9;
    const auto external_wait_tick = scheduler.CurrentTick();
    SubmitInfo external_wait;
    external_wait.AddWait(external_timeline, external_wait_value);
    constexpr size_t blocked_submission_count = 6;
    std::array<vk::CommandBuffer, blocked_submission_count> blocked_handles{};
    for (size_t i = 0; i < blocked_submission_count; ++i) {
      blocked_handles[i] = scheduler.Current().Handle();
      if (i == 0) {
        scheduler.Flush(external_wait);
      } else {
        scheduler.Flush();
      }
    }
    bool distinct_handles = true;
    for (size_t i = 0; i < blocked_handles.size(); ++i) {
      for (size_t j = i + 1; j < blocked_handles.size(); ++j) {
        distinct_handles &= blocked_handles[i] != blocked_handles[j];
      }
    }
    const auto last_blocked_tick = scheduler.CurrentTick() - 1;
    Require("SchedulerTimeline", "external timeline overflow",
            distinct_handles &&
                last_blocked_tick ==
                    external_wait_tick + blocked_submission_count - 1 &&
                !scheduler.IsFree(last_blocked_tick),
            "blocked submissions did not grow the command-buffer pool");
    vk::SemaphoreSignalInfo signal_info{};
    signal_info.sType = vk::StructureType::eSemaphoreSignalInfo;
    signal_info.semaphore = external_timeline;
    signal_info.value = external_wait_value;
    Require("SchedulerTimeline", "external timeline signal",
            m_runtime_context.device.signalSemaphore(&signal_info) ==
                vk::Result::eSuccess,
            "failed to signal the external timeline semaphore");
    scheduler.Wait(last_blocked_tick);
    m_runtime_context.device.destroySemaphore(external_timeline, nullptr);
    // Flush submits only a command buffer something was recorded into (or taken for it).
    for (int i = 0; i < 2; ++i) {
      (void)scheduler.Current().Handle();
      scheduler.Flush();
    }
    Require(
        "SchedulerTimeline", "timeline pool reuse",
        std::ranges::find(blocked_handles, scheduler.Current().Handle()) !=
            blocked_handles.end(),
        "completed command buffers were not reused after timeline progress");
    scheduler.Shutdown();

    CommandScheduler draining(Renderer(), m_runtime_context);
    draining.Begin();
    uint32_t reentrant = 0;
    draining.DeferOperation([&draining, &reentrant] {
      reentrant++;
      draining.DeferOperation([&reentrant] { reentrant++; });
    });

    std::binary_semaphore priority_entered{0};
    std::binary_semaphore release_priority{0};
    draining.DeferPriorityOperation(
        [&draining, &priority_entered, &release_priority] {
          priority_entered.release();
          draining.Shutdown();
          release_priority.acquire();
        });
    std::jthread shutdown_thread([&draining] { draining.Shutdown(); });
    priority_entered.acquire();
    std::jthread second_shutdown_thread([&draining] { draining.Shutdown(); });

    std::atomic<bool> concurrent_completed{false};
    std::jthread concurrent_defer([&draining, &concurrent_completed] {
      draining.DeferOperation(
          [&concurrent_completed] { concurrent_completed = true; });
    });
    release_priority.release();
    shutdown_thread.join();
    second_shutdown_thread.join();
    concurrent_defer.join();
    Require("SchedulerTimeline", "shutdown drain",
            reentrant == 2 && concurrent_completed.load(),
            "shutdown lost reentrant or concurrent deferred work");
    std::printf("[host]    %-32s ok\n", "SchedulerTimeline");
  }

  // KYTY_PRESENT_QUEUE: what waits for what when a scheduler has a queue of its own. The device here can have one queue: the two others are names that the
  // recorder below puts on the real one, in the order in which they come.
  struct Sent {
    vk::Queue queue;
    bool commands = false;
    std::vector<std::pair<VkSemaphore, uint64_t>> waits, signals;
  };
  static inline std::vector<Sent> s_sent;
  static inline PFN_vkQueueSubmit s_submit = nullptr;
  static inline VkQueue s_real_queue = nullptr;
  static VKAPI_ATTR VkResult VKAPI_CALL RecordSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *info, VkFence fence) {
    const auto *values = static_cast<const VkTimelineSemaphoreSubmitInfo *>(info->pNext);
    Sent sent;
    sent.queue = queue;
    sent.commands = info->commandBufferCount != 0;
    for (uint32_t i = 0; i < info->waitSemaphoreCount; i++) sent.waits.emplace_back(info->pWaitSemaphores[i], values->pWaitSemaphoreValues[i]);
    for (uint32_t i = 0; i < info->signalSemaphoreCount; i++) sent.signals.emplace_back(info->pSignalSemaphores[i], values->pSignalSemaphoreValues[i]);
    s_sent.push_back(std::move(sent));
    return s_submit(s_real_queue, count, info, fence);
  }

  // The stamps around a pass: nothing before the GPU has begun, the time it took afterwards, and nothing of a slot's last use.
  void CheckPassTimes() {
    constexpr const char *name = "PassTimes";
    using State = OwnQueueWatch::Pass::State;
    auto &gpu = m_runtime_context;
    gpu.pass_times_enabled = m_pass_times;
    if (!m_pass_times) {
      std::printf("[host]    %-32s left out: no time stamps here\n", name);
      return;
    }
    vk::SemaphoreTypeCreateInfo type{};
    type.semaphoreType = vk::SemaphoreType::eTimeline;
    vk::SemaphoreCreateInfo create{};
    create.pNext = &type;
    vk::Semaphore gate = nullptr;
    RequireVk(name, "gate", m_device.createSemaphore(&create, nullptr, &gate), "vkCreateSemaphore");
    {
      PassTimes times(gpu);
      CommandScheduler presenter(Renderer(), gpu);
      for (const uint64_t number : {uint64_t{1}, uint64_t{1} + PassTimes::kSlots}) {
        auto command = presenter.BeginCommand().Handle();
        times.Begin(command, number);
        times.End(command, number);
        SubmitInfo waits;
        waits.AddWait(gate, number);
        const uint64_t tick = presenter.Submit(waits);
        // (lavapipe waits for the whole device in vkGetQueryPoolResults, and so for this gate: not asked there)
        Require(name, "waits", gpu.physical_device_properties.deviceType == vk::PhysicalDeviceType::eCpu || times.Of(number).state == State::Waits,
                "a pass that has not begun has a time");
        vk::SemaphoreSignalInfo open{};
        open.semaphore = gate;
        open.value = number;
        RequireVk(name, "open the gate", m_device.signalSemaphore(&open), "vkSignalSemaphore");
        presenter.Wait(tick);
        const auto pass = times.Of(number);
        Require(name, "done", pass.state == State::Done && pass.took >= 0 && pass.took < 1, "a pass that is done has no time, or a wrong one");
      }
      presenter.Shutdown();
    }
    m_device.destroySemaphore(gate, nullptr);
    std::printf("[host]    %-32s ok\n", name);
  }

  // What a detour waits for on the presenter's own queue: all that was before it, or what it was told that it needs.
  void CheckDetourWaits() {
    constexpr const char *name = "DetourWaits";
    using Behind = CommandScheduler::Behind;
    using Waits = std::vector<std::pair<VkSemaphore, uint64_t>>;
    EnsureRuntimeContext();
    auto &gpu = m_runtime_context;
    const vk::Queue graphics = gpu.queue, shows(reinterpret_cast<VkQueue>(uintptr_t{0x1000}));
    gpu.present_queue = shows;
    gpu.present_queue_family = gpu.queue_family;
    s_real_queue = m_queue;
    s_submit = std::exchange(VULKAN_HPP_DEFAULT_DISPATCHER.vkQueueSubmit, &RecordSubmit);
    vk::SemaphoreTypeCreateInfo type{};
    type.semaphoreType = vk::SemaphoreType::eTimeline;
    vk::SemaphoreCreateInfo create{};
    create.pNext = &type;
    vk::Semaphore gate = nullptr; // until it opens nothing is done
    RequireVk(name, "gate", m_device.createSemaphore(&create, nullptr, &gate), "vkCreateSemaphore");
    {
      RenderContext context(gpu);
      CommandScheduler presenter(context, gpu, CommandScheduler::Work::Presents);
      const VkSemaphore shown = presenter.GetMasterSemaphore().Handle();
      const auto pass = [&](SubmitInfo submit = {}) {
        presenter.BeginCommand();
        return presenter.Submit(submit);
      };
      uint64_t last = 0, signalled = 0;
      // Whatever it waits for, the submission that takes its place waits for it and gives the tick: a tick says of all before it that it is done.
      const auto sent = [&](uint64_t tick) {
        Require(name, "its place", s_sent.size() == 2 && s_sent[0].queue == graphics && s_sent[0].commands && s_sent[0].signals.size() == 1 && s_sent[1].queue == shows && !s_sent[1].commands &&
                s_sent[1].waits == Waits{s_sent[0].signals[0]} && s_sent[1].signals == Waits{{shown, tick}}, "a tick is reached before the detour is done");
        Require(name, "ticks in order", s_sent[0].signals[0].second == tick && std::exchange(signalled, tick) < tick, "the detours' time line goes back");
        last = tick;
        return s_sent[0].waits;
      };
      const auto detour = [&](std::initializer_list<uint64_t> needs, Behind behind = Behind::Named) {
        presenter.BeginCommand(true, behind);
        for (const uint64_t tick : needs) presenter.Needs(tick);
        s_sent.clear();
        return sent(presenter.Submit());
      };
      const auto after = [&](uint64_t tick) { return Waits{{shown, tick}}; };

      SubmitInfo closed;
      closed.AddWait(gate, 1);
      const uint64_t first = pass(closed);
      Require(name, "switch off", detour({}) == after(first), "a detour goes ahead of a pass, though nobody asked for that");
      presenter.DetoursWaitForNamed(true);
      uint64_t shows_it = pass();
      Require(name, "needs nothing", detour({}).empty(), "a detour waits for a pass that it has nothing to do with");
      Require(name, "all, behind one that waited for less", detour({}, Behind::All) == after(shows_it), "a detour right behind another does not wait for a pass that that one did not wait for");
      Require(name, "waited for already", detour({shows_it}).empty() && detour({}, Behind::All).empty(), "the graphics queue waits twice for the same");
      shows_it = pass();
      const uint64_t later = pass();
      Require(name, "needs a pass", detour({shows_it}) == after(shows_it), "a detour does not wait for the pass that has its picture, or for more than that");
      Require(name, "the next needs a later one", detour({shows_it, later, 0}) == after(later), "a detour right behind another does not wait for the pass it needs");
      Require(name, "and that holds", detour({later, shows_it}).empty(), "waited for twice");
      (void)pass();
      (void)detour({});
      const uint64_t made = last;
      Require(name, "needs a detour", detour({made}).empty(), "one detour waits for another by the way over both queues");
      for (int i = 0; i < 64; i++) (void)detour({});
      Require(name, "of long ago", detour({made}) == after(made), "what nobody knows any more is not waited for");

      // As a generator does it: a frame that a pass has read is read here, in another layout. It is waited for, and what comes later waits for this.
      struct Reads final : FrameGen::Driver {
        using Driver::Driver;
        void Reset() override {}
        Between Generate(Frame &) override { return {}; }
        bool TakeGuides(Picture::FrameGen::GuideFrame *, uint64_t) override { return false; }
        bool Give(vk::CommandBuffer, Frame &, Frame &, const Picture::FrameGen::GuideFrame &, bool) override { return false; }
        bool GenerateAt(vk::CommandBuffer, Frame &, Frame &, float) override { return false; }
        void Sent(uint64_t) override {}
      } reads(presenter);
      Presenter::Frame frame, other;
      frame.present_tick = pass();
      (void)pass();
      const uint64_t read_by = frame.present_tick;
      presenter.BeginCommand(true, Behind::Named);
      reads.Use(frame);
      reads.Use(other);
      reads.Use(frame);
      s_sent.clear();
      const uint64_t tick = presenter.Submit();
      Require(name, "a frame", sent(tick) == after(read_by), "a frame changes its layout under the pass that reads it");
      reads.Submitted(tick);
      Require(name, "used by it", frame.present_tick == tick && other.present_tick == tick && reads.Behind() == Behind::All, "it is not said who has the frame now, or a generator goes ahead without a word");
      other.present_tick = 7;
      reads.Submitted(tick + 1);
      Require(name, "once", frame.present_tick == tick && other.present_tick == 7, "a frame of an earlier submission is counted in");

      vk::SemaphoreSignalInfo open{};
      open.semaphore = gate;
      open.value = 1;
      RequireVk(name, "open the gate", m_device.signalSemaphore(&open), "vkSignalSemaphore");
      presenter.Wait(last);
      const uint64_t done = pass();
      presenter.Wait(done);
      Require(name, "done", detour({done}).empty() && detour({}, Behind::All) == after(done), "what is done is waited for, or all is not all any more");
      Require(name, "counted", presenter.Detours() > 70 && presenter.DetoursThatWaited() == 7, "the detours that waited are not counted");
      presenter.Shutdown();
    }
    gpu.present_queue = nullptr;
    gpu.present_queue_family = static_cast<uint32_t>(-1);
    VULKAN_HPP_DEFAULT_DISPATCHER.vkQueueSubmit = s_submit;
    m_device.destroySemaphore(gate, nullptr);

    DetourNeeds unset(nullptr), zero("0"), on("1"), turns("alternate");
    Require(name, "switch", unset.At(1) && !unset.Alternates() && !zero.At(1) && !zero.Alternates() && on.At(1) && !on.Alternates() && turns.Alternates(), "the switch is read wrong");
    Require(name, "in turn", !turns.At(100) && !turns.At(104.9) && turns.At(105.1) && turns.At(109.9) && !turns.At(110.1), "the two do not take turns");
    std::printf("[host]    %-32s ok\n", name);
  }

  // Which family of queues shows the pictures, and which pictures go by the compute pass.
  static void CheckPresentQueueChoice() {
    constexpr const char *name = "PresentQueueChoice";
    using Bits = vk::QueueFlagBits;
    const auto family = [](vk::QueueFlags flags, uint32_t count) {
      vk::QueueFamilyProperties f{};
      f.queueFlags = flags;
      f.queueCount = count;
      return f;
    };
    const std::array radv{family(Bits::eGraphics | Bits::eCompute | Bits::eTransfer, 1), family(Bits::eCompute | Bits::eTransfer, 4), family(Bits::eSparseBinding, 1)};
    const auto all = [](uint32_t) { return true; };
    Require(name, "the compute rings", PresentQueueFamily(radv, all) == 1, "the compute family is not taken");
    Require(name, "one that cannot present", PresentQueueFamily(radv, [](uint32_t f) { return f == 0; }) == kNoQueueFamily, "a family that cannot show pictures is taken");
    Require(name, "one queue for all", PresentQueueFamily(std::span(radv).first(1), all) == kNoQueueFamily, "the graphics queue counts as another one");
    const std::array empty{radv[0], family(Bits::eCompute, 0)};
    Require(name, "no queues in it", PresentQueueFamily(empty, all) == kNoQueueFamily, "an empty family is taken");

    const PictureNeeds alone{.own_queue = true, .storage = true, .picture = true};
    Require(name, "a picture alone", ByComputePass(alone), "a picture alone is drawn");
    const auto drawn = [&](bool PictureNeeds::*what, bool value) {
      PictureNeeds n = alone;
      n.*what = value;
      return !ByComputePass(n);
    };
    Require(name, "what is drawn", drawn(&PictureNeeds::own_queue, false) && drawn(&PictureNeeds::storage, false) && drawn(&PictureNeeds::picture, false) &&
            drawn(&PictureNeeds::second_bus, true) && drawn(&PictureNeeds::post_effects, true) && drawn(&PictureNeeds::marks, true) && drawn(&PictureNeeds::taken, true),
            "a picture that needs draws goes by the compute pass");
    PictureNeeds format = alone;
    format.marks_format = true;
    Require(name, "marks by the pass", ByComputePass(format), "without a mark to draw a picture is drawn");
    format.marks = true;
    Require(name, "a format that no pass writes", NeedsDraws(format) == WhyDrawn::MarksFormat && CopyNeedsGraphics({.marks = true, .marks_format = true}, nullptr) == WhyCopyDrawn::MarksFormat, "it reads as if the switch were off");
    // The app's picture: with a drawn one, behind one by the pass, and for the title's frame ahead of its time not at all.
    Require(name, "the app's place", WhereForApp(true, true, false, true) == ForApp::BehindIt && WhereForApp(false, true, false, true) == ForApp::WithIt && WhereForApp(false, true, false, false) == ForApp::WithIt &&
            WhereForApp(true, true, false, false) == ForApp::Not && WhereForApp(true, true, true, true) == ForApp::Not && WhereForApp(false, false, false, true) == ForApp::Not, "the display waits for the app's picture, or the app gets none");
    StreamOrder order;
    Require(name, "ahead", order.MayGoAhead(), "nothing waits, and yet none goes ahead");
    order.Waits(7);
    Require(name, "none before an older one", !order.MayGoAhead(), "a frame goes to the app before an older one that is not finished");
    order.Waits(8);
    order.Went(7);
    Require(name, "still one", !order.MayGoAhead(), "the second one that waits is forgotten");
    order.Went(8);
    Require(name, "ahead again", order.MayGoAhead(), "nothing waits any more, and yet none goes ahead");
    order.Waits(9), order.Went(10); // (the flip of 9 is gone)
    Require(name, "one that is gone", order.MayGoAhead(), "a frame that never comes is waited for");
    SeenOnce<2> once;
    Require(name, "once for each", once.First(0) && once.First(64) && !once.First(0) && !once.First(64) && !once.First(65), "told twice, or not at all, or more than there is room for");
    // Why, and how often: each reason has words of its own, is told the first time, and stands in the line with its number.
    PictureNeeds two = alone;
    two.marks = two.taken = true;
    Require(name, "why it is drawn", NeedsDraws(alone) == WhyDrawn::Not && NeedsDraws(two) == WhyDrawn::Marks && NeedsDraws({}) == WhyDrawn::OwnQueue &&
            CopyNeedsGraphics({}, nullptr) == WhyCopyDrawn::Not && CopyNeedsGraphics({.follows = true}, nullptr) == WhyCopyDrawn::Follows, "another reason than there is");
    std::set<std::string> words;
    for (int i = 1; i < static_cast<int>(WhyDrawn::Count); i++) words.insert(Name(static_cast<WhyDrawn>(i)));
    Require(name, "words for each", words.size() == static_cast<size_t>(WhyDrawn::Count) - 1 && !words.contains(""), "a reason without words, or two with the same");
    Detours<WhyDrawn> ways;
    Require(name, "nothing counted", ways.Text().empty() && ways.All() == 0, "a reason that was not there");
    Require(name, "told once", !ways.Count(WhyDrawn::Not) && ways.Count(WhyDrawn::Menu) && !ways.Count(WhyDrawn::Menu) && ways.Count(WhyDrawn::Marks), "a reason is told twice, or not at all, or no reason is told");
    Require(name, "counted", ways.None() == 1 && ways.All() == 3 && ways.Text() == " (KYTY_FKAT's marks are drawn 1, a menu or a notice 2)", "the numbers in the line");

    // KYTY_PRESENT_QUEUE_HIGH: asked for with the switch on alone, as kytyps5-run.sh reads it (decky-plugin/tests/test_gpu_right.py), and why it is not had.
    Require(name, "priority", !HighPriorityAsked(nullptr) && !HighPriorityAsked("") && !HighPriorityAsked("0") && HighPriorityAsked("1"), "high priority is asked for with the switch off, or not with it on");
    using Picture::Control::Because;
    const auto why = [](const HighPriority &h) { return NoHighPriority(h); };
    const HighPriority had {.asked = true, .own = true, .queue = true, .offered = true};
    HighPriority off = had, no_own = had, no_queue = had, not_offered = had, no_right = had, refused = had;
    off.asked = false, off.made = vk::Result::eErrorNotPermitted;
    no_own.own = no_own.queue = no_own.offered = false;
    no_queue.queue = no_queue.offered = false;
    not_offered.offered = false;
    no_right.made = vk::Result::eErrorNotPermitted;
    refused.made = vk::Result::eErrorInitializationFailed;
    Require(name, "priority had or not asked for", why(had) == Because::None && why(off) == Because::None && why({}) == Because::None, "a notice though nothing is wrong");
    Require(name, "priority not had", why(no_own) == Because::GameQueue && why(no_queue) == Because::NoQueue && why(not_offered) == Because::NotOffered &&
            why(no_right) == Because::NoRight && why(refused) == Because::DriverRefused, "the player is not told why, or told something else");

    // The copy of the display buffer. 0x80208 is a compression that the texture unit reads, 0x48 one that it does not (PPSA12544).
    Require(name, "a plain copy", !CopyOnGraphics({}, nullptr), "a plain copy goes over the graphics queue");
    for (bool CopyNeeds::*what : {&CopyNeeds::headset, &CopyNeeds::other_bits, &CopyNeeds::marks, &CopyNeeds::follows}) {
      CopyNeeds n;
      n.*what = true;
      Require(name, "a copy that draws", CopyOnGraphics(n, nullptr), "a copy that needs the graphics queue does not go there");
    }
    const auto undone = [](uint64_t dcc, uint32_t control) {
      NativeGpu::NativeDisplayDcc d;
      d.dcc = dcc;
      d.control = control;
      return CopyOnGraphics({}, &d);
    };
    Require(name, "compression", undone(0x1000, 0x48) && !undone(0x1000, 0x80208) && !undone(0, 0x48), "the wrong display buffers are decompressed");
    // Every layout that is imported: of all of them the texture unit reads one, with constant encode or without.
    int layouts = 0;
    for (uint32_t bits = 0; bits < 128; bits++) {
      const uint32_t control = (bits & 3u) << 2u | (bits >> 2u & 3u) << 5u | (bits >> 4u & 1u) << 9u | (bits >> 5u & 1u) << 19u | (bits >> 6u & 1u) << 20u;
      if (!NativeGpu::DisplayDccImportable(control)) continue;
      layouts++;
      Require(name, "every layout", undone(0x1000, control) == (control != 0x208 && control != 0x80208), "a layout goes over the wrong queue");
    }
    Require(name, "layouts", layouts == 24, "not every layout was asked for");
    std::printf("[host]    %-32s ok\n", name);
  }

  // When the presenter leaves its own queue, and when it comes back. A pass begins once what it waits for is there, and takes its time then.
  static void CheckOwnQueueWatch() {
    constexpr const char *name = "OwnQueueWatch";
    using Change = OwnQueueWatch::Change;
    using Pass = OwnQueueWatch::Pass;
    struct Times { double begins, ends; };
    double now = 0, free = 0; // free: when the queue is done with the last one
    uint64_t number = 0;
    std::map<uint64_t, Times> passes;
    int left = 0, back = 0;
    // For so many seconds a picture every `apart`, whose copy or image comes `waits` later, and whose pass takes `takes`.
    const auto run = [&](OwnQueueWatch &watch, double seconds, double apart, double waits, double takes) {
      for (const double end = now + seconds; now < end; now += apart) {
        const auto change = watch.Look(now, [&](uint64_t n) {
          const Times &t = passes[n];
          return now < t.begins ? Pass{Pass::State::Waits, 0} : now < t.ends ? Pass{Pass::State::Runs, 0} : Pass{Pass::State::Done, t.ends - t.begins};
        });
        left += change == Change::Leaves ? 1 : 0;
        back += change == Change::Returns ? 1 : 0;
        if (watch.Away()) continue;
        const double begins = std::max(now + waits, free);
        free = begins + takes;
        passes[++number] = {begins, free};
        watch.Sent(number, now);
      }
    };
    OwnQueueWatch watch(0.025);
    run(watch, 60, 0.03, 0, 0.005);
    Require(name, "in time", left == 0 && watch.Slow() == 0, "a queue that is well was left");
    run(watch, 10, 0.15, 0.14, 0.005); // the title's frames, and so the copies, take 140 ms
    run(watch, 5, 0.03, 0.5, 0.002);   // the display holds its images
    Require(name, "what it waits for", left == 0 && watch.Slow() == 0, "a late copy or a held image counts as the queue's fault");
    now += 1; // Kyty stands for a second with pictures on the way
    run(watch, 1, 0.03, 0, 0.005);
    now += 30; // a title that loads shows nothing
    run(watch, 1, 0.03, 0, 0.005);
    Require(name, "pauses", left == 0 && watch.Slow() == 0, "a pause counts as the queue's fault");
    for (int i = 0; i < 20; i++) { // one long job of the title's holds up a few passes, again and again
      run(watch, 0.1, 0.03, 0, 0.15);
      run(watch, 1, 0.03, 0, 0.005);
    }
    Require(name, "hitches", left == 0 && watch.Slow() > 0, "a hitch made it leave the own queue");
    for (int i = 0; i < 5; i++) { // a slow one, ten seconds without a picture, and two slow ones from one hitch
      run(watch, 0.03, 0.03, 0, 0.1);
      now += 10;
      run(watch, 0.06, 0.03, 0, 0.1);
      now += 10;
    }
    Require(name, "across a pause", left == 0, "slow passes on both sides of a pause were taken for one row");
    run(watch, 1, 0.03, 0, 0.005);
    run(watch, 4, 0.1, 0, 0.38);
    Require(name, "starved", left == 1 && back == 0 && watch.Away(), "a queue that starves is not left");
    run(watch, 50, 0.03, 0, 0.38);
    Require(name, "stays", left == 1 && back == 0, "it came back at once");
    free = now;
    run(watch, 20, 0.03, 0, 0.005);
    Require(name, "returns", left == 1 && back == 1 && !watch.Away(), "it did not come back");
    run(watch, 2000, 0.1, 0, 0.38);
    Require(name, "no to and fro", left == 3 && back == 2 && watch.Away() && watch.ForGood(), "it does not settle");
    OwnQueueWatch evening(0.025); // three bad moments, far apart
    left = back = 0, free = now;
    for (int i = 0; i < 3; i++) {
      run(evening, 4, 0.1, 0, 0.38);
      free = now;
      run(evening, 1200, 0.1, 0, 0.005);
    }
    Require(name, "far apart", left == 3 && back == 3 && !evening.Away(), "moments that lie far apart add up");
    // One that is never done.
    OwnQueueWatch stuck(0.025);
    left = 0, free = now;
    run(stuck, 0.1, 0.03, 0, 1e9);
    Require(name, "one stuck pass", left == 0 && stuck.Slow() == 1, "one pass was counted more than once");
    OwnQueueWatch at_once(0); // KYTY_PRESENT_QUEUE_SLOW_MS=0
    left = 0, free = now;
    run(at_once, 3, 0.03, 0, 0.005);
    Require(name, "for a test", left == 1, "it cannot be made to leave");
    // What the log says of the passes: those of the time since it was last asked.
    OwnQueueWatch times(0.025);
    left = 0, free = now;
    run(times, 3, 0.03, 0, 0.002);
    run(times, 0.03, 0.03, 0, 0.02);
    run(times, 1, 0.03, 0, 0.002);
    const auto took = times.TakeTimes();
    Require(name, "their times", took.passes > 100 && std::abs(took.middle - 0.002) < 1e-6 && std::abs(took.longest - 0.02) < 1e-6, "the middle or the longest pass is wrong");
    Require(name, "their times, once", times.TakeTimes().passes == 0, "passes are told of twice");
    run(times, 400, 0.03, 0, 0.002);
    Require(name, "so many at most", times.TakeTimes().passes == OwnQueueWatch::kTimes, "the times are kept without end");
    std::printf("[host]    %-32s ok\n", name);
  }

  void CheckSchedulerQueues() {
    constexpr const char *name = "SchedulerQueues";
    EnsureRuntimeContext();
    auto &gpu = m_runtime_context;
    const vk::Queue graphics = gpu.queue, shows(reinterpret_cast<VkQueue>(uintptr_t{0x1000})), copies(reinterpret_cast<VkQueue>(uintptr_t{0x2000}));
    gpu.present_queue = shows;
    gpu.flip_queue = copies;
    gpu.present_queue_family = gpu.queue_family;
    s_real_queue = m_queue;
    s_submit = std::exchange(VULKAN_HPP_DEFAULT_DISPATCHER.vkQueueSubmit, &RecordSubmit);
    s_sent.clear();
    using Waits = std::vector<std::pair<VkSemaphore, uint64_t>>;

    vk::SemaphoreTypeCreateInfo type{};
    type.semaphoreType = vk::SemaphoreType::eTimeline;
    vk::SemaphoreCreateInfo create{};
    create.pNext = &type;
    vk::Semaphore gate = nullptr; // the title's frame
    RequireVk(name, "gate", m_device.createSemaphore(&create, nullptr, &gate), "vkCreateSemaphore");
    {
      RenderContext context(gpu);
      CommandScheduler &maker = context.GetCommandScheduler();
      CommandScheduler presenter(context, gpu, CommandScheduler::Work::Presents);
      const VkSemaphore made = maker.GetMasterSemaphore().Handle(), shown = presenter.GetMasterSemaphore().Handle();
      Require(name, "queues", maker.OwnQueue() && presenter.OwnQueue(), "a scheduler did not take the queue that was there for it");

      // A copy that waits for the title's frame, and the next one, still being recorded.
      maker.Begin();
      (void)maker.Current().Handle();
      SubmitInfo behind_title;
      behind_title.AddWait(gate, 1);
      const uint64_t copy = maker.CurrentTick();
      maker.Flush(behind_title);
      Require(name, "copy", s_sent.size() == 1 && s_sent[0].queue == copies && s_sent[0].signals == Waits{{made, copy}}, "the copy is not on its own queue");

      // A pass that reads the frame waits for the copy, once and for the latest it was told of.
      Presenter::Frame frame, older;
      frame.made_tick = copy;
      older.made_tick = 0;
      presenter.BeginCommand();
      frame.WhenMade(presenter);
      older.WhenMade(presenter);
      const uint64_t pass = presenter.Submit();
      Require(name, "pass", s_sent.size() == 2 && s_sent[1].queue == shows && s_sent[1].commands && s_sent[1].waits == Waits{{made, copy}} &&
              s_sent[1].signals == Waits{{shown, pass}}, "a pass does not wait for the copy it reads");
      presenter.BeginCommand();
      const uint64_t second = presenter.Submit();
      Require(name, "own order", second == pass + 1 && s_sent[2].waits.empty(), "a wait was carried over to the next submission");

      // A detour: the graphics queue runs it behind all before it, and an empty submission takes its place and gives the caller's signal.
      vk::Semaphore ready = nullptr;
      RequireVk(name, "ready", m_device.createSemaphore(&create, nullptr, &ready), "vkCreateSemaphore");
      SubmitInfo with_signal;
      with_signal.AddSignal(ready, 1);
      presenter.BeginCommand(true);
      frame.WhenMade(presenter);
      const uint64_t detour = presenter.Submit(with_signal);
      Require(name, "detour", s_sent.size() == 5 && s_sent[3].queue == graphics && s_sent[3].commands && s_sent[3].signals.size() == 1 &&
              s_sent[3].waits == Waits{{made, copy}, {shown, detour - 1}}, "a detour does not wait for what was before it");
      const auto over = s_sent[3].signals[0];
      Require(name, "place", s_sent[4].queue == shows && !s_sent[4].commands && s_sent[4].waits == Waits{over} && over.second == detour &&
              s_sent[4].signals == Waits{{ready, 1}, {shown, detour}}, "nothing takes the detour's place on the scheduler's queue");

      // Right behind it another: that queue's order is enough. A frame that was filled on that queue is not waited for either.
      frame.made_on_graphics = true;
      presenter.BeginCommand(true);
      frame.WhenMade(presenter);
      (void)presenter.Submit();
      Require(name, "second detour", s_sent.size() == 7 && s_sent[5].queue == graphics && s_sent[5].waits.empty(), "two detours in a row are pulled apart");
      // With a pass in between it waits for that one.
      presenter.BeginCommand();
      const uint64_t between = presenter.Submit();
      presenter.BeginCommand(true);
      (void)presenter.Submit();
      Require(name, "detour after a pass", s_sent.size() == 10 && s_sent[8].queue == graphics && s_sent[8].waits == Waits{{shown, between}},
              "a detour went ahead of a pass before it");
      Require(name, "detours", presenter.Detours() == 3, "the detours are not counted");

      // For a scheduler that is always open: what was recorded goes ahead, what follows goes over the graphics queue, also after a wait in between.
      (void)maker.Current().Handle();
      const uint64_t before = maker.CurrentTick();
      maker.NeedGraphics();
      Require(name, "asked", maker.CurrentTick() == before + 1 && s_sent.size() == 11 && s_sent[10].queue == copies, "what came before was not sent ahead");
      vk::SemaphoreSignalInfo open{};
      open.semaphore = gate;
      open.value = 1;
      RequireVk(name, "open the gate", m_device.signalSemaphore(&open), "vkSignalSemaphore");
      (void)maker.Current().Handle();
      maker.Wait(maker.CurrentTick());
      (void)maker.Current().Handle();
      maker.Flush();
      Require(name, "after a wait", s_sent.size() == 15 && s_sent[11].queue == graphics && s_sent[13].queue == graphics, "a wait in between ended the detour");
      maker.Finish();

      // A copy whose recording made the scheduler submit in between is there with the last part.
      {
        const Presenter::Frame::Filling filling(older, maker);
        (void)maker.Current().Handle();
        maker.Wait(maker.CurrentTick());
        (void)maker.Current().Handle();
      }
      Require(name, "last part", older.made_tick == maker.CurrentTick(), "a frame is said to be there before its last part is");
      maker.Finish();

      // What is done is not waited for.
      frame.made_on_graphics = false;
      s_sent.clear();
      presenter.BeginCommand();
      frame.WhenMade(presenter);
      (void)presenter.Submit();
      Require(name, "done", s_sent.size() == 1 && s_sent[0].waits.empty(), "a copy that is done is waited for");

      // The own queue starves: everything makes the detour, also what never asked for the graphics queue; and back.
      s_sent.clear();
      presenter.AllOverGraphics(true);
      presenter.BeginCommand();
      (void)presenter.Submit();
      presenter.AllOverGraphics(false);
      presenter.BeginCommand();
      (void)presenter.Submit();
      Require(name, "all over graphics", s_sent.size() == 3 && s_sent[0].queue == graphics && s_sent[0].commands && !s_sent[1].commands && s_sent[2].queue == shows && s_sent[2].commands,
              "the way over the graphics queue is not taken for all, or not left again");
      presenter.Shutdown();
      maker.Shutdown();
      m_device.destroySemaphore(ready, nullptr);
    }
    gpu.present_queue = nullptr;
    gpu.flip_queue = nullptr;
    gpu.present_queue_family = static_cast<uint32_t>(-1);
    {
      // A device without such a queue, or KYTY_PRESENT_QUEUE=0: one submission each on the graphics queue, and nothing waits for anything.
      RenderContext context(gpu);
      CommandScheduler presenter(context, gpu, CommandScheduler::Work::Presents);
      s_sent.clear();
      Presenter::Frame frame;
      frame.made_tick = context.GetCommandScheduler().CurrentTick();
      for (const bool draws : {false, true, true, false}) {
        presenter.BeginCommand(draws);
        frame.WhenMade(presenter);
        (void)presenter.Submit();
      }
      Require(name, "no other queue", !presenter.OwnQueue() && presenter.Detours() == 0 && s_sent.size() == 4 &&
              std::ranges::all_of(s_sent, [&](const Sent &s) { return s.queue == graphics && s.commands && s.waits.empty() && s.signals.size() == 1; }),
              "without another queue it is not as it always was");
      presenter.Shutdown();
    }
    VULKAN_HPP_DEFAULT_DISPATCHER.vkQueueSubmit = s_submit;
    m_device.destroySemaphore(gate, nullptr);

    CheckOwnQueueWatch();
    CheckPresentQueueChoice();
    CheckPassTimes();
    CopyRoute route;
    Require(name, "route", !route.OnGraphics(0) && route.OnGraphics(1), "a copy does not follow the presenter to the graphics queue");
    for (uint32_t i = 1; i < CopyRoute::kPictures; i++) Require(name, "route stays", route.OnGraphics(1), "the copy left the graphics queue at once");
    Require(name, "route back", !route.OnGraphics(1) && route.OnGraphics(2), "the copy does not go back, or not there again");
    std::printf("[host]    %-32s ok\n", name);
  }

  void CheckGpuMappedRangeLifecycle() {
    EnsureRuntimeContext();
    RenderContext context(m_runtime_context);
    auto &scheduler = context.GetCommandScheduler();
    scheduler.Begin();
    context.InitializeGpu(nullptr);
    auto &resources = context;

    constexpr uint64_t base = 0x0000000200000000ull;
    constexpr uint64_t page = 0x4000;
    const auto cpu_only_tick = scheduler.CurrentTick();
    resources.MapMemory(base, page * 4);
    resources.MapMemory(base + page * 2, page * 4);
    Require("GpuMappedRangeLifecycle", "union",
            resources.IsMapped(base, page * 6) &&
                !resources.IsMapped(base, page * 7),
            "overlapping maps did not form one interval union");

    resources.UnmapMemory(base + page * 2, page * 2);
    Require("GpuMappedRangeLifecycle", "subtract",
            resources.IsMapped(base, page * 2) &&
                resources.IsMapped(base + page * 4, page * 2) &&
                !resources.IsMapped(base, page * 6),
            "partial unmap did not punch the expected interval hole");

    resources.UnmapMemory(base + page * 2, page * 2);
    Require("GpuMappedRangeLifecycle", "idempotent unmap",
            resources.IsMapped(base, page * 2) &&
                resources.IsMapped(base + page * 4, page * 2),
            "unmapping an absent interval changed neighboring mappings");

    resources.UnmapMemory(base, page * 6);
    Require("GpuMappedRangeLifecycle", "clear",
            !resources.IsMapped(base, page * 6),
            "full unmap did not clear the interval union");

    constexpr uint64_t old_prt = base + page * 8;
    constexpr uint64_t new_prt = base + page * 16;
    resources.MapMemory(old_prt, page * 4);
    resources.UnmapMemory(old_prt, page * 4);
    resources.MapMemory(new_prt, page * 6);
    Require("GpuMappedRangeLifecycle", "PRT replacement",
            !resources.IsMapped(old_prt, page * 4) &&
                resources.IsMapped(new_prt, page * 6) &&
                scheduler.CurrentTick() == cpu_only_tick,
            "CPU-only unmaps submitted GPU work or lost full PRT coverage");

    scheduler.Finish();
    context.ShutdownGpu();
    std::printf("[host]    %-32s ok\n", "GpuMappedRangeLifecycle");
  }

  void CheckStreamBufferRing() {
    EnsureRuntimeContext();
    RenderContext context(m_runtime_context);
    auto &scheduler = context.GetCommandScheduler();
    scheduler.Begin();
    // The buffer cache that owned the utility streams is gone; what it asked of them is asked of streams made here.
    StreamBuffer fixed_download_stream(m_runtime_context, scheduler,
                                       MemoryUsage::Download, 64ull << 20);
    auto *fixed_download = &fixed_download_stream;
    const auto fixed_handle = fixed_download->Handle();
    Require("StreamBufferRing", "utility ownership",
            fixed_download->Usage() == MemoryUsage::Download &&
                fixed_download->Size() == (64ull << 20) &&
                fixed_handle != nullptr,
            "stream buffer does not match its requested usage and size");
    const auto [oversized_download, oversized_offset] =
        fixed_download->Map(fixed_download->Size() + 4, 64, false);
    const auto [download_probe, download_probe_offset] =
        fixed_download->Map(64, 64, false);
    Require("StreamBufferRing", "fixed download utility",
            oversized_download == nullptr && oversized_offset == 0 &&
                download_probe != nullptr && download_probe_offset == 0 &&
                fixed_download->Size() == (64ull << 20) &&
                fixed_download->Handle() == fixed_handle,
            "oversized download replaced or corrupted the fixed shared ring");
    fixed_download->Commit();

    const std::array<uint8_t, 16> overflow_data{
        0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5,
        0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5};
    StreamBuffer upload_stream(m_runtime_context, scheduler,
                               MemoryUsage::Stream, 64ull << 20);
    const auto stream_offset =
        upload_stream.Copy(overflow_data.data(), overflow_data.size(), 16);
    Require("StreamBufferRing", "stream upload",
            upload_stream.Handle() != nullptr &&
                stream_offset < upload_stream.Size() &&
                std::memcmp(upload_stream.Mapped().data() + stream_offset,
                            overflow_data.data(), overflow_data.size()) == 0,
            "stream upload lost bytes");

    const auto atom =
        m_runtime_context.physical_device_properties.limits.nonCoherentAtomSize;
    uint64_t policy_size = 17;
    uint64_t policy_alignment = 12;
    uint64_t coherent_size = policy_size;
    uint64_t coherent_alignment = policy_alignment;
    Require("StreamBufferRing", "non-coherent reservation policy",
            StreamBufferTestAccess::NormalizeReservation(
                false, 256, policy_size, policy_alignment) &&
                policy_size == 256 && policy_alignment == 768 &&
                StreamBufferTestAccess::NormalizeReservation(
                    true, 256, coherent_size, coherent_alignment) &&
                coherent_size == 17 && coherent_alignment == 12,
            "non-coherent reservations are not isolated at the atom/texel LCM");
    const auto small_ring_size = std::max<uint64_t>(64, atom * 2);
    StreamBuffer stream(m_runtime_context, scheduler, MemoryUsage::Upload,
                        small_ring_size);
    const auto first_size =
        stream.IsCoherent() ? small_ring_size - 16 : small_ring_size - atom + 1;
    constexpr uint64_t blocked_size = 24;
    const auto [first, first_offset] = stream.Map(first_size, 16, false);
    Require("StreamBufferRing", "first allocation",
            first != nullptr && first_offset == 0,
            "initial stream allocation failed");
    std::memset(first, 0x5a, static_cast<size_t>(first_size));
    stream.Commit();

    const auto [oversize, oversize_offset] =
        stream.Map(small_ring_size + 1, 1, false);
    Require("StreamBufferRing", "oversize",
            oversize == nullptr && oversize_offset == 0,
            "oversize allocation was accepted");
    const auto [blocked, blocked_offset] = stream.Map(blocked_size, 1, false);
    const auto [blocked_again, blocked_again_offset] =
        stream.Map(blocked_size, 1, false);
    Require("StreamBufferRing", "transactional failure",
            blocked == nullptr && blocked_offset == 0 &&
                blocked_again == nullptr && blocked_again_offset == 0,
            "failed wrap mutated stream state");

    scheduler.Flush();
    const auto [wrapped, wrapped_offset] = stream.Map(blocked_size, 1);
    Require("StreamBufferRing", "watched wrap",
            wrapped != nullptr && wrapped_offset == 0,
            "completed watch did not release the wrapped allocation");
    stream.Commit();

    const auto download_alignment = atom / std::gcd<uint64_t>(atom, 12) * 12;
    const auto download_ring_size = std::max<uint64_t>(
        64, download_alignment + std::max<uint64_t>(atom, 16));
    StreamBuffer download(m_runtime_context, scheduler, MemoryUsage::Download,
                          download_ring_size);
    const auto [download_data, download_offset] = download.Map(16, 8);
    Require("StreamBufferRing", "download allocation",
            download_data != nullptr && download_offset == 0,
            "download stream is not host visible");
    download.Commit();
    scheduler.Flush();
    const auto [second_download, second_download_offset] = download.Map(16, 12);
    Require("StreamBufferRing", "download atom isolation",
            second_download != nullptr &&
                (download.IsCoherent() ||
                 (download_offset % atom == 0 &&
                  second_download_offset % atom == 0 &&
                  second_download_offset >= download_offset + atom)) &&
                second_download_offset % 12 == 0,
            "download reservations share a non-coherent atom or lost caller "
            "alignment");
    download.Commit();

    scheduler.Finish();
    download.Invalidate(download_offset, 16);
    std::printf("[host]    %-32s ok\n", "StreamBufferRing");
  }

  void CheckGpuSuspendPoint() {
    constexpr const char *name = "GpuSuspendPoint";
    EnsureRuntimeContext();
    auto &context = Renderer();
    context.InitializeGpu(nullptr);
    auto &gpu = context.GetGpu();
    auto &scheduler = context.GetCommandScheduler();
    CommandProcessor setup(context, 0);

    vk::SemaphoreTypeCreateInfo timeline_type{};
    timeline_type.sType = vk::StructureType::eSemaphoreTypeCreateInfo;
    timeline_type.semaphoreType = vk::SemaphoreType::eTimeline;
    vk::SemaphoreCreateInfo timeline_create{};
    timeline_create.sType = vk::StructureType::eSemaphoreCreateInfo;
    timeline_create.pNext = &timeline_type;
    vk::Semaphore gate = nullptr;
    Require(name, "timeline create",
            m_runtime_context.device.createSemaphore(
                &timeline_create, nullptr, &gate) == vk::Result::eSuccess,
            "failed to create the native completion gate");
    const auto signal = [&](uint64_t value) {
      vk::SemaphoreSignalInfo info{};
      info.sType = vk::StructureType::eSemaphoreSignalInfo;
      info.semaphore = gate;
      info.value = value;
      Require(name, "timeline signal",
              m_runtime_context.device.signalSemaphore(&info) ==
                  vk::Result::eSuccess,
              "failed to release native GPU work");
    };
    const auto finish = [&] {
      gpu.WaitForIdle();
      gpu.SendCommandSync([&] {
        scheduler.Finish();
        scheduler.WaitPriorityOperations(scheduler.CurrentTick() - 1);
      });
    };
    const auto write = [](uint32_t *packet, uint32_t *destination,
                          uint32_t value, bool predicated = false) {
      const auto address = reinterpret_cast<uint64_t>(destination);
      packet[0] = KYTY_PM4(5, Pm4::IT_WRITE_DATA, 0) | uint32_t{predicated};
      packet[1] = 0;
      packet[2] = static_cast<uint32_t>(address);
      packet[3] = static_cast<uint32_t>(address >> 32u);
      packet[4] = value;
    };

    uint32_t graphics_value = 0;
    uint32_t async_value = 0;
    std::array<uint32_t, 5> graphics_list{}, compute_list{};
    write(graphics_list.data(), &graphics_value, 17);
    write(compute_list.data(), &async_value, 29);
    // A frame can contain many lists. (The caches these must not age are gone.) Submit takes a flip watermark here and
    // below: without one it asks VideoOut, which this check runs without.
    for (uint32_t i = 0; i < 32; ++i) {
      gpu.Submit(graphics_list, 0);
      gpu.SubmitCompute(0x20, compute_list);
    }
    finish();
    Require(name, "command lists", graphics_value == 17 && async_value == 29,
            "individual graphics or compute lists were not executed");

    gpu.SendCommandSync([&] {
      setup.BufferInit();
      SubmitInfo blocked;
      blocked.AddWait(gate, 1);
      scheduler.Flush(blocked);
    });
    std::binary_semaphore first_returned{0};
    std::jthread first([&] {
      gpu.SuspendPoint();
      first_returned.release();
    });
    const bool first_nonblocking =
        first_returned.try_acquire_for(std::chrono::seconds(2));
    if (!first_nonblocking) {
      signal(1);
    }
    first.join();
    Require(name, "first call", first_nonblocking,
            "the first suspend point waited for native GPU completion");

    // Let the marker reach Vulkan while its completion remains gated.
    std::binary_semaphore marker_parsed{0};
    std::jthread parser([&] {
      gpu.WaitForIdle();
      marker_parsed.release();
    });
    const bool parser_nonblocking =
        marker_parsed.try_acquire_for(std::chrono::seconds(2));
    if (!parser_nonblocking) {
      signal(1);
    }
    parser.join();
    Require(name, "marker insertion", parser_nonblocking,
            "inserting a suspend point blocked the GPU command thread");

    // The native pipeline hands a suspend point over once the frame's GPU work has completed, so a point processed here
    // frees the next one without waiting for native work (the reverse of what the Vulkan renderer needed).
    std::binary_semaphore second_entered{0};
    std::binary_semaphore second_returned{0};
    std::jthread second([&] {
      second_entered.release();
      gpu.SuspendPoint();
      second_returned.release();
    });
    second_entered.acquire();
    const bool second_nonblocking =
        second_returned.try_acquire_for(std::chrono::seconds(2));

    uint32_t compute_value = 0;
    std::array<uint32_t, 5> compute_commands{};
    write(compute_commands.data(), &compute_value, 33);
    bool host_lane_responded = false;
    std::binary_semaphore compute_progress{0};
    std::jthread compute([&] {
      gpu.SubmitCompute(0x20, compute_commands);
      gpu.SendCommandSync([&] { host_lane_responded = true; });
      gpu.WaitForIdle();
      compute_progress.release();
    });
    const bool compute_did_not_wait =
        compute_progress.try_acquire_for(std::chrono::seconds(2));
    signal(1);
    second.join();
    compute.join();
    finish();
    Require(name, "second call", second_nonblocking,
            "a second suspend point waited for native GPU completion");
    Require(name, "independent queue progress",
            compute_did_not_wait && host_lane_responded && compute_value == 33,
            "waiting for a previous suspend point blocked compute submissions "
            "or the host command lane");
    Require(name, "frame count", gpu.GetFrameNum() == 2,
            "suspend-point insertion did not advance the frame counter once");

    // A marker must stay behind a stalled graphics stream, then clear its
    // predicate before the next stream. Async compute releases that stream.
    alignas(16) uint64_t predicate = 0;
    uint32_t label = 0;
    uint32_t prefix = 0;
    uint32_t skipped = 0;
    uint32_t after_reset = 0;
    const auto predicate_address = reinterpret_cast<uint64_t>(&predicate);
    const auto label_address = reinterpret_cast<uint64_t>(&label);
    std::array<uint32_t, 21> before{};
    before[0] = KYTY_PM4(4, Pm4::IT_SET_PREDICATION, 0);
    before[1] = (3u << 16u) | (1u << 8u);
    before[2] = static_cast<uint32_t>(predicate_address);
    before[3] = static_cast<uint32_t>(predicate_address >> 32u);
    write(before.data() + 4, &skipped, 11, true);
    write(before.data() + 9, &prefix, 22);
    before[14] = KYTY_PM4(7, Pm4::IT_WAIT_REG_MEM, 0);
    before[15] = 0x10u | 3u;
    before[16] = static_cast<uint32_t>(label_address);
    before[17] = static_cast<uint32_t>(label_address >> 32u);
    before[18] = 1;
    before[19] = UINT32_MAX;
    std::array<uint32_t, 5> after{};
    write(after.data(), &after_reset, 44, true);
    std::binary_semaphore lane_entered{0};
    std::binary_semaphore release_lane{0};
    gpu.SendCommand([&] {
      lane_entered.release();
      release_lane.acquire();
    });
    lane_entered.acquire();
    gpu.Submit(before, 0);
    std::binary_semaphore queued_returned{0};
    std::jthread queued([&] {
      gpu.SuspendPoint();
      queued_returned.release();
    });
    const bool queued_nonblocking =
        queued_returned.try_acquire_for(std::chrono::seconds(2));
    if (!queued_nonblocking) {
      release_lane.release();
      gpu.SendCommandSync([&] { label = 1; });
      queued.join();
      finish();
      Require(name, "queued insertion", false,
              "suspend-point insertion drained pending guest graphics");
    }
    queued.join();
    // The queued point is not processed yet, so it holds the caller of another one.
    std::binary_semaphore held_returned{0};
    std::jthread held([&] {
      gpu.SuspendPoint();
      held_returned.release();
    });
    const bool held_overtook_queued =
        held_returned.try_acquire_for(std::chrono::milliseconds(100));
    gpu.Submit(after, 0);
    release_lane.release();
    bool prefix_reached = false;
    bool graphics_ordered = false;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(2);
    do {
      gpu.SendCommandSync([&] {
        prefix_reached = prefix == 22;
        graphics_ordered = skipped == 0 && after_reset == 0;
      });
      std::this_thread::yield();
    } while (!prefix_reached && std::chrono::steady_clock::now() < deadline);
    std::array<uint32_t, 5> release_graphics{};
    write(release_graphics.data(), &label, 1);
    gpu.SubmitCompute(0x20, release_graphics);
    held.join();
    finish();
    Require(name, "one outstanding point", !held_overtook_queued,
            "a suspend point returned before the one ahead of it was processed");
    Require(name, "graphics FIFO",
            prefix_reached && graphics_ordered && skipped == 0,
            "suspend point or later graphics overtook a stalled graphics stream");
    Require(name, "graphics reset", after_reset == 44,
            "suspend point preserved the previous frame's predicate");

    // Delay the completion callback beyond the owner's shutdown when possible.
    // Its credit must remain alive independently of the GuestGpu object.
    std::binary_semaphore priority_entered{0};
    std::binary_semaphore release_priority{0};
    gpu.SendCommandSync([&] {
      scheduler.DeferPriorityOperation([&] {
        priority_entered.release();
        release_priority.acquire();
      });
      SubmitInfo blocked;
      blocked.AddWait(gate, 2);
      scheduler.Flush(blocked);
    });
    gpu.SuspendPoint();
    gpu.WaitForIdle();
    std::binary_semaphore shutdown_returned{0};
    std::jthread shutdown([&] {
      context.ShutdownGpu();
      shutdown_returned.release();
    });
    const bool shutdown_overtook_native =
        shutdown_returned.try_acquire_for(std::chrono::milliseconds(100));
    signal(2);
    priority_entered.acquire();
    if (!shutdown_overtook_native) {
      (void)shutdown_returned.try_acquire_for(std::chrono::seconds(2));
    }
    release_priority.release();
    shutdown.join();
    scheduler.DrainPriorityOperations();
    m_runtime_context.device.destroySemaphore(gate, nullptr);
    Require(name, "shutdown native completion", !shutdown_overtook_native,
            "shutdown returned while the suspend point was still executing");
    std::printf("[host]    %-32s ok\n", name);
  }

  // Without the DMA, GDS, guest fault and storage readback parts, which went with the renderer's caches.
  void CheckGpuCommandLane() {
    EnsureRuntimeContext();
    auto &context = Renderer();
    context.InitializeGpu(nullptr);
    auto &gpu = context.GetGpu();
    // Submit below takes a flip watermark: without one it asks VideoOut, which this check runs without.

    const auto caller_thread = std::this_thread::get_id();
    std::thread::id gpu_thread;
    std::thread::id nested_thread;
    uint32_t order = 0;
    gpu.SendCommand([&order] { order = 1; });
    gpu.SendCommandSync([&] {
      gpu_thread = std::this_thread::get_id();
      Require("GpuCommandLane", "FIFO", order == 1,
              "synchronous command overtook an older host command");
      Require("GpuCommandLane", "GPU context", GuestGpu::IsGpuThread(),
              "host command did not run on the GPU thread");
      gpu.SendCommandSync(
          [&nested_thread] { nested_thread = std::this_thread::get_id(); });
      order = 2;
    });
    Require(
        "GpuCommandLane", "dispatch thread",
        order == 2 && gpu_thread != caller_thread &&
            nested_thread == gpu_thread,
        "host command did not run on the GPU thread or nested sync deadlocked");

    {
      const auto make_release_mem =
          [](uint32_t data_sel, uint32_t interrupt_selector, void *destination,
             uint64_t value, uint32_t action = 0x28u,
             uint32_t gcr_cntl = 1u << 9u) {
            std::array<uint32_t, 8> packet{};
            const auto address = reinterpret_cast<uint64_t>(destination);
            const auto event_index = (action >= 0x2fu ? 6u : 5u);
            packet[0] = KYTY_PM4(8, Pm4::IT_RELEASE_MEM, 0);
            packet[1] = action | (event_index << 8u) | (gcr_cntl << 12u);
            packet[2] = (interrupt_selector << 24u) | (data_sel << 29u);
            packet[3] = static_cast<uint32_t>(address);
            packet[4] = static_cast<uint32_t>(address >> 32u);
            packet[5] = static_cast<uint32_t>(value);
            packet[6] = static_cast<uint32_t>(value >> 32u);
            packet[7] = 0x123u;
            return packet;
          };

      vk::SemaphoreTypeCreateInfo timeline_type{};
      timeline_type.sType = vk::StructureType::eSemaphoreTypeCreateInfo;
      timeline_type.semaphoreType = vk::SemaphoreType::eTimeline;
      vk::SemaphoreCreateInfo timeline_create{};
      timeline_create.sType = vk::StructureType::eSemaphoreCreateInfo;
      timeline_create.pNext = &timeline_type;
      vk::Semaphore blocked_timeline = nullptr;
      Require("GpuCommandLane", "blocked timeline create",
              m_runtime_context.device.createSemaphore(
                  &timeline_create, nullptr, &blocked_timeline) ==
                      vk::Result::eSuccess &&
                  blocked_timeline != nullptr,
              "failed to create the blocked GPU timeline");

      constexpr uint64_t release_tick = 1;
      auto &gpu_scheduler = context.GetCommandScheduler();
      auto processor = std::make_unique<CommandProcessor>(context, 0);
      gpu.SendCommandSync([&] {
        processor->BufferInit();
        SubmitInfo blocked_submit;
        blocked_submit.AddWait(blocked_timeline, release_tick);
        gpu_scheduler.Flush(blocked_submit);
      });

      std::binary_semaphore parser_complete{0};
      alignas(uint64_t) uint64_t interrupt_only_gds_label = UINT64_MAX;
      alignas(uint64_t) uint64_t cb_db_release_label = UINT64_MAX;
      bool parser_kept_nonblocking_boundaries = false;
      bool host_resource_retired = false;
      bool cpu_unmap_did_not_submit = false;
      std::jthread no_gpu_wait([&] {
        gpu.SendCommandSync([&] {
          processor->BufferInit();
          const auto tick_before = gpu_scheduler.CurrentTick();
          gpu_scheduler.DeferOperation([&] { host_resource_retired = true; });
          constexpr uint64_t cpu_only_address = 0x0000000200400000ull;
          context.MapMemory(cpu_only_address, 0x4000);
          context.UnmapMemory(cpu_only_address, 0x4000);
          cpu_unmap_did_not_submit =
              gpu_scheduler.CurrentTick() == tick_before &&
              !host_resource_retired &&
              !context.IsMapped(cpu_only_address, 0x4000);
          auto packet = make_release_mem(0, 0, nullptr, 0);
          Pm4Execution execution;
          const auto result = processor->Process(execution, packet);
          const bool cache_event_did_not_submit =
              result == Pm4ProcessResult::Complete &&
              gpu_scheduler.CurrentTick() == tick_before;

          const auto cb_db_tick = gpu_scheduler.CurrentTick();
          auto cb_db_release =
              make_release_mem(2, 0, &cb_db_release_label, 0, 0x14u, 0);
          Pm4Execution cb_db_execution;
          const auto cb_db_result =
              processor->Process(cb_db_execution, cb_db_release);
          const bool cb_db_release_did_not_submit =
              cb_db_result == Pm4ProcessResult::Complete &&
              cb_db_release_label == 0 &&
              gpu_scheduler.CurrentTick() == cb_db_tick;

          for (const auto gcr : {0u, 1u << 9u}) {
            const auto before = Sync::ReadReferenceClock();
            auto timestamp =
                make_release_mem(3, 0, &cb_db_release_label, UINT64_MAX, 0x14u, gcr);
            Pm4Execution timestamp_execution;
            const auto timestamp_result =
                processor->Process(timestamp_execution, timestamp);
            Require("GpuCommandLane", "timestamp write",
                    timestamp_result == Pm4ProcessResult::Complete &&
                        cb_db_release_label >= before &&
                        cb_db_release_label <= Sync::ReadReferenceClock() &&
                        gpu_scheduler.CurrentTick() == cb_db_tick,
                    "timestamp write failed, returned an invalid time, or "
                    "submitted extra GPU work");
          }

          auto gds_interrupt_only =
              make_release_mem(5, 1, &interrupt_only_gds_label, 1ull << 16u);
          Pm4Execution gds_interrupt_execution;
          const auto interrupt_tick = gpu_scheduler.CurrentTick();
          const auto interrupt_result =
              processor->Process(gds_interrupt_execution, gds_interrupt_only);
          parser_kept_nonblocking_boundaries =
              cache_event_did_not_submit &&
              cb_db_release_did_not_submit &&
              interrupt_result == Pm4ProcessResult::Complete &&
              gpu_scheduler.CurrentTick() == interrupt_tick &&
              interrupt_only_gds_label == UINT64_MAX;
        });
        parser_complete.release();
      });
      const bool parser_did_not_wait_gpu =
          parser_complete.try_acquire_for(std::chrono::seconds(2));

      vk::SemaphoreSignalInfo signal_info{};
      signal_info.sType = vk::StructureType::eSemaphoreSignalInfo;
      signal_info.semaphore = blocked_timeline;
      signal_info.value = release_tick;
      Require("GpuCommandLane", "blocked timeline signal",
              m_runtime_context.device.signalSemaphore(&signal_info) ==
                  vk::Result::eSuccess,
              "failed to release the blocked GPU timeline");
      no_gpu_wait.join();
      gpu.SendCommandSync([&] { gpu_scheduler.Finish(); });
      m_runtime_context.device.destroySemaphore(blocked_timeline, nullptr);
      Require("GpuCommandLane", "CPU-only unmap with pending host retirement",
              parser_did_not_wait_gpu && cpu_unmap_did_not_submit &&
                  host_resource_retired,
              "CPU-only unmap submitted or waited for unrelated native work");
      Require("GpuCommandLane", "nonblocking GPU packets",
              parser_did_not_wait_gpu && parser_kept_nonblocking_boundaries,
              "a cache event, GL2 writeback, or interrupt used the wrong "
              "submission behavior");

      alignas(uint64_t) uint64_t release_label = 0;
      gpu.SendCommandSync([&] {
        processor->BufferInit();

        // Every end-of-pipe and end-of-shader action, with or without GL2
        // writeback, writes each label size and submits nothing for its interrupt.
        for (const uint32_t action : {0x04u, 0x14u, 0x28u, 0x2bu, 0x2du, 0x2fu, 0x30u}) {
          for (const uint32_t gcr : {0u, 1u << 9u}) {
            for (const uint32_t data_sel : {1u, 2u, 3u}) {
              release_label = 0;
              const auto clock_before = Sync::ReadReferenceClock();
              auto release = make_release_mem(data_sel, 2, &release_label,
                                              0x1122334455667788ull, action, gcr);
              release[3] |= 1u; // ADDRESS_LO starts at bit 2.
              Pm4Execution release_execution;
              const auto release_tick = gpu_scheduler.CurrentTick();
              const auto release_result =
                  processor->Process(release_execution, release);
              bool label_written =
                  release_label == (data_sel == 1 ? 0x55667788ull : 0x1122334455667788ull);
              if (data_sel == 3) {
                label_written = release_label >= clock_before &&
                                release_label <= Sync::ReadReferenceClock();
              }
              Require("GpuCommandLane", "release with write-confirm interrupt",
                      release_result == Pm4ProcessResult::Complete &&
                          label_written &&
                          gpu_scheduler.CurrentTick() == release_tick,
                      "an end-of-pipe action lost its label or submitted work");
            }
          }
        }
      });
      gpu.SendCommandSync([&] {
        gpu_scheduler.Finish();
        gpu_scheduler.WaitPriorityOperations(gpu_scheduler.CurrentTick() - 1);
      });
    }

    alignas(uint32_t) uint32_t packet_marker_a = 0;
    alignas(uint32_t) uint32_t packet_marker_b = 0;
    const auto write_packet = [](uint32_t *packet, uint32_t *destination,
                                 uint32_t value) {
      const auto destination_address = reinterpret_cast<uint64_t>(destination);
      packet[0] = KYTY_PM4(5, Pm4::IT_WRITE_DATA, 0);
      packet[1] = 0;
      packet[2] = static_cast<uint32_t>(destination_address);
      packet[3] = static_cast<uint32_t>(destination_address >> 32u);
      packet[4] = value;
    };

    uint32_t live_graphics_value = 0;
    std::array<uint32_t, 5> live_graphics_commands{};
    write_packet(live_graphics_commands.data(), &live_graphics_value, 11);
    std::binary_semaphore graphics_gate_entered{0};
    std::binary_semaphore graphics_gate_release{0};
    gpu.SendCommand([&] {
      graphics_gate_entered.release();
      graphics_gate_release.acquire();
    });
    gpu.Submit(live_graphics_commands, 0);
    graphics_gate_entered.acquire();
    live_graphics_commands[4] = 22;
    graphics_gate_release.release();
    gpu.WaitForIdle();
    Require("GpuCommandLane", "borrowed graphics commands",
            live_graphics_value == 22,
            "graphics submission executed a copied PM4 stream");

    uint32_t live_compute_value = 0;
    std::array<uint32_t, 5> live_compute_commands{};
    write_packet(live_compute_commands.data(), &live_compute_value, 33);
    std::binary_semaphore compute_gate_entered{0};
    std::binary_semaphore compute_gate_release{0};
    gpu.SendCommand([&] {
      compute_gate_entered.release();
      compute_gate_release.acquire();
    });
    gpu.SubmitCompute(0x20, live_compute_commands);
    compute_gate_entered.acquire();
    live_compute_commands[4] = 44;
    compute_gate_release.release();
    gpu.WaitForIdle();
    Require("GpuCommandLane", "borrowed compute commands",
            live_compute_value == 44,
            "compute submission executed a copied PM4 stream");

    LibKernel::EventQueue::KernelEqueue interrupt_queue =
        LibKernel::EventQueue::KERNEL_EQUEUE_INVALID;
    uint32_t graphics_interrupt_udata = 0;
    uint32_t compute_interrupt_udata = 0;
    uint32_t other_compute_interrupt_udata = 0;
    const bool interrupt_queue_ready =
        LibKernel::EventQueue::KernelCreateEqueue(&interrupt_queue,
                                                  "pm4-interrupts") == 0 &&
        Sync::AddEqEvent(context, interrupt_queue, 0,
                         &graphics_interrupt_udata) == 0 &&
        Sync::AddEqEvent(context, interrupt_queue, 0x20,
                         &compute_interrupt_udata) == 0 &&
        Sync::AddEqEvent(context, interrupt_queue, 0x21,
                         &other_compute_interrupt_udata) == 0;
    Require("GpuCommandLane", "interrupt queue", interrupt_queue_ready,
            "failed to register the PM4 interrupt events");

    const auto make_interrupt_packet =
        [](uint32_t data_selector, uint32_t interrupt_selector,
           void *destination, uint64_t value, uint32_t context_id) {
          std::array<uint32_t, 8> packet{};
          const auto address = reinterpret_cast<uint64_t>(destination);
          packet[0] = KYTY_PM4(8, Pm4::IT_RELEASE_MEM, 0);
          packet[1] = 0x28u | (5u << 8u);
          packet[2] = (interrupt_selector << 24u) | (data_selector << 29u);
          packet[3] = static_cast<uint32_t>(address);
          packet[4] = static_cast<uint32_t>(address >> 32u);
          packet[5] = static_cast<uint32_t>(value);
          packet[6] = static_cast<uint32_t>(value >> 32u);
          packet[7] = context_id & 0x07ffffffu;
          return packet;
        };
    // Waits only for submitted work, so an interrupt arrives only through its
    // end-of-slice flush.
    const auto finish_gpu = [&] {
      gpu.SendCommandSync([&] {
        auto &scheduler = context.GetCommandScheduler();
        scheduler.WaitPriorityOperations(scheduler.CurrentTick() - 1);
      });
    };
    const auto wait_for_interrupt =
        [&](LibKernel::EventQueue::KernelEvent &event, int &count) {
          LibKernel::KernelUseconds timeout = 0;
          return LibKernel::EventQueue::KernelWaitEqueue(
              interrupt_queue, &event, 1, &count, &timeout);
        };

    // What the event holds for a context id (KYTY_AGC_EVENT_DATA_PACKED: the event's id in the lower half).
    auto event_data = [](uint32_t context_id, uint32_t event_id) -> intptr_t {
      return AgcEventDataPacked() ? static_cast<intptr_t>((uint64_t{context_id} << 16u) | event_id)
                                  : static_cast<intptr_t>(context_id);
    };

    // kDataAfterWriteConfirm writes its label without an interrupt.
    uint32_t no_interrupt_graphics_value = 0;
    auto no_interrupt_graphics_commands =
        make_interrupt_packet(1, 3, &no_interrupt_graphics_value, 55, 0);
    gpu.Submit(no_interrupt_graphics_commands, 0);
    gpu.WaitForIdle();
    finish_gpu();

    LibKernel::EventQueue::KernelEvent interrupt_event{};
    int interrupt_count = 0;
    const auto no_graphics_interrupt_wait =
        wait_for_interrupt(interrupt_event, interrupt_count);
    Require("GpuCommandLane", "no implicit graphics interrupt",
            no_graphics_interrupt_wait == LibKernel::KERNEL_ERROR_ETIMEDOUT &&
                interrupt_count == 0 && no_interrupt_graphics_value == 55,
            "kDataAfterWriteConfirm or graphics submission completion raised an "
            "interrupt");

    auto live_interrupt_commands =
        make_interrupt_packet(0, 1, nullptr, 0, 0x234u);
    std::binary_semaphore interrupt_gate_entered{0};
    std::binary_semaphore interrupt_gate_release{0};
    gpu.SendCommand([&] {
      interrupt_gate_entered.release();
      interrupt_gate_release.acquire();
    });
    gpu.SubmitCompute(0x20, live_interrupt_commands);
    interrupt_gate_entered.acquire();
    live_interrupt_commands[2] = 0;
    interrupt_gate_release.release();
    gpu.WaitForIdle();
    finish_gpu();

    interrupt_count = 0;
    const auto no_interrupt_wait =
        wait_for_interrupt(interrupt_event, interrupt_count);
    Require("GpuCommandLane", "no implicit completion interrupt",
            no_interrupt_wait == LibKernel::KERNEL_ERROR_ETIMEDOUT &&
                interrupt_count == 0,
            "submission completion synthesized an interrupt absent from the "
            "executed PM4 stream");

    uint32_t graphics_interrupt_label = 0xa5a5a5a5u;
    auto graphics_interrupt_commands = make_interrupt_packet(
        1, 1, &graphics_interrupt_label, 0x11223344u, 0);
    gpu.Submit(graphics_interrupt_commands, 0);
    gpu.WaitForIdle();
    finish_gpu();

    interrupt_count = 0;
    const auto graphics_interrupt_wait =
        wait_for_interrupt(interrupt_event, interrupt_count);
    Require("GpuCommandLane", "graphics interrupt routing",
            graphics_interrupt_wait == 0 && interrupt_count == 1 &&
                interrupt_event.ident == 0 && interrupt_event.data == 0 &&
                interrupt_event.udata == &graphics_interrupt_udata &&
                graphics_interrupt_label == 0xa5a5a5a5u,
            "graphics kOnly interrupt was misrouted or wrote its label");

    uint32_t compute_interrupt_label = 0x5a5a5a5au;
    auto compute_interrupt_commands = make_interrupt_packet(
        1, 0, &compute_interrupt_label, 0x55667788u, 0x456u);
    std::binary_semaphore compute_interrupt_gate_entered{0};
    std::binary_semaphore compute_interrupt_gate_release{0};
    gpu.SendCommand([&] {
      compute_interrupt_gate_entered.release();
      compute_interrupt_gate_release.acquire();
    });
    gpu.SubmitCompute(0x20, compute_interrupt_commands);
    compute_interrupt_gate_entered.acquire();
    compute_interrupt_commands[2] |= 1u << 24u;
    compute_interrupt_gate_release.release();
    gpu.WaitForIdle();
    finish_gpu();

    interrupt_count = 0;
    const auto compute_interrupt_wait =
        wait_for_interrupt(interrupt_event, interrupt_count);
    const bool compute_interrupt_matches =
        compute_interrupt_wait == 0 && interrupt_count == 1 &&
        interrupt_event.ident == 0x20 && interrupt_event.data == event_data(0x456u, 0x20) &&
        interrupt_event.udata == &compute_interrupt_udata &&
        compute_interrupt_label == 0x55667788u;

    uint64_t compute_clock_label = 0;
    auto compute_clock_commands = make_interrupt_packet(
        3, 1, &compute_clock_label, 0, 0x567u);
    gpu.SubmitCompute(0x20, compute_clock_commands);
    gpu.WaitForIdle();
    finish_gpu();

    interrupt_count = 0;
    const auto compute_clock_wait =
        wait_for_interrupt(interrupt_event, interrupt_count);
    const bool compute_clock_matches =
        compute_clock_wait == 0 && interrupt_count == 1 &&
        interrupt_event.ident == 0x20 && interrupt_event.data == event_data(0x567u, 0x20) &&
        interrupt_event.udata == &compute_interrupt_udata &&
        compute_clock_label != 0;

    constexpr uint64_t compute_done_value = 0x1234567887654321ull;
    uint64_t compute_done_label = 0;
    auto compute_done_commands = make_interrupt_packet(
        2, 2, &compute_done_label, compute_done_value, 0x678u);
    compute_done_commands[1] = 0x62fu; // CS_DONE, shader-done index, no GCR action.
    gpu.SubmitCompute(0x20, compute_done_commands);
    gpu.WaitForIdle();
    finish_gpu();

    interrupt_count = 0;
    const auto compute_done_wait =
        wait_for_interrupt(interrupt_event, interrupt_count);
    Require("GpuCommandLane", "CS_DONE write-confirm interrupt",
            compute_done_wait == 0 && interrupt_count == 1 &&
                interrupt_event.ident == 0x20 && interrupt_event.data == event_data(0x678u, 0x20) &&
                interrupt_event.udata == &compute_interrupt_udata &&
                compute_done_label == compute_done_value,
            "CS_DONE lost its full 64-bit label write or write-confirm interrupt");

    auto send_context_commands = make_interrupt_packet(0, 4, nullptr, 0, 0x789u);
    gpu.SubmitCompute(0x20, send_context_commands);
    gpu.WaitForIdle();
    finish_gpu();

    interrupt_count = 0;
    const auto send_context_wait =
        wait_for_interrupt(interrupt_event, interrupt_count);
    Require("GpuCommandLane", "kSendIntCtx interrupt",
            send_context_wait == 0 && interrupt_count == 1 &&
                interrupt_event.ident == 0x20 && interrupt_event.data == event_data(0x789u, 0x20),
            "kSendIntCtx lost its interrupt or context id");

    // Repeats of the newest undelivered data count in its event instead of queuing.
    for (const uint32_t data : {1u, 1u, 2u, 3u, 3u}) {
      context.TriggerInterrupt(0, data);
    }
    const bool coalesced =
        wait_for_interrupt(interrupt_event, interrupt_count) == 0 && interrupt_event.fflags == 2 &&
        wait_for_interrupt(interrupt_event, interrupt_count) == 0 && interrupt_event.data == event_data(2u, 0) &&
        wait_for_interrupt(interrupt_event, interrupt_count) == 0 && interrupt_event.data == event_data(3u, 0);
    Require("GpuCommandLane", "interrupt coalescing", coalesced,
            "undelivered interrupts with the same data were not counted in one event");

    interrupt_count = 0;
    const auto extra_interrupt_wait =
        wait_for_interrupt(interrupt_event, interrupt_count);
    const auto delete_other_compute_event =
        Sync::DeleteEqEvent(context, interrupt_queue, 0x21);
    LibKernel::EventQueue::KernelDeleteEqueue(interrupt_queue);
    context.TriggerInterrupt(0, 0);
    context.TriggerInterrupt(0x20, 0);
    context.TriggerInterrupt(0x21, 0);
    Require("GpuCommandLane", "compute interrupt routing",
            compute_interrupt_matches && compute_clock_matches &&
                extra_interrupt_wait == LibKernel::KERNEL_ERROR_ETIMEDOUT &&
                interrupt_count == 0 && delete_other_compute_event == 0,
            "compute kOnly interrupt was misrouted, broadcast, or lost a "
            "label write");

    std::array<uint32_t, 1024> polling_loop{};
    for (size_t i = 0; i < polling_loop.size() - 4; i += 2) {
      polling_loop[i] = KYTY_PM4(2, Pm4::IT_NOP, Pm4::R_ZERO);
      polling_loop[i + 1] = 0;
    }
    const auto loop_address = reinterpret_cast<uint64_t>(polling_loop.data());
    polling_loop[1020] = KYTY_PM4(4, Pm4::IT_INDIRECT_BUFFER, 0);
    polling_loop[1021] = static_cast<uint32_t>(loop_address);
    polling_loop[1022] = static_cast<uint32_t>(loop_address >> 32u);
    polling_loop[1023] =
        0x0f200000u | static_cast<uint32_t>(polling_loop.size());

    std::array<uint32_t, 14> polling_commands{};
    write_packet(polling_commands.data(), &packet_marker_a, 11);
    polling_commands[5] = KYTY_PM4(4, Pm4::IT_INDIRECT_BUFFER, 0);
    polling_commands[6] = static_cast<uint32_t>(loop_address);
    polling_commands[7] = static_cast<uint32_t>(loop_address >> 32u);
    polling_commands[8] =
        0x0f200000u | static_cast<uint32_t>(polling_loop.size());
    write_packet(polling_commands.data() + 9, &packet_marker_b, 22);
    std::binary_semaphore stream_gate_entered{0};
    std::binary_semaphore stream_gate_release{0};
    gpu.SendCommand([&] {
      stream_gate_entered.release();
      stream_gate_release.acquire();
    });
    gpu.Submit(polling_commands, 0);
    stream_gate_entered.acquire();
    stream_gate_release.release();
    uint32_t packet_marker_a_at_callback = UINT32_MAX;
    uint32_t packet_marker_b_at_callback = UINT32_MAX;
    for (uint32_t attempt = 0; attempt < 8 && packet_marker_a_at_callback != 11;
         attempt++) {
      gpu.SendCommandSync([&] {
        if (packet_marker_a == 11 && packet_marker_b == 0) {
          packet_marker_a_at_callback = packet_marker_a;
          packet_marker_b_at_callback = packet_marker_b;
          polling_commands[13] = 33;
          polling_loop[1020] = KYTY_PM4(2, Pm4::IT_NOP, Pm4::R_ZERO);
          polling_loop[1021] = 0;
          polling_loop[1022] = KYTY_PM4(2, Pm4::IT_NOP, Pm4::R_ZERO);
          polling_loop[1023] = 0;
        }
      });
      std::this_thread::yield();
    }
    gpu.WaitForIdle();
    Require("GpuCommandLane", "packet-boundary command polling",
            packet_marker_a_at_callback == 11 &&
                packet_marker_b_at_callback == 0 && packet_marker_a == 11 &&
                packet_marker_b == 33,
            "host command waited for an entire PM4 stream or resumed a copied "
            "stream");

    uint32_t label = 0;
    uint32_t prefix = 0;
    uint32_t suffix = 0;
    const auto address = [](const void *value) {
      return reinterpret_cast<uint64_t>(value);
    };
    std::array<uint32_t, 17> commands{};
    commands[0] = KYTY_PM4(5, Pm4::IT_WRITE_DATA, 0);
    commands[1] = 0;
    commands[2] = static_cast<uint32_t>(address(&prefix));
    commands[3] = static_cast<uint32_t>(address(&prefix) >> 32u);
    commands[4] = 11;
    commands[5] = KYTY_PM4(7, Pm4::IT_WAIT_REG_MEM, 0);
    commands[6] = 0x10u | 3u;
    commands[7] = static_cast<uint32_t>(address(&label));
    commands[8] = static_cast<uint32_t>(address(&label) >> 32u);
    commands[9] = 1;
    commands[10] = UINT32_MAX;
    commands[12] = KYTY_PM4(5, Pm4::IT_WRITE_DATA, 0);
    commands[13] = 0;
    commands[14] = static_cast<uint32_t>(address(&suffix));
    commands[15] = static_cast<uint32_t>(address(&suffix) >> 32u);
    commands[16] = 22;
    gpu.Submit(commands, 0);

    std::binary_semaphore ordered_started{0};
    std::atomic<bool> ordered_finished{false};
    uint32_t ordered_suffix = 0;
    std::jthread ordered([&] {
      ordered_started.release();
      gpu.WaitForIdle();
      ordered_suffix = suffix;
      ordered_finished = true;
    });
    ordered_started.acquire();
    gpu.SendCommandSync([&] {
      Require("GpuCommandLane", "guest queue idle fence", !ordered_finished.load(),
              "idle fence returned before a queued submission");
      label = 1;
    });
    ordered.join();
    Require("GpuCommandLane", "ordered completion",
            prefix == 11 && suffix == 22 && ordered_suffix == 22 &&
                ordered_finished.load(),
            "idle fence did not drain prior PM4 work");

    auto &resources = context;
    constexpr uint64_t empty_unmap_base = 0x0000000200400000ull;
    constexpr uint64_t empty_unmap_size = 0x4000;
    resources.MapMemory(empty_unmap_base, empty_unmap_size);
    label = 0;
    prefix = 0;
    suffix = 0;
    gpu.Submit(commands, 0);

    std::binary_semaphore unmap_complete{0};
    std::jthread unmap_thread([&] {
      resources.UnmapMemory(empty_unmap_base, empty_unmap_size);
      unmap_complete.release();
    });
    const bool unmap_returned =
        unmap_complete.try_acquire_for(std::chrono::seconds(2));
    gpu.SendCommandSync([&] { label = 1; });
    if (!unmap_returned) {
      unmap_complete.acquire();
    }
    unmap_thread.join();
    gpu.WaitForIdle();
    Require("GpuCommandLane", "unmap queue progress",
            unmap_returned &&
                !resources.IsMapped(empty_unmap_base, empty_unmap_size) &&
                prefix == 11 && suffix == 22,
            "an unrelated unmap waited for a blocked PM4 submission");

    auto &scheduler = context.GetCommandScheduler();
    std::atomic<bool> completion_published{false};
    gpu.SendCommandSync([&] {
      scheduler.DeferPriorityOperation([&] { completion_published = true; });
    });
    resources.MapMemory(empty_unmap_base, empty_unmap_size);
    resources.UnmapMemory(empty_unmap_base, empty_unmap_size);
    Require("GpuCommandLane", "unmap native completion",
            completion_published.load() &&
                !resources.IsMapped(empty_unmap_base, empty_unmap_size),
            "unmap returned before an earlier native guest-memory callback");

    std::binary_semaphore priority_entered{0};
    std::binary_semaphore release_priority{0};
    gpu.SendCommandSync([&] {
      scheduler.DeferPriorityOperation([&] {
        priority_entered.release();
        release_priority.acquire();
      });
      scheduler.Flush();
    });
    priority_entered.acquire();
    resources.MapMemory(empty_unmap_base, empty_unmap_size);

    std::binary_semaphore priority_unmap_entered{0};
    std::binary_semaphore priority_unmap_complete{0};
    std::jthread priority_unmap_thread([&] {
      gpu.SendCommandSync([&] {
        priority_unmap_entered.release();
        resources.UnmapMemory(empty_unmap_base, empty_unmap_size);
      });
      priority_unmap_complete.release();
    });
    priority_unmap_entered.acquire();
    const bool unmap_overtook_priority =
        priority_unmap_complete.try_acquire_for(std::chrono::seconds(1));
    release_priority.release();
    if (!unmap_overtook_priority) {
      priority_unmap_complete.acquire();
    }
    priority_unmap_thread.join();
    Require("GpuCommandLane", "unmap priority ordering",
            !unmap_overtook_priority &&
                !resources.IsMapped(empty_unmap_base, empty_unmap_size),
            "unmap returned before an earlier guest-memory callback");

    std::binary_semaphore command_entered{0};
    std::binary_semaphore release_command{0};
    std::atomic<bool> shutdown_complete{false};
    bool shutdown_owner_visible = false;
    resources.MapMemory(empty_unmap_base, empty_unmap_size);
    gpu.SendCommand([&] {
      command_entered.release();
      release_command.acquire();
      shutdown_owner_visible = &context.GetGpu() == &gpu;
    });
    command_entered.acquire();
    std::jthread shutdown_thread([&] {
      context.ShutdownGpu();
      shutdown_complete = true;
    });
    while (!gpu.IsStopping()) {
      std::this_thread::yield();
    }
    Require("GpuCommandLane", "owned shutdown", !shutdown_complete.load(),
            "GPU owner returned before an in-flight command completed");
    release_command.release();
    shutdown_thread.join();
    Require(
        "GpuCommandLane", "owned shutdown completion",
        shutdown_complete.load() && shutdown_owner_visible,
        "GPU owner did not remain available while draining queued work");
    resources.UnmapMemory(empty_unmap_base, empty_unmap_size);
    Require("GpuCommandLane", "unmap after shutdown",
            !resources.IsMapped(empty_unmap_base, empty_unmap_size),
            "renderer retained mapped coverage after the GPU command lane stopped");
    context.ShutdownGpu();
    std::printf("[host]    %-32s ok\n", "GpuCommandLane");
  }

  // Detiling and the color transforms only: tiling back to guest memory, the D16 conversions and the image upload went
  // with the texture cache.
  void CheckGpuTilerCpuParity() {
    constexpr const char *name = "GpuTilerCpuParity";
    EnsureRuntimeContext();

    CommandScheduler scheduler(Renderer(), m_runtime_context);
    scheduler.Begin();
    StreamBuffer parameters(m_runtime_context, scheduler, MemoryUsage::Stream,
                            1u << 20);
    TileManager tile_manager(m_runtime_context, scheduler, parameters);
    const auto align_dword = [](uint64_t size) {
      return (size + sizeof(u32) - 1u) & ~(uint64_t{sizeof(u32) - 1u});
    };
    const auto to_dwords = [&](const std::vector<uint8_t> &bytes,
                               uint64_t padded_size) {
      std::vector<u32> words(static_cast<size_t>(padded_size / sizeof(u32)), 0);
      std::memcpy(words.data(), bytes.data(), bytes.size());
      return words;
    };
    const auto read_bytes = [&](const Buffer &buffer, uint64_t size) {
      const auto words = ReadBuffer(
          name, buffer, static_cast<size_t>(align_dword(size) / sizeof(u32)));
      std::vector<uint8_t> bytes(static_cast<size_t>(size));
      std::memcpy(bytes.data(), words.data(), bytes.size());
      return bytes;
    };
    const auto host_barrier = [&](vk::Buffer buffer, uint64_t size,
                                  vk::PipelineStageFlags source_stage,
                                  vk::AccessFlags source_access) {
      vk::BufferMemoryBarrier barrier{};
      barrier.sType = vk::StructureType::eBufferMemoryBarrier;
      barrier.srcAccessMask = source_access;
      barrier.dstAccessMask = vk::AccessFlagBits::eHostRead;
      barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.buffer = buffer;
      barrier.offset = 0;
      barrier.size = size;
      scheduler.Current().Handle().pipelineBarrier(
          source_stage, vk::PipelineStageFlagBits::eHost, {}, 0, nullptr, 1,
          &barrier, 0, nullptr);
    };
    auto scratch_input = CreateHostBuffer(name, 32, AllFlags,
        {0x00020001u, 0x00040003u, 0x00060005u, 0x00080007u,
         0x000a0009u, 0x000c000bu, 0x000e000du, 0x0010000fu});
    auto scratch_output = CreateHostBuffer(name, 56, AllFlags, {});
    const auto copy_scratch = [&](TileManager::Result result, uint64_t offset) {
      const vk::BufferCopy copy{result.offset, offset, result.size};
      scheduler.Current().Handle().copyBuffer(result.buffer, scratch_output.buffer, 1, &copy);
    };
    // Keep all four conversions in flight to check growth, overwrite ordering,
    // the requested span on reuse, and two simultaneously live workspaces.
    const auto first = tile_manager.TransformColor(
        {scratch_input.buffer, 0, 8}, ColorTransform::SwapBgra16, true);
    copy_scratch(first, 0);
    const auto grown = tile_manager.TransformColor(
        {scratch_input.buffer, 0, 32}, ColorTransform::SwapBgra16, true);
    copy_scratch(grown, 8);
    const auto reused = tile_manager.TransformColor(
        {scratch_input.buffer, 8, 8}, ColorTransform::SwapBgra16, true);
    copy_scratch(reused, 40);
    const auto paired = tile_manager.TransformColor(reused, ColorTransform::SwapBgra16, true);
    copy_scratch(paired, 48);
    Require(name, "scratch workspace reuse",
            first.buffer != grown.buffer && grown.buffer == reused.buffer &&
                reused.buffer != paired.buffer && reused.size == 8 && paired.size == 8,
            "scratch growth, input exclusion, or requested span was lost");
    host_barrier(scratch_output.buffer, scratch_output.size,
                    vk::PipelineStageFlagBits::eTransfer, vk::AccessFlagBits::eTransferWrite);
    scheduler.Finish();
    Require(name, "scratch workspace GPU contents",
            ReadBuffer(name, scratch_output, 14) == std::vector<u32>{
                0x00020003u, 0x00040001u,
                0x00020003u, 0x00040001u, 0x00060007u, 0x00080005u,
                0x000a000bu, 0x000c0009u, 0x000e000fu, 0x0010000du,
                0x00060007u, 0x00080005u, 0x00060005u, 0x00080007u},
            "scratch reuse overwrote an earlier result or its live conversion input");
    DestroyBuffer(&scratch_output);
    DestroyBuffer(&scratch_input);
    // Detile leaves row, slice and level padding unwritten; uploads read only
    // the copy regions, so padding compares as zero.
    const auto keep_copied_bytes = [&](std::vector<uint8_t> *linear,
                                       const ImageInfo &info) {
      std::vector<uint8_t> copied(linear->size(), 0);
      const auto &tiling = info.tiling;
      const uint64_t bpe = tiling.block.bytes_per_element;
      for (const auto &copy : info.BufferCopies()) {
        const uint64_t row_bytes =
            copy.bufferRowLength / tiling.texel_width * bpe;
        const uint64_t slice_rows =
            copy.bufferImageHeight / tiling.texel_height;
        const uint64_t rows =
            (copy.imageExtent.height + tiling.texel_height - 1u) /
            tiling.texel_height;
        const uint64_t bytes =
            (copy.imageExtent.width + tiling.texel_width - 1u) /
            tiling.texel_width * bpe;
        const uint64_t slices =
            std::max(copy.imageSubresource.layerCount, copy.imageExtent.depth);
        for (uint64_t slice = 0; slice < slices; ++slice) {
          for (uint64_t row = 0; row < rows; ++row) {
            const uint64_t offset =
                copy.bufferOffset + (slice * slice_rows + row) * row_bytes;
            Require(name, "copied detile bytes",
                    offset + bytes <= linear->size(),
                    "an upload region lies outside the detiled output");
            std::copy_n(linear->begin() + offset, bytes,
                        copied.begin() + offset);
          }
        }
      }
      *linear = std::move(copied);
    };
    const auto gpu_detile =
        [&](const std::vector<uint8_t> &tiled, std::vector<uint8_t> *linear,
            uint64_t tiled_capacity, uint64_t linear_capacity,
            const ImageInfo &info, TileManager *manager = nullptr,
            uint64_t source_offset = 0) {
          const uint64_t padded_tiled = align_dword(tiled_capacity);
          const uint64_t padded_linear = align_dword(linear_capacity);
          std::vector<uint8_t> source(source_offset + padded_tiled, 0x7b);
          std::copy(tiled.begin(), tiled.end(), source.begin() + source_offset);
          auto input = CreateHostBuffer(name, source.size(), AllFlags,
                                        to_dwords(source, source.size()));
          auto output = CreateHostBuffer(
              name, padded_linear, AllFlags,
              std::vector<u32>(static_cast<size_t>(padded_linear / sizeof(u32)),
                               0));
          auto &tiler = manager ? *manager : tile_manager;
          if (info.IsTiled()) {
            // Poison the scratch Detile reuses, so an unwritten copied byte
            // shows.
            const auto scratch =
                tiler.GetScratchBuffer(info.LinearSize(), input.buffer);
            scheduler.Current().Handle().fillBuffer(
                scratch.buffer, scratch.offset, scratch.size, 0xa5a5a5a5u);
          }
          const auto result = tiler.Detile(input.buffer, source_offset, info);
          Require(name, "detile capacity", result.size <= padded_linear,
                  "canonical transfer size exceeded the fixture output");
          const vk::BufferCopy copy{result.offset, 0, align_dword(result.size)};
          scheduler.Current().Handle().copyBuffer(result.buffer, output.buffer,
                                                  1, &copy);
          host_barrier(output.buffer, padded_linear,
                       vk::PipelineStageFlagBits::eTransfer,
                       vk::AccessFlagBits::eTransferWrite);
          scheduler.Finish();
          *linear = read_bytes(output, linear_capacity);
          if (info.IsTiled()) {
            keep_copied_bytes(linear, info);
          }
          DestroyBuffer(&output);
          DestroyBuffer(&input);
        };
    auto fill = [](std::vector<uint8_t> *bytes, u32 salt) {
      for (size_t i = 0; i < bytes->size(); i++) {
        uint64_t value =
            i + static_cast<uint64_t>(salt) * 0x9e3779b97f4a7c15ull;
        value = (value ^ (value >> 30u)) * 0xbf58476d1ce4e5b9ull;
        value = (value ^ (value >> 27u)) * 0x94d049bb133111ebull;
        (*bytes)[i] = static_cast<uint8_t>((value ^ (value >> 31u)) >> 56u);
      }
    };
    auto compare = [&](const char *stage, const std::vector<uint8_t> &expected,
                       const std::vector<uint8_t> &actual) {
      if (expected != actual) {
        const auto mismatch = static_cast<size_t>(
            std::mismatch(expected.begin(), expected.end(), actual.begin())
                .first -
            expected.begin());
        std::ostringstream out;
        out << "first mismatch at " << mismatch << " of " << expected.size();
        Fail(name, stage, out.str());
      }
    };
    auto convert_reference = [&](bool to_tiled, std::vector<uint8_t> *dst,
                                 const std::vector<uint8_t> &src,
                                 const ImageInfo &info, uint32_t level = 0) {
      const auto &block = info.tiling.block;
      const auto &mip = info.mip_layout[level];
      const auto staged = info.LinearLayout().mips[level];
      const auto active = info.MipExtent(level);
      const uint32_t width = (active.width + info.tiling.texel_width - 1u) /
                             info.tiling.texel_width;
      const uint32_t height = (active.height + info.tiling.texel_height - 1u) /
                              info.tiling.texel_height;
      const uint64_t columns =
          (mip.pitch + block.block_width - 1u) / block.block_width;
      const bool tail = level >= info.first_tail_level;
      for (u32 z = 0; z < active.depth; ++z) {
        for (u32 y = 0; y < height; ++y) {
          for (u32 x = 0; x < width; ++x) {
            const u32 bx = tail ? 0 : x / block.block_width;
            const u32 by = tail ? 0 : y / block.block_height;
            const u32 bz = z / block.block_depth;
            const u32 lx = tail ? x + mip.tail_x : x % block.block_width;
            const u32 ly = tail ? y + mip.tail_y : y % block.block_height;
            const u32 lz = z % block.block_depth;
            u32 local = 0, block_xor = 0;
            Require(name, "reference offset",
                    TileGetBlockOffset(block, lx, ly, lz, local) &&
                        TileGetBlockXor(block, bx, by, bz, block_xor),
                    "CPU reference address lookup failed");
            const uint64_t tiled =
                mip.offset + uint64_t{bz} * info.tiled_slice_stride +
                (by * columns + bx) * block.block_size + (local ^ block_xor);
            const uint64_t linear =
                staged.offset + uint64_t{z} * staged.size +
                (uint64_t{y} * staged.pitch + x) * block.bytes_per_element;
            const uint64_t dst_offset = to_tiled ? tiled : linear;
            const uint64_t src_offset = to_tiled ? linear : tiled;
            Require(name, "reference range",
                    dst_offset + block.bytes_per_element <= dst->size() &&
                        src_offset + block.bytes_per_element <= src.size(),
                    "CPU reference address escaped storage");
            if (info.GetColorTransform() == ColorTransform::Reverse10_11_11) {
              uint32_t packed = 0;
              std::memcpy(&packed, src.data() + src_offset, sizeof(packed));
              const std::array<uint32_t, 3> widths =
                  to_tiled ? std::array<uint32_t, 3>{11, 11, 10}
                           : std::array<uint32_t, 3>{10, 11, 11};
              std::array<uint32_t, 3> channels{};
              for (uint32_t channel = 0; channel < channels.size(); ++channel) {
                channels[channel] = packed & ((1u << widths[channel]) - 1u);
                packed >>= widths[channel];
              }
              uint32_t shift = 0;
              for (int channel = 2; channel >= 0; --channel) {
                packed |= channels[channel] << shift;
                shift += widths[channel];
              }
              std::memcpy(dst->data() + dst_offset, &packed, sizeof(packed));
            } else if (info.GetColorTransform() == ColorTransform::SwapBgra16) {
              std::array<uint16_t, 4> channels{};
              std::memcpy(channels.data(), src.data() + src_offset,
                          sizeof(channels));
              std::swap(channels[0], channels[2]);
              std::memcpy(dst->data() + dst_offset, channels.data(),
                          sizeof(channels));
            } else if (info.GetColorTransform() == ColorTransform::Rotate2_10_10_10) {
              uint32_t packed = 0;
              std::memcpy(&packed, src.data() + src_offset, sizeof(packed));
              // The guest format stores the two-bit channel low; the host format stores it high.
              const uint32_t alpha = to_tiled ? packed >> 30u : packed & 3u;
              const uint32_t color = to_tiled ? packed & 0x3fffffffu : packed >> 2u;
              packed = to_tiled ? (color << 2u) | alpha : color | (alpha << 30u);
              std::memcpy(dst->data() + dst_offset, &packed, sizeof(packed));
            } else {
              std::memcpy(dst->data() + dst_offset, src.data() + src_offset,
                          block.bytes_per_element);
            }
          }
        }
      }
    };
    const auto block_image = [](const TileBlockLayout &block, u32 width,
                                u32 height, u32 depth, u32 pitch,
                                uint64_t guest_size) {
      ImageInfo info{};
      info.extent = {width, height, block.block_depth > 1 ? depth : 1u};
      info.type = block.block_depth > 1 ? Prospero::ImageType::kColor3D
                                        : Prospero::ImageType::kColor2D;
      info.resources = {1, block.block_depth > 1 ? 1u : depth};
      info.tile_mode = Prospero::TileMode::kStandard4KB;
      info.bytes_per_block = block.bytes_per_element;
      info.pitch = pitch;
      info.tiling = {block, 1, 1};
      info.data.size = guest_size;
      info.first_tail_level = 16;
      const uint64_t columns =
          (pitch + block.block_width - 1u) / block.block_width;
      const uint64_t rows =
          (height + block.block_height - 1u) / block.block_height;
      info.tiled_slice_stride = columns * rows * block.block_size;
      info.mip_layout[0] = {
          0, info.IsVolume() ? info.tiled_slice_stride : guest_size, pitch,
          static_cast<uint32_t>(rows * block.block_height)};
      return info;
    };
    struct FamilyCase {
      TileBlockFamily family;
      u32 max_bpe;
    };
    constexpr FamilyCase families[] = {
        {TileBlockFamily::Standard256B, 16},
        {TileBlockFamily::Standard4KB, 16},
        {TileBlockFamily::Standard4KB3D, 16},
        {TileBlockFamily::Standard64KB, 16},
        {TileBlockFamily::Standard64KB3D, 16},
        {TileBlockFamily::Prt64KB, 16},
        {TileBlockFamily::Prt64KB3D, 16},
        {TileBlockFamily::RenderTarget64KB, 16},
        {TileBlockFamily::Depth64KB, 8},
    };

    {
      TileBlockLayout standard{}, prt{}, standard_3d{}, prt_3d{}, color{},
          depth{};
      u32 standard_offset = 0, prt_offset = 0, standard_3d_offset = 0,
          prt_3d_offset = 0, color_z = 0, depth_z = 0;
      bool fixed_addresses =
          TileGetBlockLayout(TileBlockFamily::Standard64KB, 4, standard) &&
          TileGetBlockLayout(TileBlockFamily::Prt64KB, 4, prt) &&
          TileGetBlockLayout(TileBlockFamily::Standard64KB3D, 4, standard_3d) &&
          TileGetBlockLayout(TileBlockFamily::Prt64KB3D, 4, prt_3d) &&
          TileGetBlockLayout(TileBlockFamily::RenderTarget64KB, 4, color) &&
          TileGetBlockLayout(TileBlockFamily::Depth64KB, 4, depth) &&
          TileGetBlockOffset(standard, 64, 0, 0, standard_offset) &&
          TileGetBlockOffset(prt, 64, 0, 0, prt_offset) &&
          TileGetBlockOffset(standard_3d, 16, 0, 0, standard_3d_offset) &&
          TileGetBlockOffset(prt_3d, 16, 0, 0, prt_3d_offset) &&
          TileGetBlockXor(color, 0, 0, 1, color_z) &&
          TileGetBlockXor(depth, 0, 0, 15, depth_z);
      Require(name, "fixed address vectors",
              fixed_addresses && standard_offset == 0x8000 &&
                  prt_offset == 0x8100 && standard_3d_offset == 0x8000 &&
                  prt_3d_offset == 0x8400 && standard_3d.block_width == 32 &&
                  standard_3d.block_height == 32 &&
                  standard_3d.block_depth == 16 && color_z == 0x800 &&
                  depth_z == 0xf00,
              "a fixed block address changed");

      constexpr auto format = Prospero::BufferFormat::k32Float;
      constexpr u32 levels = 7;
      TileSizeAlign total{};
      TileSizeOffset mip[levels]{};
      TilePaddedSize padded[levels]{};
      TileGetTextureSize(format, 65, 33, levels,
                         Prospero::TileMode::kStandard256B, &total, mip,
                         padded);
      constexpr u32 offsets[levels] = {0x1a00, 0xb00, 0x500, 0x300,
                                       0x200,  0x100, 0};
      constexpr u32 sizes[levels] = {0x2d00, 0xf00, 0x600, 0x200,
                                     0x100,  0x100, 0x100};
      bool layout_matches = total.size == 0x4700 && total.align == 0x100 &&
                            padded[0].width == 72 && padded[0].height == 40;
      for (u32 level = 0; level < levels; ++level) {
        layout_matches &= mip[level].offset == offsets[level] &&
                          mip[level].size == sizes[level];
      }
      Require(name, "fixed mip vector", layout_matches,
              "the reverse-packed small-block mip layout changed");
    }

    u32 case_index = 0;
    auto check_round_trip = [&](const char *stage, uint64_t tiled_size,
                                const ImageInfo &info,
                                TileManager *manager = nullptr) {
      const uint64_t linear_size = info.LinearSize();
      std::vector<uint8_t> tiled(tiled_size);
      std::vector<uint8_t> cpu(linear_size, 0);
      std::vector<uint8_t> gpu(linear_size, 0xab);
      fill(&tiled, ++case_index);
      for (uint32_t level = 0; level < info.resources.levels; ++level) {
        convert_reference(false, &cpu, tiled, info, level);
      }
      gpu_detile(tiled, &gpu, tiled_size, linear_size, info, manager);
      compare((std::string(stage) + " detile bytes").c_str(), cpu, gpu);
    };

    {
      constexpr auto format = Prospero::BufferFormat::k8UNorm;
      constexpr auto tile = Prospero::TileMode::kStandard256B;
      constexpr u32 layers = 261;
      const auto info =
          MakeTilingImage(format, 1, 1, 1, layers, tile, 0, false);
      const auto regions = info.BufferCopies();
      Require(name, "large array mip record",
              regions.size() == 1 &&
                  regions[0].imageSubresource.layerCount == layers &&
                  info.MipExtent(0).depth == layers &&
                  info.tiled_slice_stride == 256 &&
                  info.data.size == uint64_t{layers} * 256,
              "array layers expanded the mip table or lost their guest stride");
      check_round_trip("large array", info.data.size, info);
    }
    {
      // Sixteen subword mips share a guest tail block.
      TileBlockLayout block{};
      Require(name, "packed mip block",
              TileGetBlockLayout(TileBlockFamily::Standard4KB, 1, block),
              "packed mip block is unavailable");
      auto info = block_image(block, 1, 1, 1, 1, 4096);
      info.resources.levels = 16;
      info.first_tail_level = 0;
      for (u32 mip = 0; mip < info.resources.levels; ++mip) {
        info.mip_layout[mip] = {0, 4096, block.block_width, block.block_height};
        info.mip_layout[mip].tail_x = mip;
      }
      check_round_trip("16 packed subword mip records", 4096, info);
      const auto atom =
          std::max<uint64_t>(m_runtime_context.GetPhysicalDeviceProperties()
                                 .limits.nonCoherentAtomSize,
                             1);
      for (const auto [mips, bytes] :
           std::array{std::pair{1u, 64u}, std::pair{2u, 112u}}) {
        StreamBuffer compact_parameters(m_runtime_context, scheduler,
                                        MemoryUsage::Stream,
                                        Common::AlignUp<uint64_t>(bytes, atom));
        TileManager compact_tiler(m_runtime_context, scheduler,
                                  compact_parameters);
        auto compact_info = info;
        compact_info.resources.levels = mips;
        check_round_trip("compact parameter buffer", 4096, compact_info,
                         &compact_tiler);
      }
    }
    {
      constexpr auto format = Prospero::BufferFormat::k32Float;
      constexpr auto tile = Prospero::TileMode::kStandard256B;
      constexpr u32 levels = 7, layers = 3;
      constexpr uint64_t guest_stride = 0x4800,
                         guest_size = guest_stride * layers;
      constexpr uint64_t offsets[levels] = {0x1a00, 0xb00, 0x500, 0x300,
                                            0x200,  0x100, 0};
      const auto info = MakeTilingImage(format, 65, 33, levels, layers, tile,
                                        guest_size, false);
      const auto regions = info.BufferCopies();
      bool valid =
          info.tiled_slice_stride == guest_stride && regions.size() == levels;
      for (u32 mip = 0; mip < levels && valid; ++mip) {
        valid &= info.mip_layout[mip].offset == offsets[mip] &&
                 info.MipExtent(mip).depth == layers &&
                 regions[mip].imageSubresource.layerCount == layers;
      }
      Require(name, "reverse mip array addresses", valid,
              "mip order or padded guest layer stride changed");
      check_round_trip("reverse mip array", guest_size, info);
      std::vector<uint8_t> tiled(guest_size),
          expected_linear(info.LinearSize(), 0), observed_linear;
      fill(&tiled, ++case_index);
      for (u32 mip = 0; mip < levels; ++mip)
        convert_reference(false, &expected_linear, tiled, info, mip);
      gpu_detile(tiled, &observed_linear, guest_size, info.LinearSize(), info,
                 nullptr, 260);
      compare("detile nonzero source base", expected_linear, observed_linear);
      const auto saved_mips = info.mip_layout;
      const auto prefix = info.BufferCopies(256, 2);
      Require(name, "partial mip array addresses",
              prefix.size() == 2 && prefix[0].bufferOffset == 256 &&
                  prefix[1].bufferOffset ==
                      info.LinearLayout().mips[1].offset + 256 &&
                  info.mip_layout[0].offset == 0x1a00 &&
                  info.mip_layout[1].offset == 0xb00,
              "partial mip transfer recomputed the full-chain guest stride");
      Require(name, "immutable transfer metadata",
              info.mip_layout == saved_mips && info.resources.levels == levels &&
                  info.tiled_slice_stride == guest_stride,
              "partial or repeated transfer changed canonical image metadata");
    }
    for (const auto family : families) {
      for (u32 bpe = 1; bpe <= family.max_bpe; bpe <<= 1u) {
        TileBlockLayout block{};
        Require(name, "block layout",
                TileGetBlockLayout(family.family, bpe, block),
                "admitted family/BPE has no block layout");
        const bool volume = block.block_depth > 1;
        const u32 width =
            block.block_width * 3u + std::min(block.block_width, 3u);
        const u32 height =
            block.block_height * 3u + std::min(block.block_height, 3u);
        const u32 depth = volume ? block.block_depth + 1u : 1u;
        const u32 pitch = block.block_width * 4u;
        const uint64_t block_columns =
            (pitch + block.block_width - 1u) / block.block_width;
        const uint64_t block_rows =
            (height + block.block_height - 1u) / block.block_height;
        const uint64_t block_slices =
            (depth + block.block_depth - 1u) / block.block_depth;
        const uint64_t storage_size =
            block_columns * block_rows * block_slices * block.block_size;
        std::vector<uint8_t> tiled(storage_size);
        std::vector<uint8_t> cpu(storage_size, 0);
        std::vector<uint8_t> gpu(storage_size, 0xab);
        fill(&tiled, ++case_index);

        auto info =
            block_image(block, width, height, depth, pitch, storage_size);
        convert_reference(false, &cpu, tiled, info);
        gpu_detile(tiled, &gpu, storage_size, storage_size, info);
        const auto family_label = [&](const char *operation) {
          std::ostringstream out;
          out << operation << " family=" << static_cast<u32>(family.family)
              << " bpe=" << bpe;
          return out.str();
        };
        compare(family_label("detile bytes").c_str(), cpu, gpu);
      }
    }

    // Exercise the real texture-layout/info-building seam for every format
    // admitted by each texture tile mode.  Formats sharing a byte/block width
    // intentionally share a shader, but this loop still validates their
    // texel-to-element conversion (notably every BCn format).
    struct TextureMode {
      Prospero::TileMode tile;
      TileBlockFamily family;
    };
    constexpr TextureMode texture_modes[] = {
        {Prospero::TileMode::kStandard256B, TileBlockFamily::Standard256B},
        {Prospero::TileMode::kStandard4KB, TileBlockFamily::Standard4KB},
        {Prospero::TileMode::kStandard64KB, TileBlockFamily::Standard64KB},
        {Prospero::TileMode::kPrt, TileBlockFamily::Prt64KB},
        {Prospero::TileMode::kRenderTarget, TileBlockFamily::RenderTarget64KB},
        {Prospero::TileMode::kDepth, TileBlockFamily::Depth64KB},
    };
    struct TextureTileFormatCase {
      Prospero::BufferFormat format;
      u32 bytes_per_element;
      bool depth_supported;
    };
    constexpr TextureTileFormatCase texture_tile_formats[] = {
        {Prospero::BufferFormat::k8Srgb, 1, true},
        {Prospero::BufferFormat::k8_8Srgb, 2, true},
        {Prospero::BufferFormat::k9_9_9_5Float, 4, true},
        {Prospero::BufferFormat::kBc1Srgb, 8, false},
        {Prospero::BufferFormat::kBc7Srgb, 16, false},
        {Prospero::BufferFormat::k32_32_32_32Float, 16, false},
    };
    for (const auto &test : texture_tile_formats) {
      for (const auto tile :
           {Prospero::TileMode::kDepth, Prospero::TileMode::kRenderTarget}) {
        TileTextureBlockLayout texture{};
        const bool supported =
            TileGetTextureBlockLayout(test.format, tile, false, texture);
        const bool expected = tile == Prospero::TileMode::kRenderTarget ||
                              test.depth_supported;
        Require(name, "texture tile format policy",
                supported == expected &&
                    (!supported || texture.block.bytes_per_element ==
                                       test.bytes_per_element),
                "texture tile policy used attachment format restrictions");
      }
    }
    {
      TileSurfaceLayout invalid{};
      TileMipLayout invalid_mips[16];
      const TileSurfaceDescription description{
          Prospero::BufferFormat::k32Float,
          Prospero::TileMode::kStandard256B,
          TileSurfaceDimension::Dim3D,
          16,
          16,
          16,
          1,
          1,
      };
      Require(name, "3D tile policy",
              !TileGetTiledTextureLayout(description, invalid, invalid_mips),
              "Standard256B volume silently fell back to a 2D array layout");
    }
    Require(
        name, "FMASK policy",
        Prospero::IsFmaskTextureFormat(Prospero::BufferFormat::kFmask8_S4_F4),
        "FMASK sample metadata lost its explicit tiler exclusion "
        "classification");
    u32 format_cases = 0;
    for (u32 raw_format = 1;
         raw_format <= static_cast<uint32_t>(Prospero::BufferFormat::kBc7Srgb);
         ++raw_format) {
      const auto format = static_cast<Prospero::BufferFormat>(raw_format);
      // FMASK contains sample-to-fragment metadata, not texels for the GPU tiler.
      if (Prospero::IsFmaskTextureFormat(format)) {
        continue;
      }
      for (const auto &mode : texture_modes) {
        TileTextureBlockLayout texture{};
        if (!TileGetTextureBlockLayout(format, mode.tile, false, texture)) {
          continue;
        }
        const u32 bpe = texture.block.bytes_per_element;
        Require(name, "format block", texture.block.family == mode.family,
                "CPU-supported format selected the wrong block family");

        constexpr u32 width = 67;
        constexpr u32 height = 51;
        TileSizeAlign total{};
        TileGetTextureSize(format, width, height, 1, mode.tile, &total, nullptr,
                           nullptr);
        Require(name, "format size", total.size != 0,
                "supported format has an empty layout");

        const auto layout = MakeTilingImage(format, width, height, 1, 1,
                                            mode.tile, total.size, false);
        const auto regions = layout.BufferCopies();
        Require(name, "format family",
                layout.resources.levels == 1 &&
                    layout.tiling.block.family == mode.family &&
                    layout.tiling.block.bytes_per_element == bpe,
                "texture info selected the wrong shader family");

        std::vector<uint8_t> tiled(total.size);
        std::vector<uint8_t> cpu(total.size, 0);
        std::vector<uint8_t> gpu(total.size, 0xab);
        fill(&tiled, ++case_index);
        convert_reference(false, &cpu, tiled, layout);
        gpu_detile(tiled, &gpu, total.size, total.size, layout);
        compare("format bytes", cpu, gpu);
        if (layout.GetColorTransform() == ColorTransform::Rotate2_10_10_10)
          check_round_trip("low-alpha packed format", total.size, layout);
        ++format_cases;
      }
    }
    Require(name, "format coverage", format_cases != 0,
            "no CPU-supported texture formats were tested");

    {
      constexpr auto format = Prospero::BufferFormat::kBc1Srgb;
      constexpr auto tile = Prospero::TileMode::kRenderTarget;
      constexpr u32 layers = 8;
      const auto captured =
          MakeTilingImage(format, 2048, 2048, 1, layers, tile, 0, false);
      Require(name, "PPSA19577 BC1 array footprint",
              captured.data.size == 0x1000000 &&
                  captured.tiled_slice_stride == 0x200000 &&
                  captured.first_tail_level == 1 &&
                  captured.tiling.block.block_width == 128 &&
                  captured.tiling.block.block_height == 64 &&
                  captured.mip_layout[0].pitch == 512 &&
                  captured.mip_layout[0].height == 512,
              "R64 BC1 texture lost its compressed blocks or array stride");
      const auto small_array =
          MakeTilingImage(format, 67, 51, 1, layers, tile, 0, false);
      check_round_trip("R64 BC1 array", small_array.data.size, small_array);
    }

    {
      constexpr auto format = Prospero::BufferFormat::k11_11_10UInt;
      constexpr auto tile = Prospero::TileMode::kStandard64KB;
      constexpr u32 width = 128, height = 128, levels = 8;
      TileSurfaceLayout surface{};
      const TileSurfaceDescription description{
          format, tile, TileSurfaceDimension::Dim2D, width, height, 1,
          levels, 1};
      TileSizeAlign total{};
      TileGetTextureTotalSize(format, width, height, 1, levels, tile, false,
                              total);
      TileMipLayout mips[16];
      const bool built = TileGetTiledTextureLayout(description, surface, mips);
      constexpr u32 tail_xy[7][2] = {{64, 0}, {0, 64}, {32, 0}, {0, 32},
                                     {16, 0}, {8, 16}, {0, 24}};
      bool valid = built && Prospero::NumBytesPerElement(format) == 4 &&
                   Prospero::BlockCompressedBytesPerBlock(format) == 0 &&
                   Prospero::SampledTextureNumericClass(format) ==
                       Prospero::TextureNumericClass::Uint &&
                   Prospero::RemapTextureFormat(format) ==
                       Prospero::BufferFormat::k32UInt &&
                   VulkanFormat(format) == vk::Format::eUndefined &&
                   surface.texture.block.block_width == 128 &&
                   surface.texture.block.block_height == 128 &&
                   surface.texture.block.block_depth == 1 &&
                   surface.first_tail_level == 1 &&
                   mips[0].offset == 0x10000 && total.size == 0x20000 &&
                   total.align == 0x10000;
      for (u32 level = 1; level < levels && valid; level++) {
        valid &= mips[level].offset == 0 &&
                 mips[level].tail_x == tail_xy[level - 1][0] &&
                 mips[level].tail_y == tail_xy[level - 1][1];
      }
      Require(name, "11_11_10 uint layout", valid,
              "PS5 packed integer texture metadata or Standard64KB mip tail "
              "changed");

      const auto signed_format = Prospero::BufferFormat::k32SInt;
      Require(name, "signed sampled surface mapping",
              Prospero::SampledTextureNumericClass(signed_format) ==
                      Prospero::TextureNumericClass::Sint &&
                  Prospero::RemapTextureFormat(signed_format) ==
                      signed_format,
              "signed sampled texture class or native backing changed");
    }

    {
      constexpr auto format = Prospero::BufferFormat::k32_32_32Float;
      TileTextureElementLayout element{};
      Require(name, "RGB32 texture policy",
              !TileGetTextureElementLayout(format, element),
              "12-byte texel layouts must be rejected");
    }

    {
      constexpr auto format = Prospero::BufferFormat::kBc1UNorm;
      constexpr auto tile = Prospero::TileMode::kStandard64KB;
      constexpr u32 width = 256, height = 256, levels = 9;
      TileSizeAlign total{};
      TileGetTextureSize(format, width, height, levels, tile, &total, nullptr,
                         nullptr);
      const auto layout = MakeTilingImage(format, width, height, levels, 1,
                                          tile, total.size, false);
      const auto regions = layout.BufferCopies();

      const auto linear_size = layout.LinearSize();
      Require(name, "BC1 mip-tail capacities",
              total.size == 0x10000 && layout.first_tail_level == 0 &&
                  linear_size == 0x15560 && linear_size > total.size,
              "BC1 mip tail conflated tiled and linear capacities");
      check_round_trip("BC1 mip tail", total.size, layout);
    }

    {
      constexpr auto format = Prospero::BufferFormat::k32Float;
      constexpr auto tile = Prospero::TileMode::kRenderTarget;
      constexpr u32 width = 129, height = 65, layers = 3;
      TileSizeAlign total{};
      TileGetTextureTotalSize(format, width, height, layers, 1, tile, false,
                              total);
      const auto layout = MakeTilingImage(format, width, height, 1, layers,
                                          tile, total.size, false);
      const auto regions = layout.BufferCopies();

      Require(name, "array infos",
              layout.resources.levels == 1 &&
                  layout.MipExtent(0).depth == layers &&
                  layout.tiled_slice_stride == total.size / layers &&
                  regions.size() == 1 &&
                  regions[0].imageSubresource.layerCount == layers,
              "array mip lost its layer count or guest layer stride");
      check_round_trip("array", total.size, layout);
    }

    for (const auto &mode : texture_modes) {
      constexpr auto format = Prospero::BufferFormat::k32Float;
      constexpr u32 levels = 2;
      TileBlockLayout block{};
      Require(name, "odd mip block", TileGetBlockLayout(mode.family, 4, block),
              "odd multi-mip format has no block layout");
      const u32 width = block.block_width * 2u + 1u;
      const u32 height = block.block_height * 2u + 1u;
      TileSizeAlign total{};
      TileGetTextureSize(format, width, height, levels, mode.tile, &total,
                         nullptr, nullptr);
      const auto layout = MakeTilingImage(format, width, height, levels, 1,
                                          mode.tile, total.size, false);
      const auto regions = layout.BufferCopies();
      Require(name, "odd mip infos",
              layout.resources.levels == 2 &&
                  layout.mip_layout[1].pitch >=
                      layout.LinearLayout().mips[1].pitch &&
                  layout.mip_layout[1].height >=
                      ((layout.MipExtent(1).height +
                        layout.tiling.texel_height - 1u) /
                       layout.tiling.texel_height) &&
                  (mode.family == TileBlockFamily::Standard256B ||
                   layout.mip_layout[1].height >
                       ((layout.MipExtent(1).height +
                         layout.tiling.texel_height - 1u) /
                        layout.tiling.texel_height)),
              "odd multi-mip physical stride collapsed to the active linear "
              "extent");
      check_round_trip("odd multi-mip", total.size, layout);
    }

    for (const bool sparse : {false, true}) {
      const auto format = sparse ? Prospero::BufferFormat::k32_32_32_32UInt
                                 : Prospero::BufferFormat::k16_16_16_16Float;
      constexpr auto tile = Prospero::TileMode::kStandard4KB;
      const uint32_t extent = sparse ? 2 : 16;
      auto view = MakeTilingImage(format, extent, extent, 1, 1, tile, 0, false);
      view.data.address = sparse ? 0x50322e3500 : 0x5032b23800;
      view.UpdateSize();
      Require(name, "rebased mip footprint",
              view.data.size == (sparse ? 0x60 : 0x800) &&
                  view.DataAlignment() == (sparse ? 0x100 : 0x800) &&
                  view.mip_layout[0].pitch == (sparse ? 16 : 32) &&
                  view.mip_layout[0].height == 16 &&
                  view.tiled_slice_stride == 0x1000,
              "a compact view changed its allocation geometry");
      check_round_trip("rebased mip exact range", view.data.size, view);
      check_round_trip("rebased mip adjacent canary", 0x1000, view);

      std::vector<uint8_t> linear(view.LinearSize());
      fill(&linear, ++case_index);
      std::vector<uint8_t> expected(0x1000, 0xab);
      convert_reference(true, &expected, linear, view);
      std::vector<uint8_t> round_trip;
      gpu_detile(expected, &round_trip, expected.size(), linear.size(), view,
                 nullptr, 0x800);
      std::vector<uint8_t> expected_linear(linear.size(), 0);
      convert_reference(false, &expected_linear, expected, view);
      compare("rebased mip nonzero source", expected_linear, round_trip);
    }

    struct TailMode {
      Prospero::TileMode tile;
      TileBlockFamily family;
    };
    constexpr TailMode tail_modes[] = {
        {Prospero::TileMode::kStandard4KB, TileBlockFamily::Standard4KB},
        {Prospero::TileMode::kStandard64KB, TileBlockFamily::Standard64KB},
        {Prospero::TileMode::kPrt, TileBlockFamily::Prt64KB},
        {Prospero::TileMode::kRenderTarget, TileBlockFamily::RenderTarget64KB},
        {Prospero::TileMode::kDepth, TileBlockFamily::Depth64KB},
    };
    for (const auto &mode : tail_modes) {
      constexpr auto format = Prospero::BufferFormat::k32Float;
      constexpr u32 levels = 7;
      TileBlockLayout block{};
      Require(name, "2D tail block", TileGetBlockLayout(mode.family, 4, block),
              "2D tail mode has no block layout");
      const u32 width = block.block_width * 2u;
      const u32 height = block.block_height * 2u;
      TileSizeAlign total{};
      TileGetTextureSize(format, width, height, levels, mode.tile, &total,
                         nullptr, nullptr);
      const auto layout = MakeTilingImage(format, width, height, levels, 1,
                                          mode.tile, total.size, false);
      const auto regions = layout.BufferCopies();
      Require(name, "2D mip tail seam",
              layout.first_tail_level == 2 && layout.resources.levels == levels,
              "2D mip chain lost its linear/tiled tail boundary");
      check_round_trip("2D mip tail seam", total.size, layout);
    }

    {
      constexpr auto format = Prospero::BufferFormat::k32Float;
      constexpr auto tile = Prospero::TileMode::kStandard4KB;
      constexpr u32 width = 65;
      constexpr u32 height = 129;
      constexpr u32 depth = 17;
      constexpr u32 levels = 2;
      TileSizeAlign total{};
      TileGetTextureTotalSize(format, width, height, depth, levels, tile, true,
                              total);
      const auto layout = MakeTilingImage(format, width, height, levels, depth,
                                          tile, total.size, true);
      const auto regions = layout.BufferCopies();

      Require(
          name, "3D mip infos",
          regions.size() == levels && layout.resources.levels == levels &&
              regions[0].imageExtent.depth == depth &&
              regions[1].imageExtent.depth == (depth >> 1u) &&
              layout.MipExtent(0).depth == 17 &&
              layout.MipExtent(1).depth == 8 &&
              layout.mip_layout[0].offset == 0x19000 &&
              layout.tiled_slice_stride == 0x6a000 &&
              layout.mip_layout[0].offset + layout.tiled_slice_stride ==
                  0x83000 &&
              layout.mip_layout[0].offset + 2 * layout.tiled_slice_stride ==
                  0xed000 &&
              layout.mip_layout[1].offset == 0 &&
              layout.LinearLayout().mips[1].pitch == 32 &&
              ((layout.MipExtent(1).height + layout.tiling.texel_height - 1u) /
               layout.tiling.texel_height) == 64 &&
              layout.mip_layout[1].pitch == 40 &&
              layout.mip_layout[1].height == 80,
          "Standard4KB3D mip depth, packing, or physical stride changed");
      check_round_trip("3D mip", total.size, layout);
    }

    {
      constexpr auto format = Prospero::BufferFormat::kBc1UNorm;
      constexpr auto tile = Prospero::TileMode::kStandard4KB;
      constexpr u32 width = 65;
      constexpr u32 height = 129;
      constexpr u32 depth = 17;
      constexpr u32 levels = 2;
      TileSizeAlign total{};
      TileGetTextureTotalSize(format, width, height, depth, levels, tile, true,
                              total);
      const auto layout = MakeTilingImage(format, width, height, levels, depth,
                                          tile, total.size, true);
      const auto regions = layout.BufferCopies();
      Require(
          name, "3D BC mip infos",
          layout.resources.levels == levels &&
              layout.MipExtent(0).depth == depth &&
              layout.MipExtent(1).depth == (depth >> 1u) &&
              layout.LinearLayout().mips[1].pitch == 8 &&
              ((layout.MipExtent(1).height + layout.tiling.texel_height - 1u) /
               layout.tiling.texel_height) == 16 &&
              layout.mip_layout[1].pitch == 16 &&
              layout.mip_layout[1].height == 24,
          "block-compressed 3D mip lost its physical row or slice stride");
      check_round_trip("3D BC mip", total.size, layout);
    }

    {
      constexpr auto format = Prospero::BufferFormat::kBc3UNorm;
      constexpr auto tile = Prospero::TileMode::kLinear;
      constexpr u32 width = 8, height = 8, levels = 4;
      TileSizeAlign total{};
      TileGetTextureSize(format, width, height, levels, tile, &total, nullptr,
                         nullptr);
      const auto layout = MakeTilingImage(format, width, height, levels, 1,
                                          tile, total.size, false);
      const auto regions = layout.BufferCopies();
      Require(name, "linear BC native regions",
              regions.size() == levels &&
                  std::all_of(regions.begin(), regions.end(),
                              [](const auto &region) {
                                return region.bufferRowLength >=
                                           region.imageExtent.width &&
                                       region.bufferImageHeight >=
                                           region.imageExtent.height &&
                                       region.bufferRowLength % 4 == 0 &&
                                       region.bufferImageHeight % 4 == 0;
                              }),
              "linear BC mip tails emitted invalid Vulkan copy strides");
    }

    struct VolumeModeCase {
      Prospero::TileMode tile;
      TileBlockFamily family;
      Prospero::BufferFormat format;
    };
    constexpr VolumeModeCase volume_modes[] = {
        {Prospero::TileMode::kStandard64KB, TileBlockFamily::Standard64KB3D,
         Prospero::BufferFormat::k32Float},
        {Prospero::TileMode::kPrt, TileBlockFamily::Prt64KB3D,
         Prospero::BufferFormat::k32Float},
        {Prospero::TileMode::kRenderTarget, TileBlockFamily::RenderTarget64KB,
         Prospero::BufferFormat::k32Float},
        {Prospero::TileMode::kDepth, TileBlockFamily::Depth64KB,
         Prospero::BufferFormat::k32Float},
        {Prospero::TileMode::kStandard64KB, TileBlockFamily::Standard64KB3D,
         Prospero::BufferFormat::kBc1UNorm},
        {Prospero::TileMode::kPrt, TileBlockFamily::Prt64KB3D,
         Prospero::BufferFormat::kBc3UNorm},
    };
    for (const auto test : volume_modes) {
      constexpr u32 width = 65, height = 33, depth = 37, levels = 6;
      TileSizeAlign total{};
      TileGetTextureTotalSize(test.format, width, height, depth, levels,
                              test.tile, true, total);
      const auto layout = MakeTilingImage(test.format, width, height, levels,
                                          depth, test.tile, total.size, true);
      const auto regions = layout.BufferCopies();

      const bool uses_z = test.family == TileBlockFamily::RenderTarget64KB ||
                          test.family == TileBlockFamily::Depth64KB;
      Require(name, "volume family infos",
              layout.resources.levels != 0 &&
                  layout.tiling.block.family == test.family &&
                  layout.resources.levels == levels &&
                  layout.MipExtent(0).depth == depth &&
                  (!uses_z || layout.tiled_slice_stride != 0),
              "volume mode selected the wrong family or lost its slice stride");
      check_round_trip("volume family", total.size, layout);
    }

    struct VolumeTailCase {
      Prospero::BufferFormat format;
      u32 bytes;
    };
    constexpr VolumeTailCase volume_tails[] = {
        {Prospero::BufferFormat::k8UNorm, 1},
        {Prospero::BufferFormat::k16UNorm, 2},
        {Prospero::BufferFormat::k32Float, 4},
        {Prospero::BufferFormat::k16_16_16_16Float, 8},
        {Prospero::BufferFormat::k32_32_32_32Float, 16},
        {Prospero::BufferFormat::kBc1UNorm, 8},
        {Prospero::BufferFormat::kBc3UNorm, 16},
    };
    constexpr u32 volume_tail_xy[5][5][2] = {
        {{0, 8}, {8, 4}, {8, 0}, {0, 4}, {0, 0}},
        {{0, 8}, {4, 4}, {4, 0}, {0, 4}, {0, 0}},
        {{0, 8}, {4, 4}, {4, 0}, {0, 4}, {0, 0}},
        {{0, 4}, {4, 2}, {4, 0}, {0, 2}, {0, 0}},
        {{0, 4}, {2, 2}, {2, 0}, {0, 2}, {0, 0}},
    };
    for (const auto &tail : volume_tails) {
      constexpr auto tile = Prospero::TileMode::kStandard4KB;
      constexpr u32 levels = 5;
      TileBlockLayout block{};
      Require(
          name, "3D tail block",
          TileGetBlockLayout(TileBlockFamily::Standard4KB3D, tail.bytes, block),
          "Standard4KB3D tail format has no block layout");
      const bool compressed =
          Prospero::BlockCompressedBytesPerBlock(tail.format) != 0;
      const u32 width = block.block_width * (compressed ? 4u : 1u);
      const u32 height = block.block_height / 2u * (compressed ? 4u : 1u);
      const u32 depth = block.block_depth + 1u;
      TileSizeAlign total{};
      TileGetTextureTotalSize(tail.format, width, height, depth, levels, tile,
                              true, total);
      const auto layout = MakeTilingImage(tail.format, width, height, levels,
                                          depth, tile, total.size, true);
      const auto regions = layout.BufferCopies();
      bool valid = total.size == 8192 && regions.size() == levels &&
                   layout.resources.levels == levels;
      const u32 table = std::countr_zero(tail.bytes);
      for (u32 level = 0; level < levels && valid; level++) {
        const auto &mip = layout.mip_layout[level];
        valid &=
            level >= layout.first_tail_level &&
            mip.tail_x == volume_tail_xy[table][level][0] &&
            mip.tail_y == volume_tail_xy[table][level][1] && mip.offset == 0 &&
            layout.MipExtent(level).depth == std::max(depth >> level, 1u) &&
            layout.tiled_slice_stride == 4096;
      }
      if (valid) {
        valid = layout.MipExtent(0).depth == block.block_depth + 1u &&
                layout.mip_layout[0].offset + layout.tiled_slice_stride == 4096;
      }
      Require(
          name, "3D mip tail infos", valid,
          "Standard4KB3D mip tail coordinates or block-slice packing changed");
      check_round_trip("3D mip tail", total.size, layout);
    }

    for (const auto family :
         {TileBlockFamily::Standard4KB, TileBlockFamily::Standard64KB,
          TileBlockFamily::Prt64KB, TileBlockFamily::RenderTarget64KB,
          TileBlockFamily::Depth64KB}) {
      for (u32 bpe = 1; bpe <= 16; bpe <<= 1u) {
        if (family == TileBlockFamily::Depth64KB && bpe == 16)
          continue;
        TileBlockLayout block{};
        Require(name, "tail layout", TileGetBlockLayout(family, bpe, block),
                "tail family/BPE has no block layout");
        const u32 width = std::max(block.block_width / 4u, 1u);
        const u32 height = std::max(block.block_height / 4u, 1u);
        const u32 x = block.block_width / 2u;
        const u32 y = block.block_height / 2u;
        const u32 pitch = width;
        const uint64_t linear_size =
            static_cast<uint64_t>(pitch) * height * bpe;
        std::vector<uint8_t> tiled(block.block_size);
        std::vector<uint8_t> cpu(linear_size, 0xcd);
        std::vector<uint8_t> gpu(linear_size, 0xab);
        fill(&tiled, ++case_index);
        auto info =
            block_image(block, width, height, 1, pitch, block.block_size);
        info.first_tail_level = 0;
        info.mip_layout[0].tail_x = x;
        info.mip_layout[0].tail_y = y;
        convert_reference(false, &cpu, tiled, info);
        gpu_detile(tiled, &gpu, block.block_size, linear_size, info);
        compare("tail bytes", cpu, gpu);
      }
    }

    TileBlockLayout small_block{};
    Require(name, "small layout",
            TileGetBlockLayout(TileBlockFamily::Standard256B, 4, small_block),
            "small fixture layout is unavailable");
    std::vector<uint8_t> small_input(small_block.block_size);
    std::vector<uint8_t> small_expected(small_block.block_size, 0);
    std::vector<uint8_t> small_output(small_block.block_size, 0xab);
    fill(&small_input, 0xee);
    auto small_info = block_image(small_block, 1, 1, 1, small_block.block_width,
                                  small_input.size());
    convert_reference(false, &small_expected, small_input, small_info);
    gpu_detile(small_input, &small_output, small_input.size(),
               small_output.size(), small_info);
    compare("small detile", small_expected, small_output);

    std::fill(small_output.begin(), small_output.end(), 0xab);
    gpu_detile(small_input, &small_output, small_input.size(),
               small_output.size(), small_info);
    compare("scheduler-owned reuse", small_expected, small_output);

    std::printf("[gpu]     %-32s ok (%u cases, %u format/mode pairs)\n", name,
                case_index, format_cases);
  }

private:
  RenderContext &Renderer() {
    EXIT_IF(m_renderer == nullptr);
    return *m_renderer;
  }

  void EnsureRuntimeContext() {
    if (m_runtime_context.allocator != nullptr) {
      return;
    }
    m_runtime_context.instance = m_instance;
    m_runtime_context.physical_device = m_physical_device;
    m_runtime_context.device = m_device;
    m_physical_device.getProperties(&m_runtime_context.physical_device_properties);
    m_runtime_context.physical_device_memory_properties = m_memory_properties;
    m_runtime_context.queue_family = m_queue_family;
    m_runtime_context.queue = m_queue;

    VmaVulkanFunctions functions{};
    functions.vkGetInstanceProcAddr =
        VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr;
    functions.vkGetDeviceProcAddr =
        VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr;

    VmaAllocatorCreateInfo allocator_info{};
    allocator_info.instance = m_instance;
    allocator_info.physicalDevice = m_physical_device;
    allocator_info.device = m_device;
    allocator_info.pVulkanFunctions = &functions;
    allocator_info.vulkanApiVersion = VK_API_VERSION_1_3;
    allocator_info.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    RequireVk("VulkanHarness", "runtime context",
              static_cast<vk::Result>(vmaCreateAllocator(
                  &allocator_info, &m_runtime_context.allocator)),
              "vmaCreateAllocator");
    m_renderer = std::make_unique<RenderContext>(m_runtime_context);
  }

  void Init() {
    static vk::detail::DynamicLoader loader;
    const auto get_instance_proc_addr =
        loader.getProcAddress<PFN_vkGetInstanceProcAddr>(
            "vkGetInstanceProcAddr");
    Require("VulkanHarness", "dispatch", get_instance_proc_addr != nullptr,
            "could not load the Vulkan loader");
    VULKAN_HPP_DEFAULT_DISPATCHER.init(get_instance_proc_addr);

    vk::ApplicationInfo app{};
    app.sType = vk::StructureType::eApplicationInfo;
    app.pApplicationName = "HostGpuTests";
    app.apiVersion = VK_API_VERSION_1_3;

    vk::InstanceCreateInfo instance_info{};
    instance_info.sType = vk::StructureType::eInstanceCreateInfo;
    instance_info.pApplicationInfo = &app;
    RequireVk("VulkanHarness", "dispatch",
              vk::createInstance(&instance_info, nullptr, &m_instance),
              "vkCreateInstance");
    VULKAN_HPP_DEFAULT_DISPATCHER.init(m_instance);

    u32 physical_count = 0;
    RequireVk("VulkanHarness", "dispatch",
              m_instance.enumeratePhysicalDevices(&physical_count, nullptr),
              "vkEnumeratePhysicalDevices");
    Require("VulkanHarness", "dispatch", physical_count != 0,
            "no Vulkan physical devices");
    std::vector<vk::PhysicalDevice> physical_devices(physical_count);
    RequireVk("VulkanHarness", "dispatch",
              m_instance.enumeratePhysicalDevices(&physical_count,
                                                  physical_devices.data()),
              "vkEnumeratePhysicalDevices");

    // What the scheduler, the stream buffers, the tiler's and the presentation's shaders use.
    vk::PhysicalDeviceVulkan13Features features13{.synchronization2 = true,
                                                  .dynamicRendering = true};
    vk::PhysicalDeviceVulkan12Features features12{
        .pNext = &features13,
        .storageBuffer8BitAccess = true,
        .timelineSemaphore = true,
        .bufferDeviceAddress = true};
    vk::PhysicalDeviceVulkan11Features features11{
        .pNext = &features12, .storageBuffer16BitAccess = true};
    const char *extension = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    for (auto physical : physical_devices) {
      vk::PhysicalDeviceVulkan13Features available13{};
      vk::PhysicalDeviceVulkan12Features available12{.pNext = &available13};
      vk::PhysicalDeviceVulkan11Features available11{.pNext = &available12};
      vk::PhysicalDeviceFeatures2 available{.pNext = &available11};
      physical.getFeatures2(&available);
      const auto extensions = physical.enumerateDeviceExtensionProperties();
      if (!available13.synchronization2 || !available13.dynamicRendering ||
          !available12.storageBuffer8BitAccess ||
          !available12.timelineSemaphore || !available12.bufferDeviceAddress ||
          !available11.storageBuffer16BitAccess ||
          extensions.result != vk::Result::eSuccess ||
          !std::ranges::any_of(extensions.value, [&](const auto &property) {
            return std::strcmp(property.extensionName.data(), extension) == 0;
          })) {
        continue;
      }
      u32 queue_count = 0;
      physical.getQueueFamilyProperties(&queue_count, nullptr);
      std::vector<vk::QueueFamilyProperties> queues(queue_count);
      physical.getQueueFamilyProperties(&queue_count, queues.data());
      for (u32 i = 0; i < queue_count; i++) {
        if ((queues[i].queueFlags &
             (vk::QueueFlagBits::eCompute | vk::QueueFlagBits::eGraphics)) ==
            (vk::QueueFlagBits::eCompute | vk::QueueFlagBits::eGraphics)) {
          m_physical_device = physical;
          m_queue_family = i;
          break;
        }
      }
      if (m_physical_device != nullptr) {
        break;
      }
    }
    Require("VulkanHarness", "dispatch", m_physical_device != nullptr,
            "no Vulkan graphics+compute device meeting the test requirements");
    m_physical_device.getMemoryProperties(&m_memory_properties);
    vk::PhysicalDeviceVulkan12Features has12{};
    vk::PhysicalDeviceFeatures2 has{.pNext = &has12};
    m_physical_device.getFeatures2(&has);
    u32 families = 0;
    m_physical_device.getQueueFamilyProperties(&families, nullptr);
    std::vector<vk::QueueFamilyProperties> family(families);
    m_physical_device.getQueueFamilyProperties(&families, family.data());
    m_pass_times = has12.hostQueryReset && family[m_queue_family].timestampValidBits != 0;
    features12.hostQueryReset = m_pass_times;
    CreateDevice({.pNext = &features11, .enabledExtensionCount = 1,
                  .ppEnabledExtensionNames = &extension});
  }

  void CreateDevice(vk::DeviceCreateInfo device_info) {
    float priority = 1.0f;
    vk::DeviceQueueCreateInfo queue_info{};
    queue_info.sType = vk::StructureType::eDeviceQueueCreateInfo;
    queue_info.queueFamilyIndex = m_queue_family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;

    device_info.sType = vk::StructureType::eDeviceCreateInfo;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    RequireVk("VulkanHarness", "dispatch",
              m_physical_device.createDevice(&device_info, nullptr, &m_device),
              "vkCreateDevice");
    VULKAN_HPP_DEFAULT_DISPATCHER.init(m_device);
    m_device.getQueue(m_queue_family, 0, &m_queue);

    vk::CommandPoolCreateInfo pool_info{};
    pool_info.sType = vk::StructureType::eCommandPoolCreateInfo;
    pool_info.queueFamilyIndex = m_queue_family;
    pool_info.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
    RequireVk("VulkanHarness", "dispatch",
              m_device.createCommandPool(&pool_info, nullptr, &m_command_pool),
              "vkCreateCommandPool");
  }

  void Destroy() {
    if (m_device != nullptr) {
      RequireVulkanSuccess(m_device.waitIdle(), "vkDeviceWaitIdle");
      if (m_runtime_context.allocator != nullptr) {
        m_renderer.reset();
        vmaDestroyAllocator(m_runtime_context.allocator);
        m_runtime_context.allocator = nullptr;
      }
      if (m_command_pool != nullptr) {
        m_device.destroyCommandPool(m_command_pool, nullptr);
      }
      m_device.destroy(nullptr);
    }
    if (m_instance != nullptr) {
      m_instance.destroy(nullptr);
    }
  }

  bool FindMemoryType(u32 type_bits, vk::MemoryPropertyFlags required,
                      u32 *index) const {
    for (u32 i = 0; i < m_memory_properties.memoryTypeCount; i++) {
      if ((type_bits & (1u << i)) == 0) {
        continue;
      }
      if ((m_memory_properties.memoryTypes[i].propertyFlags & required) ==
          required) {
        *index = i;
        return true;
      }
    }
    return false;
  }

  static vk::AccessFlags AccessForLayout(vk::ImageLayout layout) {
    switch (layout) {
    case vk::ImageLayout::eTransferDstOptimal:
      return vk::AccessFlagBits::eTransferWrite;
    case vk::ImageLayout::eTransferSrcOptimal:
      return vk::AccessFlagBits::eTransferRead;
    case vk::ImageLayout::eShaderReadOnlyOptimal:
      return vk::AccessFlagBits::eShaderRead;
    case vk::ImageLayout::eGeneral:
      return vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite;
    default:
      return {};
    }
  }

  vk::CommandBuffer BeginCommands(const char *shader_name, const char *stage) {
    vk::CommandBufferAllocateInfo cmd_alloc{};
    cmd_alloc.sType = vk::StructureType::eCommandBufferAllocateInfo;
    cmd_alloc.commandPool = m_command_pool;
    cmd_alloc.level = vk::CommandBufferLevel::ePrimary;
    cmd_alloc.commandBufferCount = 1;
    vk::CommandBuffer cmd = nullptr;
    RequireVk(shader_name, stage,
              m_device.allocateCommandBuffers(&cmd_alloc, &cmd),
              "vkAllocateCommandBuffers");

    vk::CommandBufferBeginInfo begin{};
    begin.sType = vk::StructureType::eCommandBufferBeginInfo;
    begin.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
    RequireVk(shader_name, stage, cmd.begin(&begin), "vkBeginCommandBuffer");
    return cmd;
  }

  void EndSubmitAndFree(const char *shader_name, const char *stage,
                        vk::CommandBuffer cmd) {
    RequireVk(shader_name, stage, cmd.end(), "vkEndCommandBuffer");

    vk::FenceCreateInfo fence_info{};
    fence_info.sType = vk::StructureType::eFenceCreateInfo;
    vk::Fence fence = nullptr;
    RequireVk(shader_name, stage,
              m_device.createFence(&fence_info, nullptr, &fence),
              "vkCreateFence");

    vk::SubmitInfo submit{};
    submit.sType = vk::StructureType::eSubmitInfo;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    RequireVk(shader_name, stage, m_queue.submit(1, &submit, fence),
              "vkQueueSubmit");
    RequireVk(shader_name, stage,
              m_device.waitForFences(1, &fence, true, UINT64_MAX),
              "vkWaitForFences");

    m_device.destroyFence(fence, nullptr);
    m_device.freeCommandBuffers(m_command_pool, 1, &cmd);
  }

  void AddImageBarrier(vk::CommandBuffer cmd, vk::Image image,
                       vk::ImageLayout old_layout, vk::ImageLayout new_layout,
                       vk::PipelineStageFlags src_stage,
                       vk::PipelineStageFlags dst_stage,
                       vk::AccessFlags src_access, vk::AccessFlags dst_access,
                       u32 mip_levels = 1, u32 layers = 1) {
    vk::ImageMemoryBarrier barrier{};
    barrier.sType = vk::StructureType::eImageMemoryBarrier;
    barrier.srcAccessMask = src_access;
    barrier.dstAccessMask = dst_access;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
    barrier.subresourceRange.baseMipLevel = 0;
    barrier.subresourceRange.levelCount = mip_levels;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = layers;
    cmd.pipelineBarrier(src_stage, dst_stage, {}, 0, nullptr, 0, nullptr, 1,
                        &barrier);
  }

  void TransitionImage(const char *shader_name, Image *image,
                       vk::ImageLayout new_layout,
                       vk::PipelineStageFlags src_stage,
                       vk::PipelineStageFlags dst_stage,
                       vk::AccessFlags src_access, vk::AccessFlags dst_access) {
    vk::CommandBuffer cmd = BeginCommands(shader_name, "dispatch");
    AddImageBarrier(cmd, image->image, image->layout, new_layout, src_stage,
                    dst_stage, src_access, dst_access, image->mip_levels,
                    image->layers);
    EndSubmitAndFree(shader_name, "dispatch", cmd);
    image->layout = new_layout;
  }

  void UploadImageMips(const char *shader_name, Image *image,
                       vk::Buffer staging, vk::ImageLayout final_layout) {
    vk::CommandBuffer cmd = BeginCommands(shader_name, "dispatch");
    AddImageBarrier(cmd, image->image, vk::ImageLayout::eUndefined,
                    vk::ImageLayout::eTransferDstOptimal,
                    vk::PipelineStageFlagBits::eTopOfPipe,
                    vk::PipelineStageFlagBits::eTransfer, {},
                    vk::AccessFlagBits::eTransferWrite, image->mip_levels,
                    image->layers);
    std::vector<vk::BufferImageCopy> copies;
    copies.reserve(image->mip_levels);
    vk::DeviceSize offset = 0;
    for (u32 level = 0; level < image->mip_levels; level++) {
      vk::BufferImageCopy copy{};
      copy.bufferOffset = offset;
      copy.imageSubresource.aspectMask = vk::ImageAspectFlagBits::eColor;
      copy.imageSubresource.mipLevel = level;
      copy.imageSubresource.baseArrayLayer = 0;
      copy.imageSubresource.layerCount = image->layers;
      copy.imageExtent.width = MipExtent(image->width, level);
      copy.imageExtent.height = MipExtent(image->height, level);
      copy.imageExtent.depth = 1;
      copies.push_back(copy);
      offset += static_cast<vk::DeviceSize>(
          ImageMipDwordCount(image->width, image->height,
                             image->format, level, image->layers) *
          sizeof(u32));
    }
    cmd.copyBufferToImage(staging, image->image,
                          vk::ImageLayout::eTransferDstOptimal,
                          static_cast<u32>(copies.size()), copies.data());
    AddImageBarrier(cmd, image->image, vk::ImageLayout::eTransferDstOptimal,
                    final_layout, vk::PipelineStageFlagBits::eTransfer,
                    vk::PipelineStageFlagBits::eComputeShader,
                    vk::AccessFlagBits::eTransferWrite,
                    AccessForLayout(final_layout), image->mip_levels,
                    image->layers);
    EndSubmitAndFree(shader_name, "dispatch", cmd);
    image->layout = final_layout;
  }

  Buffer CreateHostBuffer(const char *shader_name, vk::DeviceSize size,
                          vk::BufferUsageFlags usage,
                          const std::vector<u32> &contents) {
    Buffer ret;
    ret.size = std::max<vk::DeviceSize>(size, sizeof(u32));

    vk::BufferCreateInfo buffer_info{};
    buffer_info.sType = vk::StructureType::eBufferCreateInfo;
    buffer_info.size = ret.size;
    buffer_info.usage = usage;
    buffer_info.sharingMode = vk::SharingMode::eExclusive;
    RequireVk(shader_name, "dispatch",
              m_device.createBuffer(&buffer_info, nullptr, &ret.buffer),
              "vkCreateBuffer");

    vk::MemoryRequirements req{};
    m_device.getBufferMemoryRequirements(ret.buffer, &req);
    u32 memory_type = 0;
    ret.coherent = FindMemoryType(req.memoryTypeBits,
                                  vk::MemoryPropertyFlagBits::eHostVisible |
                                      vk::MemoryPropertyFlagBits::eHostCoherent,
                                  &memory_type);
    if (!ret.coherent) {
      Require(shader_name, "dispatch",
              FindMemoryType(req.memoryTypeBits,
                             vk::MemoryPropertyFlagBits::eHostVisible,
                             &memory_type),
              "no host-visible memory type for staging buffer");
    }

    vk::MemoryAllocateInfo alloc{};
    alloc.sType = vk::StructureType::eMemoryAllocateInfo;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memory_type;
    RequireVk(shader_name, "dispatch",
              m_device.allocateMemory(&alloc, nullptr, &ret.memory),
              "vkAllocateMemory");
    RequireVk(shader_name, "dispatch",
              m_device.bindBufferMemory(ret.buffer, ret.memory, 0),
              "vkBindBufferMemory");
    if (!contents.empty()) {
      WriteBuffer(shader_name, ret, contents);
    }
    return ret;
  }

  void WriteBuffer(const char *shader_name, const Buffer &buffer,
                   const std::vector<u32> &contents) {
    void *data = nullptr;
    RequireVk(shader_name, "dispatch",
              m_device.mapMemory(buffer.memory, 0, buffer.size, {}, &data),
              "vkMapMemory");
    std::memcpy(data, contents.data(), contents.size() * sizeof(u32));
    if (!buffer.coherent) {
      vk::MappedMemoryRange range{};
      range.sType = vk::StructureType::eMappedMemoryRange;
      range.memory = buffer.memory;
      range.offset = 0;
      range.size = VK_WHOLE_SIZE;
      RequireVk(shader_name, "dispatch",
                m_device.flushMappedMemoryRanges(1, &range),
                "vkFlushMappedMemoryRanges");
    }
    m_device.unmapMemory(buffer.memory);
  }

  std::vector<u32> ReadBuffer(const char *shader_name, const Buffer &buffer,
                              size_t dword_count, size_t first_dword = 0) {
    if (!buffer.coherent) {
      vk::MappedMemoryRange range{};
      range.sType = vk::StructureType::eMappedMemoryRange;
      range.memory = buffer.memory;
      range.offset = 0;
      range.size = VK_WHOLE_SIZE;
      RequireVk(shader_name, "readback",
                m_device.invalidateMappedMemoryRanges(1, &range),
                "vkInvalidateMappedMemoryRanges");
    }

    void *data = nullptr;
    RequireVk(shader_name, "readback",
              m_device.mapMemory(buffer.memory, 0, buffer.size, {}, &data),
              "vkMapMemory");
    std::vector<u32> ret(dword_count, 0);
    std::memcpy(ret.data(), static_cast<const u32 *>(data) + first_dword, dword_count * sizeof(u32));
    m_device.unmapMemory(buffer.memory);
    return ret;
  }

  void DestroyBuffer(Buffer *buffer) {
    if (buffer == nullptr) {
      return;
    }
    if (buffer->buffer != nullptr) {
      m_device.destroyBuffer(buffer->buffer, nullptr);
      buffer->buffer = nullptr;
    }
    if (buffer->memory != nullptr) {
      m_device.freeMemory(buffer->memory, nullptr);
      buffer->memory = nullptr;
    }
  }

  Image CreateImage2D(const char *shader_name, u32 width, u32 height,
                      vk::Format format, vk::ImageUsageFlags usage,
                      const std::vector<u32> &initial, u32 dwords_per_pixel,
                      vk::ImageLayout final_layout,
                      vk::Format view_format = vk::Format::eUndefined) {
    std::vector<std::vector<u32>> mips;
    if (!initial.empty()) {
      mips.push_back(initial);
    }
    return CreateImageMips(shader_name, width, height, format, usage, mips,
                           dwords_per_pixel, final_layout, vk::ImageType::e2D,
                           vk::ImageViewType::e2D, 1, 0, 0,
                           vk::SampleCountFlagBits::e1, view_format);
  }

  static u32 MipExtent(u32 value, u32 level) {
    for (u32 i = 0; i < level && value > 1u; i++) {
      value >>= 1u;
    }
    return std::max(value, 1u);
  }

  static size_t ImageMipDwordCount(u32 width, u32 height, vk::Format format,
                                   u32 level, u32 layers = 1) {
    const auto block = vk::blockExtent(format);
    const auto blocks_x = (MipExtent(width, level) + block[0] - 1u) / block[0];
    const auto blocks_y = (MipExtent(height, level) + block[1] - 1u) / block[1];
    return (size_t{blocks_x} * blocks_y * layers * vk::blockSize(format) + 3u) / 4u;
  }

  Image CreateImageMips(const char *shader_name, u32 width, u32 height,
                        vk::Format format, vk::ImageUsageFlags usage,
                        const std::vector<std::vector<u32>> &initial_mips,
                        u32 dwords_per_pixel, vk::ImageLayout final_layout,
                        vk::ImageType image_type, vk::ImageViewType view_type,
                        u32 layers, u32 view_base_layer = 0,
                        u32 view_layers = 0,
                        vk::SampleCountFlagBits samples = vk::SampleCountFlagBits::e1,
                        vk::Format view_format = vk::Format::eUndefined,
                        u32 view_base_mip = 0) {
    Image ret;
    ret.format = format;
    ret.width = width;
    ret.height = height;
    ret.layers = layers;
    ret.mip_levels = std::max<u32>(static_cast<u32>(initial_mips.size()), 1u);
    Require(shader_name, "image format size", dwords_per_pixel == (vk::blockSize(format) + 3u) / 4u,
            "image fixture word size disagrees with its native format");

    vk::ImageCreateInfo image_info{};
    image_info.sType = vk::StructureType::eImageCreateInfo;
    image_info.imageType = image_type;
    image_info.format = format;
    image_info.extent.width = width;
    image_info.extent.height = height;
    image_info.extent.depth = 1;
    image_info.mipLevels = ret.mip_levels;
    image_info.arrayLayers = layers;
    image_info.samples = samples;
    image_info.tiling = vk::ImageTiling::eOptimal;
    image_info.usage = usage | vk::ImageUsageFlagBits::eTransferDst |
                       vk::ImageUsageFlagBits::eTransferSrc;
    image_info.sharingMode = vk::SharingMode::eExclusive;
    image_info.initialLayout = vk::ImageLayout::eUndefined;
    if (view_format != vk::Format::eUndefined && view_format != format) {
      image_info.flags |= vk::ImageCreateFlagBits::eMutableFormat;
    }
    RequireVk(shader_name, "dispatch",
              m_device.createImage(&image_info, nullptr, &ret.image),
              "vkCreateImage");

    vk::MemoryRequirements req{};
    m_device.getImageMemoryRequirements(ret.image, &req);
    u32 memory_type = 0;
    if (!FindMemoryType(req.memoryTypeBits,
                        vk::MemoryPropertyFlagBits::eDeviceLocal,
                        &memory_type)) {
      Require(shader_name, "dispatch",
              FindMemoryType(req.memoryTypeBits, {}, &memory_type),
              "no memory type for image");
    }

    vk::MemoryAllocateInfo alloc{};
    alloc.sType = vk::StructureType::eMemoryAllocateInfo;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memory_type;
    RequireVk(shader_name, "dispatch",
              m_device.allocateMemory(&alloc, nullptr, &ret.memory),
              "vk::Device::allocateMemory(image)");
    RequireVk(shader_name, "dispatch",
              m_device.bindImageMemory(ret.image, ret.memory, 0),
              "vkBindImageMemory");

    vk::ImageViewCreateInfo view_info{};
    view_info.sType = vk::StructureType::eImageViewCreateInfo;
    view_info.image = ret.image;
    view_info.viewType = view_type;
    view_info.format = view_format == vk::Format::eUndefined ? format : view_format;
    view_info.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
    Require(shader_name, "dispatch", view_base_mip < ret.mip_levels,
            "image view base mip is out of bounds");
    view_info.subresourceRange.baseMipLevel = view_base_mip;
    view_info.subresourceRange.levelCount = ret.mip_levels - view_base_mip;
    Require(shader_name, "dispatch", view_base_layer < layers,
            "image view base layer is out of bounds");
    if (view_layers == 0) {
      view_layers = layers - view_base_layer;
    }
    Require(shader_name, "dispatch", view_layers <= layers - view_base_layer,
            "image view layer count is out of bounds");
    view_info.subresourceRange.baseArrayLayer = view_base_layer;
    view_info.subresourceRange.layerCount = view_layers;
    RequireVk(shader_name, "dispatch",
              m_device.createImageView(&view_info, nullptr, &ret.view),
              "vkCreateImageView");

    if (!initial_mips.empty()) {
      size_t total_dwords = 0;
      for (u32 level = 0; level < ret.mip_levels; level++) {
        total_dwords +=
            ImageMipDwordCount(width, height, format, level, layers);
      }
      std::vector<u32> contents(total_dwords, 0);
      size_t offset = 0;
      for (u32 level = 0; level < ret.mip_levels; level++) {
        const auto level_dwords =
            ImageMipDwordCount(width, height, format, level, layers);
        const auto &src = initial_mips[level];
        for (size_t i = 0; i < src.size() && i < level_dwords; i++) {
          contents[offset + i] = src[i];
        }
        offset += level_dwords;
      }
      auto staging =
          CreateHostBuffer(shader_name, contents.size() * sizeof(u32),
                           vk::BufferUsageFlagBits::eTransferSrc, contents);
      UploadImageMips(shader_name, &ret, staging.buffer, final_layout);
      DestroyBuffer(&staging);
    } else {
      TransitionImage(shader_name, &ret, final_layout,
                      vk::PipelineStageFlagBits::eTopOfPipe,
                      vk::PipelineStageFlagBits::eComputeShader, {},
                      AccessForLayout(final_layout));
    }
    return ret;
  }

  void DestroyImage(Image *image) {
    if (image == nullptr) {
      return;
    }
    if (image->view != nullptr) {
      m_device.destroyImageView(image->view, nullptr);
      image->view = nullptr;
    }
    if (image->image != nullptr) {
      m_device.destroyImage(image->image, nullptr);
      image->image = nullptr;
    }
    if (image->memory != nullptr) {
      m_device.freeMemory(image->memory, nullptr);
      image->memory = nullptr;
    }
  }

  std::vector<u32> ReadImage(const char *shader_name, Image *image) {
    const auto dword_count = ImageMipDwordCount(image->width, image->height,
                                               image->format, 0, image->layers);
    auto staging = CreateHostBuffer(shader_name, dword_count * sizeof(u32),
                                   vk::BufferUsageFlagBits::eTransferDst, {});

    vk::CommandBuffer cmd = BeginCommands(shader_name, "readback");
    AddImageBarrier(
        cmd, image->image, image->layout, vk::ImageLayout::eTransferSrcOptimal,
        vk::PipelineStageFlagBits::eAllCommands,
        vk::PipelineStageFlagBits::eTransfer,
        vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite,
        vk::AccessFlagBits::eTransferRead, image->mip_levels, image->layers);
    vk::BufferImageCopy copy{};
    copy.bufferOffset = 0;
    copy.imageSubresource.aspectMask = vk::ImageAspectFlagBits::eColor;
    copy.imageSubresource.mipLevel = 0;
    copy.imageSubresource.baseArrayLayer = 0;
    copy.imageSubresource.layerCount = image->layers;
    copy.imageExtent.width = image->width;
    copy.imageExtent.height = image->height;
    copy.imageExtent.depth = 1;
    cmd.copyImageToBuffer(image->image, vk::ImageLayout::eTransferSrcOptimal,
                          staging.buffer, 1, &copy);
    EndSubmitAndFree(shader_name, "readback", cmd);
    image->layout = vk::ImageLayout::eTransferSrcOptimal;

    auto ret = ReadBuffer(shader_name, staging, dword_count);
    DestroyBuffer(&staging);
    return ret;
  }

  vk::Sampler CreateSampler(const char *shader_name, u32 mip_levels = 1,
                            vk::Filter filter = vk::Filter::eNearest,
                            vk::SamplerAddressMode address_mode =
                                vk::SamplerAddressMode::eClampToEdge) {
    vk::SamplerCreateInfo sampler_info{};
    sampler_info.sType = vk::StructureType::eSamplerCreateInfo;
    sampler_info.magFilter = filter;
    sampler_info.minFilter = filter;
    sampler_info.mipmapMode = vk::SamplerMipmapMode::eNearest;
    sampler_info.addressModeU = address_mode;
    sampler_info.addressModeV = address_mode;
    sampler_info.addressModeW = address_mode;
    sampler_info.minLod = 0.0f;
    sampler_info.maxLod = static_cast<float>(mip_levels - 1u);
    vk::Sampler sampler = nullptr;
    RequireVk(shader_name, "dispatch",
              m_device.createSampler(&sampler_info, nullptr, &sampler),
              "vkCreateSampler");
    return sampler;
  }

  vk::Instance m_instance = nullptr;
  vk::PhysicalDevice m_physical_device = nullptr;
  vk::Device m_device = nullptr;
  vk::Queue m_queue = nullptr;
  vk::CommandPool m_command_pool = nullptr;
  u32 m_queue_family = 0;
  bool m_pass_times = false; // time stamps that the CPU can reset
  vk::PhysicalDeviceMemoryProperties m_memory_properties{};
  GraphicContext m_runtime_context{};
  std::unique_ptr<RenderContext> m_renderer;
};

void CheckStorageTextureLinearUploadLayout() {
  constexpr auto format = Prospero::BufferFormat::k8_8_8_8UNorm;
  constexpr uint32_t width = 3840;
  constexpr uint32_t height = 2160;
  constexpr uint32_t depth = 1;
  constexpr auto tile = Prospero::TileMode::kLinear;
  const auto pitch = TileGetTexturePitch(format, width, tile);
  TileSizeAlign total{};
  TileGetTextureTotalSize(format, width, height, depth, 1, tile, false, total);
  const auto layout =
      MakeTilingImage(format, width, height, 1, depth, tile, total.size, false);
  const auto regions = layout.BufferCopies();
  Require("StorageTextureLinearUpload", "layout",
          pitch == width && total.size == 0x1fa4000 && total.align == 256 &&
              layout.tile_mode == tile && layout.pitch == width &&
              layout.LinearLayout().slice_stride == total.size && regions.size() == 1 &&
              regions[0].bufferOffset == 0 &&
              regions[0].imageExtent.width == width &&
              regions[0].imageExtent.height == height &&
              regions[0].bufferRowLength == width,
          "linear RGBA8 storage upload lost Prospero pitch or allocation size");
  std::printf("[host]    %-32s ok\n", "StorageTextureLinearUpload");
}

void CheckStorageTextureDepthTileUploadLayout() {
  constexpr auto format = Prospero::BufferFormat::k8UInt;
  constexpr uint32_t width = 1;
  constexpr uint32_t height = 1;
  constexpr uint32_t depth = 1;
  constexpr auto tile = Prospero::TileMode::kDepth;
  const auto pitch = TileGetTexturePitch(format, width, tile);
  TileSizeAlign slice{};
  TileSizeAlign total{};
  TileSizeOffset level{};
  TilePaddedSize padded{};
  TileGetTextureSize(format, width, height, 1, tile, &slice, &level, &padded);
  TileGetTextureTotalSize(format, width, height, depth, 1, tile, false, total);
  const auto layout =
      MakeTilingImage(format, width, height, 1, depth, tile, total.size, false);
  const auto regions = layout.BufferCopies();
  Require("StorageTextureDepthTileUpload", "PPSA14053 layout",
          pitch == 256 && padded.width == 256 && padded.height == 256 &&
              slice.size == 0x10000 && slice.align == 0x10000 &&
              level.size == slice.size && level.offset == 0 &&
              total.size == slice.size && total.align == slice.align &&
              layout.tile_mode == tile &&
              layout.tiling.block.family == TileBlockFamily::Depth64KB &&
              layout.pitch == pitch && layout.LinearLayout().slice_stride == 0 &&
              layout.tiled_slice_stride == total.size &&
              layout.LinearLayout().mips[0].size == pitch &&
              layout.mip_layout[0].size == total.size && regions.size() == 1 &&
              regions[0].bufferOffset == 0 &&
              regions[0].imageExtent.width == width &&
              regions[0].imageExtent.height == height &&
              regions[0].bufferRowLength == pitch,
          "1x1 R8_UINT depth tile lost its 64 KiB source footprint");
  std::printf("[host]    %-32s ok\n", "StorageTextureDepthTileUpload");
}

void CheckStorageTextureVolumeUploadLayout() {
  constexpr auto format = Prospero::BufferFormat::k16_16_16_16Float;
  constexpr uint32_t width = 33;
  constexpr uint32_t height = 33;
  constexpr uint32_t depth = 33;
  const auto pitch =
      TileGetTexturePitch(format, width, Prospero::TileMode::kRenderTarget);
  TileSizeAlign total{};
  TileGetTextureTotalSize(format, width, height, depth, 1,
                          Prospero::TileMode::kRenderTarget, true, total);
  const auto layout =
      MakeTilingImage(format, width, height, 1, depth,
                      Prospero::TileMode::kRenderTarget, total.size, true);
  const auto regions = layout.BufferCopies();
  const auto linear = layout.LinearLayout();
  Require("StorageTextureVolumeUpload", "layout",
          pitch == 128 && total.size == 0x210000 &&
              linear.slice_stride == 0 &&
              layout.tiled_slice_stride == 0x10000 &&
              linear.mips[0].size == 0x2208 &&
              layout.mip_layout[0].size == 0x10000 && regions.size() == 1 &&
              regions[0].imageExtent.depth == depth,
          "3D render-target upload did not preserve its compact linear layout");

  Require("StorageTextureVolumeUpload", "GPU records",
          layout.resources.levels == 1 && layout.MipExtent(0).depth == depth,
          "3D render-target canonical mip record lost its depth");
  for (const uint32_t z : {0u, 1u, depth - 1u}) {
    const auto &mip = layout.mip_layout[0];
    const auto &staged = linear.mips[0];
    Require("StorageTextureVolumeUpload", "slice offsets",
            staged.offset + z * staged.size == uint64_t{z} * 0x2208 &&
                mip.offset + z * layout.tiled_slice_stride ==
                    uint64_t{z} * 0x10000 &&
                staged.pitch == width,
            "volume slice lost its linear stride or block slice");
  }
  std::printf("[host]    %-32s ok\n", "StorageTextureVolumeUpload");
}

void CheckStorageTextureVolumeMipRegions() {
  constexpr auto format = Prospero::BufferFormat::k8_8_8_8UNorm;
  constexpr uint32_t width = 8;
  constexpr uint32_t height = 4;
  constexpr uint32_t depth = 5;
  constexpr uint32_t levels = 3;
  constexpr auto tile = Prospero::TileMode::kLinear;
  TileSizeAlign total{};
  TileGetTextureTotalSize(format, width, height, depth, levels, tile, true,
                          total);
  const auto layout = MakeTilingImage(format, width, height, levels, depth,
                                      tile, total.size, true);
  const auto copies = layout.BufferCopies();
  const auto linear = layout.LinearLayout();

  bool valid = copies.size() == levels;
  for (uint32_t level = 0; level < levels && valid; ++level) {
    const auto &copy = copies[level];
    const auto &mip = linear.mips[level];
    const auto active = layout.MipExtent(level);
    valid &= copy.imageSubresource.mipLevel == level &&
             copy.imageOffset.z == 0 &&
             copy.imageExtent.width == active.width &&
             copy.imageExtent.height == active.height &&
             copy.imageExtent.depth == active.depth &&
             copy.bufferOffset == mip.offset &&
             copy.bufferRowLength == mip.pitch &&
             uint64_t{copy.bufferRowLength} * copy.bufferImageHeight *
                     sizeof(uint32_t) ==
                 linear.slice_stride;
  }
  const auto saved_mips = layout.mip_layout;
  const auto prefix = layout.BufferCopies(1024, 1);
  const auto again = layout.BufferCopies();
  valid &= prefix.size() == 1 &&
           prefix[0].bufferOffset == 1024 + linear.mips[0].offset &&
           copies[0].bufferOffset == 768 && copies[1].bufferOffset == 256 &&
           copies[2].bufferOffset == 0 && again == copies &&
           layout.mip_layout == saved_mips;
  Require("StorageTextureVolumeMipRegions", "per-mip depth", valid,
          "direction-neutral image copies did not shrink depth or preserve "
          "Vulkan Z coordinates");
  std::printf("[host]    %-32s ok\n", "StorageTextureVolumeMipRegions");
}

void CheckStandard64RenderTargetTileRoundTrip() {
  constexpr auto format = Prospero::BufferFormat::k32Float;
  constexpr auto tile = Prospero::TileMode::kStandard64KB;

  constexpr uint32_t observed_width = 3840;
  constexpr uint32_t observed_height = 2160;
  const auto observed_pitch = TileGetTexturePitch(format, observed_width, tile);
  TileSizeAlign observed{};
  TileGetTextureSize(format, observed_width, observed_height, 1, tile,
                     &observed, nullptr, nullptr);
  Require("Standard64RenderTarget", "observed layout",
          observed_pitch == 3840 && observed.size == 0x1fe0000 &&
              observed.align == 0x10000,
          "PPSA02721 Standard64KB render-target footprint changed");

  constexpr uint32_t width = 257;
  constexpr uint32_t height = 131;
  const auto pitch = TileGetTexturePitch(format, width, tile);
  TileSizeAlign storage{};
  TileGetTextureSize(format, width, height, 1, tile, &storage, nullptr,
                     nullptr);
  Require("Standard64RenderTarget", "partial layout",
          pitch == 384 && storage.size == 0x60000 && storage.align == 0x10000,
          "partial Standard64KB footprint was not padded in 128x128 blocks");

  std::printf("[host]    %-32s ok\n", "Standard64RenderTarget");
}

void CheckDepthTargetFootprints() {
  TileSizeAlign stencil{};
  TileSizeAlign htile{};
  TileSizeAlign depth{};
  struct AttachmentFormatCase {
    const char *name;
    Prospero::DepthFormat depth_format;
    bool has_stencil;
    vk::Format expected;
  };
  constexpr AttachmentFormatCase attachment_cases[] = {
      {"Z16", Prospero::DepthFormat::kZ16, false, vk::Format::eD16Unorm},
      {"Z16S8", Prospero::DepthFormat::kZ16, true, vk::Format::eD16UnormS8Uint},
      {"Z32", Prospero::DepthFormat::kZ32F, false, vk::Format::eD32Sfloat},
      {"Z32S8", Prospero::DepthFormat::kZ32F, true,
       vk::Format::eD32SfloatS8Uint},
  };
  for (const auto &test : attachment_cases) {
    const auto *policy = FindDepthFormatPolicy(test.depth_format);
    Require("DepthTargetFootprints", test.name,
            policy != nullptr &&
                DepthAttachmentFormat(*policy, test.has_stencil) ==
                    test.expected,
            "PS5 depth/stencil attachment mapping changed");
  }
  Require("DepthTargetFootprints", "invalid depth",
          FindDepthFormatPolicy(static_cast<Prospero::DepthFormat>(2u)) ==
              nullptr,
          "PS5 depth/stencil attachment mapping changed");
  Require("DepthTargetFootprints", "1920x1080 Z16S8 without HTile",
          TileGetDepthSize(1920, 1080, Prospero::DepthFormat::kZ16,
                           Prospero::StencilFormat::k8UInt, false, stencil,
                           htile, depth) &&
              depth.size == 0x480000 && depth.align == 0x10000 &&
              stencil.size == 0x280000 && stencil.align == 0x10000 &&
              htile.size == 0,
          "captured Z16S8 footprint disagrees with Prospero block rules");
  struct TargetFormatCase {
    const char *name;
    vk::Format host_format;
    Prospero::BufferFormat guest_format;
    uint32_t bytes_per_element;
    bool stencil;
    bool supported;
    bool readback;
  };
  constexpr TargetFormatCase target_cases[] = {
      {"D16", vk::Format::eD16Unorm, Prospero::BufferFormat::k16UNorm, 2, false,
       true, true},
      {"D16S8", vk::Format::eD16UnormS8Uint, Prospero::BufferFormat::k16UNorm,
       2, true, true, true},
      {"D16 via D24S8", vk::Format::eD24UnormS8Uint,
       Prospero::BufferFormat::k16UNorm, 2, true, true, true},
      {"D16 via D32S8", vk::Format::eD32SfloatS8Uint,
       Prospero::BufferFormat::k16UNorm, 2, true, true, true},
      {"D32", vk::Format::eD32Sfloat, Prospero::BufferFormat::k32Float, 4,
       false, true, true},
      {"D32S8", vk::Format::eD32SfloatS8Uint, Prospero::BufferFormat::k32Float,
       4, true, true, true},
      {"D16 plus stencil mismatch", vk::Format::eD16Unorm,
       Prospero::BufferFormat::k16UNorm, 2, true, false, false},
      {"fallback without stencil", vk::Format::eD24UnormS8Uint,
       Prospero::BufferFormat::k16UNorm, 2, false, false, false},
      {"D32 guest via D24", vk::Format::eD24UnormS8Uint,
       Prospero::BufferFormat::k32Float, 4, true, false, false},
      {"D16 byte mismatch", vk::Format::eD16Unorm,
       Prospero::BufferFormat::k16UNorm, 4, false, false, false},
  };
  for (const auto &test : target_cases) {
    ImageInfo target{};
    target.pixel_format = test.host_format;
    target.guest_format = test.guest_format;
    target.bytes_per_block = test.bytes_per_element;
    target.stencil = test.stencil ? GuestRange{0x10000, 0x10000} : GuestRange{};
    Require("DepthTargetFootprints", test.name,
            IsSupportedDepthTargetFormat(target) == test.supported &&
                IsSupportedDepthPlaneReadback(target) == test.readback,
            "host/guest depth format or exact readback policy changed");
  }
  ImageInfo compressed_stencil{};
  compressed_stencil.pixel_format = vk::Format::eD32SfloatS8Uint;
  compressed_stencil.guest_format = Prospero::BufferFormat::k32Float;
  compressed_stencil.bytes_per_block = 4;
  compressed_stencil.stencil = {0x10000, 0x10000};
  compressed_stencil.metadata.stencil_compressed = true;
  Require("DepthTargetFootprints", "compressed stencil depth-plane readback",
          IsSupportedDepthTargetFormat(compressed_stencil) &&
              IsSupportedDepthPlaneReadback(compressed_stencil),
          "stencil metadata incorrectly blocked independent depth-plane "
          "readback");
  Require("DepthTargetFootprints", "lexicographic subresource comparison",
          ImageSubresources{2, 1} > ImageSubresources{1, 4} &&
              ImageSubresources{1, 4} < ImageSubresources{2, 1},
          "subresource ordering diverged from required overlap semantics");
  struct TransferPlaneCase {
    const char *name;
    vk::Format attachment;
    vk::Format transfer;
    uint32_t bytes;
  };
  constexpr TransferPlaneCase transfer_cases[] = {
      {"D16S8 transfer", vk::Format::eD16UnormS8Uint, vk::Format::eD16Unorm, 2},
      {"D24S8 transfer", vk::Format::eD24UnormS8Uint,
       vk::Format::eX8D24UnormPack32, 4},
      {"D32S8 transfer", vk::Format::eD32SfloatS8Uint, vk::Format::eD32Sfloat,
       4},
      {"invalid transfer", vk::Format::eR16Unorm, vk::Format::eUndefined, 0},
  };
  for (const auto &test : transfer_cases) {
    Require("DepthTargetFootprints", test.name,
            DepthAspectTransferFormat(test.attachment) == test.transfer &&
                DepthAspectTransferBytes(test.attachment) == test.bytes,
            "combined depth transfer-plane layout changed");
  }
  Require("DepthTargetFootprints", "640x360 Z32S8 without HTile",
          TileGetDepthSize(640, 360, Prospero::DepthFormat::kZ32F,
                           Prospero::StencilFormat::k8UInt, false, stencil,
                           htile, depth),
          "valid non-HTile depth/stencil footprint was rejected");
  Require(
      "DepthTargetFootprints", "640x360 Prospero block sizes",
      depth.size == 0xf0000 && depth.align == 0x10000 &&
          stencil.size == 0x60000 && stencil.align == 0x10000 &&
          htile.size == 0 && htile.align == 0,
      "non-HTile depth/stencil footprint disagrees with Prospero block rules");

  const auto depth_pitch = TileGetTexturePitch(Prospero::BufferFormat::k32Float,
                                               640, Prospero::TileMode::kDepth);
  TileSizeAlign texture_depth{};
  TileGetTextureTotalSize(Prospero::BufferFormat::k32Float, 640, 360, 1, 1,
                          Prospero::TileMode::kDepth, false, texture_depth);
  Require("DepthTargetFootprints", "640x360 generic depth tile",
          depth_pitch == 640 && texture_depth.size == 0xf0000 &&
              texture_depth.align == 0x10000,
          "generic depth texture sizing bypassed 64 KiB block padding");

  Require(
      "DepthTargetFootprints", "960x540 Z32S8 with HTile",
      TileGetDepthSize(960, 540, Prospero::DepthFormat::kZ32F,
                       Prospero::StencilFormat::k8UInt, true, stencil, htile,
                       depth) &&
          depth.size == 0x280000 && depth.align == 0x10000 &&
          stencil.size == 0xc0000 && stencil.align == 0x10000 &&
          htile.size == 0x10000 && htile.align == 0x8000,
      "generic Prospero HTile block calculation rejected the title footprint");
  Require("DepthTargetFootprints", "known HTile extent",
          TileGetDepthSize(1280, 720, Prospero::DepthFormat::kZ32F,
                           Prospero::StencilFormat::k8UInt, true, stencil,
                           htile, depth) &&
              depth.size == 0x3c0000 && stencil.size == 0xf0000 &&
              htile.size == 0x20000,
          "validated 1280x720 HTile footprint regressed");
  Require("DepthTargetFootprints", "PPSA06228 3840x2160 Z32S8 with HTile",
          TileGetDepthSize(3840, 2160, Prospero::DepthFormat::kZ32F,
                           Prospero::StencilFormat::k8UInt, true, stencil,
                           htile, depth) &&
              depth.size == 0x1fe0000 && depth.align == 0x10000 &&
              stencil.size == 0x870000 && stencil.align == 0x10000 &&
              htile.size == 0xa0000 && htile.align == 0x8000,
          "captured 3840x2160 depth/stencil/HTile footprint disagrees with "
          "Prospero rules");
  Require("DepthTargetFootprints", "invalid depth format",
          !TileGetDepthSize(960, 540, static_cast<Prospero::DepthFormat>(2u),
                            Prospero::StencilFormat::k8UInt, true, stencil,
                            htile, depth),
          "unsupported depth format was silently admitted");
  Require("DepthTargetFootprints", "invalid stencil format",
          !TileGetDepthSize(960, 540, Prospero::DepthFormat::kZ32F,
                            static_cast<Prospero::StencilFormat>(2u), true,
                            stencil, htile, depth),
          "unsupported stencil format was silently admitted");
  Require("DepthTargetFootprints", "invalid extent",
          !TileGetDepthSize(0, 540, Prospero::DepthFormat::kZ32F,
                            Prospero::StencilFormat::k8UInt, true, stencil,
                            htile, depth) &&
              !TileGetDepthSize(16385, 540, Prospero::DepthFormat::kZ32F,
                                Prospero::StencilFormat::k8UInt, true, stencil,
                                htile, depth),
          "invalid HTile extent was silently admitted");
  std::printf("[host]    %-32s ok\n", "DepthTargetFootprints");
}

void CheckReferenceClockScale() {
  uint64_t value = 0;
  Require("ReferenceClockScale", "zero",
          Sync::ScaleReferenceClock(0, 3000000000ull, value) && value == 0,
          "zero host tick did not produce a zero GPU clock");
  Require("ReferenceClockScale", "fractional second",
          Sync::ScaleReferenceClock(1500000000ull, 3000000000ull, value) &&
              value == 50000000ull,
          "host half-second did not scale to 50,000,000 ticks");
  Require("ReferenceClockScale", "whole and fractional",
          Sync::ScaleReferenceClock(3750000000ull, 3000000000ull, value) &&
              value == 125000000ull,
          "host 1.25 seconds did not scale to 125,000,000 ticks");
  Require("ReferenceClockScale", "monotonic floor",
          Sync::ScaleReferenceClock(3750000001ull, 3000000000ull, value) &&
              value == 125000000ull,
          "sub-reference-tick increment did not use a monotonic floor");
  Require("ReferenceClockScale", "guards",
          !Sync::ScaleReferenceClock(1, 0, value) &&
              !Sync::ScaleReferenceClock(UINT64_MAX, 1, value),
          "invalid frequency or overflow was accepted");
  std::printf("[host]    %-32s ok\n", "ReferenceClockScale");
}

void CheckVulkan13FeatureRequirements() {
  const auto features = WindowContext::RequiredVulkan13Features();
  Require(
      "Vulkan13FeatureRequirements", "production requirements",
      features.sType == vk::StructureType::ePhysicalDeviceVulkan13Features &&
          features.pNext == nullptr && features.dynamicRendering == VK_TRUE &&
          features.synchronization2 == VK_TRUE,
      "production device creation did not require dynamic rendering and "
      "synchronization2 from one feature declaration");
  std::printf("[host]    %-32s ok\n", "Vulkan13FeatureRequirements");
}

void CheckPm4Predication(RenderContext &renderer) {
  constexpr const char *name = "Pm4Predication";
  constexpr uint64_t ready = 1ull << 63u;
  CommandProcessor processor(renderer, 0);
  processor.BufferInit();
  alignas(16) std::array<uint64_t, 32> query{};
  alignas(16) uint64_t boolean = 0;
  uint32_t predicated = 0;
  uint32_t unconditional = 0;
  const auto commands = [&](uint32_t op, uint32_t condition, uint32_t wait,
                            const void *source) {
    const auto address = reinterpret_cast<uint64_t>(source);
    const auto predicated_address = reinterpret_cast<uint64_t>(&predicated);
    const auto unconditional_address = reinterpret_cast<uint64_t>(&unconditional);
    return std::array<uint32_t, 14>{
        // Captured packet form: c0022000 00010100 <query low> <query high>.
        0xc0022000u, (op << 16u) | (wait << 12u) | (condition << 8u),
        static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32u),
        KYTY_PM4(5, Pm4::IT_WRITE_DATA, 0) | 1u, 0,
        static_cast<uint32_t>(predicated_address),
        static_cast<uint32_t>(predicated_address >> 32u), 11,
        KYTY_PM4(5, Pm4::IT_WRITE_DATA, 0), 0,
        static_cast<uint32_t>(unconditional_address),
        static_cast<uint32_t>(unconditional_address >> 32u), 22};
  };
  const auto check = [&](const char *stage, uint32_t op, uint32_t condition,
                         uint32_t wait, const void *source, bool skip) {
    predicated = unconditional = 0;
    const auto packet = commands(op, condition, wait, source);
    const auto tick = renderer.GetCommandScheduler().CurrentTick();
    Pm4Execution execution;
    Require(name, stage,
            processor.Process(execution, packet) == Pm4ProcessResult::Complete &&
                processor.ShouldSkipPredicatedPackets() == skip &&
                predicated == (skip ? 0u : 11u) && unconditional == 22,
            "predicate polarity, tagged packet execution, or packet consumption is wrong");
    Require(name, stage, renderer.GetCommandScheduler().CurrentTick() == tick,
            "predication unnecessarily submitted and drained the host queue");
  };
  struct Case {
    uint64_t delta;
    uint32_t condition;
    bool skip;
  };
  constexpr Case cases[]{{1, 1, false}, {1, 0, true},
                         {0, 1, true}, {0, 0, false}};
  for (const auto &test : cases) {
    query.fill(ready | 0x344u);
    for (size_t db = 0; db < 16; db++) {
      query[db * 2 + 1] += test.delta;
    }
    boolean = test.delta;
    for (uint32_t wait : {0u, 1u}) {
      check("ready Z-pass", 1, test.condition, wait, query.data(), test.skip);
      check("bool preservation", 3, test.condition, wait, &boolean, test.skip);
    }
  }
  query.fill(ready | 0x344u);
  query[31]++;
  check("only last DB visible", 1, 1, 0, query.data(), false);
  check("inverse last DB visibility", 1, 0, 0, query.data(), true);
  check("clear", 0, 0, 0, nullptr, false);

  // Every begin AND end counter must be ready; no-wait must discard old skip state.
  for (size_t missing = 0; missing < query.size(); missing++) {
    query.fill(ready | 0x344u);
    query[missing] &= ~ready;
    for (uint32_t condition : {0u, 1u}) {
      boolean = 0;
      processor.SetPredication(1, 3, 0, &boolean);
      check("unavailable no-wait", 1, condition, 1, query.data(), false);
    }
  }

  // Retry the same packet when its last DB's begin or end arrives later.
  for (size_t missing : {30u, 31u}) {
    query.fill(ready | 0x344u);
    query[31]++;
    query[missing] &= ~ready;
    boolean = 0;
    processor.SetPredication(1, 3, 0, &boolean);
    predicated = unconditional = 0;
    const auto packet = commands(1, 1, 0, query.data());
    Pm4Execution execution;
    for (int retry = 0; retry < 2; retry++) {
      Require(name, "pending wait suspends",
              processor.Process(execution, packet) == Pm4ProcessResult::Blocked &&
                  !execution.MadeProgress() && predicated == 0 && unconditional == 0 &&
                  processor.ShouldSkipPredicatedPackets(),
              "pending query advanced its packet or changed the prior predicate");
    }
    query[missing] |= ready;
    Require(name, "ready wait resumes",
            processor.Process(execution, packet) == Pm4ProcessResult::Complete &&
                execution.MadeProgress() && predicated == 11 && unconditional == 22 &&
                !processor.ShouldSkipPredicatedPackets(),
            "ready query did not reevaluate and execute the suspended packet's suffix");
  }
  renderer.GetCommandScheduler().Finish();
  std::printf("[host]    %-32s ok\n", name);
}

void CheckShaderFusion() {
  struct Case {
    bool gs;
    uint32_t front1, front2, back1, back2, fused1, fused2, older2;
  };
  // Expected register results for both shader-fusion variants.
  constexpr Case cases[]{
      {true, 0x600c0007, 0x00030010, 0x600c0007, 0x008b0000,
       0x600c0007, 0x008b0010, 0x008b0010}, // Captured volume ES + GS.
      {true, 0x20ac0003, 0xf805004a, 0x40ec0007, 0x028b003e,
       0x40ec0007, 0x1a8f000a, 0xfa8f000a},
      {false, 0x20ac0003, 0xf805004a, 0x10ec0007, 0x028b003e,
       0x20ec0007, 0x1a8b000a, 0xfa8b000a},
  };
  ShaderUserData user_data{};
  ShaderSpecialRegs specials{};
  for (const auto &c : cases) {
    const auto checksum = c.gs ? Pm4::SPI_SHADER_PGM_CHKSUM_GS : Pm4::SPI_SHADER_PGM_CHKSUM_HS;
    const auto rsrc1 = c.gs ? Pm4::SPI_SHADER_PGM_RSRC1_GS : Pm4::SPI_SHADER_PGM_RSRC1_HS;
    const auto rsrc2 = c.gs ? Pm4::SPI_SHADER_PGM_RSRC2_GS : Pm4::SPI_SHADER_PGM_RSRC2_HS;
    const auto lo = c.gs ? Pm4::SPI_SHADER_PGM_LO_ES : Pm4::SPI_SHADER_PGM_LO_LS;
    std::array<ShaderRegister, 6> front_regs{{
        {checksum, 0x1234}, {checksum, 0x5678}, {rsrc1, c.front1},
        {rsrc2, c.front2}, {lo, 0}, {lo + 1u, 0}}};
    const std::array<ShaderRegister, 6> back_regs{{
        {checksum, 0}, {checksum, 0}, {rsrc1, c.back1},
        {rsrc2, c.back2}, {lo, 0}, {lo + 1u, 0xabcdef00}}};
    Shader front{};
    front.user_data = &user_data;
    front.code = reinterpret_cast<const void *>(0x12580e91c00ull);
    front.sh_registers = front_regs.data();
    front.specials = &specials;
    front.type = static_cast<uint8_t>(c.gs ? Prospero::ShaderBinaryType::kGsFront
                                         : Prospero::ShaderBinaryType::kHsFront);
    front.num_sh_registers = front_regs.size();
    for (const bool older : {false, true}) {
      for (const bool in_place : {false, true}) {
        auto registers = back_regs;
        std::array<ShaderRegister, 6> scratch{};
        Shader back = front;
        back.sh_registers = registers.data();
        back.type = static_cast<uint8_t>(c.gs ? Prospero::ShaderBinaryType::kGsBack
                                            : Prospero::ShaderBinaryType::kHsBack);
        Shader fused{};
        const auto fuse = older ? Gen5::AgcFuseShaderHalves : Gen5::AgcFuseShaderHalves_0200;
        const auto result = fuse(&fused, &front, &back, in_place ? nullptr : scratch.data());
        const auto *regs = fused.sh_registers;
        Require("ShaderFusion", "native fused registers",
                result == 0 && regs == (in_place ? registers.data() : scratch.data()) &&
                    regs[0].value == 0x1234 && regs[1].value == 0x5678 &&
                    regs[2].value == c.fused1 && regs[3].value == (older ? c.older2 : c.fused2) &&
                    regs[4].value == 0x2580e91c && regs[5].value == 0xabcdef01 &&
                    fused.type == static_cast<uint8_t>(c.gs ? Prospero::ShaderBinaryType::kGs
                                                            : Prospero::ShaderBinaryType::kHs) &&
                    fused.user_data == (older ? &user_data : nullptr) &&
                    (in_place || std::memcmp(registers.data(), back_regs.data(), sizeof(registers)) == 0),
                "shader fusion lost front resources or changed the export's allocation/metadata behavior");
      }
    }
  }
  std::printf("[host]    %-32s ok\n", "ShaderFusion");
}

void CheckAgcSystemTable(RenderContext &renderer) {
  constexpr const char *name = "AgcSystemTable";
  constexpr uint64_t driver_base = 0x0fe0000000ull;
  constexpr uint64_t table_address = driver_base + 0x40000;
  constexpr std::array<uint32_t, 16> native_validator{
      0xbeeb03ff, 0x00000021, 0xb96a1818, 0xbf06106a,
      0xbf800000, 0x8590807e, 0xb96a0a18, 0xbf066a80,
      0xbf800000, 0x85ea807e, 0x88ea106a, 0xbf870003,
      0xbefc03ff, 0x8a6ca000, 0xbf920009, 0xbefd210e};
  LibKernel::Memory::InstallGpuResources(&renderer);
  Require(name, "driver module startup", Gen5Driver::Initialize() == 0,
          "driver module startup failed before guest initialization");
  const auto direct_memory_size = LibKernel::Memory::KernelGetDirectMemorySize();
  int64_t available_offset = -1;
  size_t available_size = 0;
  Require(name, "remaining direct pool",
          LibKernel::Memory::KernelAvailableDirectMemorySize(
              0, direct_memory_size, 0, &available_offset, &available_size) == 0 &&
              available_size == direct_memory_size - 0x200000,
          "driver startup did not reserve its backing in the reported direct pool");
  int64_t guest_allocation = -1;
  Require(name, "guest consumes remaining direct pool",
          LibKernel::Memory::KernelAllocateDirectMemory(
              0, direct_memory_size, available_size, 0x4000, 0, &guest_allocation) == 0,
          "guest could not allocate all remaining direct memory");
  uint32_t state = 0xabcdef01u;
  Require(name, "driver startup", Gen5::AgcInit(&state, 13) == 0 && state == 0xabcdef01u,
          "Agc startup required free guest memory or changed its ignored public state pointer");
  LibKernel::Memory::VirtualQueryInfo mapping{};
  Require(name, "shared driver backing",
          LibKernel::Memory::KernelVirtualQuery(reinterpret_cast<void *>(driver_base), 0,
                                                 &mapping, sizeof(mapping)) == 0 &&
              mapping.start == driver_base && mapping.end == driver_base + 0x200000 &&
              mapping.memory_type == 12 && mapping.protection == 0x33 && mapping.is_direct &&
              std::strcmp(mapping.name, "SceAgcDriver") == 0 &&
              renderer.IsMapped(driver_base, 0x200000),
          "driver startup bypassed shared DMEM metadata or GPU range registration");
  ShaderBufferResource descriptor{};
  std::array<uint64_t, 16> functions{};
  std::array<uint32_t, 16> code{};
  Require(name, "ordered-count function backing",
          LibKernel::Memory::TryReadBacking(table_address, &descriptor, sizeof(descriptor)) &&
              descriptor.Base48() == table_address + 0x60 && descriptor.Stride() == 16 &&
              descriptor.NumRecords() == 8 && descriptor.fields[3] == 0x5204 &&
              LibKernel::Memory::TryReadBacking(descriptor.Base48(), functions.data(),
                                                 sizeof(functions)) &&
              functions[4] != 0 && (functions[4] & 0xffu) == 0 && functions[5] == 0 &&
              LibKernel::Memory::TryReadBacking(functions[4], code.data(), sizeof(code)) &&
              code == native_validator,
          "system descriptor did not reach the queue validator and its user data");
  auto *instrumentation = reinterpret_cast<uint64_t *>(table_address + 0x18);
  Require(name, "default instrumentation", *instrumentation == 0,
          "unused vertex validation was enabled at startup");
  *instrumentation = 0x12340000u;
  Require(name, "repeat startup", Gen5Driver::Initialize() == 0 &&
              Gen5::AgcInit(nullptr, 13) == 0 &&
              *instrumentation == 0x12340000u,
          "repeat Agc initialization reset existing system state");
  *instrumentation = 0;
  Require(name, "release guest allocation",
          LibKernel::Memory::KernelCheckedReleaseDirectMemory(guest_allocation, available_size) == 0,
          "guest allocation release failed");
  LibKernel::Memory::InstallGpuResources(nullptr);
  std::printf("[host]    %-32s ok\n", name);
}

struct CommandBufferLayout {
  using Callback = KYTY_SYSV_ABI bool (*)(Gen5::CommandBuffer *, uint32_t,
                                          void *);

  uint32_t *bottom;
  uint32_t *top;
  uint32_t *cursor_up;
  uint32_t *cursor_down;
  Callback callback;
  void *user_data;
  uint32_t reserved_dw;
};
static_assert(offsetof(CommandBufferLayout, cursor_up) == 0x10);
static_assert(offsetof(CommandBufferLayout, reserved_dw) == 0x30);

void CheckPm4AcquireMemPackets(RenderContext &renderer) {
  constexpr const char *name = "Pm4AcquireMemPackets";
  CommandProcessor processor(renderer, 0);
  // Byte ranges cover every touched 256-byte block, including partial first and last blocks.
  struct Case {
    const char *label;
    bool async;
    uint8_t engine;
    uint32_t cb_db, gcr;
    uint64_t base, size;
    uint32_t poll;
    std::array<uint32_t, 8> expected;
  };
  const Case cases[]{
      {"captured byte range", false, 1, 0, 0x9000, 0x2036000308ull, 0x20, 400,
       {0xc0065800, 0x80000000, 1, 0, 0x20360003, 0, 25, 0x9000}},
      {"crossing high address", false, 0, 0x7fc0, 0x20, 0xab12345678f0ull, 0x40, 400,
       {0xc0065800, 0x7fc0, 2, 0, 0x12345678, 0xab, 25, 0x20}},
      {"full range", false, 0, 0x7fc0, 0x20, 0, UINT64_MAX, 400,
       {0xc0065800, 0x7fc0, UINT32_MAX, 0xff, 0, 0, 25, 0x20}},
      {"wide range and saturated poll", false, 1, 0, 0x380, 0, 0x10000000000ull, UINT32_MAX,
       {0xc0065800, 0x80000000, 0, 1, 0, 0, 0xffff, 0x380}},
      {"async byte range", true, 0, 0, 0x9000, 0x2036000308ull, 0x20, 400,
       {0xc0065800, 0, 1, 0, 0x20360003, 0, 25, 0x9000}},
  };
  Require(name, "packet sizes", Gen5::AgcDcbAcquireMemGetSize() == 32 &&
              Gen5::AgcAcbAcquireMemGetSize() == 32,
          "native single ACQUIRE_MEM packet size changed");
  for (const auto &test : cases) {
    std::array<uint32_t, 8> packet{};
    CommandBufferLayout layout{packet.data(), packet.data() + packet.size(),
                               packet.data(), packet.data() + packet.size(),
                               nullptr, nullptr, 0};
    auto *buffer = reinterpret_cast<Gen5::CommandBuffer *>(&layout);
    const auto *base = reinterpret_cast<const volatile void *>(test.base);
    auto *emitted = test.async
        ? Gen5::AgcAcbAcquireMem(buffer, test.gcr, base, test.size, test.poll)
        : Gen5::AgcDcbAcquireMem(buffer, test.engine, test.cb_db, test.gcr,
                                 base, test.size, test.poll);
    Require(name, test.label, emitted == packet.data() &&
                layout.cursor_up == packet.data() + packet.size() && packet == test.expected,
            "ACQUIRE_MEM differs from the pinned native packet");
    const auto tick = renderer.GetCommandScheduler().CurrentTick();
    Pm4Execution execution;
    Require(name, test.label,
            processor.Process(execution, packet) == Pm4ProcessResult::Complete &&
                packet == test.expected && renderer.GetCommandScheduler().CurrentTick() == tick,
            "native ACQUIRE_MEM was not consumed without mutation or queue submission");
  }
  const std::array<uint32_t, 7> ps4_packet{0xc0055800, 0x00400000, 1, 0, 0, 0, 10};
  Pm4Execution execution;
  Require(name, "native PS4 packet",
          processor.Process(execution, ps4_packet) == Pm4ProcessResult::Complete,
          "seven-DWORD ACQUIRE_MEM was not consumed");
  std::printf("[host]    %-32s ok\n", name);
}

// The packets and their traversal; the register state they reset is no longer kept here.
void CheckPm4ResetQueue(RenderContext &renderer) {
  constexpr const char *name = "Pm4ResetQueue";
  namespace Op = Pm4::ResetQueueOp;
  CommandProcessor processor(renderer, 0);
  const auto reset = [&](uint32_t op) {
    std::array<uint32_t, 128> packets{};
    CommandBufferLayout dcb{packets.data(), packets.data() + packets.size(),
                            packets.data(), packets.data() + packets.size(),
                            nullptr, nullptr, 0};
    Gen5::AgcDcbResetQueue(reinterpret_cast<Gen5::CommandBuffer *>(&dcb), op,
                           0);
    Pm4Execution execution;
    Require(name, "processed",
            dcb.cursor_up != packets.data() &&
                processor.Process(execution, {packets.data(), dcb.cursor_up}) ==
                    Pm4ProcessResult::Complete,
            "the reset packets did not complete");
    return packets;
  };
  const auto packets = reset(0xfffu);
  // Behind the register tables, whose addresses and counts vary.
  const std::array<uint32_t, 26> expected{
      0xc0002f00u, 1,           0xc0017a00u,
      0x20000243u, 0x480u, 0xc0012600u, 0,           0,           0xc0001300u,
      0xffffffffu, 0xc0021102u, 1,      0,           0,           0xc0021100u,
      1,           0,      0,           0xc0065800u, 0x86007fc0u, 0xfffffffeu,
      0xffu,       1,      0,           0x19u,       0xc3e1u};
  Require(name, "native packets",
          packets[1] == 0xc0027904u && packets[2] == 0x342u &&
              // Bit 21 is set before AgcInit has named a version.
              (packets[3] & ~(1u << 21u)) == 0xce000fffu &&
              !std::ranges::search(packets, expected).empty(),
          "the reset packets are not the native ones");
  reset(Op::ShState | Op::UcState | Op::PopContext);
  reset(Op::CxState | Op::BaseIndirectPointers);
  std::printf("[host]    %-32s ok\n", name);
}

void CheckPm4WaitPackets(RenderContext &renderer) {
  CommandProcessor processor(renderer, 0);
  constexpr auto packet_mismatch = static_cast<int>(0x8a6c000cu);
  const auto execute = [&](uint32_t *packet, uint32_t size_dw) {
    Pm4Execution execution;
    return processor.Process(execution, {packet, size_dw}) ==
           Pm4ProcessResult::Complete;
  };

  alignas(8) uint32_t label32 = 0x11223344u;
  std::array<uint32_t, 16> packet32{};
  CommandBufferLayout dcb32{packet32.data(),
                            packet32.data() + packet32.size(),
                            packet32.data(),
                            packet32.data() + packet32.size(),
                            nullptr,
                            nullptr,
                            0};
  const auto address32 = reinterpret_cast<uint64_t>(&label32);
  auto *emitted32 =
      Gen5::AgcDcbWaitRegMem(reinterpret_cast<Gen5::CommandBuffer *>(&dcb32), 0,
                             3, 0, 0, &label32, label32, UINT32_MAX, 400);
  Require("Pm4WaitPackets", "native 32-bit packet",
          Gen5::AgcDcbWaitOnAddressGetSize(0) == 56 &&
              emitted32 == packet32.data() &&
              dcb32.cursor_up == packet32.data() + 14 &&
              packet32[0] == 0xc0027904u && packet32[1] == 0x342u &&
              packet32[2] ==
                  (0xc8010000u |
                   (static_cast<uint32_t>(address32 >> 32u) & 0xffffu)) &&
              packet32[3] == static_cast<uint32_t>(address32) &&
              packet32[4] == 0xc0053c00u && packet32[5] == 0x13u &&
              packet32[6] == (static_cast<uint32_t>(address32) & ~0x3u) &&
              packet32[7] ==
                  (static_cast<uint32_t>(address32 >> 32u) & 0x3ffffu) &&
              packet32[8] == label32 && packet32[9] == UINT32_MAX &&
              packet32[10] == 25u && packet32[11] == 0xc0017904u &&
              packet32[12] == 0x342u && packet32[13] == 0xc8000000u &&
              execute(packet32.data(), 14),
          "32-bit wait packet differs from the expected stream");

  alignas(8) uint32_t patched_label32 = 0xaabbccddu;
  const auto patched_address32 = reinterpret_cast<uint64_t>(&patched_label32);
  packet32[6] |= 0x2u;
  packet32[7] |= 0xa5a40000u;
  Require(
      "Pm4WaitPackets", "native 32-bit patch",
      Gen5::AgcWaitRegMemPatchAddress(packet32.data(), &patched_label32) == 0 &&
          Gen5::AgcWaitRegMemPatchReference(packet32.data(), patched_label32) ==
              0 &&
          packet32[2] ==
              (0xc8010000u |
               (static_cast<uint32_t>(patched_address32 >> 32u) & 0xffffu)) &&
          packet32[3] == static_cast<uint32_t>(patched_address32) &&
          packet32[6] ==
              ((static_cast<uint32_t>(patched_address32) & ~0x3u) | 0x2u) &&
          packet32[7] ==
              ((static_cast<uint32_t>(patched_address32 >> 32u) & 0x3ffffu) |
               0xa5a40000u) &&
          packet32[8] == patched_label32 && execute(packet32.data(), 14),
      "32-bit native wait patch did not update metadata and hardware packet");

  alignas(8) uint64_t label64 = 0x1122334455667788ull;
  std::array<uint32_t, 16> packet64{};
  CommandBufferLayout dcb64{packet64.data(),
                            packet64.data() + packet64.size(),
                            packet64.data(),
                            packet64.data() + packet64.size(),
                            nullptr,
                            nullptr,
                            0};
  const auto address64 = reinterpret_cast<uint64_t>(&label64);
  auto *emitted64 =
      Gen5::AgcDcbWaitRegMem(reinterpret_cast<Gen5::CommandBuffer *>(&dcb64), 1,
                             3, 0, 0, &label64, label64, UINT64_MAX, 400);
  Require("Pm4WaitPackets", "native 64-bit packet",
          Gen5::AgcDcbWaitOnAddressGetSize(1) == 64 &&
              Gen5::AgcDcbWaitOnAddressGetSize(2) == 0 &&
              emitted64 == packet64.data() &&
              dcb64.cursor_up == packet64.data() + packet64.size() &&
              packet64[0] == 0xc0027904u && packet64[1] == 0x342u &&
              packet64[2] ==
                  (0xc8020000u |
                   (static_cast<uint32_t>(address64 >> 32u) & 0xffffu)) &&
              packet64[3] == static_cast<uint32_t>(address64) &&
              packet64[4] == 0xc0079300u && packet64[5] == 0x13u &&
              packet64[6] == (static_cast<uint32_t>(address64) & ~0x7u) &&
              packet64[7] ==
                  (static_cast<uint32_t>(address64 >> 32u) & 0x3ffffu) &&
              packet64[8] == static_cast<uint32_t>(label64) &&
              packet64[9] == static_cast<uint32_t>(label64 >> 32u) &&
              packet64[10] == UINT32_MAX && packet64[11] == UINT32_MAX &&
              packet64[12] == 25u && packet64[13] == 0xc0017904u &&
              packet64[14] == 0x342u && packet64[15] == 0xc8000000u &&
              execute(packet64.data(), packet64.size()),
          "64-bit wait packet differs from the expected stream");

  alignas(8) uint64_t patched_label64 = 0x11223344aabbccddull;
  const auto patched_address64 = reinterpret_cast<uint64_t>(&patched_label64);
  packet64[6] |= 0x5u;
  packet64[7] |= 0x5a580000u;
  Require(
      "Pm4WaitPackets", "native 64-bit patch",
      Gen5::AgcWaitRegMemPatchAddress(packet64.data(), &patched_label64) == 0 &&
          Gen5::AgcWaitRegMemPatchReference(packet64.data(),
                                            0xdeadbeefaabbccddull) == 0 &&
          packet64[2] ==
              (0xc8020000u |
               (static_cast<uint32_t>(patched_address64 >> 32u) & 0xffffu)) &&
          packet64[3] == static_cast<uint32_t>(patched_address64) &&
          packet64[6] ==
              ((static_cast<uint32_t>(patched_address64) & ~0x7u) | 0x5u) &&
          packet64[7] ==
              ((static_cast<uint32_t>(patched_address64 >> 32u) & 0x3ffffu) |
               0x5a580000u) &&
          packet64[8] == 0xaabbccddu && packet64[9] == 0x11223344u &&
          execute(packet64.data(), packet64.size()),
      "64-bit native wait patch did not preserve the native high reference "
      "DWORD");

  std::array<uint32_t, 16> invalid{};
  const uint32_t short_payload = 0x342u;
  Require(
      "Pm4WaitPackets", "invalid packet",
      Gen5::AgcWaitRegMemPatchAddress(invalid.data(), &label32) ==
              packet_mismatch &&
          Gen5::AgcWaitRegMemPatchReference(invalid.data(), label32) ==
              packet_mismatch &&
          !Gen5::AgcIsInternalDataPacket(
              KYTY_PM4(2, Pm4::IT_SET_UCONFIG_REG, 1), &short_payload),
      "wait patch accepted a packet without the metadata prefix");
  std::printf("[host]    %-32s ok\n", "Pm4WaitPackets");
}

// The packets and their traversal; the native path draws.
void CheckPm4DrawIndirectMultiPacket(RenderContext &renderer) {
  CommandProcessor processor(renderer, 0);
  const auto execute = [&](uint32_t *packet, uint32_t size_dw) {
    Pm4Execution execution;
    return processor.Process(execution, {packet, size_dw}) ==
           Pm4ProcessResult::Complete;
  };

  constexpr uint64_t modifier = 0x0000000069380b1dull;
  constexpr auto packet_mismatch = static_cast<int>(0x8a6c000cu);
  const auto *count_address = reinterpret_cast<const volatile void *>(
      static_cast<uintptr_t>(0x123456789abcdef3ull));
  constexpr std::array<uint32_t, 16> expected{
      0xc0017904u, 0x00000342u, 0xc6000008u, 0xc0082c00u,
      0x11223344u, 0x00000111u, 0x00000113u, 0xc8000115u,
      0x55667788u, 0x9abcdef0u, 0x12345678u, 0xaabbccddu,
      0x00000022u, 0xc0017904u, 0x00000342u, 0xc6000000u};

  std::array<uint32_t, 16> packet{};
  CommandBufferLayout dcb{packet.data(),
                          packet.data() + packet.size(),
                          packet.data(),
                          packet.data() + packet.size(),
                          nullptr,
                          nullptr,
                          0};
  auto *emitted = Gen5::AgcDcbDrawIndirectMulti(
      reinterpret_cast<Gen5::CommandBuffer *>(&dcb), 0x11223344u, 1u,
      0x55667788u, count_address, 0xaabbccddu, modifier);

  const uint32_t invalid_payload[]{0x342u, 0xc6000010u};
  Require("Pm4DrawIndirectMulti", "native packet",
          emitted == packet.data() &&
              dcb.cursor_up == packet.data() + packet.size() &&
              packet == expected && execute(packet.data(), 3u) &&
              execute(packet.data() + 13u, 3u) &&
              Gen5::AgcWaitRegMemPatchAddress(packet.data(), count_address) ==
                  packet_mismatch &&
              Gen5::AgcWaitRegMemPatchReference(packet.data(), 0x12345678u) ==
                  packet_mismatch &&
              !Gen5::AgcIsInternalDataPacket(0xc0017904u, invalid_payload),
          "indirect multi-draw packet differs from the expected stream");

  constexpr uint32_t data_offset = 0x5c08;
  constexpr uint32_t stride = 32;
  for (const bool indexed : {false, true}) {
    for (const bool multi : {false, true}) {
      for (const uint64_t draw_modifier : {0ull, 0x100ull, 1ull << 32u, (1ull << 32u) | 0x100ull}) {
        packet.fill(0);
        dcb.cursor_up = packet.data();
        auto *buffer = reinterpret_cast<Gen5::CommandBuffer *>(&dcb);
        alignas(4) uint32_t draw_count = 3;
        if (multi) {
          emitted = indexed ? Gen5::AgcDcbDrawIndexIndirectMulti(buffer, data_offset, 1, 2,
                                  &draw_count, stride, draw_modifier)
                            : Gen5::AgcDcbDrawIndirectMulti(buffer, data_offset, 1, 2,
                                  &draw_count, stride, draw_modifier);
        } else {
          emitted = indexed ? Gen5::AgcDcbDrawIndexIndirect(buffer, data_offset, draw_modifier)
                            : Gen5::AgcDcbDrawIndirect(buffer, data_offset, draw_modifier);
        }
        const uint32_t begin = multi ? 3 : 0;
        const uint32_t words = multi ? 16 : 5;
        const uint32_t opcode = multi ? (indexed ? 0xc0083800u : 0xc0082c00u)
                                      : (indexed ? 0xc0032500u : 0xc0032400u);
        const uint32_t initiator = (indexed ? 0 : 2) |
            (draw_modifier == 0x100 ? 0x20 : 0);
        Require("Pm4DrawIndirectMulti", "indexed/auto initiator emission",
                emitted == packet.data() && dcb.cursor_up == packet.data() + words &&
                    packet[begin] == opcode && packet[begin + 1] == data_offset &&
                    packet[begin + (multi ? 9 : 4)] == initiator,
                "indirect opcode, source select, or modifier bits differ from the native packet");
        Require("Pm4DrawIndirectMulti", "single/multi argument execution",
                execute(packet.data(), words),
                "indirect draw was not passed over by its length");
      }
    }
  }
  std::printf("[host]    %-32s ok\n", "Pm4DrawIndirectMulti");
}

// From Pm4NativeTargetGeometry, whose register half is gone.
void CheckPm4LegacyPackets() {
  // PS5 has no constant engine: WRITE_CONST_RAM, DUMP_CONST_RAM, the CE/DE
  // counter increments and waits. RELEASE_MEM replaces EVENT_WRITE_EOP/EOS.
  bool legacy_slots_are_unhandled = true;
  for (const uint32_t opcode :
       {0x47u, 0x48u, 0x81u, 0x83u, 0x84u, 0x85u, 0x86u, 0x88u}) {
    legacy_slots_are_unhandled &= g_cp_op_func[opcode] == nullptr;
  }
  Require("Pm4LegacyPackets", "legacy packet holes", legacy_slots_are_unhandled,
          "a PS4 packet has a handler");
  std::printf("[host]    %-32s ok\n", "Pm4LegacyPackets");
}

// The packets' sizes, their traversal and the push flags they keep in memory; the context they push, pop and clear is no
// longer kept here.
void CheckPm4ContextStateOperations(RenderContext &renderer) {
  CommandProcessor processor(renderer, 0);
  std::array<uint32_t, 32> packet{};
  const auto invoke = [&](ContextStateOperation operation) {
    packet.fill(0);
    CommandBufferLayout dcb{packet.data(),
                            packet.data() + packet.size(),
                            packet.data(),
                            packet.data() + packet.size(),
                            nullptr,
                            nullptr,
                            0};
    const auto operation_value = static_cast<uint32_t>(operation);
    const auto size_dw = static_cast<size_t>(
        Gen5::AgcDcbContextStateOpGetSize(operation_value) / 4);
    auto *emitted = Gen5::AgcDcbContextStateOp(
        reinterpret_cast<Gen5::CommandBuffer *>(&dcb), operation_value);
    Require("Pm4ContextState", "HLE packet",
            emitted == packet.data() &&
                dcb.cursor_up == packet.data() + size_dw,
            "context-state HLE packet does not match its real allocation size");
    Pm4Execution execution;
    return processor.Process(execution, {packet.data(), size_dw});
  };

  Require("Pm4ContextState", "push",
          invoke(ContextStateOperation::Push) == Pm4ProcessResult::Complete,
          "push did not complete");
  // The push starts with a COND_EXEC on the first of its two flags.
  const auto *flags = reinterpret_cast<const uint32_t *>(
      (packet[1] & ~0x3u) | (static_cast<uint64_t>(packet[2]) << 32u));
  Require("Pm4ContextState", "pushed flags", flags[0] == 1 && flags[1] == 0,
          "push did not swap the flags of a pushed context in");
  Require("Pm4ContextState", "pop",
          invoke(ContextStateOperation::Pop) == Pm4ProcessResult::Complete &&
              flags[0] == 0 && flags[1] == 1,
          "pop did not swap the flags back");
  Require("Pm4ContextState", "clear",
          invoke(ContextStateOperation::Clear) == Pm4ProcessResult::Complete &&
              flags[0] == 0 && flags[1] == 1,
          "clear did not complete or changed the flags");
  Require("Pm4ContextState", "push-clear",
          invoke(ContextStateOperation::PushClear) ==
                  Pm4ProcessResult::Complete &&
              flags[0] == 1 && flags[1] == 0 &&
              invoke(ContextStateOperation::Pop) ==
                  Pm4ProcessResult::Complete,
          "push-clear did not complete or lost the pushed flags");

  Require("Pm4ContextState", "HLE packet size",
          Gen5::AgcDcbContextStateOpGetSize(0) == 20 &&
              Gen5::AgcDcbContextStateOpGetSize(1) == 108 &&
              Gen5::AgcDcbContextStateOpGetSize(2) == 108 &&
              Gen5::AgcDcbContextStateOpGetSize(3) == 128 &&
              Gen5::AgcDcbContextStateOpGetSize(4) == 0,
          "context-state HLE sizes do not match the expected packet layout");
  std::printf("[host]    %-32s ok\n", "Pm4ContextState");
}

void CheckPm4IndirectControlFlow(RenderContext &renderer) {
  constexpr const char *name = "Pm4IndirectControlFlow";
  CommandProcessor processor(renderer, 0);
  uint32_t selected = 0;
  uint32_t returned = 0;
  const auto address = [](const void *value) {
    return reinterpret_cast<uint64_t>(value);
  };
  const auto write = [&](uint32_t *destination, uint32_t value) {
    return std::array<uint32_t, 5>{
        KYTY_PM4(5, Pm4::IT_WRITE_DATA, 0), 0,
        static_cast<uint32_t>(address(destination)),
        static_cast<uint32_t>(address(destination) >> 32u), value};
  };
  const auto indirect = [&](std::span<const uint32_t> target, bool chain) {
    uint32_t control = 0x0f200000u | static_cast<uint32_t>(target.size());
    if (chain) {
      control |= 1u << 20u;
    }
    return std::array<uint32_t, 4>{
        KYTY_PM4(4, Pm4::IT_INDIRECT_BUFFER, 0),
        static_cast<uint32_t>(address(target.data())),
        static_cast<uint32_t>(address(target.data()) >> 32u), control};
  };
  // A one-word NOP must leave the following completion write reachable.
  std::array<uint32_t, 7> nop_commands{};
  CommandBufferLayout nop_dcb{nop_commands.data(), nop_commands.data() + nop_commands.size(),
      nop_commands.data(), nop_commands.data() + nop_commands.size(), nullptr, nullptr, 0};
  auto* nop_cb = reinterpret_cast<Gen5::CommandBuffer*>(&nop_dcb);
  Require(name, "zero-sized NOP", Gen5::AgcCbNop(nop_cb, 0) == nullptr &&
              nop_dcb.cursor_up == nop_commands.data() && nop_commands[0] == 0,
          "zero-sized reservation changed the command buffer");
  Require(name, "empty command list NOP", Gen5::AgcCbNop(nop_cb, 1) == nop_commands.data() &&
              nop_dcb.cursor_up == nop_commands.data() + 1 && nop_commands[0] == 0xffff1000u &&
              Gen5::AgcCbNopGetSize(1) == 4 && Gen5::AgcGetPacketSize(nop_commands.data()) == 1,
          "native NOP(1) did not reserve one DWORD");
  const auto completion = write(&selected, 7);
  std::copy(completion.begin(), completion.end(), nop_commands.begin() + 1);
  nop_commands.back() = 0xffff1000u;
  for (uint32_t predication : {1u, 0u}) {
    Gen5::AgcSetRangePredication(nop_commands.data(), nop_commands.data() + nop_commands.size(), predication);
    Require(name, "NOP range predication", nop_commands[0] == (0xffff1000u | predication) &&
                nop_commands.back() == (0xffff1000u | predication) &&
                nop_commands[1] == (completion[0] | predication) && nop_commands[5] == 7,
            "range predication skipped a packet or modified a payload");
    Pm4Execution execution;
    selected = 0;
    Require(name, "NOP and completion execution",
            processor.Process(execution, nop_commands) == Pm4ProcessResult::Complete && selected == 7,
            "one-DWORD NOP prevented the completion write or overread the stream end");
  }
  const auto dump_path =
      std::filesystem::temp_directory_path() /
      fmt::format("kyty_pm4_nop_dump_{}.txt", std::chrono::steady_clock::now().time_since_epoch().count());
  Common::File dump;
  Require(name, "NOP dump file", dump.Create(dump_path), "could not create PM4 dump");
  Pm4::DumpPm4PacketStream(&dump, nop_commands.data(), 0, nop_commands.size());
  dump.Close();
  std::filesystem::remove(dump_path);
  std::array<uint32_t, 3> payload{0, 0x12345678u, 0x9abcdef0u};
  CommandBufferLayout payload_dcb{payload.data(), payload.data() + payload.size(),
      payload.data(), payload.data() + payload.size(), nullptr, nullptr, 0};
  Require(name, "NOP payload reservation",
          Gen5::AgcCbNop(reinterpret_cast<Gen5::CommandBuffer*>(&payload_dcb), 3) == payload.data() &&
              payload == std::array<uint32_t, 3>{0xc0011000u, 0x12345678u, 0x9abcdef0u},
          "NOP emitter overwrote the caller's reserved payload");
  // The PS4-era flip tags are payload too.
  for (const uint32_t value : {0x68750820u, 0x68751777u, 0x68751004u,
                               0x68750777u, 0x68750778u, 0x68750781u}) {
    std::array<uint32_t, 8> commands{KYTY_PM4(3, Pm4::IT_NOP, Pm4::R_ZERO), value, 0x12345678u};
    std::copy(completion.begin(), completion.end(), commands.begin() + 3);
    selected = 0;
    Pm4Execution execution;
    Require(name, "opaque NOP payload",
            processor.Process(execution, commands) == Pm4ProcessResult::Complete && selected == 7 &&
                commands[1] == value,
            "a NOP payload executed or blocked the following packet");
  }
  alignas(8) uint64_t released = 0;
  std::array<uint32_t, 20> disabled_commands{};
  const auto disabled_write = write(&returned, 99);
  std::copy(disabled_write.begin(), disabled_write.end(), disabled_commands.begin());
  disabled_commands[5] = KYTY_PM4(2, Pm4::IT_NUM_INSTANCES, 0);
  disabled_commands[6] = 0x68750123u;
  CommandBufferLayout release_dcb{disabled_commands.data() + 7, disabled_commands.data() + 15,
      disabled_commands.data() + 7, disabled_commands.data() + 15, nullptr, nullptr, 0};
  auto* release = Gen5::AgcCbReleaseMem(
      reinterpret_cast<Gen5::CommandBuffer*>(&release_dcb), 0x28, 0, 0, 0,
      reinterpret_cast<const volatile Gen5::Label*>(&released), 2, 77, 0, 0, 0, 0);
  const auto enabled_write = write(&selected, 88);
  std::copy(enabled_write.begin(), enabled_write.end(), disabled_commands.begin() + 15);
  const auto unpatched_commands = disabled_commands;
  Require(name, "SetNop packets",
          release == disabled_commands.data() + 7 &&
              Gen5::AgcSetNop(disabled_commands.data()) == 0 &&
              Gen5::AgcSetNop(disabled_commands.data() + 5) == 0 && Gen5::AgcSetNop(release) == 0 &&
              disabled_commands[0] == ((disabled_write[0] & 0xffff00ffu) | (Pm4::IT_NOP << 8u)) &&
              disabled_commands[5] == KYTY_PM4(2, Pm4::IT_NOP, Pm4::R_ZERO) &&
              disabled_commands[6] == 0x68750123u &&
              release[0] == KYTY_PM4(8, Pm4::IT_NOP, Pm4::R_ZERO) &&
              unpatched_commands[7] == 0xc0064900u &&
              Gen5::AgcGetPacketSize(disabled_commands.data()) == disabled_write.size() &&
              Gen5::AgcGetPacketSize(disabled_commands.data() + 5) == 2 &&
              Gen5::AgcGetPacketSize(release) == 8 &&
              std::equal(disabled_commands.begin() + 1, disabled_commands.begin() + 5,
                         unpatched_commands.begin() + 1) &&
              std::equal(disabled_commands.begin() + 8, disabled_commands.end(),
                         unpatched_commands.begin() + 8),
          "SetNop changed a packet length, kept its operation, or touched its payload");
  selected = returned = 0;
  Pm4Execution disabled_execution;
  Require(name, "SetNop execution",
          processor.Process(disabled_execution, disabled_commands) == Pm4ProcessResult::Complete &&
              returned == 0 && released == 0 && selected == 88,
          "a disabled packet still executed or hid the packet after it");
  // Like the driver, the end-of-pipe patch helpers take only a native
  // RELEASE_MEM, keep the address alignment bits and skip kSendIntCtx.
  std::array<uint32_t, 8> patched{};
  std::copy_n(unpatched_commands.begin() + 7, patched.size(), patched.begin());
  patched[3] |= 1u;
  const auto* label = reinterpret_cast<const volatile Gen5::Label*>(0x123456789abcdef7ull);
  bool patch_helpers_match =
      Gen5::AgcQueueEndOfPipeActionPatchAddress(patched.data(), label) == 0 &&
      patched[3] == 0x9abcdef5u && patched[4] == 0x12345678u &&
      Gen5::AgcQueueEndOfPipeActionPatchData(patched.data(), 0x1122334455667788ull) == 0 &&
      patched[5] == 0x55667788u && patched[6] == 0x11223344u;
  patched[2] |= 4u << 24u;
  patch_helpers_match &= Gen5::AgcQueueEndOfPipeActionPatchAddress(patched.data(), nullptr) == 0 &&
                         patched[3] == 0x9abcdef5u && patched[4] == 0x12345678u;
  patched[0] = KYTY_PM4(8, Pm4::IT_NOP, 0x18);
  patch_helpers_match &=
      Gen5::AgcQueueEndOfPipeActionPatchAddress(patched.data(), label) ==
          static_cast<int>(0x8a6c000cu) &&
      Gen5::AgcQueueEndOfPipeActionPatchData(patched.data(), 0) == static_cast<int>(0x8a6c000cu);
  Require(name, "end-of-pipe patch helpers", patch_helpers_match,
          "RELEASE_MEM or its patch helpers diverged from the driver");
  const auto then_commands = write(&selected, 11);
  const auto else_commands = write(&selected, 33);
  const auto branch_suffix = write(&selected, 44);
  const auto caller_suffix = write(&returned, 22);
  alignas(8) uint64_t condition = 0;
  std::array<uint32_t, 19> branch{
      KYTY_PM4(14, Pm4::IT_INDIRECT_BUFFER, 0), 0,
      static_cast<uint32_t>(address(&condition)),
      static_cast<uint32_t>(address(&condition) >> 32u), UINT32_MAX,
      UINT32_MAX, 1, 0,
      static_cast<uint32_t>(address(then_commands.data())),
      static_cast<uint32_t>(address(then_commands.data()) >> 32u),
      static_cast<uint32_t>(then_commands.size()),
      static_cast<uint32_t>(address(else_commands.data())),
      static_cast<uint32_t>(address(else_commands.data()) >> 32u),
      static_cast<uint32_t>(else_commands.size())};
  std::copy(branch_suffix.begin(), branch_suffix.end(), branch.begin() + 14);
  std::array<uint32_t, 9> caller{};
  const auto call_branch = indirect(branch, false);
  std::copy(call_branch.begin(), call_branch.end(), caller.begin());
  std::copy(caller_suffix.begin(), caller_suffix.end(), caller.begin() + 4);
  for (uint32_t mode : {1u, 2u}) {
    branch[1] = mode | (3u << 8u);
    for (uint64_t value : {0ull, 1ull}) {
      condition = value;
      selected = returned = 0;
      uint32_t expected = 44;
      if (value == 1) {
        expected = 11;
      } else if (mode == 2) {
        expected = 33;
      }
      Pm4Execution execution;
      Require(name, "conditional fetcher replacement",
              processor.Process(execution, caller) == Pm4ProcessResult::Complete &&
                  selected == expected && returned == 22,
              "taken branch resumed its discarded suffix or lost the caller's return");
    }
  }

  std::array<uint32_t, 5> cx_packet{};
  CommandBufferLayout cx_dcb{cx_packet.data(), cx_packet.data() + cx_packet.size(),
                            cx_packet.data(), cx_packet.data() + cx_packet.size(),
                            nullptr, nullptr, 0};
  const ShaderRegister cx_register{Pm4::CB_TARGET_MASK, 0x76543210u};
  Require(name, "indirect context packet size",
          Gen5::AgcDcbSetCxRegistersIndirectGetSize() == sizeof(cx_packet) &&
              Gen5::AgcDcbSetCxRegistersIndirect(
                  reinterpret_cast<Gen5::CommandBuffer *>(&cx_dcb), &cx_register, 1) ==
                  cx_packet.data() && cx_dcb.cursor_up == cx_dcb.top,
          "indirect Cx size did not match the emitted command buffer");

  std::array<uint32_t, 14> patched_branch{};
  CommandBufferLayout branch_dcb{
      patched_branch.data(), patched_branch.data() + patched_branch.size(),
      patched_branch.data(), patched_branch.data() + patched_branch.size(),
      nullptr, nullptr, 0};
  Require(name, "branch packet size",
          Gen5::AgcCbBranchGetSize() == sizeof(patched_branch) &&
              Gen5::AgcCbBranch(reinterpret_cast<Gen5::CommandBuffer *>(&branch_dcb),
                                1, 0, &condition, 0, 0, 0, nullptr, 0,
                                3, else_commands.data(), else_commands.size()) ==
                  patched_branch.data() && branch_dcb.cursor_up == branch_dcb.top,
          "branch size did not match the emitted command buffer");
  patched_branch[8] = 3;
  patched_branch[10] = 0xc5a00000u;
  const auto unpatched = patched_branch;
  Require(name, "patched indirect context branch",
          Gen5::AgcBranchPatchSetThenTarget(patched_branch.data(), 2,
                                            cx_packet.data(), cx_packet.size()) == 0 &&
              (patched_branch[8] & 3u) == 3u &&
              patched_branch[10] == 0xe5a00005u &&
              std::equal(patched_branch.begin(), patched_branch.begin() + 8,
                         unpatched.begin()) &&
              std::equal(patched_branch.begin() + 11, patched_branch.end(),
                         unpatched.begin() + 11),
          "branch target patch lost reserved fields or changed the condition/else target");
  Pm4Execution patched_execution;
  Require(name, "patched branch execution",
          processor.Process(patched_execution, patched_branch) == Pm4ProcessResult::Complete,
          "patched branch did not fetch its indirect context registers");
  patched_branch[0] = KYTY_PM4(14, Pm4::IT_NOP, 0);
  const auto mismatched = patched_branch;
  Require(name, "branch packet mismatch",
          Gen5::AgcBranchPatchSetThenTarget(patched_branch.data(), 0,
                                            then_commands.data(), then_commands.size()) ==
                  static_cast<int>(0x8a6c000cu) && patched_branch == mismatched,
          "branch patch accepted or changed a different packet type");

  // This stream exceeds native recursion capacity, while chains need one fetcher cursor.
  std::vector<std::array<uint32_t, 4>> links(65536);
  std::span<const uint32_t> target = then_commands;
  for (auto &link : links) {
    link = indirect(target, true);
    target = link;
  }
  const auto call_chain = indirect(target, false);
  std::copy(call_chain.begin(), call_chain.end(), caller.begin());
  selected = returned = 0;
  Pm4Execution execution;
  Require(name, "long chain and call return",
          processor.Process(execution, caller) == Pm4ProcessResult::Complete &&
              selected == 11 && returned == 22,
          "long chain did not complete and return to the original caller");
  std::printf("[host]    %-32s ok\n", name);
}

// Device creation enables each optional extension the GPU has, and reports the features and
// limits the GPU gives.
void CheckDeviceCreation() {
  constexpr const char *name = "DeviceCreation";
  Config::Load({.printf_direction = Config::LogDirection::Silent});
  Require(name, "video", SDL_InitSubSystem(SDL_INIT_VIDEO), "SDL video init failed");
  WindowContext window;
  window.graphic_ctx.screen_width = 64;
  window.graphic_ctx.screen_height = 64;
  window.window = SDL_CreateWindow(name, 64, 64, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN);
  Require(name, "window", window.window != nullptr, "hidden Vulkan window failed");
  window.CreateVulkan();
  const auto &graphics = window.graphic_ctx;
  const auto extensions = graphics.physical_device.enumerateDeviceExtensionProperties().value;
  const auto has = [&](std::string_view extension) {
    return std::ranges::any_of(extensions, [&](const auto &properties) {
      return extension == properties.extensionName.data();
    });
  };
  const auto properties = graphics.physical_device.getProperties2();
  const auto command = [&](const char *function) {
    return graphics.device.getProcAddr(function) != nullptr;
  };
  Require(name, "extensions",
          graphics.memory_budget_ext_enabled == has(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) &&
              command("vkCmdPushDescriptorSetKHR"),
          "an extension the GPU has was not enabled");
  // What only the game's own drawing needed: not asked for, so a driver without it is no reason to refuse.
  Require(name, "no drawing extensions",
          !command("vkCmdBeginConditionalRenderingEXT") && !command("vkCmdDrawMeshTasksEXT") &&
              !command("vkCmdSetAttachmentFeedbackLoopEnableEXT") && !command("vkCmdSetDepthClipEnableEXT"),
          "an extension nothing uses was enabled");
  Require(name, "limits",
          graphics.physical_device_properties.deviceID == properties.properties.deviceID,
          "device properties were not recorded");
  std::printf("[host]    %-32s ok\n", name);
}

// A flip block reserves its flip in VideoOut and its release performs it; a wait for a shown buffer names it by its
// label and returns once its flip is presented, and a blank one waits for nothing. (Without the storage image and the
// occlusion counters the Vulkan renderer published at a flip.)
void CheckPm4Flip() {
  namespace EventQueue = LibKernel::EventQueue;
  constexpr const char *name = "Pm4Flip";
  Config::Load({.printf_direction = Config::LogDirection::Silent});
  Require(name, "video", SDL_InitSubSystem(SDL_INIT_VIDEO),
          "SDL video init failed");
  WindowContext window;
  window.graphic_ctx.screen_width = 64;
  window.graphic_ctx.screen_height = 64;
  window.window =
      SDL_CreateWindow(name, 64, 64, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN);
  Require(name, "window", window.window != nullptr,
          "hidden Vulkan window failed");
  window.CreateVulkan();
  auto &video_out = VideoOut::VideoOutInit(64, 64, *window.presenter);
  auto &renderer = *window.render_context;
  renderer.InitializeGpu(&video_out);
  auto &gpu = renderer.GetGpu();
  AgcRendererSlot() = &renderer; // the packets' builders reserve the flip in its VideoOut

  const int handle = VideoOut::VideoOutOpen(255, 0, 0, nullptr);
  EventQueue::KernelEqueue flips = EventQueue::KERNEL_EQUEUE_INVALID;
  uint32_t udata = 0;
  Require(name, "events",
          handle > 0 && EventQueue::KernelCreateEqueue(&flips, "flips") == 0 &&
              VideoOut::VideoOutAddFlipEvent(flips, handle, &udata) == 0,
          "video-out or flip event registration failed");

  constexpr int64_t flip_arg = 0x123456789ll;
  std::array<uint32_t, 64 + 32 + 32> commands{};
  // A vsync flip of the blank buffer, then waits for buffer 0 and for the
  // blank buffer.
  auto *begin = commands.data();
  auto *end = commands.data() + commands.size();
  CommandBufferLayout dcb{begin, end, begin, end, nullptr, nullptr, 0};
  auto *buffer = reinterpret_cast<Gen5::CommandBuffer *>(&dcb);
  int bus = -1;
  const auto label = reinterpret_cast<uint64_t>(
      VideoOut::VideoOutGetBufferLabels(handle, &bus));
  const bool emitted =
      Gen5::AgcDcbSetFlip(buffer, handle, 16, 1, 0) == nullptr &&
      Gen5::AgcDcbWaitUntilSafeForRendering(buffer, handle, -3) == nullptr &&
      Gen5::AgcDcbSetFlip(buffer, handle, -1, 1, flip_arg) == begin &&
      Gen5::AgcDcbWaitUntilSafeForRendering(buffer, handle, 0) == begin + 64 &&
      Gen5::AgcDcbWaitUntilSafeForRendering(buffer, handle, -1) ==
          begin + 96 &&
      dcb.cursor_up == end;
  // The flip's interrupt context, a kernel one (bit 27) with VideoOut's request.
  const uint32_t flip_context = begin[17];
  const std::array<uint32_t, 19> flip{
      0xc0027904u, 0x342u,      0xc70101f8u, 0,           0xc0043704u,
      0x06010000u, 0xc343u,     0,           0x23456789u, 0x1u,
      0xc0064900u, 0x06200504u, 0x02010000u, 0,           0,
      0,           0,           flip_context, 0xc02c1000u};
  const std::array<uint32_t, 16> wait{0xc0017904u,
                                      0x342u,
                                      0xcb000000u,
                                      0xc0079300u,
                                      0x06000113u,
                                      static_cast<uint32_t>(label),
                                      static_cast<uint32_t>(label >> 32u),
                                      0,
                                      0,
                                      0xffffffffu,
                                      0xffffffffu,
                                      0x40u,
                                      0xc0017904u,
                                      0x342u,
                                      0xcb000020u,
                                      0xc00f1000u};
  const auto *blank = begin + 96;
  Require(name, "native packets",
          emitted && (flip_context & 0x0f000000u) == 0x08000000u &&
              std::equal(flip.begin(), flip.end(), begin) &&
              std::equal(wait.begin(), wait.end(), begin + 64) &&
              blank[2] == 0xcb00001fu && blank[3] == 0xc0071000u &&
              blank[14] == 0xcb00003fu,
          "the flip or wait packets are not the native ones");
  bool complete = false;
  gpu.SendCommandSync([&] {
    CommandProcessor processor(renderer, 0);
    processor.BufferInit();
    Pm4Execution execution;
    complete =
        processor.Process(execution, commands) == Pm4ProcessResult::Complete;
    processor.BufferFlush();
  });
  // A present stalled on the graphics queue leaves the port readable.
  std::binary_semaphore queried{0};
  int pending = -1;
  window.graphic_ctx.queue_mutex.Lock();
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  std::thread reader([&] {
    pending = VideoOut::VideoOutIsFlipPending(handle);
    queried.release();
  });
  const bool readable = queried.try_acquire_for(std::chrono::seconds(1));
  window.graphic_ctx.queue_mutex.Unlock();
  reader.join();
  Require(name, "flip pending during present", readable && pending == 1,
          "the present held the port lock");

  EventQueue::KernelEvent event{};
  int count = 0;
  LibKernel::KernelUseconds timeout = 2'000'000;
  int64_t flipped_arg = -1;
  Require(name, "flip",
          complete &&
              EventQueue::KernelWaitEqueue(flips, &event, 1, &count,
                                           &timeout) == 0 &&
              count == 1 &&
              VideoOut::VideoOutGetEventData(&event, &flipped_arg) == 0 &&
              flipped_arg == flip_arg,
          "the flip block did not flip");

  // A compute queue's flip clears R and releases at the end of the shader.
  constexpr int64_t compute_arg = flip_arg + 1;
  std::array<uint32_t, 64> acb{};
  CommandBufferLayout acb_layout{acb.data(), acb.data() + acb.size(),
                                 acb.data(), acb.data() + acb.size(),
                                 nullptr,    nullptr,
                                 0};
  auto compute_flip = flip;
  compute_flip[0] = 0xc0027900u;
  compute_flip[4] = 0xc0043700u;
  compute_flip[8] = static_cast<uint32_t>(compute_arg);
  compute_flip[11] = 0x0620062fu;
  const bool compute_emitted =
      Gen5::AgcAcbSetFlip(reinterpret_cast<Gen5::CommandBuffer *>(&acb_layout),
                          handle, -1, 1, compute_arg) == acb.data() &&
      (acb[17] & 0x0f000000u) == 0x08000000u && acb[17] != flip_context &&
      std::equal(compute_flip.begin(), compute_flip.begin() + 17, acb.begin()) &&
      acb[18] == compute_flip[18];
  bool compute_complete = false;
  gpu.SendCommandSync([&] {
    CommandProcessor processor(renderer, 0x20);
    processor.BufferInit();
    Pm4Execution execution;
    compute_complete =
        processor.Process(execution, acb) == Pm4ProcessResult::Complete;
    processor.BufferFlush();
  });
  timeout = 2'000'000;
  Require(name, "compute flip",
          compute_emitted && compute_complete &&
              EventQueue::KernelWaitEqueue(flips, &event, 1, &count,
                                           &timeout) == 0 &&
              count == 1 &&
              VideoOut::VideoOutGetEventData(&event, &flipped_arg) == 0 &&
              flipped_arg == compute_arg,
          "the compute flip packet is not the native one or did not flip");

  // Vblanks while the event is undelivered count in that one event.
  Require(name, "vblank event",
          VideoOut::VideoOutAddVblankEvent(flips, handle, nullptr) == 0,
          "vblank event registration failed");
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  timeout = 0;
  Require(name, "vblank count",
          EventQueue::KernelWaitEqueue(flips, &event, 1, &count, &timeout) == 0 &&
              VideoOut::VideoOutGetEventCount(&event) >= 2,
          "undelivered vblanks were queued as separate events");

  // A shown buffer's flip and wait, on the headset port, which flips buffers
  // that are not registered. The wait holds its queue until a later flip has
  // taken the buffer off the screen.
  const int headset = VideoOut::VideoOutOpen(255, 32, 0, nullptr);
  std::array<uint32_t, 64 + 32 + 5> shown{};
  CommandBufferLayout shown_dcb{shown.data(), shown.data() + shown.size(),
                                shown.data(), shown.data() + shown.size(),
                                nullptr,      nullptr,
                                0};
  auto *shown_buffer = reinterpret_cast<Gen5::CommandBuffer *>(&shown_dcb);
  const auto headset_label = reinterpret_cast<uint64_t>(
      VideoOut::VideoOutGetBufferLabels(headset, &bus));
  Require(name, "shown flip packet",
          Gen5::AgcDcbSetFlip(shown_buffer, headset, 0, 1, 0) ==
                  shown.data() &&
              Gen5::AgcDcbWaitUntilSafeForRendering(shown_buffer, headset, 0) ==
                  shown.data() + 64 &&
              shown[2] == 0xc7010100u && shown[3] == 0u &&
              shown[12] == 0x42010000u &&
              shown[13] == static_cast<uint32_t>(headset_label) &&
              shown[14] == static_cast<uint32_t>(headset_label >> 32u) &&
              shown[15] == 1u,
          "the flip packet of a shown buffer is not the native one");
  uint32_t passed = 0;
  const auto passed_address = reinterpret_cast<uint64_t>(&passed);
  shown[96] = KYTY_PM4(5, Pm4::IT_WRITE_DATA, 0);
  shown[98] = static_cast<uint32_t>(passed_address);
  shown[99] = static_cast<uint32_t>(passed_address >> 32u);
  shown[100] = 1;
  const auto read_passed = [&] {
    uint32_t value = 0;
    gpu.SendCommandSync([&] { value = passed; });
    return value;
  };
  gpu.Submit(shown);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const bool held = read_passed() == 0;
  acb_layout.cursor_up = acb.data();
  const bool blank_emitted =
      Gen5::AgcAcbSetFlip(reinterpret_cast<Gen5::CommandBuffer *>(&acb_layout),
                          headset, -1, 1, 0) == acb.data();
  gpu.SubmitCompute(0x20, acb);
  for (int attempt = 0; attempt < 200 && read_passed() == 0; ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  Require(name, "wait for a shown buffer",
          held && blank_emitted && read_passed() == 1 &&
              VideoOut::VideoOutIsFlipPending(headset) == 0,
          "the wait passed a buffer on the screen, or never ended");

  gpu.WaitForIdle();
  AgcRendererSlot() = nullptr;
  Require(name, "close",
          VideoOut::VideoOutClose(headset) == 0 &&
              VideoOut::VideoOutClose(handle) == 0,
          "video-out close failed");
  EventQueue::KernelDeleteEqueue(flips);
  renderer.ShutdownGpu();
  VideoOut::VideoOutShutdown();
  std::printf("[host]    %-32s ok\n", name);
}

// Device information by handle checks the handle, then clears the output
// before it checks that the library is initialized. No reprojection pass runs
// on the host, so every status field is zero once reprojection is initialized.
// Vibration checks the handle, then the frequency only while a headset is
// connected.
void CheckHmd2() {
  constexpr const char *name = "Hmd2";
  Loader::SymbolDatabase hmd2;
  Libs::InitHmd2_1(&hmd2);
  const auto func = [&](const char *nid) {
    return hmd2.FindByNid(nid, Loader::SymbolType::Func)->vaddr;
  };
  const auto get_status =
      reinterpret_cast<int(KYTY_SYSV_ABI *)(void *)>(func("8GkaY2B7opM"));
  const auto initialize =
      reinterpret_cast<int(KYTY_SYSV_ABI *)(const void *, void *)>(
          func("C0rPwER-yxg"));
  const auto device_info =
      reinterpret_cast<int(KYTY_SYSV_ABI *)(int32_t, void *)>(
          func("4BlE4IPXP0Q"));
  std::array<uint8_t, 28> info;
  info.fill(0xff);
  const auto filled = info;
  Require(name, "device information by handle",
          device_info(0x0f000002, info.data()) == -1972240381 && // 0x8a720003
              info == filled &&
              device_info(0x0f000001, info.data()) == -1972240382 && // 0x8a720002
              info == std::array<uint8_t, 28>{},
          "the handle or the output was checked out of order");
  const auto set_vibration =
      reinterpret_cast<int(KYTY_SYSV_ABI *)(int32_t, int32_t)>(
          func("Al4qjNREVQQ"));
  const auto vibration_checked = [&](bool connected) {
    Config::Load({.vr_enabled = connected});
    const int out_of_range = connected ? -1972240375 : 0; // 0x8a720009
    return set_vibration(0x0f000002, 26) == -1972240381 && // 0x8a720003
           set_vibration(0x0f000001, 0) == 0 &&
           set_vibration(0x0f000001, 25) == 0 &&
           set_vibration(0x0f000001, 26) == out_of_range &&
           set_vibration(0x0f000001, -1) == out_of_range;
  };
  Require(name, "vibration",
          vibration_checked(false) && vibration_checked(true),
          "the handle or the frequency was checked wrongly");
  static Hmd2::ReprojectionState work;
  // Work and display buffers, and no see-through buffer.
  const std::array<void *, 9> param{&work, &work};
  std::array<uint8_t, 0x68> status;
  status.fill(0xff);
  Require(name, "status",
          get_status(status.data()) ==
                  Hmd2::ERROR_REPROJECTION_NOT_INITIALIZED &&
              initialize(param.data(), nullptr) == 0 &&
              get_status(status.data()) == 0 &&
              status == std::array<uint8_t, 0x68>{},
          "the reprojection status is not that of none completed");
  // The picture of a flip, given with its textures, comes back for that flip.
  const auto set_picture =
      reinterpret_cast<int(KYTY_SYSV_ABI *)(int32_t, int64_t, const void *,
                                            const void *)>(func("QxBJF-G2v5k"));
  struct {
    uint32_t type = 0x12, reserved = 0;
    std::array<uint32_t, 8> texture{0x1203c000, 0xc3200000, 0x021bc3bf,
                                    0x91b00fac, 0,          0x00700000,
                                    0x207b0000, 0x00120017};
    std::array<uint32_t, 64> rest{};
  } layer;
  struct {
    const void *layers;
    int32_t count;
    const void *option;
  } picture{&layer, 1, nullptr};
  Hmd2::ReprojectionPicture shown;
  // Of a buffer that was registered without a picture.
  const auto take = [](int32_t index, int64_t flip_arg,
                       Hmd2::ReprojectionPicture &out) {
    out = Hmd2::TakeFlipPicture(index, flip_arg, {});
    return out.count != 0;
  };
  Require(name, "picture of a flip",
          set_picture(2, 7, nullptr, nullptr) == -1972240376 && // 0x8a720008
              set_picture(2, 7, &picture, nullptr) == 0 &&
              !take(1, 7, shown) &&
              take(2, 7, shown) && shown.count == 1 &&
              shown.width == 3840 && shown.height == 2160 &&
              shown.textures[0] == layer.texture &&
              !take(2, 7, shown),
          "the flip did not get the picture the title gave for it");
  // Foveated eyes: their tables are read at the flip, unless the title has given the memory back meanwhile.
  constexpr uint64_t table_bytes = 0x10000;
  const uint64_t tables = LibKernel::Memory::AllocateRuntimeMemory(
      0, table_bytes, Common::VirtualMemory::Mode::ReadWrite, "tables");
  Require(name, "table memory", tables != 0, "no memory for the tables");
  for (int i = 0; i < 64; i++) {
    reinterpret_cast<float *>(tables)[i] = static_cast<float>(i) / 63.0f;
  }
  Hmd2::SceHmd2ReprojectionSettingVr3d eyes{};
  eyes.head.layerType = 0x10;
  eyes.foveated = 1;
  for (size_t eye = 0; eye < 2; eye++) {
    std::copy(layer.texture.begin(), layer.texture.end(), eyes.head.textures[eye]);
    eyes.head.textures[eye][0] += static_cast<uint32_t>(eye) << 16u;
    for (auto &table : eyes.spread[eye].textures) {
      table[0] = static_cast<uint32_t>(tables >> 8u);
      table[1] = static_cast<uint32_t>((tables >> 40u) & 0xffu) | (0x016u << 20u) | (3u << 30u);
      table[2] = 63u >> 2u;
      table[3] = 0x80000004u;
    }
  }
  auto foveated = picture;
  foveated.layers = &eyes;
  Require(name, "foveation tables",
          set_picture(2, 8, &foveated, nullptr) == 0 &&
              take(2, 8, shown) && shown.count == 2 &&
              shown.spread != nullptr && shown.spread->rows[1].size() == 64,
          "the flip did not get its tables");
  // Memory that only the GPU may read and the CPU write is readable for Kyty, as every title's buffers are.
  void *gpu_tables = nullptr;
  Require(name, "table memory of the GPU",
          LibKernel::Memory::KernelMapNamedFlexibleMemory(&gpu_tables, table_bytes, 0x32, 0, "tables") == 0,
          "no memory for the tables");
  std::copy_n(reinterpret_cast<const float *>(tables), 64, static_cast<float *>(gpu_tables));
  auto gpu_eyes = eyes;
  for (auto &spread : gpu_eyes.spread) {
    for (auto &table : spread.textures) {
      table[0] = static_cast<uint32_t>(reinterpret_cast<uint64_t>(gpu_tables) >> 8u);
      table[1] = static_cast<uint32_t>((reinterpret_cast<uint64_t>(gpu_tables) >> 40u) & 0xffu) | (0x016u << 20u) | (3u << 30u);
    }
  }
  auto gpu_foveated = picture;
  gpu_foveated.layers = &gpu_eyes;
  Require(name, "foveation tables in the GPU's memory",
          set_picture(2, 10, &gpu_foveated, nullptr) == 0 &&
              take(2, 10, shown) && shown.spread != nullptr,
          "tables in memory with protection 0x32 were not read");
  Require(name, "foveation tables that are gone",
          set_picture(2, 9, &foveated, nullptr) == 0 &&
              LibKernel::Memory::FreeGuestMemory(tables, table_bytes) &&
              take(2, 9, shown) && shown.count == 2 &&
              shown.spread == nullptr,
          "tables were read from memory that is not mapped");
  // Pictures without textures of their own, as PPSA01556 gives them: those the
  // buffer was registered with, for the head and the field of view said here.
  const uint64_t eye_tables = LibKernel::Memory::AllocateRuntimeMemory(
      0, table_bytes, Common::VirtualMemory::Mode::ReadWrite, "tables");
  Require(name, "table memory", eye_tables != 0, "no memory for the tables");
  for (int i = 0; i < 64; i++) {
    reinterpret_cast<float *>(eye_tables)[i] = static_cast<float>(i) / 63.0f;
  }
  Hmd2::SceHmd2ReprojectionSourceVr3d own{};
  own.layerType = 0x10;
  own.foveated = 1;
  for (int eye = 0; eye < 2; eye++) { // side by side in one texture
    std::copy(layer.texture.begin(), layer.texture.end(), own.textures[eye]);
    for (auto &table : own.spread[eye].textures) {
      std::copy_n(eyes.spread[0].textures[0], 8, table);
      table[0] = static_cast<uint32_t>(eye_tables >> 8u);
      table[1] = (table[1] & ~0xffu) | static_cast<uint32_t>((eye_tables >> 40u) & 0xffu);
    }
  }
  std::array<Hmd2::SceHmd2ReprojectionSource, 2> sources{};
  std::memcpy(&sources[0], &own, sizeof(own));
  sources[1].layerType = 0x11; // (another layer of the same buffer)
  const struct {
    const void *sources;
    uint32_t count;
  } buffer{sources.data(), 2};
  Hmd2::ReprojectionPicture registered;
  Require(name, "registered eyes",
          Hmd2::GetRegisteredPicture(&buffer, registered) &&
              registered.count == 1 && registered.stereo &&
              registered.spread_from.has_value() && !registered.spread,
          "the buffer's eyes or their tables were not found");
  const auto set_param =
      reinterpret_cast<int(KYTY_SYSV_ABI *)(int32_t, int64_t, const void *,
                                            const void *)>(func("xMo9ENEu2E0"));
  std::array<Hmd2::SceHmd2ReprojectionParamVr3d, 2> said{};
  said[0].layerType = 0x10;
  const float fov[2][4] = {{1.4f, 0.9f, 1.2f, 1.1f}, {0.9f, 1.4f, 1.2f, 1.1f}};
  std::memcpy(said[0].fov, fov, sizeof(fov));
  said[1].layerType = 0x11;
  auto params = picture;
  params.layers = said.data();
  params.count = 2;
  Vr::HeadReading head;
  head.state = 77;
  Hmd2::KeepHead(20, head, true);
  head.state = 78; // for the time of the eyes' last look: not drawn with
  Hmd2::KeepHead(20, head, false);
  head.state = 79;
  Hmd2::KeepHead(21, head, false); // (nothing better is known for this one)
  Require(name, "arguments of the parameters",
          set_param(0, 20, nullptr, nullptr) == -1972240376 && // 0x8a720008
              set_param(0, 20, &params, &params) == -1972240375,
          "a missing or an unknown argument was taken");
  Require(name, "registered eyes with parameters",
          set_param(0, 20, &params, nullptr) == 0 &&
              set_param(1, 21, &params, nullptr) == 0,
          "the parameters were refused");
  shown = Hmd2::TakeFlipPicture(0, 20, registered);
  Require(name, "head and field of view",
          shown.count == 1 && shown.textures[0] == layer.texture &&
              shown.head && shown.head->state == 77 && shown.drawn &&
              shown.drawn->out == 1.4f && shown.drawn->bottom == 1.1f &&
              shown.spread != nullptr && shown.spread->columns[1].size() == 64,
          "the flip lost what the title said about it");
  shown = Hmd2::TakeFlipPicture(1, 21, registered);
  Require(name, "the only head known", shown.head && shown.head->state == 79,
          "a reading for a time that has passed was thrown away");
  shown = Hmd2::TakeFlipPicture(0, 20, registered);
  Require(name, "parameters of another flip",
          shown.count == 1 && !shown.head && !shown.drawn,
          "a flip got what the title said about an earlier one");
  // The layers over the picture: a panel in the buffer, shown when it is named,
  // as long as its memory is there and KYTY_VR_LAYERS is not 0.
  constexpr uint64_t panel_bytes = 0x100000;
  const uint64_t panel_memory = LibKernel::Memory::AllocateRuntimeMemory(
      0, panel_bytes + 0x10000, Common::VirtualMemory::Mode::ReadWrite, "panel");
  const uint64_t panel_at = (panel_memory + 0xffffu) & ~uint64_t{0xffff};
  Require(name, "panel memory", panel_memory != 0, "no memory for the panel");
  const std::array<uint32_t, 8> panel_texture{
      static_cast<uint32_t>(panel_at >> 8u),
      static_cast<uint32_t>((panel_at >> 40u) & 0xffu) | (56u << 20u) | (3u << 30u),
      (255u >> 2u) | (255u << 14u), 0x91b00fac, 0, 0x00700000, 0, 0};
  std::copy(panel_texture.begin(), panel_texture.end(), sources[1].data);
  Hmd2::SceHmd2ReprojectionParamPanel panel{};
  panel.layerType = 0x11;
  panel.source = 1;
  panel.part[0] = panel.part[1] = 256;
  panel.blend = 1;
  panel.metres[0] = panel.metres[1] = 2.0f;
  panel.position[2] = -2.0f;
  panel.orientation[3] = 1.0f;
  std::memcpy(static_cast<void *>(&said[1]), &panel, sizeof(panel));
  const auto flip = [&](int64_t flip_arg) {
    Hmd2::ReprojectionPicture all;
    return Hmd2::GetRegisteredPicture(&buffer, all) &&
                   set_param(0, flip_arg, &params, nullptr) == 0
               ? Hmd2::TakeFlipPicture(0, flip_arg, all)
               : Hmd2::ReprojectionPicture{};
  };
  shown = flip(30);
  Require(name, "a panel over the picture",
          shown.count == 1 && shown.layer_count == 1 &&
              shown.layers[0].type == 0x11 && shown.layers[0].bytes == 256 * 256 * 4 &&
              shown.layers[0].textures[1] == panel_texture &&
              shown.layers[0].metres[0] == 2.0f && shown.layers[0].blend == 1 &&
              shown.layers[0].pose.position[2] == -2.0f,
          "the flip did not get the panel");
  Hmd2::ReprojectionPicture unnamed;
  Require(name, "a panel that is not named",
          Hmd2::GetRegisteredPicture(&buffer, unnamed) && unnamed.layer_count == 1 &&
              Hmd2::TakeFlipPicture(0, 31, unnamed).layer_count == 0,
          "a panel was shown without being named");
  // Fixed to the room it comes nearer with the head, and stays where it is
  // when the head turns.
  said[0].position[2] = -0.5f;
  said[0].orientation[3] = 1.0f;
  ::setenv("KYTY_VR_LAYERS", "room", 1);
  shown = flip(32);
  ::unsetenv("KYTY_VR_LAYERS");
  const auto still = flip(33);
  Require(name, "a panel in the room",
          shown.layer_count == 1 && shown.layers[0].pose.position[2] == -1.5f &&
              still.layer_count == 1 && still.layers[0].pose.position[2] == -2.0f,
          "the head's place was counted wrongly");
  ::setenv("KYTY_VR_LAYERS", "0", 1);
  Hmd2::ReprojectionPicture off;
  const bool registered_off = Hmd2::GetRegisteredPicture(&buffer, off);
  shown = flip(34);
  ::unsetenv("KYTY_VR_LAYERS");
  Require(name, "KYTY_VR_LAYERS=0",
          registered_off && off.layer_count == 0 && shown.count == 1 && shown.layer_count == 0,
          "layers were shown though they are turned off");
  // More layers than there can be, and one of an unknown type.
  std::array<Hmd2::SceHmd2ReprojectionParamVr3d, 9> many{};
  many[0] = said[0];
  std::fill(many.begin() + 1, many.end(), said[1]);
  many[1].layerType = 0x7f;
  params.layers = many.data();
  params.count = 9;
  shown = flip(35);
  Require(name, "too many layers", shown.count == 1 && shown.layer_count == 3,
          "not the known ones of the first five were shown");
  params.count = 2;
  params.layers = said.data();
  LibKernel::Memory::FreeGuestMemory(panel_memory, panel_bytes + 0x10000);
  shown = flip(36);
  Require(name, "a panel whose memory is gone",
          shown.count == 1 && shown.layer_count == 0,
          "a panel is shown from memory that is not mapped");
  LibKernel::Memory::FreeGuestMemory(eye_tables, table_bytes);
  std::printf("[host]    %-32s ok\n", name);
}

// The headset library as PPSA01556 starts it, call by call, when it goes into
// VR, and as it leaves it: the second start is like the first one. Its work
// memory is given back in between, so nothing of Kyty's may lie in it.
void CheckHmd2Rounds() {
  constexpr const char *name = "Hmd2 rounds";
  constexpr int not_initialized = -1972240382;    // 0x8a720002
  constexpr int handle_invalid = -1972240381;     // 0x8a720003
  constexpr int parameter_null = -1972240376;     // 0x8a720008
  constexpr int no_reprojection = Hmd2::ERROR_REPROJECTION_NOT_INITIALIZED;
  ::setenv("KYTY_VR_VIRTUAL", "1", 1); // a worn headset nobody has
  Config::Load({.vr_enabled = true});
  Loader::SymbolDatabase hmd2;
  Libs::InitHmd2_1(&hmd2);
  const auto func = [&](const char *nid) {
    return hmd2.FindByNid(nid, Loader::SymbolType::Func)->vaddr;
  };
  const auto call = [&](const char *nid) {
    return reinterpret_cast<int(KYTY_SYSV_ABI *)()>(func(nid))();
  };
  const auto call_with = [&](const char *nid, const void *param) {
    return reinterpret_cast<int(KYTY_SYSV_ABI *)(const void *)>(func(nid))(
        param);
  };
  const auto size = [&](const char *nid) {
    return reinterpret_cast<SizeAlign(KYTY_SYSV_ABI *)()>(func(nid))();
  };
  const auto field_of_view =
      reinterpret_cast<int(KYTY_SYSV_ABI *)(int32_t, float *)>(
          func("E+b+c1Idyew"));
  const auto enable =
      reinterpret_cast<int(KYTY_SYSV_ABI *)(uint64_t)>(func("VVvFh51o20s"));
  const auto set_timing =
      reinterpret_cast<int(KYTY_SYSV_ABI *)(int32_t)>(func("FkQX7rjFomk"));
  const auto open = reinterpret_cast<int(KYTY_SYSV_ABI *)(
      int32_t, int32_t, int32_t, const void *)>(func("f3kPeoTZnIE"));
  constexpr const char *initialize = "c812oYs7Vsc", *terminate = "QU2M1pPNbaY",
                       *start = "C0rPwER-yxg", *end = "4Q11W4M2h5Q",
                       *disable = "wj1kOyNF4vM", *mirror = "Qx7SkcgAzok",
                       *no_mirror = "asilo8VNGvg";
  float fov[4]{};
  Require(name, "before the start",
          call(terminate) == not_initialized && call(end) == no_reprojection &&
              call(no_mirror) == no_reprojection &&
              call_with(mirror, nullptr) == no_reprojection &&
              field_of_view(0x0f000001, fov) == not_initialized,
          "something ended that had not begun");
  const std::array<uint64_t, 2> plain{};
  for (int round = 0; round < 3; round++) {
    if (round != 1) { // (the second time the title keeps the library)
      Require(name, "initialize", call_with(initialize, plain.data()) == 0,
              "the library does not start again");
    }
    for (const char *nid : {"U-CnbmeyYaA", "-C2nkoEYOnU", "Pb1d+j-bBSc",
                            "wEO+gMHs9NU"}) {
      const auto [bytes, align] = size(nid);
      Require(name, "size", bytes != 0 && std::has_single_bit(align),
              "a size no memory can be allocated for");
    }
    std::vector<uint8_t> work(64, 0xa5), display(64, 0xa5);
    std::array<uint64_t, 9> param{reinterpret_cast<uint64_t>(work.data()),
                                  reinterpret_cast<uint64_t>(display.data()),
                                  0x1fff00000100, 0, 1};
    Require(name, "start",
            call_with(start, param.data()) == 0 && !Hmd2::InVrMode() &&
                enable(0x2000f) == 0 && Hmd2::InVrMode() &&
                set_timing(3000) == 0,
            "VR mode does not start");
    const int handle = open(Config::GetUserId(), 0, 0, nullptr);
    std::fill(std::begin(fov), std::end(fov), 0.0f);
    Require(name, "field of view",
            handle > 0 && field_of_view(handle, fov) == 0 && fov[0] > 0.3f &&
                fov[1] > 0.3f && fov[2] > 0.3f && fov[3] > 0.3f &&
                field_of_view(handle, nullptr) == parameter_null &&
                field_of_view(handle + 1, fov) == handle_invalid,
            "the field of view by handle is not the headset's");
    const std::array<const void *, 2> mirrored{work.data(), display.data()},
        half{work.data(), nullptr};
    Require(name, "mirroring",
            call_with(mirror, mirrored.data()) == 0 && call(no_mirror) == 0 &&
                call_with(mirror, nullptr) == parameter_null &&
                call_with(mirror, half.data()) == parameter_null,
            "the TV's picture was not taken or left as the title asks");
    // PPSA01556 leaves VR mode first; one that does not is out of it, too.
    Require(name, "end",
            (round == 2 || call(disable) == 0) && call(end) == 0 &&
                !Hmd2::InVrMode() && call(end) == no_reprojection &&
                call(disable) == no_reprojection &&
                enable(0x2000f) == no_reprojection,
            "reprojection does not end");
    Require(name, "the title's memory",
            std::all_of(work.begin(), work.end(),
                        [](uint8_t b) { return b == 0xa5; }),
            "something of Kyty's lies in memory the title frees");
    if (round != 0) {
      Require(name, "terminate",
              call(terminate) == 0 && call(terminate) == not_initialized,
              "the library does not end");
    }
  }
  std::printf("[host]    %-32s ok\n", name);
}

// A flip rate is the shortest flip interval, counted from the last flip.
void CheckFlipRate() {
  namespace EventQueue = LibKernel::EventQueue;
  using Common::DebugCounters::Counter;
  constexpr const char *name = "FlipRate";
  constexpr std::chrono::duration<double> period{1.0 / 30};
  Config::Load({.vblank_frequency = 30,
                .vblank_frequency_auto = false,
                .printf_direction = Config::LogDirection::Silent});
  Require(name, "video", SDL_InitSubSystem(SDL_INIT_VIDEO),
          "SDL video init failed");
  WindowContext window;
  window.graphic_ctx.screen_width = 64;
  window.graphic_ctx.screen_height = 64;
  window.window =
      SDL_CreateWindow(name, 64, 64, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN);
  Require(name, "window", window.window != nullptr,
          "hidden Vulkan window failed");
  window.CreateVulkan();
  auto &video_out = VideoOut::VideoOutInit(64, 64, *window.presenter);
  auto &renderer = *window.render_context;
  renderer.InitializeGpu(&video_out);

  const int handle = VideoOut::VideoOutOpen(255, 0, 0, nullptr);
  EventQueue::KernelEqueue flips = EventQueue::KERNEL_EQUEUE_INVALID;
  Require(name, "setup",
          handle > 0 && EventQueue::KernelCreateEqueue(&flips, "flips") == 0 &&
              VideoOut::VideoOutAddFlipEvent(flips, handle, nullptr) == 0 &&
              VideoOut::VideoOutSetFlipRate(handle, 1) == 0,
          "video-out setup failed");
  const auto flip = [&] {
    EventQueue::KernelEvent event{};
    int count = 0;
    LibKernel::KernelUseconds timeout = 2'000'000;
    Require(name, "flip",
            VideoOut::VideoOutSubmitFlip(handle, -1, 1, 0) == 0 &&
                EventQueue::KernelWaitEqueue(flips, &event, 1, &count,
                                             &timeout) == 0 &&
                count == 1,
            "the flip did not complete");
    return std::chrono::steady_clock::now();
  };

  // At rate 1 a frame submitted after its slot flips at the next vblank, 3
  // vblanks after the last flip, and the frame after it waits 2 vblanks again.
  // The first two presents of the port can be slow (each builds pipelines when
  // no blank frame came before the port was opened), so the timed flips follow
  // two warm-ups and one idle vblank that settles their lateness count.
  Common::DebugCounters::SetEnabled(true);
  flip();
  flip();
  std::this_thread::sleep_for(period);
  const auto late_vblanks = Common::DebugCounters::Get(Counter::LateVblanks);
  const auto first = flip();
  std::this_thread::sleep_until(first + period * 2.4);
  const auto late = flip();
  const auto next = flip();
  Require(name, "pacing",
          Common::DebugCounters::Get(Counter::LateVblanks) == late_vblanks,
          "the present thread fell behind the vblank rate");
  Common::DebugCounters::SetEnabled(false);
  const double next_gap = (next - late) / period;
  Require(name, "late flip", (late - first) / period < 3.5,
          "a late frame did not flip at the next vblank");
  Require(name, "interval", next_gap > 1.5 && next_gap < 2.5,
          "the frame after a late flip did not wait 2 vblanks");

  renderer.GetGpu().WaitForIdle();
  Require(name, "close", VideoOut::VideoOutClose(handle) == 0,
          "video-out close failed");
  EventQueue::KernelDeleteEqueue(flips);
  renderer.ShutdownGpu();
  VideoOut::VideoOutShutdown();
  std::printf("[host]    %-32s ok\n", name);
}

void CheckPm4WaitResume(RenderContext &renderer) {
  CommandProcessor processor(renderer, 0);

  uint32_t label = 0;
  uint32_t prefix = 0;
  uint32_t child_observation = UINT32_MAX;
  uint32_t suffix = 0;
  const auto address = [](const void *value) {
    return reinterpret_cast<uint64_t>(value);
  };

  std::array<uint32_t, 12> child{};
  child[0] = KYTY_PM4(5, Pm4::IT_WRITE_DATA, 0);
  child[1] = 0;
  child[2] = static_cast<uint32_t>(address(&child_observation));
  child[3] = static_cast<uint32_t>(address(&child_observation) >> 32u);
  child[4] = 0;
  child[5] = KYTY_PM4(7, Pm4::IT_WAIT_REG_MEM, 0);
  child[6] = 0x10u | 3u;
  child[7] = static_cast<uint32_t>(address(&label));
  child[8] = static_cast<uint32_t>(address(&label) >> 32u);
  child[9] = 1;
  child[10] = UINT32_MAX;

  std::array<uint32_t, 4> nested{};
  nested[0] = KYTY_PM4(4, Pm4::IT_INDIRECT_BUFFER, 0);
  nested[1] = static_cast<uint32_t>(address(child.data()));
  nested[2] = static_cast<uint32_t>(address(child.data()) >> 32u);
  nested[3] = 0x0f300000u | static_cast<uint32_t>(child.size());

  std::array<uint32_t, 14> commands{};
  commands[0] = KYTY_PM4(5, Pm4::IT_WRITE_DATA, 0);
  commands[1] = 0;
  commands[2] = static_cast<uint32_t>(address(&prefix));
  commands[3] = static_cast<uint32_t>(address(&prefix) >> 32u);
  commands[4] = 11;
  commands[5] = KYTY_PM4(4, Pm4::IT_INDIRECT_BUFFER, 0);
  commands[6] = static_cast<uint32_t>(address(nested.data()));
  commands[7] = static_cast<uint32_t>(address(nested.data()) >> 32u);
  commands[8] = 0x0f200000u | static_cast<uint32_t>(nested.size());
  commands[9] = KYTY_PM4(5, Pm4::IT_WRITE_DATA, 0);
  commands[10] = 0;
  commands[11] = static_cast<uint32_t>(address(&suffix));
  commands[12] = static_cast<uint32_t>(address(&suffix) >> 32u);
  commands[13] = 22;

  Pm4Execution execution;
  Require("Pm4WaitResume", "suspend",
          processor.Process(execution, commands) == Pm4ProcessResult::Blocked &&
              prefix == 11 && child_observation == 0 && suffix == 0,
          "blocked indirect wait did not preserve its command position");
  Require("Pm4WaitResume", "still blocked",
          processor.Process(execution, commands) == Pm4ProcessResult::Blocked &&
              !execution.MadeProgress() && suffix == 0,
          "blocked wait advanced or replayed its caller");

  label = 1;
  child[4] = 1;
  Require(
      "Pm4WaitResume", "resume",
      processor.Process(execution, commands) == Pm4ProcessResult::Complete &&
          prefix == 11 && child_observation == 0 && suffix == 22,
      "resumed indirect wait replayed a child or did not finish its parent");
  std::printf("[host]    %-32s ok\n", "Pm4WaitResume");
}

void CheckPm4MemSemaphore(RenderContext &renderer) {
  constexpr const char *name = "Pm4MemSemaphore";
  Loader::SymbolDatabase symbols;
  Libs::InitAgcDriver_1(&symbols);
  const auto *symbol = symbols.FindByNid("q4VuU-QsLOE", Loader::SymbolType::Func);
  Require(name, "async export",
          symbol != nullptr &&
              symbol->vaddr == reinterpret_cast<uint64_t>(&Gen5::AgcAcbMemSemaphore),
          "async semaphore import did not resolve to the emitter");

  CommandProcessor processor(renderer, 0x20);
  const auto execute = [&](std::span<const uint32_t> commands) {
    Pm4Execution execution;
    return processor.Process(execution, commands) == Pm4ProcessResult::Complete;
  };

  alignas(8) uint64_t counter = 0;
  const auto address = reinterpret_cast<uint64_t>(&counter);
  const auto low = static_cast<uint32_t>(address);
  const auto high = static_cast<uint32_t>(address >> 32u);
  std::array<uint32_t, 11> packet{};
  auto *const end = packet.data() + packet.size();
  CommandBufferLayout acb{packet.data(), end, packet.data(), end, nullptr, nullptr, 0};
  // A packet header in unwritten DWORDs shows the CP skips the signal's pad by its length.
  constexpr uint32_t poison = 0xc0023900u;
  const auto emit = [&](uint8_t signal_type, uint8_t op) {
    packet.fill(poison);
    acb.cursor_up = packet.data();
    return Gen5::AgcAcbMemSemaphore(reinterpret_cast<Gen5::CommandBuffer *>(&acb), &counter, 1,
                                    signal_type, op) == packet.data() &&
           acb.cursor_up == end;
  };

  Require(name, "wait stream",
          emit(0, 7) &&
              packet == decltype(packet){0xc0027900u, 0x342u, 0xc9020000u | (high & 0xffffu), low,
                                         0xc0023900u, low & ~0x7u, high, 0xe0010000u,
                                         0xc0017900u, 0x342u, 0xc9000000u} &&
              Gen5::AgcIsInternalDataPacket(packet[0], packet.data() + 1) &&
              Gen5::AgcIsInternalDataPacket(packet[8], packet.data() + 9),
          "semaphore wait differs from the native stream");
  const auto wait = packet;
  Pm4Execution waiting;
  Require(name, "empty wait",
          processor.Process(waiting, wait) == Pm4ProcessResult::Blocked &&
              processor.Process(waiting, wait) == Pm4ProcessResult::Blocked &&
              !waiting.MadeProgress() && counter == 0,
          "semaphore wait passed or advanced on a zero counter");

  Require(name, "increment stream",
          emit(0, 6) &&
              packet == decltype(packet){0xc0027900u, 0x342u, 0xc9010000u | (high & 0xffffu), low,
                                         0xc0011000u, poison, poison,
                                         0xc0023900u, low & ~0x7u, high, 0xc0010000u} &&
              Gen5::AgcIsInternalDataPacket(packet[0], packet.data() + 1) &&
              execute(packet) && counter == 1 && execute(packet) && counter == 2,
          "semaphore increment differs from the native stream or count");
  Require(name, "resume",
          processor.Process(waiting, wait) == Pm4ProcessResult::Complete && counter == 1,
          "semaphore wait did not consume one count after a signal");

  counter = 5;
  Require(name, "write",
          emit(1, 6) && packet[10] == 0xc0110000u && execute(packet) && counter == 1,
          "semaphore write signal did not set the counter to one");
  std::printf("[host]    %-32s ok\n", name);
}

void CheckPm4RewindResume(RenderContext &renderer) {
  constexpr const char *name = "Pm4RewindResume";
  Loader::SymbolDatabase symbols;
  Libs::InitAgcDriver_1(&symbols);
  const auto *emit_symbol = symbols.FindByNid("DwICrVxerkY", Loader::SymbolType::Func);
  const auto *patch_symbol = symbols.FindByNid("eWaWyFegzgQ", Loader::SymbolType::Func);
  Require(name, "async exports",
          emit_symbol != nullptr && patch_symbol != nullptr &&
              emit_symbol->vaddr == reinterpret_cast<uint64_t>(&Gen5::AgcAcbRewind) &&
              patch_symbol->vaddr ==
                  reinterpret_cast<uint64_t>(&Gen5::AgcRewindPatchSetRewindState),
          "async rewind imports did not resolve to the emitter and state patch");
  const auto async_patch = reinterpret_cast<decltype(&Gen5::AgcRewindPatchSetRewindState)>(
      patch_symbol->vaddr);

  constexpr uint32_t sentinel = 0x12345678u;
  std::array<uint32_t, 4> packet{sentinel, sentinel, sentinel, sentinel};
  CommandBufferLayout acb{packet.data(), packet.data() + packet.size(),
                          packet.data() + 1, packet.data() + 3, nullptr, nullptr, 0};
  auto *buffer = reinterpret_cast<Gen5::CommandBuffer *>(&acb);
  for (const uint8_t state : {0, 1}) {
    for (const uint8_t offload : {0, 1}) {
      acb.cursor_up = packet.data() + 1;
      Require(name, "async packet",
              Gen5::AgcAcbRewind(buffer, state, offload) == packet.data() + 1 &&
                  acb.cursor_up == packet.data() + 3 &&
                  packet[0] == sentinel && packet[3] == sentinel &&
                  packet[1] == 0xc0005900u &&
                  packet[2] == ((uint32_t{state} << 31u) | (uint32_t{offload} << 24u)),
              "async rewind packet or two-DWORD allocation differs from the native command");
    }
  }
  const auto before = packet;
  acb.cursor_up = packet.data() + 1;
  acb.reserved_dw = 1;
  Require(name, "bounded allocation",
          Gen5::AgcAcbRewind(buffer, 1, 1) == nullptr &&
              Gen5::AgcAcbRewind(nullptr, 1, 1) == nullptr &&
              acb.cursor_up == packet.data() + 1 && packet == before,
          "failed rewind allocation changed the cursor or command storage");

  // Native patchers inspect only the opcode, preserving the header and low 31 bits.
  std::array<uint32_t, 2> command{0xa5ff591fu, 0x0155aa55u};
  Require(name, "patch preserves fields",
          async_patch(command.data(), 1) == 0 && command[0] == 0xa5ff591fu &&
              command[1] == 0x8155aa55u && async_patch(command.data(), 0) == 0 &&
              command[0] == 0xa5ff591fu && command[1] == 0x0155aa55u,
          "rewind patch changed the offload bit, header, or unrelated payload bits");
  command[0] = 0xc0001000u;
  const auto invalid = command;
  Require(name, "wrong opcode",
          async_patch(command.data(), 1) == static_cast<int>(0x8a6c000cu) &&
              command == invalid,
          "rewind patch accepted or modified a packet with the wrong opcode");

  CommandProcessor processor(renderer, 0);
  for (const bool async : {false, true}) {
    for (const uint8_t offload : {0, 1}) {
      if (!async && offload != 0) {
        continue;
      }
      uint32_t suffix = 0;
      const auto address = reinterpret_cast<uint64_t>(&suffix);
      std::array<uint32_t, 7> commands{
          0, 0, KYTY_PM4(5, Pm4::IT_WRITE_DATA, 0), 0,
          static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32u), 33};
      CommandBufferLayout cb{commands.data(), commands.data() + 2,
                             commands.data(), commands.data() + 2, nullptr, nullptr, 0};
      auto *command_buffer = reinterpret_cast<Gen5::CommandBuffer *>(&cb);
      const auto *emitted = async ? Gen5::AgcAcbRewind(command_buffer, 0, offload)
                                 : Gen5::AgcDcbRewind(command_buffer, 0);
      const auto patch = async ? async_patch : &Gen5::AgcRewindPatchSetRewindState;
      Pm4Execution execution;
      Require(name, "pending",
              emitted == commands.data() &&
                  processor.Process(execution, commands) == Pm4ProcessResult::Blocked &&
                  suffix == 0,
              "pending rewind did not preserve its command position");
      Require(name, "still pending",
              processor.Process(execution, commands) == Pm4ProcessResult::Blocked &&
                  !execution.MadeProgress() && suffix == 0,
              "pending rewind advanced before its state was patched");
      Require(name, "patch and resume",
              patch(commands.data(), 1) == 0 &&
                  commands[1] == (0x80000000u | (uint32_t{offload} << 24u)) &&
                  processor.Process(execution, commands) == Pm4ProcessResult::Complete &&
                  suffix == 33,
              "patched rewind lost the offload bit or failed to resume");
    }
  }
  std::printf("[host]    %-32s ok\n", name);
}

} // namespace
} // namespace Libs::Graphics


int main(int argc, char **argv) {
  using namespace Libs::Graphics;

  std::setvbuf(stdout, nullptr, _IONBF, 0);
  // The window checks need a video device: SDL's own off-screen one where there is no display.
  if (std::getenv("DISPLAY") == nullptr && std::getenv("WAYLAND_DISPLAY") == nullptr) {
    setenv("SDL_VIDEO_DRIVER", "offscreen", 0);
  }
  EnsureConfigInitialized();

  const auto layout_checks = [] {
    CheckStorageTextureLinearUploadLayout();
    CheckStorageTextureDepthTileUploadLayout();
    CheckStandard64RenderTargetTileRoundTrip();
    CheckStorageTextureVolumeUploadLayout();
    CheckStorageTextureVolumeMipRegions();
    CheckDepthTargetFootprints();
  };
  const auto dialog_checks = [] {
    CheckErrorDialogLifecycle();
    CheckSigninDialogLifecycle();
  };

  if (argc == 2) {
    const std::string_view selector = argv[1];
    if (selector == "--system-dialog-only") {
      dialog_checks();
    } else if (selector == "--reference-clock-only") {
      CheckReferenceClockScale();
    } else if (selector == "--image-layout-only") {
      layout_checks();
    } else if (selector == "--shader-fusion-only") {
      CheckShaderFusion();
    } else if (selector == "--scheduler-only") {
      VulkanHarness().CheckSchedulerTimeline();
      VulkanHarness().CheckSchedulerQueues();
      VulkanHarness().CheckDetourWaits();
    } else if (selector == "--host-image-allocation-only") {
      VulkanHarness().CheckHostImageAllocation();
    } else if (selector == "--video-out-only") {
      VulkanHarness().CheckVideoOutHdr10ToSdr();
    } else if (selector == "--mapped-range-only") {
      VulkanHarness().CheckGpuMappedRangeLifecycle();
    } else if (selector == "--stream-buffer-only") {
      VulkanHarness().CheckStreamBufferRing();
    } else if (selector == "--gpu-tiler-only") {
      VulkanHarness().CheckGpuTilerCpuParity();
    } else if (selector == "--suspend-point-only") {
      VulkanHarness().CheckGpuSuspendPoint();
    } else if (selector == "--gpu-command-lane-only") {
      VulkanHarness vulkan;
      vulkan.CheckGpuCommandLane();
      CheckAgcSystemTable(vulkan.RuntimeRenderer());
      CheckPm4IndirectControlFlow(vulkan.RuntimeRenderer());
      CheckPm4WaitResume(vulkan.RuntimeRenderer());
      CheckPm4RewindResume(vulkan.RuntimeRenderer());
    } else if (selector == "--indirect-buffer-only") {
      VulkanHarness vulkan;
      CheckPm4IndirectControlFlow(vulkan.RuntimeRenderer());
    } else if (selector == "--reset-queue-only") {
      VulkanHarness vulkan;
      CheckPm4ResetQueue(vulkan.RuntimeRenderer());
    } else if (selector == "--predication-only") {
      VulkanHarness vulkan;
      CheckPm4Predication(vulkan.RuntimeRenderer());
    } else if (selector == "--context-state-only") {
      VulkanHarness vulkan;
      CheckPm4ContextStateOperations(vulkan.RuntimeRenderer());
    } else if (selector == "--pm4-draw-multi-only") {
      VulkanHarness vulkan;
      CheckPm4DrawIndirectMultiPacket(vulkan.RuntimeRenderer());
    } else if (selector == "--pm4-wait-only") {
      VulkanHarness vulkan;
      CheckPm4AcquireMemPackets(vulkan.RuntimeRenderer());
      CheckPm4WaitPackets(vulkan.RuntimeRenderer());
      CheckPm4WaitResume(vulkan.RuntimeRenderer());
      CheckPm4MemSemaphore(vulkan.RuntimeRenderer());
    } else if (selector == "--rewind-only") {
      VulkanHarness vulkan;
      CheckPm4RewindResume(vulkan.RuntimeRenderer());
    } else if (selector == "--device-creation-only") {
      CheckDeviceCreation();
    } else if (selector == "--flip-only") {
      CheckPm4Flip();
    } else if (selector == "--hmd2-only") {
      CheckHmd2Rounds();
      CheckHmd2();
    } else if (selector == "--flip-rate-only") {
      CheckFlipRate();
    } else {
      std::fprintf(stderr, "unknown test selector: %s\n", argv[1]);
      return 2;
    }
    return 0;
  }
  if (argc != 1) {
    std::fprintf(stderr, "unknown test selector: %s\n", argv[1]);
    return 2;
  }

  // Without a Vulkan device.
  dialog_checks();
  CheckReferenceClockScale();
  CheckVulkan13FeatureRequirements();
  CheckShaderFusion();
  CheckPm4LegacyPackets();
  layout_checks();

  {
    VulkanHarness vulkan;
    auto &renderer = vulkan.RuntimeRenderer();
    CheckAgcSystemTable(renderer);
    CheckPm4AcquireMemPackets(renderer);
    CheckPm4ResetQueue(renderer);
    CheckPm4Predication(renderer);
    CheckPm4WaitPackets(renderer);
    CheckPm4DrawIndirectMultiPacket(renderer);
    CheckPm4ContextStateOperations(renderer);
    CheckPm4IndirectControlFlow(renderer);
    CheckPm4WaitResume(renderer);
    CheckPm4MemSemaphore(renderer);
    CheckPm4RewindResume(renderer);
    vulkan.CheckSchedulerTimeline();
    vulkan.CheckSchedulerQueues();
    vulkan.CheckDetourWaits();
    vulkan.CheckHostImageAllocation();
    vulkan.CheckVideoOutHdr10ToSdr();
    vulkan.CheckGpuMappedRangeLifecycle();
    vulkan.CheckStreamBufferRing();
    vulkan.CheckGpuTilerCpuParity();
    vulkan.CheckGpuSuspendPoint();
    vulkan.CheckGpuCommandLane();
  }

  // With a window of the emulator's own.
  if (SDL_InitSubSystem(SDL_INIT_VIDEO)) {
    CheckDeviceCreation();
    CheckPm4Flip();
    CheckFlipRate();
  } else {
    std::printf("HostGpuTests: window checks skipped, no video device: %s\n",
                SDL_GetError());
  }
  CheckHmd2Rounds();
  CheckHmd2(); // (changes the configuration: last)
  std::printf("HostGpuTests: all cases passed\n");
  return 0;
}
