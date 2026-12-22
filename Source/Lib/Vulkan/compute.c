#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include "compute.h"
#include "sad_spv.h"

#define VK_CHECK(call)                                      \
    do {                                                    \
        VkResult r_ = (call);                               \
        if (r_ != VK_SUCCESS) {                             \
            fprintf(stderr, "%s failed (%d)\n", #call, r_); \
            goto fail;                                      \
        }                                                   \
    } while (0)

struct SvtCompute {
    VkInstance            instance;
    VkDevice              dev;
    VkQueue               queue;
    VkBuffer              buf;
    VkDeviceMemory        allocation;
    void*                 mapped;
    VkDescriptorSetLayout layout;
    VkDescriptorPool      pool;
    VkDescriptorSet       set;
    VkShaderModule        module;
    VkPipelineLayout      pl;
    VkPipeline            pipeline;
    VkCommandPool         commands;
    VkCommandBuffer       cmd;
};

SvtCompute* svt_compute_create(void) {
    SvtCompute* ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        return NULL;
    }
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    VK_CHECK(vkCreateInstance(&ci, NULL, &ctx->instance));
    uint32_t n = 0;
    VK_CHECK(vkEnumeratePhysicalDevices(ctx->instance, &n, NULL));
    if (!n) {
        goto fail;
    }
    VkPhysicalDevice devices[32];
    if (n > 32) {
        goto fail;
    }
    VK_CHECK(vkEnumeratePhysicalDevices(ctx->instance, &n, devices));
    VkPhysicalDevice           gpu = devices[0];
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu, &props);

    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, NULL);
    VkQueueFamilyProperties families[64];
    if (n > 64) {
        goto fail;
    }
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, families);
    unsigned family = 0;
    while (family < n && !(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
        family++;
    }
    if (family == n) {
        goto fail;
    }
    float                   priority = 1;
    VkDeviceQueueCreateInfo qi       = {.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                        .queueFamilyIndex = family,
                                        .queueCount       = 1,
                                        .pQueuePriorities = &priority};
    VkDeviceCreateInfo      di       = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi};
    VK_CHECK(vkCreateDevice(gpu, &di, NULL, &ctx->dev));
    vkGetDeviceQueue(ctx->dev, family, 0, &ctx->queue);

    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                             .size  = SVT_BATCH_BYTES,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VK_CHECK(vkCreateBuffer(ctx->dev, &bi, NULL, &ctx->buf));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(ctx->dev, ctx->buf, &req);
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
        goto fail;
    }
    VkMemoryAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = t};
    VK_CHECK(vkAllocateMemory(ctx->dev, &ai, NULL, &ctx->allocation));
    VK_CHECK(vkBindBufferMemory(ctx->dev, ctx->buf, ctx->allocation, 0));
    VK_CHECK(vkMapMemory(ctx->dev, ctx->allocation, 0, SVT_BATCH_BYTES, 0, &ctx->mapped));

    VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li   = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &binding};
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->dev, &li, NULL, &ctx->layout));
    VkDescriptorPoolSize       ps = {binding.descriptorType, 1};
    VkDescriptorPoolCreateInfo pi = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps};
    VK_CHECK(vkCreateDescriptorPool(ctx->dev, &pi, NULL, &ctx->pool));
    VkDescriptorSetAllocateInfo si = {.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                      .descriptorPool     = ctx->pool,
                                      .descriptorSetCount = 1,
                                      .pSetLayouts        = &ctx->layout};
    VK_CHECK(vkAllocateDescriptorSets(ctx->dev, &si, &ctx->set));
    VkDescriptorBufferInfo info  = {ctx->buf, 0, SVT_BATCH_BYTES};
    VkWriteDescriptorSet   write = {.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                    .dstSet          = ctx->set,
                                    .descriptorCount = 1,
                                    .descriptorType  = binding.descriptorType,
                                    .pBufferInfo     = &info};
    vkUpdateDescriptorSets(ctx->dev, 1, &write, 0, NULL);

    VkShaderModuleCreateInfo shader = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(sad_spv), .pCode = sad_spv};
    VK_CHECK(vkCreateShaderModule(ctx->dev, &shader, NULL, &ctx->module));
    VkPipelineLayoutCreateInfo pli = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &ctx->layout};
    VK_CHECK(vkCreatePipelineLayout(ctx->dev, &pli, NULL, &ctx->pl));
    VkComputePipelineCreateInfo pipeline_info = {.sType  = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                                 .layout = ctx->pl,
                                                 .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                           .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                           .module = ctx->module,
                                                           .pName  = "main"}};
    VK_CHECK(vkCreateComputePipelines(ctx->dev, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &ctx->pipeline));

    VkCommandPoolCreateInfo cp = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family};
    VK_CHECK(vkCreateCommandPool(ctx->dev, &cp, NULL, &ctx->commands));
    VkCommandBufferAllocateInfo ca = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = ctx->commands, .commandBufferCount = 1};
    VK_CHECK(vkAllocateCommandBuffers(ctx->dev, &ca, &ctx->cmd));
    fprintf(stderr, "SVT Vulkan compute device %s\n", props.deviceName);
    return ctx;
fail:
    svt_compute_destroy(ctx);
    return NULL;
}

Search* svt_compute_buffer(SvtCompute* ctx) {
    return ctx->mapped;
}

int svt_compute_dispatch(SvtCompute* ctx, unsigned count) {
    if (!count || count > SVT_BATCH_BYTES / sizeof(Search)) {
        return 1;
    }
    VK_CHECK(vkResetCommandPool(ctx->dev, ctx->commands, 0));
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VK_CHECK(vkBeginCommandBuffer(ctx->cmd, &begin));
    vkCmdBindPipeline(ctx->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->pipeline);
    vkCmdBindDescriptorSets(ctx->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->pl, 0, 1, &ctx->set, 0, NULL);
    vkCmdDispatch(ctx->cmd, count, 1, 1);
    VkMemoryBarrier barrier = {.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                               .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(
        ctx->cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
    VK_CHECK(vkEndCommandBuffer(ctx->cmd));
    VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &ctx->cmd};
    VK_CHECK(vkQueueSubmit(ctx->queue, 1, &submit, VK_NULL_HANDLE));
    VK_CHECK(vkQueueWaitIdle(ctx->queue));
    return 0;
fail:
    return 1;
}

void svt_compute_destroy(SvtCompute* ctx) {
    if (!ctx) {
        return;
    }
    if (ctx->dev) {
        vkDestroyCommandPool(ctx->dev, ctx->commands, NULL);
        vkDestroyPipeline(ctx->dev, ctx->pipeline, NULL);
        vkDestroyPipelineLayout(ctx->dev, ctx->pl, NULL);
        vkDestroyShaderModule(ctx->dev, ctx->module, NULL);
        vkDestroyDescriptorPool(ctx->dev, ctx->pool, NULL);
        vkDestroyDescriptorSetLayout(ctx->dev, ctx->layout, NULL);
        if (ctx->mapped) {
            vkUnmapMemory(ctx->dev, ctx->allocation);
        }
        vkDestroyBuffer(ctx->dev, ctx->buf, NULL);
        vkFreeMemory(ctx->dev, ctx->allocation, NULL);
        vkDestroyDevice(ctx->dev, NULL);
    }
    if (ctx->instance) {
        vkDestroyInstance(ctx->instance, NULL);
    }
    free(ctx);
}
