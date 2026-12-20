/*
 * Offscreen PanVK smoke test: records and submits the command types a game
 * or Zink frame uses (direct/indexed/indirect/instanced draws, points,
 * occlusion queries, MSAA resolve, multiview, compute direct/indirect,
 * copies, blits, clears, fills, secondary command buffers).
 *
 * On the noop drm-shim nothing executes, so pixel results are meaningless.
 * What it checks is that every path records and submits without crashing or
 * asserting, and with PANVK_DEBUG=trace, that pandecode accepts the
 * descriptors and job chains the driver built.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define CHECK(x)                                                               \
   do {                                                                        \
      VkResult _r = (x);                                                       \
      if (_r != VK_SUCCESS) {                                                  \
         fprintf(stderr, "%s:%d: %s failed: %d\n", __FILE__, __LINE__, #x, _r);\
         exit(1);                                                              \
      }                                                                        \
   } while (0)

#define W 256
#define H 256

static VkDevice dev;
static VkPhysicalDevice pdev;
static VkPhysicalDeviceMemoryProperties mem_props;

static uint32_t
find_mem(uint32_t bits, VkMemoryPropertyFlags flags)
{
   for (uint32_t i = 0; i < mem_props.memoryTypeCount; i++) {
      if ((bits & (1u << i)) &&
          (mem_props.memoryTypes[i].propertyFlags & flags) == flags)
         return i;
   }
   fprintf(stderr, "no memory type\n");
   exit(1);
}

struct buf {
   VkBuffer buf;
   VkDeviceMemory mem;
   void *map;
};

static struct buf
make_buffer(VkDeviceSize size, VkBufferUsageFlags usage)
{
   struct buf b = {0};
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = usage,
   };
   CHECK(vkCreateBuffer(dev, &bci, NULL, &b.buf));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(dev, b.buf, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = find_mem(req.memoryTypeBits,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
   };
   CHECK(vkAllocateMemory(dev, &mai, NULL, &b.mem));
   CHECK(vkBindBufferMemory(dev, b.buf, b.mem, 0));
   CHECK(vkMapMemory(dev, b.mem, 0, VK_WHOLE_SIZE, 0, &b.map));
   return b;
}

struct img {
   VkImage img;
   VkDeviceMemory mem;
   VkImageView view;
};

static struct img
make_image(VkFormat fmt, uint32_t w, uint32_t h, uint32_t layers,
           VkSampleCountFlagBits samples, VkImageUsageFlags usage,
           VkImageAspectFlags aspect)
{
   struct img i = {0};
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = fmt,
      .extent = {w, h, 1},
      .mipLevels = 1,
      .arrayLayers = layers,
      .samples = samples,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   CHECK(vkCreateImage(dev, &ici, NULL, &i.img));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(dev, i.img, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex =
         find_mem(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
   };
   CHECK(vkAllocateMemory(dev, &mai, NULL, &i.mem));
   CHECK(vkBindImageMemory(dev, i.img, i.mem, 0));
   VkImageViewCreateInfo vci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = i.img,
      .viewType =
         layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
      .format = fmt,
      .subresourceRange = {aspect, 0, 1, 0, layers},
   };
   CHECK(vkCreateImageView(dev, &vci, NULL, &i.view));
   return i;
}

static VkShaderModule
load_spv(const char *path)
{
   FILE *f = fopen(path, "rb");
   if (!f) {
      perror(path);
      exit(1);
   }
   fseek(f, 0, SEEK_END);
   long sz = ftell(f);
   fseek(f, 0, SEEK_SET);
   uint32_t *code = malloc(sz);
   if (fread(code, 1, sz, f) != (size_t)sz)
      exit(1);
   fclose(f);
   VkShaderModuleCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = sz,
      .pCode = code,
   };
   VkShaderModule m;
   CHECK(vkCreateShaderModule(dev, &ci, NULL, &m));
   free(code);
   return m;
}

static void
barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect,
        VkImageLayout from, VkImageLayout to, uint32_t layers)
{
   VkImageMemoryBarrier b = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
      .oldLayout = from,
      .newLayout = to,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = img,
      .subresourceRange = {aspect, 0, 1, 0, layers},
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL,
                        1, &b);
}

static VkRenderPass
make_render_pass(VkFormat color, VkFormat depth, VkSampleCountFlagBits samples,
                 bool resolve, uint32_t view_mask)
{
   VkAttachmentDescription att[3];
   uint32_t n = 0;
   att[n++] = (VkAttachmentDescription){
      .format = color,
      .samples = samples,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
   };
   if (depth != VK_FORMAT_UNDEFINED) {
      att[n++] = (VkAttachmentDescription){
         .format = depth,
         .samples = samples,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
      };
   }
   if (resolve) {
      att[n++] = (VkAttachmentDescription){
         .format = color,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      };
   }
   VkAttachmentReference cref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
   VkAttachmentReference dref = {1,
                                 VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
   VkAttachmentReference rref = {n - 1,
                                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
   VkSubpassDescription sub = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &cref,
      .pResolveAttachments = resolve ? &rref : NULL,
      .pDepthStencilAttachment = depth != VK_FORMAT_UNDEFINED ? &dref : NULL,
   };
   VkRenderPassMultiviewCreateInfo mv = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO,
      .subpassCount = 1,
      .pViewMasks = &view_mask,
   };
   VkRenderPassCreateInfo rpci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .pNext = view_mask ? &mv : NULL,
      .attachmentCount = n,
      .pAttachments = att,
      .subpassCount = 1,
      .pSubpasses = &sub,
   };
   VkRenderPass rp;
   CHECK(vkCreateRenderPass(dev, &rpci, NULL, &rp));
   return rp;
}

static VkPipeline
make_gfx_pipeline(VkPipelineLayout layout, VkRenderPass rp, VkShaderModule vs,
                  VkShaderModule fs, VkPrimitiveTopology topo,
                  VkSampleCountFlagBits samples, bool depth, bool instanced)
{
   VkPipelineShaderStageCreateInfo stages[2] = {
      {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
       .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
      {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
       .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"},
   };
   VkVertexInputBindingDescription bindings[2] = {
      {0, 32, VK_VERTEX_INPUT_RATE_VERTEX},
      {1, 8, VK_VERTEX_INPUT_RATE_INSTANCE},
   };
   VkVertexInputAttributeDescription attrs[3] = {
      {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
      {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16},
      {2, 1, VK_FORMAT_R32G32_SFLOAT, 0},
   };
   VkPipelineVertexInputStateCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
      .vertexBindingDescriptionCount = instanced ? 2 : 1,
      .pVertexBindingDescriptions = bindings,
      .vertexAttributeDescriptionCount = instanced ? 3 : 1,
      .pVertexAttributeDescriptions = attrs,
   };
   VkPipelineInputAssemblyStateCreateInfo ia = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = topo,
   };
   VkPipelineViewportStateCreateInfo vp = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .scissorCount = 1,
   };
   VkPipelineRasterizationStateCreateInfo rs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode = VK_CULL_MODE_BACK_BIT,
      .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
      .depthBiasEnable = VK_TRUE,
      .depthBiasConstantFactor = 1.0f,
      .lineWidth = 1.0f,
   };
   VkPipelineMultisampleStateCreateInfo ms = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = samples,
      .sampleShadingEnable = samples > 1,
      .minSampleShading = 1.0f,
      .alphaToCoverageEnable = samples > 1,
   };
   VkPipelineDepthStencilStateCreateInfo ds = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
      .depthTestEnable = depth,
      .depthWriteEnable = depth,
      .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL,
   };
   VkPipelineColorBlendAttachmentState cba = {
      .blendEnable = VK_TRUE,
      .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
      .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
      .colorBlendOp = VK_BLEND_OP_ADD,
      .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
      .dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
      .alphaBlendOp = VK_BLEND_OP_ADD,
      .colorWriteMask = 0xf,
   };
   VkPipelineColorBlendStateCreateInfo cb = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &cba,
   };
   VkDynamicState dyn[] = {
      VK_DYNAMIC_STATE_VIEWPORT,
      VK_DYNAMIC_STATE_SCISSOR,
      VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
      VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
   };
   VkPipelineDynamicStateCreateInfo dy = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount = 4,
      .pDynamicStates = dyn,
   };
   VkGraphicsPipelineCreateInfo gpci = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .stageCount = 2,
      .pStages = stages,
      .pVertexInputState = &vi,
      .pInputAssemblyState = &ia,
      .pViewportState = &vp,
      .pRasterizationState = &rs,
      .pMultisampleState = &ms,
      .pDepthStencilState = &ds,
      .pColorBlendState = &cb,
      .pDynamicState = &dy,
      .layout = layout,
      .renderPass = rp,
   };
   VkPipeline p;
   CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &p));
   return p;
}

static void
set_vp(VkCommandBuffer cb, uint32_t w, uint32_t h)
{
   VkViewport v = {0, 0, (float)w, (float)h, 0, 1};
   VkRect2D s = {{0, 0}, {w, h}};
   vkCmdSetViewport(cb, 0, 1, &v);
   vkCmdSetScissor(cb, 0, 1, &s);
}

int
main(int argc, char **argv)
{
   const char *dir = argc > 1 ? argv[1] : ".";
   setvbuf(stdout, NULL, _IONBF, 0);
   char path[512];

   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "pvk-counters",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   VkInstance inst;
   CHECK(vkCreateInstance(&ici, NULL, &inst));
   uint32_t n = 1;
   CHECK(vkEnumeratePhysicalDevices(inst, &n, &pdev));
   if (n == 0) {
      fprintf(stderr, "no device\n");
      return 1;
   }
   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pdev, &props);
   printf("device: %s api %u.%u.%u\n", props.deviceName,
          VK_API_VERSION_MAJOR(props.apiVersion),
          VK_API_VERSION_MINOR(props.apiVersion),
          VK_API_VERSION_PATCH(props.apiVersion));
   vkGetPhysicalDeviceMemoryProperties(pdev, &mem_props);

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = 0,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkPhysicalDeviceVulkan11Features f11 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
      .multiview = VK_TRUE,
      .shaderDrawParameters = VK_TRUE,
   };
   VkPhysicalDeviceVulkan13Features f13 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
      .pNext = &f11,
   };
   VkPhysicalDeviceFeatures2 f2 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
      .pNext = &f13,
      .features = {.sampleRateShading = VK_TRUE, .largePoints = VK_TRUE,
                   .occlusionQueryPrecise = VK_TRUE,
                   .fullDrawIndexUint32 = VK_TRUE,
                   .drawIndirectFirstInstance = VK_TRUE,
                   .depthBiasClamp = VK_TRUE},
   };
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext = &f2,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   CHECK(vkCreateDevice(pdev, &dci, NULL, &dev));
   VkQueue queue;
   vkGetDeviceQueue(dev, 0, 0, &queue);

   /* Resources */
   struct buf vbo = make_buffer(4 * 32, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
   float verts[4][8] = {
      {-0.5f, -0.5f, 0.5f, 1, 1, 0, 0, 1},
      {0.5f, -0.5f, 0.5f, 1, 0, 1, 0, 1},
      {-0.5f, 0.5f, 0.5f, 1, 0, 0, 1, 1},
      {0.5f, 0.5f, 0.5f, 1, 1, 1, 1, 1},
   };
   memcpy(vbo.map, verts, sizeof(verts));
   struct buf ibo_inst = make_buffer(4 * 8, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
   float inst_offsets[4][2] = {{0, 0}, {0.1f, 0}, {0, 0.1f}, {0.1f, 0.1f}};
   memcpy(ibo_inst.map, inst_offsets, sizeof(inst_offsets));
   struct buf idx16 = make_buffer(64, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
   uint16_t i16[] = {0, 1, 2, 0xffff, 2, 1, 3};
   memcpy(idx16.map, i16, sizeof(i16));
   struct buf idx32 = make_buffer(64, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
   uint32_t i32[] = {0, 1, 2, 2, 1, 3};
   memcpy(idx32.map, i32, sizeof(i32));
   struct buf ubo = make_buffer(64, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
   float mvp[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
   memcpy(ubo.map, mvp, sizeof(mvp));
   struct buf ind = make_buffer(256, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
   VkDrawIndirectCommand *di = ind.map;
   *di = (VkDrawIndirectCommand){4, 3, 0, 1};
   VkDrawIndexedIndirectCommand *dii =
      (VkDrawIndexedIndirectCommand *)((char *)ind.map + 64);
   *dii = (VkDrawIndexedIndirectCommand){6, 2, 0, 0, 1};
   VkDispatchIndirectCommand *dpi =
      (VkDispatchIndirectCommand *)((char *)ind.map + 128);
   *dpi = (VkDispatchIndirectCommand){2, 2, 1};
   struct buf ssbo = make_buffer(64 * 1024, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                               VK_BUFFER_USAGE_TRANSFER_DST_BIT);
   struct buf staging = make_buffer(16 * 16 * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
   memset(staging.map, 0xff, 16 * 16 * 4);
   struct buf readback =
      make_buffer(W * H * 4 * 2, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
   struct buf qres = make_buffer(64, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

   const VkFormat cfmt = VK_FORMAT_R8G8B8A8_UNORM;
   const VkFormat dfmt = VK_FORMAT_D32_SFLOAT;
   struct img tex = make_image(cfmt, 16, 16, 1, VK_SAMPLE_COUNT_1_BIT,
                               VK_IMAGE_USAGE_SAMPLED_BIT |
                                  VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                               VK_IMAGE_ASPECT_COLOR_BIT);
   struct img color = make_image(cfmt, W, H, 1, VK_SAMPLE_COUNT_1_BIT,
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                 VK_IMAGE_ASPECT_COLOR_BIT);
   struct img depth = make_image(dfmt, W, H, 1, VK_SAMPLE_COUNT_1_BIT,
                                 VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                 VK_IMAGE_ASPECT_DEPTH_BIT);
   struct img msaa = make_image(cfmt, W, H, 1, VK_SAMPLE_COUNT_4_BIT,
                                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                VK_IMAGE_ASPECT_COLOR_BIT);
   struct img resolved = make_image(cfmt, W, H, 1, VK_SAMPLE_COUNT_1_BIT,
                                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                       VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                    VK_IMAGE_ASPECT_COLOR_BIT);
   struct img layered = make_image(cfmt, W, H, 2, VK_SAMPLE_COUNT_1_BIT,
                                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                   VK_IMAGE_ASPECT_COLOR_BIT);

   VkSamplerCreateInfo sci = {
      .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
      .magFilter = VK_FILTER_LINEAR,
      .minFilter = VK_FILTER_LINEAR,
      .maxLod = 1.0f,
   };
   VkSampler sampler;
   CHECK(vkCreateSampler(dev, &sci, NULL, &sampler));

   /* Descriptors */
   VkDescriptorSetLayoutBinding gfx_b[2] = {
      {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT},
      {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
       VK_SHADER_STAGE_FRAGMENT_BIT},
   };
   VkDescriptorSetLayoutCreateInfo dslci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 2,
      .pBindings = gfx_b,
   };
   VkDescriptorSetLayout gfx_dsl, cs_dsl;
   CHECK(vkCreateDescriptorSetLayout(dev, &dslci, NULL, &gfx_dsl));
   VkDescriptorSetLayoutBinding cs_b = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                        VK_SHADER_STAGE_COMPUTE_BIT};
   dslci.bindingCount = 1;
   dslci.pBindings = &cs_b;
   CHECK(vkCreateDescriptorSetLayout(dev, &dslci, NULL, &cs_dsl));

   VkDescriptorPoolSize ps[3] = {
      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4},
      {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4},
      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4},
   };
   VkDescriptorPoolCreateInfo dpci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 4,
      .poolSizeCount = 3,
      .pPoolSizes = ps,
   };
   VkDescriptorPool dpool;
   CHECK(vkCreateDescriptorPool(dev, &dpci, NULL, &dpool));
   VkDescriptorSet gfx_set, cs_set;
   VkDescriptorSetAllocateInfo dsai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = dpool,
      .descriptorSetCount = 1,
      .pSetLayouts = &gfx_dsl,
   };
   CHECK(vkAllocateDescriptorSets(dev, &dsai, &gfx_set));
   dsai.pSetLayouts = &cs_dsl;
   CHECK(vkAllocateDescriptorSets(dev, &dsai, &cs_set));
   VkDescriptorBufferInfo ubo_info = {ubo.buf, 0, 64};
   VkDescriptorImageInfo tex_info = {sampler, tex.view,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
   VkDescriptorBufferInfo ssbo_info = {ssbo.buf, 0, VK_WHOLE_SIZE};
   VkWriteDescriptorSet writes[3] = {
      {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = gfx_set,
       .dstBinding = 0, .descriptorCount = 1,
       .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
       .pBufferInfo = &ubo_info},
      {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = gfx_set,
       .dstBinding = 1, .descriptorCount = 1,
       .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
       .pImageInfo = &tex_info},
      {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = cs_set,
       .dstBinding = 0, .descriptorCount = 1,
       .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
       .pBufferInfo = &ssbo_info},
   };
   vkUpdateDescriptorSets(dev, 3, writes, 0, NULL);

   VkPushConstantRange gfx_pcr = {VK_SHADER_STAGE_VERTEX_BIT, 0, 16};
   VkPipelineLayoutCreateInfo plci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &gfx_dsl,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &gfx_pcr,
   };
   VkPipelineLayout gfx_layout, cs_layout, mv_layout;
   CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &gfx_layout));
   VkPushConstantRange cs_pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
   plci.pSetLayouts = &cs_dsl;
   plci.pPushConstantRanges = &cs_pcr;
   CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &cs_layout));
   plci.setLayoutCount = 0;
   plci.pushConstantRangeCount = 0;
   CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &mv_layout));

   snprintf(path, sizeof(path), "%s/tri.vert.spv", dir);
   VkShaderModule tri_vs = load_spv(path);
   snprintf(path, sizeof(path), "%s/tri.frag.spv", dir);
   VkShaderModule tri_fs = load_spv(path);
   snprintf(path, sizeof(path), "%s/mv.vert.spv", dir);
   VkShaderModule mv_vs = load_spv(path);
   snprintf(path, sizeof(path), "%s/mv.frag.spv", dir);
   VkShaderModule mv_fs = load_spv(path);
   snprintf(path, sizeof(path), "%s/fill.comp.spv", dir);
   VkShaderModule cs = load_spv(path);

   VkRenderPass rp_main = make_render_pass(cfmt, dfmt, VK_SAMPLE_COUNT_1_BIT,
                                           false, 0);
   VkRenderPass rp_msaa = make_render_pass(cfmt, VK_FORMAT_UNDEFINED,
                                           VK_SAMPLE_COUNT_4_BIT, true, 0);
   VkRenderPass rp_mv = make_render_pass(cfmt, VK_FORMAT_UNDEFINED,
                                         VK_SAMPLE_COUNT_1_BIT, false, 0x3);

   VkPipeline p_tri =
      make_gfx_pipeline(gfx_layout, rp_main, tri_vs, tri_fs,
                        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                        VK_SAMPLE_COUNT_1_BIT, true, true);
   VkPipeline p_pts =
      make_gfx_pipeline(gfx_layout, rp_main, tri_vs, tri_fs,
                        VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                        VK_SAMPLE_COUNT_1_BIT, true, true);
   VkPipeline p_lines =
      make_gfx_pipeline(gfx_layout, rp_main, tri_vs, tri_fs,
                        VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
                        VK_SAMPLE_COUNT_1_BIT, true, true);
   VkPipeline p_msaa =
      make_gfx_pipeline(gfx_layout, rp_msaa, tri_vs, tri_fs,
                        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                        VK_SAMPLE_COUNT_4_BIT, false, true);
   VkPipeline p_mv =
      make_gfx_pipeline(mv_layout, rp_mv, mv_vs, mv_fs,
                        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                        VK_SAMPLE_COUNT_1_BIT, false, false);

   VkComputePipelineCreateInfo cpci = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = cs,
                .pName = "main"},
      .layout = cs_layout,
   };
   VkPipeline p_cs;
   CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, NULL, &p_cs));

   VkImageView main_views[2] = {color.view, depth.view};
   VkImageView msaa_views[2] = {msaa.view, resolved.view};
   VkFramebufferCreateInfo fci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = rp_main,
      .attachmentCount = 2,
      .pAttachments = main_views,
      .width = W,
      .height = H,
      .layers = 1,
   };
   VkFramebuffer fb_main, fb_msaa, fb_mv, fb_layered;
   CHECK(vkCreateFramebuffer(dev, &fci, NULL, &fb_main));
   fci.renderPass = rp_msaa;
   fci.pAttachments = msaa_views;
   CHECK(vkCreateFramebuffer(dev, &fci, NULL, &fb_msaa));
   fci.renderPass = rp_mv;
   fci.attachmentCount = 1;
   fci.pAttachments = &layered.view;
   CHECK(vkCreateFramebuffer(dev, &fci, NULL, &fb_mv));
   VkRenderPass rp_layered = make_render_pass(cfmt, VK_FORMAT_UNDEFINED,
                                              VK_SAMPLE_COUNT_1_BIT, false, 0);
   fci.renderPass = rp_layered;
   fci.layers = 2;
   CHECK(vkCreateFramebuffer(dev, &fci, NULL, &fb_layered));

   VkQueryPoolCreateInfo qpci = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS,
      .queryCount = 3,
      .pipelineStatistics =
         VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT |
         VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT,
   };
   VkQueryPool qpool;
   CHECK(vkCreateQueryPool(dev, &qpci, NULL, &qpool));

   VkCommandPoolCreateInfo cpi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = 0,
   };
   VkCommandPool cpool;
   CHECK(vkCreateCommandPool(dev, &cpi, NULL, &cpool));
   VkCommandBuffer cbs[2];
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = cpool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   CHECK(vkAllocateCommandBuffers(dev, &cbai, &cbs[0]));
   cbai.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
   CHECK(vkAllocateCommandBuffers(dev, &cbai, &cbs[1]));
   VkCommandBuffer cb = cbs[0], sec = cbs[1];

   /* Secondary: a compute dispatch, replayed by the primary. */
   VkCommandBufferInheritanceInfo inh = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,
   };
   VkCommandBufferBeginInfo sbi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .pInheritanceInfo = &inh,
   };
   CHECK(vkBeginCommandBuffer(sec, &sbi));
   vkCmdBindPipeline(sec, VK_PIPELINE_BIND_POINT_COMPUTE, p_cs);
   vkCmdBindDescriptorSets(sec, VK_PIPELINE_BIND_POINT_COMPUTE, cs_layout, 0,
                           1, &cs_set, 0, NULL);
   uint32_t base2 = 2000;
   vkCmdPushConstants(sec, cs_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4,
                      &base2);
   vkCmdDispatch(sec, 1, 1, 1);
   CHECK(vkEndCommandBuffer(sec));

   VkCommandBufferBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   };
   CHECK(vkBeginCommandBuffer(cb, &bi));

   /* Upload the texture (meta copy) */
   barrier(cb, tex.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1);
   VkBufferImageCopy bic = {
      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .imageExtent = {16, 16, 1},
   };
   vkCmdCopyBufferToImage(cb, staging.buf, tex.img,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
   barrier(cb, tex.img, VK_IMAGE_ASPECT_COLOR_BIT,
           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
           VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1);

   /* Fill (precompiled kernel), compute direct + indirect + secondary */
   vkCmdFillBuffer(cb, ssbo.buf, 0, VK_WHOLE_SIZE, 0xdeadbeef);
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p_cs);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cs_layout, 0, 1,
                           &cs_set, 0, NULL);
   uint32_t base = 1000;
   vkCmdPushConstants(cb, cs_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &base);
   vkCmdDispatch(cb, 4, 2, 1);
   vkCmdDispatchIndirect(cb, ind.buf, 128);
   vkCmdExecuteCommands(cb, 1, &sec);

   vkCmdResetQueryPool(cb, qpool, 0, 3);

   /* Main pass */
   VkClearValue clears[2] = {{.color = {{0.1f, 0.2f, 0.3f, 1}}},
                             {.depthStencil = {1.0f, 0}}};
   VkRenderPassBeginInfo rpbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = rp_main,
      .framebuffer = fb_main,
      .renderArea = {{0, 0}, {W, H}},
      .clearValueCount = 2,
      .pClearValues = clears,
   };
   vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
   set_vp(cb, W, H);
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_tri);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, gfx_layout, 0,
                           1, &gfx_set, 0, NULL);
   float tint[4] = {1, 1, 1, 0.8f};
   vkCmdPushConstants(cb, gfx_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, tint);
   VkBuffer vbs[2] = {vbo.buf, ibo_inst.buf};
   VkDeviceSize offs[2] = {0, 0};
   vkCmdBindVertexBuffers(cb, 0, 2, vbs, offs);
   vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
   vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);

   vkCmdBeginQuery(cb, qpool, 0, 0);
   vkCmdDraw(cb, 3, 2, 1, 1);
   vkCmdEndQuery(cb, qpool, 0);

   vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP);
   vkCmdSetPrimitiveRestartEnable(cb, VK_TRUE);
   vkCmdBindIndexBuffer(cb, idx16.buf, 0, VK_INDEX_TYPE_UINT16);
   vkCmdDrawIndexed(cb, 7, 2, 0, 0, 0);

   vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
   vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
   vkCmdBeginQuery(cb, qpool, 1, 0);
   vkCmdDrawIndirect(cb, ind.buf, 0, 1, sizeof(VkDrawIndirectCommand));
   vkCmdEndQuery(cb, qpool, 1);
   vkCmdBindIndexBuffer(cb, idx32.buf, 4, VK_INDEX_TYPE_UINT32);
   vkCmdDrawIndexed(cb, 3, 1, 1, -1, 2);
   vkCmdBindIndexBuffer(cb, idx32.buf, 0, VK_INDEX_TYPE_UINT32);
   vkCmdDrawIndexedIndirect(cb, ind.buf, 64, 1,
                            sizeof(VkDrawIndexedIndirectCommand));

   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_pts);
   vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_POINT_LIST);
   vkCmdDraw(cb, 4, 1, 0, 0);
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_lines);
   vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP);
   vkCmdSetLineWidth(cb, 1.0f);
   vkCmdDraw(cb, 4, 1, 0, 0);
   vkCmdEndRenderPass(cb);

   /* A query that begins and ends with no batch around it. */
   vkCmdBeginQuery(cb, qpool, 2, 0);
   vkCmdEndQuery(cb, qpool, 2);

   vkCmdCopyQueryPoolResults(cb, qpool, 0, 3, qres.buf, 0, 24,
                             VK_QUERY_RESULT_64_BIT |
                                VK_QUERY_RESULT_WITH_AVAILABILITY_BIT |
                                VK_QUERY_RESULT_WAIT_BIT);

   /* MSAA with a resolve attachment (sample shading + alpha to coverage) */
   rpbi.renderPass = rp_msaa;
   rpbi.framebuffer = fb_msaa;
   rpbi.clearValueCount = 1;
   vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
   set_vp(cb, W, H);
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_msaa);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, gfx_layout, 0,
                           1, &gfx_set, 0, NULL);
   vkCmdPushConstants(cb, gfx_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, tint);
   vkCmdBindVertexBuffers(cb, 0, 2, vbs, offs);
   vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP);
   vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
   vkCmdDraw(cb, 4, 1, 0, 0);
   vkCmdEndRenderPass(cb);

   /* Multiview, two views */
   rpbi.renderPass = rp_mv;
   rpbi.framebuffer = fb_mv;
   vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
   set_vp(cb, W, H);
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_mv);
   vkCmdBindVertexBuffers(cb, 0, 1, vbs, offs);
   vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
   vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
   vkCmdDraw(cb, 3, 1, 0, 0);
   vkCmdEndRenderPass(cb);

   /* Layered framebuffer: vk_meta clears both layers with a gl_Layer
    * writing vertex shader, and an application draw only hits layer 0. */
   rpbi.renderPass = rp_layered;
   rpbi.framebuffer = fb_layered;
   vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
   set_vp(cb, W, H);
   VkClearAttachment ca = {
      .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
      .colorAttachment = 0,
      .clearValue = {.color = {{0, 1, 0, 1}}},
   };
   VkClearRect cr = {{{16, 16}, {64, 64}}, 0, 2};
   vkCmdClearAttachments(cb, 1, &ca, 1, &cr);
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_mv);
   vkCmdBindVertexBuffers(cb, 0, 1, vbs, offs);
   vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
   vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
   vkCmdDraw(cb, 3, 1, 0, 0);
   vkCmdEndRenderPass(cb);

   /* Blit, clear and read back */
   barrier(cb, resolved.img, VK_IMAGE_ASPECT_COLOR_BIT,
           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1);
   VkImageBlit blit = {
      .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .srcOffsets = {{0, 0, 0}, {W, H, 1}},
      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .dstOffsets = {{0, 0, 0}, {W / 2, H / 2, 1}},
   };
   vkCmdBlitImage(cb, color.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  resolved.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                  VK_FILTER_LINEAR);
   VkClearColorValue cc = {{1, 0, 1, 1}};
   VkImageSubresourceRange rng = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
   vkCmdClearColorImage(cb, resolved.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        &cc, 1, &rng);
   VkBufferImageCopy rb = {
      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .imageExtent = {W, H, 1},
   };
   vkCmdCopyImageToBuffer(cb, color.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          readback.buf, 1, &rb);
   rb.bufferOffset = W * H * 4;
   rb.imageSubresource.baseArrayLayer = 1;
   vkCmdCopyImageToBuffer(cb, layered.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          readback.buf, 1, &rb);
   CHECK(vkEndCommandBuffer(cb));

   VkFenceCreateInfo fci2 = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   VkFence fence;
   CHECK(vkCreateFence(dev, &fci2, NULL, &fence));
   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   int iterations = getenv("SMOKE_ITERATIONS") ? atoi(getenv("SMOKE_ITERATIONS")) : 2;
   for (int it = 0; it < iterations; it++) {
      /* The second submit exercises the batch re-issue path. */
      CHECK(vkQueueSubmit(queue, 1, &si, fence));
      /* On real hardware a broken job chain may never complete: give up
       * after SMOKE_TIMEOUT_S seconds (default 30) instead of hanging. */
      uint64_t timeout_ns =
         (uint64_t)(getenv("SMOKE_TIMEOUT_S") ? atoi(getenv("SMOKE_TIMEOUT_S")) : 30) *
         1000000000ull;
      VkResult wr = vkWaitForFences(dev, 1, &fence, VK_TRUE, timeout_ns);
      if (wr == VK_TIMEOUT) {
         fprintf(stderr, "pvk-smoke: TIMEOUT waiting for submit %d\n", it);
         return 2;
      }
      CHECK(wr);
      CHECK(vkResetFences(dev, 1, &fence));
   }
   CHECK(vkQueueWaitIdle(queue));

   uint32_t *px = readback.map;
   uint64_t *q = qres.map;
   printf("readback[0]=%08x ssbo[0]=%08x occlusion=%llu,%llu\n", px[0],
          ((uint32_t *)ssbo.map)[0], (unsigned long long)q[0],
          (unsigned long long)q[1]);

   /* SMOKE_PPM=<prefix>: write the main colour target and layer 1 of the
    * layered target as <prefix>-color.ppm / <prefix>-layer1.ppm so a hardware
    * run can be looked at. (Zero on the drm-shim, nothing executes there.) */
   if (getenv("SMOKE_PPM")) {
      static const char *names[2] = {"color", "layer1"};
      for (int i = 0; i < 2; i++) {
         snprintf(path, sizeof(path), "%s-%s.ppm", getenv("SMOKE_PPM"), names[i]);
         FILE *f = fopen(path, "wb");
         if (!f) {
            perror(path);
            continue;
         }
         fprintf(f, "P6\n%d %d\n255\n", W, H);
         const uint8_t *p8 = (const uint8_t *)readback.map + (size_t)i * W * H * 4;
         for (int k = 0; k < W * H; k++)
            fwrite(p8 + k * 4, 1, 3, f);
         fclose(f);
         printf("wrote %s\n", path);
      }
      /* A few numbers that are easy to compare between drivers. */
      uint32_t sum = 0;
      for (int k = 0; k < W * H * 2; k++)
         sum = sum * 31 + px[k];
      printf("readback hash=%08x center=%08x ssbo[1]=%08x ssbo[100]=%08x\n", sum,
             px[(H / 2) * W + W / 2], ((uint32_t *)ssbo.map)[1],
             ((uint32_t *)ssbo.map)[100]);
   }

   vkDeviceWaitIdle(dev);
   VkPipeline pipelines[] = {p_tri, p_pts, p_lines, p_msaa, p_mv, p_cs};
   for (unsigned i = 0; i < sizeof(pipelines) / sizeof(pipelines[0]); i++)
      vkDestroyPipeline(dev, pipelines[i], NULL);
   VkShaderModule modules[] = {tri_vs, tri_fs, mv_vs, mv_fs, cs};
   for (unsigned i = 0; i < sizeof(modules) / sizeof(modules[0]); i++)
      vkDestroyShaderModule(dev, modules[i], NULL);
   vkDestroyFence(dev, fence, NULL);
   vkDestroyCommandPool(dev, cpool, NULL);
   vkDestroyQueryPool(dev, qpool, NULL);
   vkDestroyFramebuffer(dev, fb_main, NULL);
   vkDestroyFramebuffer(dev, fb_msaa, NULL);
   vkDestroyFramebuffer(dev, fb_mv, NULL);
   vkDestroyFramebuffer(dev, fb_layered, NULL);
   vkDestroyRenderPass(dev, rp_layered, NULL);
   vkDestroyRenderPass(dev, rp_main, NULL);
   vkDestroyRenderPass(dev, rp_msaa, NULL);
   vkDestroyRenderPass(dev, rp_mv, NULL);
   vkDestroyPipelineLayout(dev, gfx_layout, NULL);
   vkDestroyPipelineLayout(dev, cs_layout, NULL);
   vkDestroyPipelineLayout(dev, mv_layout, NULL);
   vkDestroyDescriptorPool(dev, dpool, NULL);
   vkDestroyDescriptorSetLayout(dev, gfx_dsl, NULL);
   vkDestroyDescriptorSetLayout(dev, cs_dsl, NULL);
   vkDestroySampler(dev, sampler, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   printf("pvk-counters: OK\n");
   return 0;
}
