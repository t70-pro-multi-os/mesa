/*
 * Offscreen geometry shader test for the PanVK poly chain: every kind of draw
 * the chain has a path for, in one render pass, submitted twice.
 * Nothing executes on the drm-shim; the point is that it records and that
 * pandecode accepts the job chains (PANVK_DEBUG=trace).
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

#define W 64
#define H 64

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

static VkShaderModule
load_spv(const char *dir, const char *name)
{
   char path[512];
   snprintf(path, sizeof(path), "%s/%s.spv", dir, name);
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

static VkPipeline
make_pipeline(VkPipelineLayout layout, VkShaderModule vs, VkShaderModule gs,
              VkShaderModule fs, VkPrimitiveTopology topo, bool discard)
{
   VkPipelineShaderStageCreateInfo stages[3];
   uint32_t n = 0;
   stages[n++] = (VkPipelineShaderStageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"};
   if (gs) {
      stages[n++] = (VkPipelineShaderStageCreateInfo){
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_GEOMETRY_BIT, .module = gs, .pName = "main"};
   }
   stages[n++] = (VkPipelineShaderStageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"};

   VkVertexInputBindingDescription bindings[2] = {
      {0, 16, VK_VERTEX_INPUT_RATE_VERTEX},
      {1, 8, VK_VERTEX_INPUT_RATE_INSTANCE},
   };
   VkVertexInputAttributeDescription attrs[2] = {
      {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
      {1, 1, VK_FORMAT_R32G32_SFLOAT, 0},
   };
   VkPipelineVertexInputStateCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
      .vertexBindingDescriptionCount = 2,
      .pVertexBindingDescriptions = bindings,
      .vertexAttributeDescriptionCount = 2,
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
      .cullMode = VK_CULL_MODE_NONE,
      .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
      .rasterizerDiscardEnable = discard,
      .lineWidth = 1.0f,
   };
   VkPipelineMultisampleStateCreateInfo ms = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   };
   VkPipelineDepthStencilStateCreateInfo ds = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
   };
   VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xf};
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
   VkFormat cfmt = VK_FORMAT_R8G8B8A8_UNORM;
   VkPipelineRenderingCreateInfo ri = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
      .colorAttachmentCount = 1,
      .pColorAttachmentFormats = &cfmt,
   };
   VkGraphicsPipelineCreateInfo gpci = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .pNext = &ri,
      .stageCount = n,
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
   };
   VkPipeline p;
   CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &p));
   return p;
}

int
main(int argc, char **argv)
{
   const char *dir = argc > 1 ? argv[1] : ".";
   /* Optional: number of extra heap-using draws, to exercise the batch
    * split. */
   const int many = argc > 2 ? atoi(argv[2]) : 0;
   setvbuf(stdout, NULL, _IONBF, 0);

   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "pvk-gs",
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
   VkPhysicalDeviceFeatures feats;
   vkGetPhysicalDeviceFeatures(pdev, &feats);
   if (!feats.geometryShader) {
      printf("pvk-gs: geometryShader not supported (panvk_enable_gs_xfb=true?)\n");
      return 77;
   }
   vkGetPhysicalDeviceMemoryProperties(pdev, &mem_props);

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkPhysicalDeviceVulkan11Features f11 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
      .shaderDrawParameters = VK_TRUE,
   };
   VkPhysicalDeviceVulkan13Features f13 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
      .pNext = &f11,
      .dynamicRendering = VK_TRUE,
   };
   VkPhysicalDeviceFeatures2 f2 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
      .pNext = &f13,
      .features = {.geometryShader = VK_TRUE,
                   .drawIndirectFirstInstance = VK_TRUE},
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

   struct buf vbo = make_buffer(8 * 16, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
   float verts[8][4] = {
      {-0.5f, -0.5f, 0.5f, 1}, {0.5f, -0.5f, 0.5f, 1}, {-0.5f, 0.5f, 0.5f, 1},
      {0.5f, 0.5f, 0.5f, 1},   {0.0f, 0.0f, 0.5f, 1},  {0.2f, 0.0f, 0.5f, 1},
      {0.0f, 0.2f, 0.5f, 1},   {0.2f, 0.2f, 0.5f, 1},
   };
   memcpy(vbo.map, verts, sizeof(verts));
   struct buf inst_vbo = make_buffer(4 * 8, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
   float inst_offsets[4][2] = {{0, 0}, {0.1f, 0}, {0, 0.1f}, {0.1f, 0.1f}};
   memcpy(inst_vbo.map, inst_offsets, sizeof(inst_offsets));
   struct buf idx16 = make_buffer(64, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
   uint16_t i16[] = {0, 1, 2, 3, 0xffff, 4, 5, 6, 7};
   memcpy(idx16.map, i16, sizeof(i16));
   struct buf idx32 = make_buffer(64, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
   uint32_t i32[] = {0, 1, 2, 2, 1, 3, 0xffffffff, 4, 5, 6};
   memcpy(idx32.map, i32, sizeof(i32));
   struct buf ubo = make_buffer(64, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
   memset(ubo.map, 0, 64);
   struct buf ind = make_buffer(256, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
   *(VkDrawIndirectCommand *)ind.map = (VkDrawIndirectCommand){6, 2, 1, 1};
   *(VkDrawIndexedIndirectCommand *)((char *)ind.map + 64) =
      (VkDrawIndexedIndirectCommand){9, 2, 0, 0, 1};
   *(VkDrawIndirectCommand *)((char *)ind.map + 128) =
      (VkDrawIndirectCommand){0, 0, 0, 0};

   const VkFormat cfmt = VK_FORMAT_R8G8B8A8_UNORM;
   VkImageCreateInfo imci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = cfmt,
      .extent = {W, H, 1},
      .mipLevels = 1,
      .arrayLayers = 2,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
   };
   VkImage img;
   CHECK(vkCreateImage(dev, &imci, NULL, &img));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(dev, img, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex =
         find_mem(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
   };
   VkDeviceMemory img_mem;
   CHECK(vkAllocateMemory(dev, &mai, NULL, &img_mem));
   CHECK(vkBindImageMemory(dev, img, img_mem, 0));
   VkImageViewCreateInfo vci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = img,
      .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
      .format = cfmt,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2},
   };
   VkImageView view;
   CHECK(vkCreateImageView(dev, &vci, NULL, &view));

   VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
                                     VK_SHADER_STAGE_GEOMETRY_BIT};
   VkDescriptorSetLayoutCreateInfo dslci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 1,
      .pBindings = &b,
   };
   VkDescriptorSetLayout dsl;
   CHECK(vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl));
   VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1};
   VkDescriptorPoolCreateInfo dpci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1,
      .poolSizeCount = 1,
      .pPoolSizes = &ps,
   };
   VkDescriptorPool dpool;
   CHECK(vkCreateDescriptorPool(dev, &dpci, NULL, &dpool));
   VkDescriptorSetAllocateInfo dsai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = dpool,
      .descriptorSetCount = 1,
      .pSetLayouts = &dsl,
   };
   VkDescriptorSet set;
   CHECK(vkAllocateDescriptorSets(dev, &dsai, &set));
   VkDescriptorBufferInfo dbi = {ubo.buf, 0, 64};
   VkWriteDescriptorSet wds = {
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = set,
      .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
      .pBufferInfo = &dbi,
   };
   vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);

   VkPushConstantRange pcr = {VK_SHADER_STAGE_VERTEX_BIT, 0, 16};
   VkPipelineLayoutCreateInfo plci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &dsl,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pcr,
   };
   VkPipelineLayout layout;
   CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &layout));

   VkShaderModule vs = load_spv(dir, "gs.vert");
   VkShaderModule plain_vs = load_spv(dir, "plain.vert");
   VkShaderModule gs_static = load_spv(dir, "gs_static.geom");
   VkShaderModule gs_dyn = load_spv(dir, "gs_dyn.geom");
   VkShaderModule gs_layer = load_spv(dir, "gs_layer.geom");
   VkShaderModule fs = load_spv(dir, "gs.frag");

   VkPipeline p_static = make_pipeline(
      layout, vs, gs_static, fs, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false);
   VkPipeline p_dyn = make_pipeline(layout, vs, gs_dyn, fs,
                                    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false);
   VkPipeline p_layer = make_pipeline(layout, vs, gs_layer, fs,
                                      VK_PRIMITIVE_TOPOLOGY_POINT_LIST, false);
   VkPipeline p_discard = make_pipeline(
      layout, vs, gs_static, fs, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, true);
   VkPipeline p_plain = make_pipeline(layout, plain_vs, VK_NULL_HANDLE, fs,
                                      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false);

   VkCommandPoolCreateInfo cpci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
   };
   VkCommandPool cpool;
   CHECK(vkCreateCommandPool(dev, &cpci, NULL, &cpool));
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = cpool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(dev, &cbai, &cb));

   VkCommandBufferBeginInfo cbbi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   };
   CHECK(vkBeginCommandBuffer(cb, &cbbi));

   VkImageMemoryBarrier imb = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = img,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2},
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0,
                        NULL, 0, NULL, 1, &imb);

   VkRenderingAttachmentInfo att = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = view,
      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
   };
   VkRenderingInfo ri = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
      .renderArea = {{0, 0}, {W, H}},
      .layerCount = 2,
      .colorAttachmentCount = 1,
      .pColorAttachments = &att,
   };
   vkCmdBeginRendering(cb, &ri);

   VkViewport v = {0, 0, W, H, 0, 1};
   VkRect2D s = {{0, 0}, {W, H}};
   vkCmdSetViewport(cb, 0, 1, &v);
   vkCmdSetScissor(cb, 0, 1, &s);
   VkBuffer vbs[2] = {vbo.buf, inst_vbo.buf};
   VkDeviceSize offs[2] = {0, 0};
   vkCmdBindVertexBuffers(cb, 0, 2, vbs, offs);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1,
                           &set, 0, NULL);
   float tint[4] = {1, 1, 1, 1};
   vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, tint);

   VkPipeline gs_pipes[2] = {p_static, p_dyn};
   for (int p = 0; p < 2; p++) {
      vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, gs_pipes[p]);

      /* 1. direct */
      vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
      vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
      vkCmdDraw(cb, 6, 1, 0, 0);

      /* 2. direct, instanced, first instance */
      vkCmdDraw(cb, 3, 3, 1, 1);

      /* 3. direct indexed, no restart */
      vkCmdBindIndexBuffer(cb, idx32.buf, 0, VK_INDEX_TYPE_UINT32);
      vkCmdDrawIndexed(cb, 6, 2, 0, 1, 1);

      /* 4. direct indexed strip with restart (unrolled on the GPU) */
      vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP);
      vkCmdSetPrimitiveRestartEnable(cb, VK_TRUE);
      vkCmdBindIndexBuffer(cb, idx16.buf, 0, VK_INDEX_TYPE_UINT16);
      vkCmdDrawIndexed(cb, 9, 2, 0, 0, 1);

      /* 5. indexed indirect strip with restart */
      vkCmdDrawIndexedIndirect(cb, ind.buf, 64, 1, 0);

      /* 6. indexed list with restart enabled, 32-bit */
      vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
      vkCmdBindIndexBuffer(cb, idx32.buf, 0, VK_INDEX_TYPE_UINT32);
      vkCmdDrawIndexed(cb, 10, 1, 0, 0, 0);

      /* 7. indirect */
      vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
      vkCmdDrawIndirect(cb, ind.buf, 0, 1, 0);

      /* 8. indexed indirect, no restart */
      vkCmdDrawIndexedIndirect(cb, ind.buf, 64, 1, 0);

      /* 9. indirect, empty command */
      vkCmdDrawIndirect(cb, ind.buf, 128, 1, 0);
   }

   /* 10. without geometry shader in between, then with again */
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_plain);
   vkCmdDraw(cb, 3, 1, 0, 0);
   vkCmdDrawIndirect(cb, ind.buf, 0, 1, 0);
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_static);
   vkCmdDraw(cb, 3, 1, 0, 0);

   /* 11. geometry shader writing gl_Layer: replayed on both layers */
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_layer);
   vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_POINT_LIST);
   vkCmdDraw(cb, 4, 1, 0, 0);
   vkCmdDrawIndirect(cb, ind.buf, 0, 1, 0);

   /* 12. rasterizer discard: nothing to do yet */
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_discard);
   vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
   vkCmdDraw(cb, 3, 1, 0, 0);

   /* 13. many heap-using draws: batch split */
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_dyn);
   for (int i = 0; i < many; i++)
      vkCmdDrawIndirect(cb, ind.buf, 0, 1, 0);

   vkCmdEndRendering(cb);
   CHECK(vkEndCommandBuffer(cb));

   VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   VkFence fence;
   CHECK(vkCreateFence(dev, &fci, NULL, &fence));
   for (int it = 0; it < 2; it++) {
      VkSubmitInfo si = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &cb,
      };
      CHECK(vkQueueSubmit(queue, 1, &si, fence));
      VkResult wr = vkWaitForFences(dev, 1, &fence, VK_TRUE, 30000000000ull);
      if (wr == VK_TIMEOUT) {
         fprintf(stderr, "pvk-gs: TIMEOUT waiting for submit %d\n", it);
         return 2;
      }
      CHECK(wr);
      CHECK(vkResetFences(dev, 1, &fence));
   }
   CHECK(vkQueueWaitIdle(queue));
   vkDeviceWaitIdle(dev);

   VkPipeline pipelines[] = {p_static, p_dyn, p_layer, p_discard, p_plain};
   for (unsigned i = 0; i < sizeof(pipelines) / sizeof(pipelines[0]); i++)
      vkDestroyPipeline(dev, pipelines[i], NULL);
   VkShaderModule modules[] = {vs, plain_vs, gs_static, gs_dyn, gs_layer, fs};
   for (unsigned i = 0; i < sizeof(modules) / sizeof(modules[0]); i++)
      vkDestroyShaderModule(dev, modules[i], NULL);
   vkDestroyFence(dev, fence, NULL);
   vkDestroyCommandPool(dev, cpool, NULL);
   vkDestroyPipelineLayout(dev, layout, NULL);
   vkDestroyDescriptorPool(dev, dpool, NULL);
   vkDestroyDescriptorSetLayout(dev, dsl, NULL);
   vkDestroyImageView(dev, view, NULL);
   vkDestroyImage(dev, img, NULL);
   vkFreeMemory(dev, img_mem, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   printf("pvk-gs: OK\n");
   return 0;
}
