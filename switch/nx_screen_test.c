// The screen's own test (env.txt's NVRS_SWITCH_SCREEN_TEST=1), run by nx_switch.c before the game:
// the smallest Vulkan program that shows something, as nfsu2x's vktest, on the same NVK and the
// same window (libnx's default) the game draws into through wgpu, then everything taken down and
// the game started as usual. Four phases of 2 s, each on a swap chain of its own and a colour of
// its own, each one way of filling the frame, so what the screen shows says which way reaches it:
//
//   1. red to purple  a transfer clear (vkCmdClearColorImage), usage colour + transfer: vktest's
//   2. green          a dynamic rendering clear (vkCmdBeginRendering), usage colour only: wgpu's
//                     (vendor/wgpu-hal's dynamic_rendering.rs on Vulkan 1.3)
//   3. blue           a dynamic rendering clear, usage colour + transfer
//   4. yellow         a render pass clear (vkCmdBeginRenderPass), usage colour only
//
// The first run (one phase, vktest's) showed its colours and then the game's frames black: the
// fault is in how wgpu's frames are made, not in NVK, the window or the system's layer.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <switch.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_vi.h>

#define LOG(...) (fprintf(stderr, "switch: screen test: " __VA_ARGS__), fputc('\n', stderr))
#define CK(x)                                                                                                     \
    do {                                                                                                          \
        VkResult r_ = (x);                                                                                        \
        if (r_ != VK_SUCCESS) {                                                                                   \
            LOG("%s failed: %d", #x, r_);                                                                         \
            ok = false;                                                                                           \
            goto out;                                                                                             \
        }                                                                                                         \
    } while (0)

enum Fill { TRANSFER, DYNAMIC_RENDERING, RENDER_PASS };

typedef struct {
    const char *name;
    enum Fill fill;
    bool transfer_usage;
    float colour[3];
} Phase;

static const Phase phases[] = {
    {"1 red to purple: transfer clear, usage colour + transfer", TRANSFER, true, {1.0f, 0.1f, 0.1f}},
    {"2 green: dynamic rendering clear, usage colour only (wgpu's)", DYNAMIC_RENDERING, false, {0.1f, 0.9f, 0.1f}},
    {"3 blue: dynamic rendering clear, usage colour + transfer", DYNAMIC_RENDERING, true, {0.1f, 0.2f, 1.0f}},
    {"4 yellow: render pass clear, usage colour only", RENDER_PASS, false, {1.0f, 0.9f, 0.0f}},
};

typedef struct {
    VkPhysicalDevice pd;
    VkDevice dev;
    VkQueue q;
    VkSurfaceKHR surf;
    VkFormat format;
    VkColorSpaceKHR space;
    VkSurfaceCapabilitiesKHR caps;
} Ctx;

// One phase: its own swap chain, 2 s of frames; false when a step failed (the test stops).
static bool run_phase(Ctx *c, const Phase *ph) {
    bool ok = true;
    VkDevice dev = c->dev;
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkSemaphore acq = VK_NULL_HANDLE, done = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkRenderPass rp = VK_NULL_HANDLE;
    VkImageView views[8] = {0};
    VkFramebuffer fbs[8] = {0};
    uint32_t ni = 8;
    VkImage imgs[8];
    LOG("phase %s", ph->name);

    VkSwapchainCreateInfoKHR swci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    swci.surface = c->surf;
    swci.minImageCount = c->caps.minImageCount < 2 ? 2 : c->caps.minImageCount;
    swci.imageFormat = c->format;
    swci.imageColorSpace = c->space;
    swci.imageExtent = (VkExtent2D){1280, 720};
    swci.imageArrayLayers = 1;
    swci.imageUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (ph->transfer_usage ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0);
    swci.preTransform = c->caps.currentTransform;
    swci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    swci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    swci.clipped = VK_TRUE;
    CK(vkCreateSwapchainKHR(dev, &swci, NULL, &sc));
    CK(vkGetSwapchainImagesKHR(dev, sc, &ni, imgs));

    if (ph->fill != TRANSFER) {
        for (uint32_t i = 0; i < ni; ++i) {
            VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = imgs[i];
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = c->format;
            vci.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            CK(vkCreateImageView(dev, &vci, NULL, &views[i]));
        }
    }
    if (ph->fill == RENDER_PASS) {
        VkAttachmentDescription att = {0, c->format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
                                       VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                       VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED,
                                       VK_IMAGE_LAYOUT_PRESENT_SRC_KHR};
        VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub = {0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &ref, NULL, NULL, 0, NULL};
        VkSubpassDependency dep = {VK_SUBPASS_EXTERNAL,
                                   0,
                                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                   0,
                                   VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                   0};
        VkRenderPassCreateInfo rpci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &att, 1, &sub, 1, &dep};
        CK(vkCreateRenderPass(dev, &rpci, NULL, &rp));
        for (uint32_t i = 0; i < ni; ++i) {
            VkFramebufferCreateInfo fci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rp, 1, &views[i],
                                           1280, 720, 1};
            CK(vkCreateFramebuffer(dev, &fci, NULL, &fbs[i]));
        }
    }

    VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL,
                                    VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0};
    CK(vkCreateCommandPool(dev, &cpci, NULL, &pool));
    VkCommandBuffer cb;
    VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
                                        VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    CK(vkAllocateCommandBuffers(dev, &cbai, &cb));
    VkSemaphoreCreateInfo semci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    CK(vkCreateSemaphore(dev, &semci, NULL, &acq));
    CK(vkCreateSemaphore(dev, &semci, NULL, &done));
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    CK(vkCreateFence(dev, &fci, NULL, &fence));

    u64 t0 = armGetSystemTick();
    int frames = 0;
    VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    while (appletMainLoop() && armTicksToNs(armGetSystemTick() - t0) < 2000000000ull) {
        uint32_t idx;
        CK(vkAcquireNextImageKHR(dev, sc, 2000000000ull, acq, VK_NULL_HANDLE, &idx));
        vkResetCommandBuffer(cb, 0);
        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                       VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        vkBeginCommandBuffer(cb, &bi);
        // Phase 1 cycles towards purple; the others hold their colour (a black screen is no colour).
        float t = ph->fill == TRANSFER ? (frames % 120) / 120.0f : 0.0f;
        VkClearValue clear = {.color = {{ph->colour[0] * (1.0f - t), ph->colour[1], ph->colour[2] + t, 1.0f}}};
        VkPipelineStageFlags ws;
        if (ph->fill == TRANSFER) {
            VkImageMemoryBarrier b1 = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                                       VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, imgs[idx], rg};
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
                                 NULL, 1, &b1);
            vkCmdClearColorImage(cb, imgs[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear.color, 1, &rg);
            VkImageMemoryBarrier b2 = b1;
            b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b2.dstAccessMask = 0;
            b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b2.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL,
                                 0, NULL, 1, &b2);
            ws = VK_PIPELINE_STAGE_TRANSFER_BIT;
        } else if (ph->fill == DYNAMIC_RENDERING) {
            VkImageMemoryBarrier b1 = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0,
                                       VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                                       VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
                                       VK_QUEUE_FAMILY_IGNORED, imgs[idx], rg};
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
            VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            ca.imageView = views[idx];
            ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            ca.clearValue = clear;
            VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = (VkRect2D){{0, 0}, {1280, 720}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &ca;
            vkCmdBeginRendering(cb, &ri);
            vkCmdEndRendering(cb);
            VkImageMemoryBarrier b2 = b1;
            b2.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            b2.dstAccessMask = 0;
            b2.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            b2.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b2);
            ws = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        } else {
            VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fbs[idx],
                                         {{0, 0}, {1280, 720}}, 1, &clear};
            vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
            vkCmdEndRenderPass(cb);
            ws = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        }
        vkEndCommandBuffer(cb);
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 1, &acq, &ws, 1, &cb, 1, &done};
        CK(vkQueueSubmit(c->q, 1, &si, fence));
        VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &done, 1, &sc, &idx, NULL};
        CK(vkQueuePresentKHR(c->q, &pi));
        CK(vkWaitForFences(dev, 1, &fence, VK_TRUE, 2000000000ull));
        vkResetFences(dev, 1, &fence);
        ++frames;
    }
    LOG("phase %c: %d frames presented, %u images", ph->name[0], frames, ni);

out:
    vkDeviceWaitIdle(dev);
    for (uint32_t i = 0; i < 8; ++i) {
        if (fbs[i])
            vkDestroyFramebuffer(dev, fbs[i], NULL);
        if (views[i])
            vkDestroyImageView(dev, views[i], NULL);
    }
    if (rp)
        vkDestroyRenderPass(dev, rp, NULL);
    if (fence)
        vkDestroyFence(dev, fence, NULL);
    if (done)
        vkDestroySemaphore(dev, done, NULL);
    if (acq)
        vkDestroySemaphore(dev, acq, NULL);
    if (pool)
        vkDestroyCommandPool(dev, pool, NULL);
    if (sc)
        vkDestroySwapchainKHR(dev, sc, NULL);
    return ok;
}

void nx_screen_test(void) {
    bool ok = true;
    VkInstance inst = VK_NULL_HANDLE;
    Ctx c = {0};
    LOG("start: four phases of 2 s, each a colour of its own (red to purple, green, blue, yellow)");

    const char *iext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_NN_VI_SURFACE_EXTENSION_NAME};
    VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "nv-rs screen test", 1, "nv-rs", 1,
                            VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &ai, 0, NULL, 2, iext};
    CK(vkCreateInstance(&ici, NULL, &inst));
    uint32_t n = 1;
    CK(vkEnumeratePhysicalDevices(inst, &n, &c.pd));

    NWindow *win = nwindowGetDefault();
    u32 dim_rc = nwindowSetDimensions(win, 1280, 720);
    u32 w = 0, h = 0;
    nwindowGetDimensions(win, &w, &h);
    LOG("window %p valid %d, dimensions set (0x%X), now %ux%u", (void *)win, nwindowIsValid(win), dim_rc, w, h);
    VkViSurfaceCreateInfoNN sci = {VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN, NULL, 0, win};
    CK(vkCreateViSurfaceNN(inst, &sci, NULL, &c.surf));

    // Vulkan 1.3's dynamic rendering, as wgpu's device has it on.
    VkPhysicalDeviceVulkan13Features v13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    v13.dynamicRendering = VK_TRUE;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio};
    const char *dext[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &v13, 0, 1, &qci, 0, NULL, 1, dext, NULL};
    CK(vkCreateDevice(c.pd, &dci, NULL, &c.dev));
    vkGetDeviceQueue(c.dev, 0, 0, &c.q);

    CK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c.pd, c.surf, &c.caps));
    uint32_t nf = 8;
    VkSurfaceFormatKHR fmts[8];
    CK(vkGetPhysicalDeviceSurfaceFormatsKHR(c.pd, c.surf, &nf, fmts));
    c.format = fmts[0].format;
    c.space = fmts[0].colorSpace;
    LOG("surface %ux%u, %u formats, the first %d, images %u..%u, usages 0x%X", c.caps.currentExtent.width,
        c.caps.currentExtent.height, nf, fmts[0].format, c.caps.minImageCount, c.caps.maxImageCount,
        c.caps.supportedUsageFlags);

    for (size_t i = 0; i < sizeof phases / sizeof phases[0]; ++i)
        if (!run_phase(&c, &phases[i]))
            break;

out:
    if (c.dev) {
        vkDeviceWaitIdle(c.dev);
        vkDestroyDevice(c.dev, NULL);
    }
    if (c.surf)
        vkDestroySurfaceKHR(inst, c.surf, NULL);
    if (inst)
        vkDestroyInstance(inst, NULL);
    LOG("done%s, the game starts", ok ? "" : " (stopped by a failed step)");
}
