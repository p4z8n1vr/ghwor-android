#include <SDL3/SDL.h>
#if GHWOR_RECOMP
#include "ghwor_android.h"
#endif
#include <vulkan/vulkan.h>
#include <SDL3/SDL_vulkan.h>
#include <android/log.h>
#include <rex/memory/virtual_memory.h>
#include <rex/platform/thread.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

int RunGuestProbe(SDL_Window* window, const std::filesystem::path& game_iso);

namespace {
constexpr const char* kTag = "GHWOR";
constexpr const char* kRuntimeSuccess =
#if GHWOR_RECOMP
    "GHWoR ARM64 function registration and record reads passed. The game was not started.\n\n"
#endif
    "Native recompiled PPC homebrew title launch, kernel imports, normal exit and runtime regression tests passed.";
void log(const char* value) { __android_log_print(ANDROID_LOG_INFO, kTag, "%s", value); }
void check(bool ok, const char* where) {
    if (!ok) throw std::runtime_error(where);
}
void vkcheck(VkResult r, const char* where) {
    if (r != VK_SUCCESS) {
        throw std::runtime_error(std::string(where) + " (VkResult=" + std::to_string(r) + ")");
    }
}

struct Probe {
    SDL_Window* window = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE;
    VkSemaphore finished = VK_NULL_HANDLE;

    void release_vulkan() {
        if (device) {
            vkDeviceWaitIdle(device);
            if (finished) vkDestroySemaphore(device, finished, nullptr);
            if (acquired) vkDestroySemaphore(device, acquired, nullptr);
            if (pool) vkDestroyCommandPool(device, pool, nullptr);
            if (framebuffer) vkDestroyFramebuffer(device, framebuffer, nullptr);
            if (pass) vkDestroyRenderPass(device, pass, nullptr);
            if (view) vkDestroyImageView(device, view, nullptr);
            if (swapchain) vkDestroySwapchainKHR(device, swapchain, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (surface) SDL_Vulkan_DestroySurface(instance, surface, nullptr);
        if (instance) vkDestroyInstance(instance, nullptr);
        instance = VK_NULL_HANDLE;
        surface = VK_NULL_HANDLE;
        device = VK_NULL_HANDLE;
        swapchain = VK_NULL_HANDLE;
        view = VK_NULL_HANDLE;
        pass = VK_NULL_HANDLE;
        framebuffer = VK_NULL_HANDLE;
        pool = VK_NULL_HANDLE;
        acquired = VK_NULL_HANDLE;
        finished = VK_NULL_HANDLE;
    }

    ~Probe() {
        release_vulkan();
        if (window) SDL_DestroyWindow(window);
    }

    void open() {
        window = SDL_CreateWindow("GHWoR", 1280, 720,
                                  SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
        check(window != nullptr, SDL_GetError());
        log("PASS SDL window");
    }

    void present() {
        Uint32 extension_count = 0;
        const char* const* extensions = SDL_Vulkan_GetInstanceExtensions(&extension_count);
        check(extensions != nullptr && extension_count, SDL_GetError());
        VkApplicationInfo application{};
        application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        application.pApplicationName = "ReXGlue runtime test";
        application.apiVersion = VK_API_VERSION_1_0;
        VkInstanceCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ci.pApplicationInfo = &application;
        ci.enabledExtensionCount = extension_count;
        ci.ppEnabledExtensionNames = extensions;
        vkcheck(vkCreateInstance(&ci, nullptr, &instance), "vkCreateInstance");
        check(SDL_Vulkan_CreateSurface(window, instance, nullptr, &surface), SDL_GetError());
        log("PASS Vulkan surface");

        uint32_t count = 0;
        vkcheck(vkEnumeratePhysicalDevices(instance, &count, nullptr), "enumerate devices");
        check(count != 0, "no Vulkan physical device");
        std::vector<VkPhysicalDevice> devices(count);
        vkcheck(vkEnumeratePhysicalDevices(instance, &count, devices.data()), "enumerate devices");
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        uint32_t family = 0;
        for (auto candidate : devices) {
            uint32_t family_count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &family_count, nullptr);
            std::vector<VkQueueFamilyProperties> properties(family_count);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &family_count, properties.data());
            for (uint32_t i = 0; i < family_count; ++i) {
                VkBool32 supported = VK_FALSE;
                vkcheck(vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface, &supported),
                        "surface support");
                if (supported && (properties[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                    physical = candidate;
                    family = i;
                    break;
                }
            }
            if (physical) break;
        }
        check(physical != VK_NULL_HANDLE, "no graphics/present queue");
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(physical, &properties);
        __android_log_print(ANDROID_LOG_INFO, kTag, "GPU: %s", properties.deviceName);

        const float priority = 1.0f;
        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = family;
        qci.queueCount = 1;
        qci.pQueuePriorities = &priority;
        const char* swap_extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = 1;
        dci.ppEnabledExtensionNames = &swap_extension;
        vkcheck(vkCreateDevice(physical, &dci, nullptr, &device), "vkCreateDevice");
        VkQueue queue = VK_NULL_HANDLE;
        vkGetDeviceQueue(device, family, 0, &queue);

        VkSurfaceCapabilitiesKHR caps{};
        vkcheck(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps), "surface caps");
        uint32_t format_count = 0;
        vkcheck(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &format_count, nullptr),
                "surface formats");
        check(format_count != 0, "no surface formats");
        std::vector<VkSurfaceFormatKHR> formats(format_count);
        vkcheck(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &format_count, formats.data()),
                "surface formats");
        VkSurfaceFormatKHR format = formats.front();
        if (format.format == VK_FORMAT_UNDEFINED) format.format = VK_FORMAT_R8G8B8A8_UNORM;
        VkExtent2D extent = caps.currentExtent;
        if (extent.width == std::numeric_limits<uint32_t>::max()) {
            int w = 0, h = 0;
            check(SDL_GetWindowSizeInPixels(window, &w, &h), SDL_GetError());
            check(w > 0 && h > 0, "invalid window size");
            extent.width = std::clamp(static_cast<uint32_t>(w), caps.minImageExtent.width,
                                      caps.maxImageExtent.width);
            extent.height = std::clamp(static_cast<uint32_t>(h), caps.minImageExtent.height,
                                       caps.maxImageExtent.height);
        }
        check(extent.width && extent.height, "empty surface");
        check(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
              "surface lacks color attachment");
        VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        for (auto flag : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
                          VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                          VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
                          VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR}) {
            if (caps.supportedCompositeAlpha & flag) { alpha = flag; break; }
        }
        VkSwapchainCreateInfoKHR sci{};
        sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        sci.surface = surface;
        sci.minImageCount = caps.minImageCount + 1;
        if (caps.maxImageCount) sci.minImageCount = std::min(sci.minImageCount, caps.maxImageCount);
        sci.imageFormat = format.format;
        sci.imageColorSpace = format.colorSpace;
        sci.imageExtent = extent;
        sci.imageArrayLayers = 1;
        sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        sci.preTransform = caps.currentTransform;
        sci.compositeAlpha = alpha;
        sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        sci.clipped = VK_TRUE;
        vkcheck(vkCreateSwapchainKHR(device, &sci, nullptr, &swapchain), "create swapchain");
        uint32_t image_count = 0;
        vkcheck(vkGetSwapchainImagesKHR(device, swapchain, &image_count, nullptr), "swapchain images");
        std::vector<VkImage> images(image_count);
        vkcheck(vkGetSwapchainImagesKHR(device, swapchain, &image_count, images.data()), "swapchain images");

        VkSemaphoreCreateInfo sem{};
        sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        vkcheck(vkCreateSemaphore(device, &sem, nullptr, &acquired), "acquire semaphore");
        vkcheck(vkCreateSemaphore(device, &sem, nullptr, &finished), "present semaphore");
        uint32_t image_index = 0;
        VkResult acquire = vkAcquireNextImageKHR(device, swapchain, 3000000000ULL,
                                                  acquired, VK_NULL_HANDLE, &image_index);
        if (acquire != VK_SUBOPTIMAL_KHR) vkcheck(acquire, "acquire image");
        VkImageViewCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image = images.at(image_index);
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format.format;
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        vi.subresourceRange.levelCount = 1;
        vi.subresourceRange.layerCount = 1;
        vkcheck(vkCreateImageView(device, &vi, nullptr, &view), "image view");

        VkAttachmentDescription attachment{};
        attachment.format = format.format;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &ref;
        VkSubpassDependency dependency{};
        dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
        dependency.dstSubpass = 0;
        dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        VkRenderPassCreateInfo rp{};
        rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rp.attachmentCount = 1;
        rp.pAttachments = &attachment;
        rp.subpassCount = 1;
        rp.pSubpasses = &subpass;
        rp.dependencyCount = 1;
        rp.pDependencies = &dependency;
        vkcheck(vkCreateRenderPass(device, &rp, nullptr, &pass), "render pass");
        VkFramebufferCreateInfo fb{};
        fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fb.renderPass = pass;
        fb.attachmentCount = 1;
        fb.pAttachments = &view;
        fb.width = extent.width;
        fb.height = extent.height;
        fb.layers = 1;
        vkcheck(vkCreateFramebuffer(device, &fb, nullptr, &framebuffer), "framebuffer");
        VkCommandPoolCreateInfo cp{};
        cp.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cp.queueFamilyIndex = family;
        vkcheck(vkCreateCommandPool(device, &cp, nullptr, &pool), "command pool");
        VkCommandBufferAllocateInfo ca{};
        ca.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        ca.commandPool = pool;
        ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ca.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkcheck(vkAllocateCommandBuffers(device, &ca, &cmd), "command buffer");
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkcheck(vkBeginCommandBuffer(cmd, &begin), "begin command");
        VkClearValue color{};
        color.color = {{0.025f, 0.22f, 0.16f, 1.0f}};
        VkRenderPassBeginInfo render{};
        render.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        render.renderPass = pass;
        render.framebuffer = framebuffer;
        render.renderArea.extent = extent;
        render.clearValueCount = 1;
        render.pClearValues = &color;
        vkCmdBeginRenderPass(cmd, &render, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdEndRenderPass(cmd);
        vkcheck(vkEndCommandBuffer(cmd), "end command");
        const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &acquired;
        submit.pWaitDstStageMask = &stage;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &finished;
        vkcheck(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "queue submit");
        VkPresentInfoKHR present{};
        present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &finished;
        present.swapchainCount = 1;
        present.pSwapchains = &swapchain;
        present.pImageIndices = &image_index;
        VkResult result = vkQueuePresentKHR(queue, &present);
        if (result != VK_SUBOPTIMAL_KHR) vkcheck(result, "queue present");
        vkcheck(vkQueueWaitIdle(queue), "queue wait");
        log("PASS Vulkan frame presentation");
    }
};
void RunHost(Probe& probe) {
    probe.open();
#if GHWOR_RECOMP
    auto disc = SelectGhworDisc(probe.window);
    if (!disc) return;
    if (!disc->path.empty()) {
        SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
        RunGuestProbe(probe.window, disc->path);
        return;
    }
#endif
    probe.present();
    SDL_AudioSpec spec{};
    spec.freq = 48000;
    spec.channels = 2;
    spec.format = SDL_AUDIO_F32;
    auto audio = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec);
    check(audio != 0, SDL_GetError());
    SDL_CloseAudioDevice(audio);
    log("PASS SDL audio device");
    // Do not attach two Vulkan swapchains to the same Android window.
    probe.release_vulkan();
    const int mode = RunGuestProbe(probe.window, {});
    log("ALL PASS Android APK runtime probe");
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION,
        mode == 2 ? "Homebrew ISO" : mode == 1 ? "ISO diagnostic" : "Runtime test",
        mode == 2 ? "Original recompiled homebrew booted directly from ISO and exited normally."
                  : mode == 1 ? "GDFX mount, filesystem, XEX header and read-only streaming passed."
                              : kRuntimeSuccess, probe.window);
}
} // namespace

extern "C" __attribute__((visibility("default"))) int SDL_main(int, char**) {
    log("START Android runtime host");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "SDL_Init: %s", SDL_GetError());
        return 1;
    }
    rex::platform::AndroidInitialize();
    rex::memory::AndroidInitialize();
    int result = 0;
    {
        Probe probe;
        try {
            RunHost(probe);
        } catch (const std::exception& error) {
            __android_log_print(ANDROID_LOG_ERROR, kTag, "FAIL %s", error.what());
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "GHWoR",
                                     error.what(), probe.window);
            result = 1;
        }
    }
    rex::memory::AndroidShutdown();
    rex::platform::AndroidShutdown();
    SDL_Quit();
    return result;
}
