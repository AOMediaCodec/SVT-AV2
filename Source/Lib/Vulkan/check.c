#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include "compute_sad_c.h"
#include "build/sad.h"

#define VK_CHECK(call)                                      \
    do {                                                    \
        VkResult r_ = (call);                               \
        if (r_ != VK_SUCCESS) {                             \
            fprintf(stderr, "%s failed (%d)\n", #call, r_); \
            exit(1);                                        \
        }                                                   \
    } while (0)

typedef struct {
    uint32_t src, ref, ss, rs, raw, w, h, nx, ny, sad, x, y;
} Search;

_Static_assert(sizeof(Search) == 48, "shader ABI");

enum { COUNT = 48, PLANE = 96 * 96, SIZE_BYTES = COUNT * (sizeof(Search) + 2 * PLANE) };

static void prepare(Search* jobs) {
    uint8_t* bytes = (uint8_t*)jobs;
    uint32_t seed  = 17;
    for (unsigned i = 0; i < COUNT; i++) {
        unsigned src = COUNT * sizeof(Search) + 2 * i * PLANE + 1, ref = src + PLANE + 2;
        unsigned step = 1 + (i / 3) % 2, w = 16u << (i % 3);
        jobs[i] = (Search){.src = src,
                           .ref = ref,
                           .ss  = 91 * step,
                           .rs  = 93 * step,
                           .raw = 93,
                           .w   = w,
                           .h   = w / step,
                           .nx  = i < 6 ? 1 : 17,
                           .ny  = i < 6 ? 1 : 9};
        for (unsigned j = 0; j < PLANE - 4; j++) {
            seed           = 1664525u * seed + 1013904223u;
            bytes[src + j] = i < 12 ? 0 : seed >> 24;
            bytes[ref + j] = i < 6 ? 255 : i < 12 ? 0 : seed >> 16;
        }
    }
}

static int verify(Search* jobs) {
    uint8_t* bytes = (uint8_t*)jobs;
    for (unsigned i = 0; i < COUNT; i++) {
        Search   p = jobs[i];
        uint64_t sad;
        int16_t  x = 0, y = 0;
        svt_sad_loop_kernel_c(bytes + p.src, p.ss, bytes + p.ref, p.rs, p.h, p.w, &sad, &x, &y, p.raw, 0, p.nx, p.ny);
        if (p.sad != sad || p.x != (unsigned)x || p.y != (unsigned)y) {
            fprintf(stderr, "job %u got %u (%u,%u), expected %u (%d,%d)\n", i, p.sad, p.x, p.y, (unsigned)sad, x, y);
            return 1;
        }
    }
    printf("%d searches matched SVT scalar SAD and coordinates\n", COUNT);
    return 0;
}

int main(void) {
    VkInstance           instance;
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    VK_CHECK(vkCreateInstance(&ci, NULL, &instance));
    uint32_t n = 0;
    VK_CHECK(vkEnumeratePhysicalDevices(instance, &n, NULL));
    if (!n) {
        return 1;
    }
    VkPhysicalDevice devices[n];
    VK_CHECK(vkEnumeratePhysicalDevices(instance, &n, devices));
    VkPhysicalDevice           gpu = devices[0];
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu, &props);
    puts(props.deviceName);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, NULL);
    VkQueueFamilyProperties families[n];
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, families);
    unsigned family = 0;
    while (family < n && !(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
        family++;
    }
    if (family == n) {
        return 1;
    }
    float                   priority = 1;
    VkDeviceQueueCreateInfo qi       = {.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                        .queueFamilyIndex = family,
                                        .queueCount       = 1,
                                        .pQueuePriorities = &priority};
    VkDeviceCreateInfo      di       = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi};
    VkDevice dev;
    VK_CHECK(vkCreateDevice(gpu, &di, NULL, &dev));
    VkQueue queue;
    vkGetDeviceQueue(dev, family, 0, &queue);

    VkBuffer           buf;
    VkBufferCreateInfo bi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = SIZE_BYTES, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VK_CHECK(vkCreateBuffer(dev, &bi, NULL, &buf));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev, buf, &req);
    VkPhysicalDeviceMemoryProperties mem;
    vkGetPhysicalDeviceMemoryProperties(gpu, &mem);
    unsigned flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    unsigned t     = 0;
    for (; t < mem.memoryTypeCount; t++) {
        if ((req.memoryTypeBits & (1u << t)) && (mem.memoryTypes[t].propertyFlags & flags) == flags) {
            break;
        }
    }
    if (t == mem.memoryTypeCount) {
        return 1;
    }
    VkMemoryAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = t};
    VkDeviceMemory allocation;
    VK_CHECK(vkAllocateMemory(dev, &ai, NULL, &allocation));
    VK_CHECK(vkBindBufferMemory(dev, buf, allocation, 0));
    void* mapped;
    VK_CHECK(vkMapMemory(dev, allocation, 0, SIZE_BYTES, 0, &mapped));
    prepare(mapped);

    VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li   = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &binding};
    VkDescriptorSetLayout layout;
    VK_CHECK(vkCreateDescriptorSetLayout(dev, &li, NULL, &layout));
    VkDescriptorPoolSize       ps = {binding.descriptorType, 1};
    VkDescriptorPoolCreateInfo pi = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps};
    VkDescriptorPool pool;
    VK_CHECK(vkCreateDescriptorPool(dev, &pi, NULL, &pool));
    VkDescriptorSetAllocateInfo si = {.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                      .descriptorPool     = pool,
                                      .descriptorSetCount = 1,
                                      .pSetLayouts        = &layout};
    VkDescriptorSet             set;
    VK_CHECK(vkAllocateDescriptorSets(dev, &si, &set));
    VkDescriptorBufferInfo info  = {buf, 0, SIZE_BYTES};
    VkWriteDescriptorSet   write = {.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                    .dstSet          = set,
                                    .descriptorCount = 1,
                                    .descriptorType  = binding.descriptorType,
                                    .pBufferInfo     = &info};
    vkUpdateDescriptorSets(dev, 1, &write, 0, NULL);

    VkShaderModuleCreateInfo shader = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(sad_spv), .pCode = sad_spv};
    VkShaderModule module;
    VK_CHECK(vkCreateShaderModule(dev, &shader, NULL, &module));
    VkPipelineLayoutCreateInfo pli = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &layout};
    VkPipelineLayout pl;
    VK_CHECK(vkCreatePipelineLayout(dev, &pli, NULL, &pl));
    VkComputePipelineCreateInfo pipeline_info = {.sType  = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                                 .layout = pl,
                                                 .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                           .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                           .module = module,
                                                           .pName  = "main"}};
    VkPipeline                  pipeline;
    VK_CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline));

    VkCommandPoolCreateInfo cp = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family};
    VkCommandPool           commands;
    VK_CHECK(vkCreateCommandPool(dev, &cp, NULL, &commands));
    VkCommandBufferAllocateInfo ca = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = commands, .commandBufferCount = 1};
    VkCommandBuffer cmd;
    VK_CHECK(vkAllocateCommandBuffers(dev, &ca, &cmd));
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VK_CHECK(vkBeginCommandBuffer(cmd, &begin));
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &set, 0, NULL);
    vkCmdDispatch(cmd, COUNT, 1, 1);
    VkMemoryBarrier barrier = {.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                               .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(
        cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
    VK_CHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    VK_CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    VK_CHECK(vkQueueWaitIdle(queue));
    int result = verify(mapped);
    vkDestroyCommandPool(dev, commands, NULL);
    vkDestroyPipeline(dev, pipeline, NULL);
    vkDestroyPipelineLayout(dev, pl, NULL);
    vkDestroyShaderModule(dev, module, NULL);
    vkDestroyDescriptorPool(dev, pool, NULL);
    vkDestroyDescriptorSetLayout(dev, layout, NULL);
    vkUnmapMemory(dev, allocation);
    vkDestroyBuffer(dev, buf, NULL);
    vkFreeMemory(dev, allocation, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(instance, NULL);
    return result;
}
