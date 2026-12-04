#pragma once

#include <vulkan/vulkan.h>
#include <openvr.h>

#include <cstdint>
#include <vector>

// Vulkan overlay texture: avoids SetOverlayRaw flicker. OpenVR copies on our queue during SetOverlayTexture, so one
// image suffices.
struct VkPanel {
    VkInstance inst = VK_NULL_HANDLE;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue q = VK_NULL_HANDLE;
    uint32_t qf = 0;
    VkImage img = VK_NULL_HANDLE;
    VkBuffer buf = VK_NULL_HANDLE;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    void *map = nullptr;
    bool first = true;
    bool init();
    void upload(const std::vector<unsigned char> &px, vr::VROverlayHandle_t h);

  private:
    [[nodiscard]] uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) const;
};
