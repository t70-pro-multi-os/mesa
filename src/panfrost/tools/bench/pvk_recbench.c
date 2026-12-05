/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

/* Command recording cost of a Vulkan driver.
 *
 * Records one command buffer of N draws in one of several patterns (only
 * draws, a vertex buffer or descriptor set bind before each draw, push
 * constants, a varying firstInstance, indexed draws, dynamic viewport and
 * scissor, alternating pipelines, a render pass and barrier every ten draws),
 * submits it and waits for it, ITERS times per case. It prints one JSON
 * object per case with the median and minimum CPU time of the recording, of
 * vkEndCommandBuffer, of vkQueueSubmit and of the wait, and, when
 * libpan_ioctl_count.so is preloaded, the DRM ioctls and mmaps of the
 * recording ("record_ioctls", "first_record_ioctls" for the first one) and
 * of the submission with the fence wait and reset ("submit_ioctls").
 *
 *    pvk-recbench [--draws N] [--iters N] [--case NAME[,NAME...]]
 *                 [--reset pool|release|cmdbuf]
 *
 * On the drm-shim nothing executes, so the numbers are the CPU cost of the
 * driver only; the same binary runs unchanged on the device.
 */

#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <vulkan/vulkan.h>

#include "pan_ioctl_count.h"
#include "pvk_recbench_frag.h"
#include "pvk_recbench_vert.h"

#define RT_SIZE     256
#define TEX_SIZE    16
#define UBO_STRIDE  256
#define UBO_SLOTS   2
#define INSTANCES   16
#define RP_DRAWS    10
#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

#define CHECK(expr)                                                            \
   do {                                                                        \
      VkResult r_ = (expr);                                                    \
      if (r_ != VK_SUCCESS) {                                                  \
         fprintf(stderr, "pvk-recbench: %s:%d: %s returned %d\n", __FILE__,   \
                 __LINE__, #expr, r_);                                         \
         exit(1);                                                              \
      }                                                                        \
   } while (0)

enum bench_case {
   CASE_DRAW,
   CASE_VB,
   CASE_DS,
   CASE_VB_DS,
   CASE_PUSH,
   CASE_FIRST_INSTANCE,
   CASE_INDEXED,
   CASE_DYN_STATE,
   CASE_PIPELINE,
   CASE_RP_BARRIER,
   CASE_COUNT,
};

static const char *case_names[CASE_COUNT] = {
   [CASE_DRAW] = "draw",
   [CASE_VB] = "vb",
   [CASE_DS] = "ds",
   [CASE_VB_DS] = "vb_ds",
   [CASE_PUSH] = "push",
   [CASE_FIRST_INSTANCE] = "first_instance",
   [CASE_INDEXED] = "indexed",
   [CASE_DYN_STATE] = "dyn_state",
   [CASE_PIPELINE] = "pipeline",
   [CASE_RP_BARRIER] = "rp_barrier",
};

enum reset_mode {
   RESET_POOL,
   RESET_POOL_RELEASE,
   RESET_CMDBUF,
};

struct bench {
   VkInstance inst;
   VkPhysicalDevice pdev;
   VkPhysicalDeviceMemoryProperties mem_props;
   VkDevice dev;
   VkQueue queue;
   uint32_t qfam;

   VkImage rt;
   VkImageView rt_view;
   VkRenderPass rp;
   VkFramebuffer fb;

   VkImage tex[2];
   VkImageView tex_view[2];
   VkSampler sampler;

   VkBuffer vb, ib, ubo;

   VkDescriptorSetLayout dsl;
   VkPipelineLayout layout;
   VkDescriptorPool dpool;
   VkDescriptorSet ds[2];
   VkPipeline pipe[2];

   VkCommandPool cpool;
   VkCommandBuffer cmd;
   VkFence fence;

   VkDeviceMemory mems[16];
   unsigned mem_count;

   pan_ioctl_count_snapshot_fn snapshot;
};

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static uint32_t
find_memory_type(struct bench *b, uint32_t type_bits,
                 VkMemoryPropertyFlags flags)
{
   for (uint32_t i = 0; i < b->mem_props.memoryTypeCount; i++) {
      if ((type_bits & (1u << i)) &&
          (b->mem_props.memoryTypes[i].propertyFlags & flags) == flags)
         return i;
   }

   fprintf(stderr, "pvk-recbench: no memory type with flags 0x%x\n", flags);
   exit(1);
}

static VkDeviceMemory
alloc_memory(struct bench *b, VkMemoryRequirements req,
             VkMemoryPropertyFlags flags)
{
   VkMemoryAllocateInfo info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = find_memory_type(b, req.memoryTypeBits, flags),
   };
   VkDeviceMemory mem;
   CHECK(vkAllocateMemory(b->dev, &info, NULL, &mem));

   if (b->mem_count < ARRAY_LEN(b->mems))
      b->mems[b->mem_count++] = mem;
   return mem;
}

static VkBuffer
create_buffer(struct bench *b, VkDeviceSize size, VkBufferUsageFlags usage,
              const void *data)
{
   VkBufferCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer buf;
   CHECK(vkCreateBuffer(b->dev, &info, NULL, &buf));

   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(b->dev, buf, &req);
   VkDeviceMemory mem =
      alloc_memory(b, req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   CHECK(vkBindBufferMemory(b->dev, buf, mem, 0));

   void *map;
   CHECK(vkMapMemory(b->dev, mem, 0, VK_WHOLE_SIZE, 0, &map));
   if (data)
      memcpy(map, data, size);
   else
      memset(map, 0, size);
   vkUnmapMemory(b->dev, mem);
   return buf;
}

static VkImage
create_image(struct bench *b, uint32_t size, VkImageUsageFlags usage,
             VkImageView *view)
{
   VkImageCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = {size, size, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage img;
   CHECK(vkCreateImage(b->dev, &info, NULL, &img));

   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(b->dev, img, &req);
   VkDeviceMemory mem =
      alloc_memory(b, req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   CHECK(vkBindImageMemory(b->dev, img, mem, 0));

   VkImageViewCreateInfo vinfo = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = img,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
   };
   CHECK(vkCreateImageView(b->dev, &vinfo, NULL, view));
   return img;
}

static VkShaderModule
create_module(struct bench *b, const uint32_t *code, size_t size)
{
   VkShaderModuleCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = size,
      .pCode = code,
   };
   VkShaderModule mod;
   CHECK(vkCreateShaderModule(b->dev, &info, NULL, &mod));
   return mod;
}

static void
create_device(struct bench *b)
{
   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "pvk-recbench",
      .apiVersion = VK_API_VERSION_1_1,
   };
   VkInstanceCreateInfo iinfo = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   CHECK(vkCreateInstance(&iinfo, NULL, &b->inst));

   uint32_t count = 1;
   VkResult res = vkEnumeratePhysicalDevices(b->inst, &count, &b->pdev);
   if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || count == 0) {
      fprintf(stderr, "pvk-recbench: no physical device\n");
      exit(1);
   }
   vkGetPhysicalDeviceMemoryProperties(b->pdev, &b->mem_props);

   uint32_t nfam = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(b->pdev, &nfam, NULL);
   VkQueueFamilyProperties fams[8];
   if (nfam > ARRAY_LEN(fams))
      nfam = ARRAY_LEN(fams);
   vkGetPhysicalDeviceQueueFamilyProperties(b->pdev, &nfam, fams);
   b->qfam = UINT32_MAX;
   for (uint32_t i = 0; i < nfam; i++) {
      if (fams[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         b->qfam = i;
         break;
      }
   }
   if (b->qfam == UINT32_MAX) {
      fprintf(stderr, "pvk-recbench: no graphics queue\n");
      exit(1);
   }

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qinfo = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = b->qfam,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDeviceCreateInfo dinfo = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qinfo,
   };
   CHECK(vkCreateDevice(b->pdev, &dinfo, NULL, &b->dev));
   vkGetDeviceQueue(b->dev, b->qfam, 0, &b->queue);
}

static void
create_resources(struct bench *b)
{
   b->rt = create_image(b, RT_SIZE, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                        &b->rt_view);
   for (unsigned i = 0; i < 2; i++) {
      b->tex[i] = create_image(b, TEX_SIZE,
                               VK_IMAGE_USAGE_SAMPLED_BIT |
                                  VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                               &b->tex_view[i]);
   }

   VkSamplerCreateInfo sinfo = {
      .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
      .magFilter = VK_FILTER_LINEAR,
      .minFilter = VK_FILTER_LINEAR,
      .addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT,
      .addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT,
      .addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
      .maxLod = 1.0f,
   };
   CHECK(vkCreateSampler(b->dev, &sinfo, NULL, &b->sampler));

   /* Two copies of a triangle (binding 0, per vertex) followed by
    * INSTANCES colors (binding 1, per instance). */
   float vdata[2 * 3 * 2 + 4 * INSTANCES];
   const float tri[6] = {-0.5f, -0.5f, 0.5f, -0.5f, 0.0f, 0.5f};
   memcpy(vdata, tri, sizeof(tri));
   memcpy(vdata + 6, tri, sizeof(tri));
   for (unsigned i = 0; i < 4 * INSTANCES; i++)
      vdata[12 + i] = (float)(i % 4) / 4.0f;
   b->vb = create_buffer(b, sizeof(vdata), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                         vdata);

   const uint16_t idx[3] = {0, 1, 2};
   b->ib = create_buffer(b, sizeof(idx), VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                         idx);

   float udata[UBO_SLOTS * UBO_STRIDE / sizeof(float)];
   for (unsigned i = 0; i < ARRAY_LEN(udata); i++)
      udata[i] = 0.5f;
   b->ubo = create_buffer(b, sizeof(udata), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                          udata);

   VkAttachmentDescription att = {
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
   VkSubpassDescription sub = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &ref,
   };
   VkRenderPassCreateInfo rpinfo = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &att,
      .subpassCount = 1,
      .pSubpasses = &sub,
   };
   CHECK(vkCreateRenderPass(b->dev, &rpinfo, NULL, &b->rp));

   VkFramebufferCreateInfo fbinfo = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = b->rp,
      .attachmentCount = 1,
      .pAttachments = &b->rt_view,
      .width = RT_SIZE,
      .height = RT_SIZE,
      .layers = 1,
   };
   CHECK(vkCreateFramebuffer(b->dev, &fbinfo, NULL, &b->fb));

   VkDescriptorSetLayoutBinding bindings[2] = {
      {
         .binding = 0,
         .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
         .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
      },
      {
         .binding = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
      },
   };
   VkDescriptorSetLayoutCreateInfo dslinfo = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 2,
      .pBindings = bindings,
   };
   CHECK(vkCreateDescriptorSetLayout(b->dev, &dslinfo, NULL, &b->dsl));

   VkPushConstantRange pcr = {VK_SHADER_STAGE_VERTEX_BIT, 0, 16};
   VkPipelineLayoutCreateInfo plinfo = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &b->dsl,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pcr,
   };
   CHECK(vkCreatePipelineLayout(b->dev, &plinfo, NULL, &b->layout));

   VkDescriptorPoolSize sizes[2] = {
      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2},
      {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2},
   };
   VkDescriptorPoolCreateInfo dpinfo = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 2,
      .poolSizeCount = 2,
      .pPoolSizes = sizes,
   };
   CHECK(vkCreateDescriptorPool(b->dev, &dpinfo, NULL, &b->dpool));

   VkDescriptorSetLayout layouts[2] = {b->dsl, b->dsl};
   VkDescriptorSetAllocateInfo dsinfo = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = b->dpool,
      .descriptorSetCount = 2,
      .pSetLayouts = layouts,
   };
   CHECK(vkAllocateDescriptorSets(b->dev, &dsinfo, b->ds));

   for (unsigned i = 0; i < 2; i++) {
      VkDescriptorBufferInfo binfo = {b->ubo, i * UBO_STRIDE, 32};
      VkDescriptorImageInfo iinfo = {
         b->sampler, b->tex_view[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
      VkWriteDescriptorSet writes[2] = {
         {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = b->ds[i],
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            .pBufferInfo = &binfo,
         },
         {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = b->ds[i],
            .dstBinding = 1,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &iinfo,
         },
      };
      vkUpdateDescriptorSets(b->dev, 2, writes, 0, NULL);
   }

   VkShaderModule vs = create_module(b, pvk_recbench_vert,
                                     sizeof(pvk_recbench_vert));
   VkShaderModule fs = create_module(b, pvk_recbench_frag,
                                     sizeof(pvk_recbench_frag));
   VkPipelineShaderStageCreateInfo stages[2] = {
      {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vs,
         .pName = "main",
      },
      {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = fs,
         .pName = "main",
      },
   };
   VkVertexInputBindingDescription vbind[2] = {
      {0, 2 * sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX},
      {1, 4 * sizeof(float), VK_VERTEX_INPUT_RATE_INSTANCE},
   };
   VkVertexInputAttributeDescription vattr[2] = {
      {0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
      {1, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
   };
   VkPipelineVertexInputStateCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
      .vertexBindingDescriptionCount = 2,
      .pVertexBindingDescriptions = vbind,
      .vertexAttributeDescriptionCount = 2,
      .pVertexAttributeDescriptions = vattr,
   };
   VkPipelineInputAssemblyStateCreateInfo ia = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   };
   VkPipelineViewportStateCreateInfo vp = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .scissorCount = 1,
   };
   VkPipelineRasterizationStateCreateInfo rs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode = VK_CULL_MODE_NONE,
      .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
      .lineWidth = 1.0f,
   };
   VkPipelineMultisampleStateCreateInfo ms = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   };
   VkPipelineColorBlendAttachmentState blend[2] = {
      {.colorWriteMask = 0xf},
      {
         .blendEnable = VK_TRUE,
         .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
         .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
         .colorBlendOp = VK_BLEND_OP_ADD,
         .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
         .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
         .alphaBlendOp = VK_BLEND_OP_ADD,
         .colorWriteMask = 0xf,
      },
   };
   VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT,
                            VK_DYNAMIC_STATE_SCISSOR};
   VkPipelineDynamicStateCreateInfo dy = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount = 2,
      .pDynamicStates = dyn,
   };

   for (unsigned i = 0; i < 2; i++) {
      VkPipelineColorBlendStateCreateInfo cb = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
         .attachmentCount = 1,
         .pAttachments = &blend[i],
      };
      VkGraphicsPipelineCreateInfo pinfo = {
         .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
         .stageCount = 2,
         .pStages = stages,
         .pVertexInputState = &vi,
         .pInputAssemblyState = &ia,
         .pViewportState = &vp,
         .pRasterizationState = &rs,
         .pMultisampleState = &ms,
         .pColorBlendState = &cb,
         .pDynamicState = &dy,
         .layout = b->layout,
         .renderPass = b->rp,
      };
      CHECK(vkCreateGraphicsPipelines(b->dev, VK_NULL_HANDLE, 1, &pinfo,
                                      NULL, &b->pipe[i]));
   }
   vkDestroyShaderModule(b->dev, vs, NULL);
   vkDestroyShaderModule(b->dev, fs, NULL);

   VkCommandPoolCreateInfo cpinfo = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = b->qfam,
   };
   CHECK(vkCreateCommandPool(b->dev, &cpinfo, NULL, &b->cpool));
   VkCommandBufferAllocateInfo cbinfo = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = b->cpool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   CHECK(vkAllocateCommandBuffers(b->dev, &cbinfo, &b->cmd));

   VkFenceCreateInfo finfo = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   CHECK(vkCreateFence(b->dev, &finfo, NULL, &b->fence));
}

static void
submit_and_wait(struct bench *b, uint64_t *submit_ns, uint64_t *wait_ns)
{
   VkSubmitInfo sinfo = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &b->cmd,
   };

   uint64_t t0 = now_ns();
   CHECK(vkQueueSubmit(b->queue, 1, &sinfo, b->fence));
   uint64_t t1 = now_ns();
   CHECK(vkWaitForFences(b->dev, 1, &b->fence, VK_TRUE, UINT64_MAX));
   uint64_t t2 = now_ns();
   CHECK(vkResetFences(b->dev, 1, &b->fence));

   if (submit_ns)
      *submit_ns = t1 - t0;
   if (wait_ns)
      *wait_ns = t2 - t1;
}

/* Put the render target and the textures in the layouts the benchmark
 * uses. */
static void
init_layouts(struct bench *b)
{
   VkCommandBufferBeginInfo begin = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   CHECK(vkBeginCommandBuffer(b->cmd, &begin));

   VkImageMemoryBarrier barriers[3];
   VkImage images[3] = {b->rt, b->tex[0], b->tex[1]};
   for (unsigned i = 0; i < 3; i++) {
      barriers[i] = (VkImageMemoryBarrier){
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .dstAccessMask = i == 0 ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                                 : VK_ACCESS_SHADER_READ_BIT,
         .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .newLayout = i == 0 ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                             : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .image = images[i],
         .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
      };
   }
   vkCmdPipelineBarrier(b->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, 0, 0, NULL, 0,
                        NULL, 3, barriers);
   CHECK(vkEndCommandBuffer(b->cmd));
   submit_and_wait(b, NULL, NULL);
}

static void
begin_render_pass(struct bench *b)
{
   VkRenderPassBeginInfo info = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = b->rp,
      .framebuffer = b->fb,
      .renderArea = {{0, 0}, {RT_SIZE, RT_SIZE}},
   };
   vkCmdBeginRenderPass(b->cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
}

static void
bind_common_state(struct bench *b, enum bench_case c)
{
   VkDeviceSize zero = 0, inst = 12 * sizeof(float);
   VkBuffer bufs[2] = {b->vb, b->vb};
   VkDeviceSize offsets[2] = {zero, inst};
   VkViewport viewport = {0, 0, RT_SIZE, RT_SIZE, 0, 1};
   VkRect2D scissor = {{0, 0}, {RT_SIZE, RT_SIZE}};

   vkCmdBindPipeline(b->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, b->pipe[0]);
   vkCmdBindVertexBuffers(b->cmd, 0, 2, bufs, offsets);
   vkCmdBindDescriptorSets(b->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, b->layout,
                           0, 1, &b->ds[0], 0, NULL);
   vkCmdSetViewport(b->cmd, 0, 1, &viewport);
   vkCmdSetScissor(b->cmd, 0, 1, &scissor);

   float pc[4] = {0};
   vkCmdPushConstants(b->cmd, b->layout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                      sizeof(pc), pc);

   if (c == CASE_INDEXED)
      vkCmdBindIndexBuffer(b->cmd, b->ib, 0, VK_INDEX_TYPE_UINT16);
}

static void
record_draws(struct bench *b, enum bench_case c, unsigned draws)
{
   const VkDeviceSize tri_bytes = 6 * sizeof(float);
   VkViewport viewport = {0, 0, RT_SIZE, RT_SIZE, 0, 1};
   VkRect2D scissor = {{0, 0}, {RT_SIZE, RT_SIZE}};

   begin_render_pass(b);
   bind_common_state(b, c);

   for (unsigned i = 0; i < draws; i++) {
      unsigned first_instance = 0;

      if (c == CASE_VB || c == CASE_VB_DS) {
         VkDeviceSize off = (i & 1) * tri_bytes;
         vkCmdBindVertexBuffers(b->cmd, 0, 1, &b->vb, &off);
      }

      if (c == CASE_DS || c == CASE_VB_DS) {
         vkCmdBindDescriptorSets(b->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                 b->layout, 0, 1, &b->ds[i & 1], 0, NULL);
      }

      switch (c) {
      case CASE_PUSH: {
         float pc[4] = {(float)(i & 7) / 64.0f, 0, 0, 0};
         vkCmdPushConstants(b->cmd, b->layout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                            sizeof(pc), pc);
         break;
      }
      case CASE_FIRST_INSTANCE:
         first_instance = i % INSTANCES;
         break;
      case CASE_DYN_STATE:
         viewport.x = (float)(i & 3);
         scissor.offset.x = (int32_t)(i & 3);
         vkCmdSetViewport(b->cmd, 0, 1, &viewport);
         vkCmdSetScissor(b->cmd, 0, 1, &scissor);
         break;
      case CASE_PIPELINE:
         vkCmdBindPipeline(b->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                           b->pipe[i & 1]);
         break;
      case CASE_RP_BARRIER:
         if (i && i % RP_DRAWS == 0) {
            vkCmdEndRenderPass(b->cmd);
            VkMemoryBarrier mb = {
               .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
               .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
               .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            };
            vkCmdPipelineBarrier(b->cmd,
                                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 0, 1, &mb, 0, NULL, 0, NULL);
            begin_render_pass(b);
            bind_common_state(b, c);
         }
         break;
      default:
         break;
      }

      if (c == CASE_INDEXED)
         vkCmdDrawIndexed(b->cmd, 3, 1, 0, 0, 0);
      else
         vkCmdDraw(b->cmd, 3, 1, 0, first_instance);
   }

   vkCmdEndRenderPass(b->cmd);
}

static int
cmp_u64(const void *a, const void *b)
{
   uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
   return x < y ? -1 : x > y;
}

static uint64_t
median(uint64_t *v, unsigned n)
{
   qsort(v, n, sizeof(*v), cmp_u64);
   return n ? v[n / 2] : 0;
}

static uint64_t
minimum(const uint64_t *v, unsigned n)
{
   uint64_t m = UINT64_MAX;
   for (unsigned i = 0; i < n; i++)
      m = v[i] < m ? v[i] : m;
   return n ? m : 0;
}

static void
print_counts(const char *key, const struct pan_ioctl_counts *a,
             const struct pan_ioctl_counts *b, unsigned iters)
{
   printf(", \"%s\": {", key);
   bool first = true;
   for (unsigned i = 0; i < PAN_IOCTL_COUNT_NR; i++) {
      uint64_t n = b->calls[i] - a->calls[i];
      if (!n)
         continue;
      const char *name = pan_ioctl_count_name(i);
      char buf[16];
      if (!name) {
         snprintf(buf, sizeof(buf), "nr_%02x", i);
         name = buf;
      }
      printf("%s\"%s\": %.2f", first ? "" : ", ", name, (double)n / iters);
      first = false;
   }
   printf("%s\"mmap\": %.2f, \"munmap\": %.2f}", first ? "" : ", ",
          (double)(b->mmaps - a->mmaps) / iters,
          (double)(b->munmaps - a->munmaps) / iters);
}

static void
run_case(struct bench *b, enum bench_case c, unsigned draws, unsigned iters,
         enum reset_mode reset)
{
   const unsigned warmup = 2;
   uint64_t *rec = calloc(iters, sizeof(uint64_t));
   uint64_t *end = calloc(iters, sizeof(uint64_t));
   uint64_t *sub = calloc(iters, sizeof(uint64_t));
   uint64_t *wait = calloc(iters, sizeof(uint64_t));
   struct pan_ioctl_counts c0 = {0}, c1 = {0}, c2 = {0}, f0 = {0}, f1 = {0};
   struct pan_ioctl_counts rec_sum = {0}, sub_sum = {0};

   for (unsigned it = 0; it < warmup + iters; it++) {
      switch (reset) {
      case RESET_POOL:
         CHECK(vkResetCommandPool(b->dev, b->cpool, 0));
         break;
      case RESET_POOL_RELEASE:
         CHECK(vkResetCommandPool(b->dev, b->cpool,
                                  VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT));
         break;
      case RESET_CMDBUF:
         CHECK(vkResetCommandBuffer(b->cmd, 0));
         break;
      }

      VkCommandBufferBeginInfo begin = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
         .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
      };

      if (b->snapshot)
         b->snapshot(&c0);
      if (it == 0)
         f0 = c0;

      uint64_t t0 = now_ns();
      CHECK(vkBeginCommandBuffer(b->cmd, &begin));
      record_draws(b, c, draws);
      uint64_t t1 = now_ns();
      CHECK(vkEndCommandBuffer(b->cmd));
      uint64_t t2 = now_ns();

      if (b->snapshot)
         b->snapshot(&c1);
      if (it == 0)
         f1 = c1;

      uint64_t s_ns, w_ns;
      submit_and_wait(b, &s_ns, &w_ns);

      if (b->snapshot)
         b->snapshot(&c2);

      if (it < warmup)
         continue;

      unsigned k = it - warmup;
      rec[k] = t1 - t0;
      end[k] = t2 - t1;
      sub[k] = s_ns;
      wait[k] = w_ns;

      for (unsigned i = 0; i < PAN_IOCTL_COUNT_NR; i++) {
         rec_sum.calls[i] += c1.calls[i] - c0.calls[i];
         sub_sum.calls[i] += c2.calls[i] - c1.calls[i];
      }
      rec_sum.mmaps += c1.mmaps - c0.mmaps;
      rec_sum.munmaps += c1.munmaps - c0.munmaps;
      sub_sum.mmaps += c2.mmaps - c1.mmaps;
      sub_sum.munmaps += c2.munmaps - c1.munmaps;
   }

   uint64_t rec_min = minimum(rec, iters), end_min = minimum(end, iters);
   uint64_t rec_med = median(rec, iters), end_med = median(end, iters);
   uint64_t sub_med = median(sub, iters), wait_med = median(wait, iters);

   printf("{\"case\": \"%s\", \"draws\": %u, \"iters\": %u", case_names[c],
          draws, iters);
   printf(", \"record_ns_per_draw_med\": %.1f, "
          "\"record_ns_per_draw_min\": %.1f",
          (double)rec_med / draws, (double)rec_min / draws);
   printf(", \"end_us_med\": %.1f, \"end_us_min\": %.1f", end_med / 1e3,
          end_min / 1e3);
   printf(", \"submit_us_med\": %.1f, \"wait_us_med\": %.1f", sub_med / 1e3,
          wait_med / 1e3);

   if (b->snapshot) {
      struct pan_ioctl_counts zero = {0};
      print_counts("record_ioctls", &zero, &rec_sum, iters);
      print_counts("submit_ioctls", &zero, &sub_sum, iters);
      print_counts("first_record_ioctls", &f0, &f1, 1);
   }
   printf("}\n");
   fflush(stdout);

   free(rec);
   free(end);
   free(sub);
   free(wait);
}

static void
usage(void)
{
   fprintf(stderr,
           "usage: pvk-recbench [--draws N] [--iters N]\n"
           "                    [--case NAME[,NAME...]]\n"
           "                    [--reset pool|release|cmdbuf]\n"
           "cases:");
   for (unsigned i = 0; i < CASE_COUNT; i++)
      fprintf(stderr, " %s", case_names[i]);
   fprintf(stderr, "\n");
   exit(2);
}

int
main(int argc, char **argv)
{
   unsigned draws = 1000, iters = 20;
   bool want[CASE_COUNT];
   enum reset_mode reset = RESET_POOL;
   const char *reset_name = "pool";

   for (unsigned i = 0; i < CASE_COUNT; i++)
      want[i] = true;

   for (int i = 1; i < argc; i++) {
      if (!strcmp(argv[i], "--draws") && i + 1 < argc) {
         draws = (unsigned)strtoul(argv[++i], NULL, 0);
      } else if (!strcmp(argv[i], "--iters") && i + 1 < argc) {
         iters = (unsigned)strtoul(argv[++i], NULL, 0);
      } else if (!strcmp(argv[i], "--reset") && i + 1 < argc) {
         reset_name = argv[++i];
         if (!strcmp(reset_name, "pool"))
            reset = RESET_POOL;
         else if (!strcmp(reset_name, "release"))
            reset = RESET_POOL_RELEASE;
         else if (!strcmp(reset_name, "cmdbuf"))
            reset = RESET_CMDBUF;
         else
            usage();
      } else if (!strcmp(argv[i], "--case") && i + 1 < argc) {
         char *list = strdup(argv[++i]);
         for (unsigned c = 0; c < CASE_COUNT; c++)
            want[c] = false;
         for (char *tok = strtok(list, ","); tok; tok = strtok(NULL, ",")) {
            bool found = false;
            for (unsigned c = 0; c < CASE_COUNT; c++) {
               if (!strcmp(tok, case_names[c])) {
                  want[c] = found = true;
               }
            }
            if (!found)
               usage();
         }
         free(list);
      } else {
         usage();
      }
   }
   if (!draws || !iters)
      usage();

   struct bench b = {0};
   b.snapshot = (pan_ioctl_count_snapshot_fn)dlsym(RTLD_DEFAULT,
                                                   PAN_IOCTL_COUNT_SNAPSHOT);
   create_device(&b);
   create_resources(&b);
   init_layouts(&b);

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(b.pdev, &props);
   printf("{\"device\": \"%s\", \"driver_version\": %u, \"reset\": \"%s\", "
          "\"ioctl_counts\": %s}\n",
          props.deviceName, props.driverVersion, reset_name,
          b.snapshot ? "true" : "false");

   for (unsigned c = 0; c < CASE_COUNT; c++) {
      if (want[c])
         run_case(&b, (enum bench_case)c, draws, iters, reset);
   }

   CHECK(vkDeviceWaitIdle(b.dev));
   vkDestroyFence(b.dev, b.fence, NULL);
   vkDestroyCommandPool(b.dev, b.cpool, NULL);
   for (unsigned i = 0; i < 2; i++)
      vkDestroyPipeline(b.dev, b.pipe[i], NULL);
   vkDestroyDescriptorPool(b.dev, b.dpool, NULL);
   vkDestroyPipelineLayout(b.dev, b.layout, NULL);
   vkDestroyDescriptorSetLayout(b.dev, b.dsl, NULL);
   vkDestroyFramebuffer(b.dev, b.fb, NULL);
   vkDestroyRenderPass(b.dev, b.rp, NULL);
   vkDestroySampler(b.dev, b.sampler, NULL);
   for (unsigned i = 0; i < 2; i++) {
      vkDestroyImageView(b.dev, b.tex_view[i], NULL);
      vkDestroyImage(b.dev, b.tex[i], NULL);
   }
   vkDestroyImageView(b.dev, b.rt_view, NULL);
   vkDestroyImage(b.dev, b.rt, NULL);
   vkDestroyBuffer(b.dev, b.vb, NULL);
   vkDestroyBuffer(b.dev, b.ib, NULL);
   vkDestroyBuffer(b.dev, b.ubo, NULL);
   for (unsigned i = 0; i < b.mem_count; i++)
      vkFreeMemory(b.dev, b.mems[i], NULL);
   vkDestroyDevice(b.dev, NULL);
   vkDestroyInstance(b.inst, NULL);
   return 0;
}
