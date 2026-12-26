// The texture of the small window with another player's video (coop_pip.h). The pictures come at the video's rate, each
// into the next part of one upload buffer; the copy is recorded before the overlay's pass begins (gfx_present.c), as no
// copy may be inside one. Made when a window first shows and freed when none has for a while (ui/coop_menu.cpp).
#include <string.h>

#include "vk.h"

#include "coop_pip.h"
#include "line_hooks.h"
#include "vk_line_hooks.h"

enum { PARTS = 6, BYTES = PIP_W * PIP_H * 4 };   // PARTS: more than the presents under way at once (gfx_present.c has 4)

static struct {
    VkImage img;
    VmaAllocation img_mem, buf_mem;
    VkImageView view;
    VkSampler sampler;
    VkBuffer buf;
    uint8_t *map;
    int part, filled;     // filled: the image has had a picture (or black)
    uint32_t seen;
} T;

void coop_pip_vk_down(void) {
    VkCtx *c = vk_ctx();
    if (!c) return;
    if (T.sampler) vkDestroySampler(c->device, T.sampler, NULL);
    if (T.view) vkDestroyImageView(c->device, T.view, NULL);
    if (T.img) vmaDestroyImage(c->vma, T.img, T.img_mem);
    if (T.buf) vmaDestroyBuffer(c->vma, T.buf, T.buf_mem);
    memset(&T, 0, sizeof T);
}

VkImageView coop_pip_vk_up(VkSampler *sampler) {
    VkCtx *c = vk_ctx();
    if (!c) return VK_NULL_HANDLE;
    if (!T.sampler) {
        VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                                .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {PIP_W, PIP_H, 1}, .mipLevels = 1, .arrayLayers = 1,
                                .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ia = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (VkDeviceSize)PARTS * BYTES,
                                 .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
        VmaAllocationCreateInfo ba = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR,
                                  .minFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        if (vmaCreateImage(c->vma, &ii, &ia, &T.img, &T.img_mem, NULL) != VK_SUCCESS) return T.img = VK_NULL_HANDLE, coop_pip_vk_down(), VK_NULL_HANDLE;
        if (vmaCreateBuffer(c->vma, &bi, &ba, &T.buf, &T.buf_mem, &info) != VK_SUCCESS) return T.buf = VK_NULL_HANDLE, coop_pip_vk_down(), VK_NULL_HANDLE;
        T.map = info.pMappedData;
        VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = T.img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                    .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        if (vkCreateImageView(c->device, &vi, NULL, &T.view) != VK_SUCCESS) return T.view = VK_NULL_HANDLE, coop_pip_vk_down(), VK_NULL_HANDLE;
        if (vkCreateSampler(c->device, &si, NULL, &T.sampler) != VK_SUCCESS) return T.sampler = VK_NULL_HANDLE, coop_pip_vk_down(), VK_NULL_HANDLE;
    }
    *sampler = T.sampler;
    return T.view;
}

static void to_layout(VkCommandBuffer cb, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 s0, VkAccessFlags2 a0,
                      VkPipelineStageFlags2 s1, VkAccessFlags2 a1) {
    VkImageMemoryBarrier2 b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = s0, .srcAccessMask = a0,
                               .dstStageMask = s1, .dstAccessMask = a1, .oldLayout = from, .newLayout = to,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .image = T.img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo d = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cb, &d);
}

void coop_menu_overlay_record(VkCommandBuffer cb) {
    if (!T.sampler) return;
    int fresh = coop_pip_picture(&T.seen, T.map + (size_t)T.part * BYTES);
    if (!fresh && T.filled) return;
    // Presents before this one read the picture that is replaced here: their fragment shaders come first
    to_layout(cb, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
              VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if (fresh) {
        vmaFlushAllocation(vk_ctx()->vma, T.buf_mem, (VkDeviceSize)T.part * BYTES, BYTES);
        VkBufferImageCopy r = {.bufferOffset = (VkDeviceSize)T.part * BYTES,
                               .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {PIP_W, PIP_H, 1}};
        vkCmdCopyBufferToImage(cb, T.buf, T.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
        T.part = (T.part + 1) % PARTS;
    } else {   // the player stopped between the layout of the window and here
        VkClearColorValue black = {.float32 = {0, 0, 0, 1}};
        VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb, T.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
    }
    T.filled = 1;
    to_layout(cb, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
              VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}
