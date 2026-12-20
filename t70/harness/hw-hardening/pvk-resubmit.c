/*
 * pvk-resubmit: one command buffer, recorded once, submitted three times.
 *
 *   pvk-resubmit [output-prefix]
 *
 * What the GPU patches in a job chain (job types, counts, FAUs, attribute
 * offsets, workgroup counts) must come out the same every time the chain
 * runs. The command buffer holds:
 *
 *   render pass (64x64 RGBA8, cleared to black)
 *     indirect draw          6 vertices (a box in the top half), 2
 *                            instances, firstInstance 2
 *     indexed indirect draw  6 indices, vertexOffset 6 (a box in the bottom
 *                            half), 1 instance, firstInstance 5
 *     direct draw            6 vertices (a box in the bottom half), 1
 *                            instance, firstInstance 7
 *   indirect dispatch        (2, 1, 1) workgroups of 64 invocations writing
 *                            data[i] = 3 * i + 7 + 1000 * gl_NumWorkGroups.x
 *   copy of the image to a buffer
 *
 * A per-instance attribute moves the box of instance k to column k of 8
 * columns (8 pixels wide each). Expected after every submission: top half
 * covered in columns 2 and 3, bottom half in columns 5 and 7, nothing else;
 * data[i] = 3 * i + 2007 for the 128 invocations. If the base instance were
 * added to the attribute offsets once per submission, the second submission
 * would cover columns 4, 5 (top) and none (bottom, column 10 is off screen).
 *
 * The readback buffers are filled with 0xa5 before each submission, so
 * "nothing was written" can be told apart. Exit status: 0 = all three
 * submissions right and identical, 1 = wrong or different results,
 * 2 = timeout, 3 = Vulkan error. Needs drawIndirectFirstInstance.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "pvk_resubmit_vert.h"
#include "pvk_resubmit_frag.h"
#include "pvk_resubmit_comp.h"

#define W 64
#define H 64
#define COLS 8
#define SUBMITS 3
#define INVOCATIONS 128

#define CHECK(x)                                                               \
   do {                                                                        \
      VkResult _r = (x);                                                       \
      if (_r != VK_SUCCESS) {                                                  \
         fprintf(stderr, "%s:%d: %s failed: %d\n", __FILE__, __LINE__, #x, _r);\
         exit(3);                                                              \
      }                                                                        \
   } while (0)

static VkDevice dev;
static VkPhysicalDevice pdev;
static VkQueue queue;
static VkPhysicalDeviceMemoryProperties mem_props;

static uint32_t
find_mem(uint32_t bits, VkMemoryPropertyFlags flags)
{
   for (uint32_t i = 0; i < mem_props.memoryTypeCount; i++) {
      if ((bits & (1u << i)) &&
          (mem_props.memoryTypes[i].propertyFlags & flags) == flags)
         return i;
   }
   fprintf(stderr, "no memory type for flags %x\n", flags);
   exit(3);
}

struct buf {
   VkBuffer buf;
   VkDeviceMemory mem;
   void *map;
   VkDeviceSize size;
};

static struct buf
make_buffer(VkDeviceSize size, VkBufferUsageFlags usage)
{
   struct buf b = {.size = size};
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
   memset(b.map, 0xa5, size);
   return b;
}

static VkShaderModule
make_module(const uint32_t *code, size_t size)
{
   VkShaderModuleCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = size,
      .pCode = code,
   };
   VkShaderModule m;
   CHECK(vkCreateShaderModule(dev, &ci, NULL, &m));
   return m;
}

static void
write_ppm(const char *prefix, int submit, const uint8_t *rgba)
{
   char path[600];
   snprintf(path, sizeof(path), "%s-%d.ppm", prefix, submit);
   FILE *f = fopen(path, "wb");
   if (!f)
      return;
   fprintf(f, "P6\n%d %d\n255\n", W, H);
   for (int i = 0; i < W * H; i++)
      fwrite(rgba + i * 4, 1, 3, f);
   fclose(f);
}

/* Which columns of a half (0 = top, 1 = bottom) are covered: the pixel at
 * the centre of the column and of the half is red. */
static unsigned
covered_columns(const uint8_t *rgba, int half)
{
   unsigned mask = 0;
   const int y = half ? (3 * H) / 4 : H / 4;

   for (int c = 0; c < COLS; c++) {
      const int x = c * (W / COLS) + W / COLS / 2;
      const uint8_t *p = rgba + (y * W + x) * 4;

      if (p[0] > 200 && p[3] > 200)
         mask |= 1u << c;
   }
   return mask;
}

static bool
all_a5(const void *data, size_t size)
{
   const uint8_t *p = data;

   for (size_t i = 0; i < size; i++) {
      if (p[i] != 0xa5)
         return false;
   }
   return true;
}

int
main(int argc, char **argv)
{
   const char *prefix = argc > 1 ? argv[1] : "pvk-resubmit";
   setvbuf(stdout, NULL, _IONBF, 0);

   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "pvk-resubmit",
      .apiVersion = VK_API_VERSION_1_1,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   VkInstance inst;
   CHECK(vkCreateInstance(&ici, NULL, &inst));
   VkPhysicalDevice pdevs[8];
   uint32_t n = 8;
   VkResult r = vkEnumeratePhysicalDevices(inst, &n, pdevs);
   if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || n == 0) {
      fprintf(stderr, "no Vulkan device (result %d, count %u)\n", r, n);
      return 3;
   }
   pdev = pdevs[0];
   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pdev, &props);
   printf("device: %s\n", props.deviceName);
   vkGetPhysicalDeviceMemoryProperties(pdev, &mem_props);

   VkPhysicalDeviceFeatures feats;
   vkGetPhysicalDeviceFeatures(pdev, &feats);
   if (!feats.drawIndirectFirstInstance) {
      fprintf(stderr, "drawIndirectFirstInstance is not supported\n");
      return 3;
   }

   VkQueueFamilyProperties qf[16];
   uint32_t nqf = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(pdev, &nqf, qf);
   uint32_t family = UINT32_MAX;
   const VkQueueFlags want = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
   for (uint32_t i = 0; i < nqf && family == UINT32_MAX; i++) {
      if ((qf[i].queueFlags & want) == want)
         family = i;
   }
   if (family == UINT32_MAX)
      return 3;

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = family,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkPhysicalDeviceFeatures enable = {.drawIndirectFirstInstance = VK_TRUE};
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
      .pEnabledFeatures = &enable,
   };
   CHECK(vkCreateDevice(pdev, &dci, NULL, &dev));
   vkGetDeviceQueue(dev, family, 0, &queue);

   /* Vertex data: two boxes 0.2 wide around x = 0 (top half, then bottom
    * half), six vertices each. Per-instance attribute: the x offset of
    * column k, -0.875 + 0.25 * k, for 16 instances (8 and up off screen). */
   const float boxes[2][6][2] = {
      {{-0.1f, -0.9f}, {0.1f, -0.9f}, {0.1f, -0.1f},
       {-0.1f, -0.9f}, {0.1f, -0.1f}, {-0.1f, -0.1f}},
      {{-0.1f, 0.1f}, {0.1f, 0.1f}, {0.1f, 0.9f},
       {-0.1f, 0.1f}, {0.1f, 0.9f}, {-0.1f, 0.9f}},
   };
   struct buf vb = make_buffer(sizeof(boxes), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
   memcpy(vb.map, boxes, sizeof(boxes));
   struct buf ib_inst = make_buffer(16 * sizeof(float),
                                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
   for (int k = 0; k < 16; k++)
      ((float *)ib_inst.map)[k] = -0.875f + 0.25f * k;
   struct buf ib = make_buffer(6 * sizeof(uint16_t),
                               VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
   for (int i = 0; i < 6; i++)
      ((uint16_t *)ib.map)[i] = i;

   struct buf args = make_buffer(256, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
   const VkDrawIndirectCommand draw_cmd = {
      .vertexCount = 6, .instanceCount = 2, .firstVertex = 0,
      .firstInstance = 2,
   };
   const VkDrawIndexedIndirectCommand indexed_cmd = {
      .indexCount = 6, .instanceCount = 1, .firstIndex = 0,
      .vertexOffset = 6, .firstInstance = 5,
   };
   const VkDispatchIndirectCommand dispatch_cmd = {2, 1, 1};
   memcpy((uint8_t *)args.map + 0, &draw_cmd, sizeof(draw_cmd));
   memcpy((uint8_t *)args.map + 64, &indexed_cmd, sizeof(indexed_cmd));
   memcpy((uint8_t *)args.map + 128, &dispatch_cmd, sizeof(dispatch_cmd));

   struct buf ssbo = make_buffer(INVOCATIONS * sizeof(uint32_t),
                                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
   struct buf readback = make_buffer(W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

   /* Render target. */
   const VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
   VkImageCreateInfo imci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = fmt,
      .extent = {W, H, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
   };
   VkImage img;
   CHECK(vkCreateImage(dev, &imci, NULL, &img));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(dev, img, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = find_mem(req.memoryTypeBits, 0),
   };
   VkDeviceMemory img_mem;
   CHECK(vkAllocateMemory(dev, &mai, NULL, &img_mem));
   CHECK(vkBindImageMemory(dev, img, img_mem, 0));
   VkImageViewCreateInfo vci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = img,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = fmt,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
   };
   VkImageView view;
   CHECK(vkCreateImageView(dev, &vci, NULL, &view));

   VkAttachmentDescription att = {
      .format = fmt,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
   };
   VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
   VkSubpassDescription sub = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &ref,
   };
   VkSubpassDependency deps[2] = {
      {
         .srcSubpass = VK_SUBPASS_EXTERNAL,
         .dstSubpass = 0,
         .srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT |
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                         VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
         .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT |
                          VK_ACCESS_SHADER_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                          VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
      },
      {
         .srcSubpass = 0,
         .dstSubpass = VK_SUBPASS_EXTERNAL,
         .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
         .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
      },
   };
   VkRenderPassCreateInfo rpci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &att,
      .subpassCount = 1,
      .pSubpasses = &sub,
      .dependencyCount = 2,
      .pDependencies = deps,
   };
   VkRenderPass rp;
   CHECK(vkCreateRenderPass(dev, &rpci, NULL, &rp));
   VkFramebufferCreateInfo fbci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = rp,
      .attachmentCount = 1,
      .pAttachments = &view,
      .width = W,
      .height = H,
      .layers = 1,
   };
   VkFramebuffer fb;
   CHECK(vkCreateFramebuffer(dev, &fbci, NULL, &fb));

   /* Graphics pipeline. */
   VkShaderModule vs = make_module(pvk_resubmit_vert, sizeof(pvk_resubmit_vert));
   VkShaderModule fs = make_module(pvk_resubmit_frag, sizeof(pvk_resubmit_frag));
   VkPipelineLayoutCreateInfo plci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
   };
   VkPipelineLayout gfx_layout;
   CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &gfx_layout));
   VkPipelineShaderStageCreateInfo stages[2] = {
      {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
       .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
      {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
       .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"},
   };
   VkVertexInputBindingDescription bindings[2] = {
      {0, 2 * sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX},
      {1, sizeof(float), VK_VERTEX_INPUT_RATE_INSTANCE},
   };
   VkVertexInputAttributeDescription attrs[2] = {
      {0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
      {1, 1, VK_FORMAT_R32_SFLOAT, 0},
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
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   };
   VkViewport vp = {0, 0, W, H, 0, 1};
   VkRect2D sc = {{0, 0}, {W, H}};
   VkPipelineViewportStateCreateInfo vps = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1, .pViewports = &vp,
      .scissorCount = 1, .pScissors = &sc,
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
   VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xf};
   VkPipelineColorBlendStateCreateInfo cb = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1, .pAttachments = &cba,
   };
   VkGraphicsPipelineCreateInfo gpci = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .stageCount = 2, .pStages = stages,
      .pVertexInputState = &vi,
      .pInputAssemblyState = &ia,
      .pViewportState = &vps,
      .pRasterizationState = &rs,
      .pMultisampleState = &ms,
      .pColorBlendState = &cb,
      .layout = gfx_layout,
      .renderPass = rp,
   };
   VkPipeline gfx;
   CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &gfx));

   /* Compute pipeline: one storage buffer. */
   VkDescriptorSetLayoutBinding dslb = {
      .binding = 0,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .descriptorCount = 1,
      .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
   };
   VkDescriptorSetLayoutCreateInfo dslci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 1,
      .pBindings = &dslb,
   };
   VkDescriptorSetLayout dsl;
   CHECK(vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl));
   VkPipelineLayoutCreateInfo cplci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &dsl,
   };
   VkPipelineLayout cs_layout;
   CHECK(vkCreatePipelineLayout(dev, &cplci, NULL, &cs_layout));
   VkShaderModule cs =
      make_module(pvk_resubmit_comp, sizeof(pvk_resubmit_comp));
   VkComputePipelineCreateInfo cpci = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_COMPUTE_BIT,
         .module = cs,
         .pName = "main",
      },
      .layout = cs_layout,
   };
   VkPipeline comp;
   CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, NULL, &comp));
   VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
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
   VkDescriptorBufferInfo dbi = {ssbo.buf, 0, VK_WHOLE_SIZE};
   VkWriteDescriptorSet wds = {
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = set,
      .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .pBufferInfo = &dbi,
   };
   vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);

   /* The command buffer, recorded once. */
   VkCommandPoolCreateInfo cpoolci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = family,
   };
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &cpoolci, NULL, &pool));
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer cmd;
   CHECK(vkAllocateCommandBuffers(dev, &cbai, &cmd));
   VkCommandBufferBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   };
   CHECK(vkBeginCommandBuffer(cmd, &bi));

   VkClearValue clear = {.color = {{0, 0, 0, 1}}};
   VkRenderPassBeginInfo rpbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = rp,
      .framebuffer = fb,
      .renderArea = {{0, 0}, {W, H}},
      .clearValueCount = 1,
      .pClearValues = &clear,
   };
   vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gfx);
   VkBuffer vbs[2] = {vb.buf, ib_inst.buf};
   VkDeviceSize offs[2] = {0, 0};
   vkCmdBindVertexBuffers(cmd, 0, 2, vbs, offs);
   vkCmdBindIndexBuffer(cmd, ib.buf, 0, VK_INDEX_TYPE_UINT16);
   vkCmdDrawIndirect(cmd, args.buf, 0, 1, sizeof(VkDrawIndirectCommand));
   vkCmdDrawIndexedIndirect(cmd, args.buf, 64, 1,
                            sizeof(VkDrawIndexedIndirectCommand));
   vkCmdDraw(cmd, 6, 1, 6, 7);
   vkCmdEndRenderPass(cmd);

   VkBufferImageCopy region = {
      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .imageExtent = {W, H, 1},
   };
   vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          readback.buf, 1, &region);

   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, comp);
   vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cs_layout, 0,
                           1, &set, 0, NULL);
   vkCmdDispatchIndirect(cmd, args.buf, 128);

   VkMemoryBarrier mb = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
   };
   vkCmdPipelineBarrier(cmd,
                        VK_PIPELINE_STAGE_TRANSFER_BIT |
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0,
                        NULL);
   CHECK(vkEndCommandBuffer(cmd));

   /* Submit it three times. */
   uint8_t *images[SUBMITS];
   uint32_t *datas[SUBMITS];
   int status = 0;
   const uint64_t secs =
      getenv("TRI_TIMEOUT_S") ? atoi(getenv("TRI_TIMEOUT_S")) : 20;

   for (int s = 0; s < SUBMITS; s++) {
      memset(readback.map, 0xa5, readback.size);
      memset(ssbo.map, 0xa5, ssbo.size);

      VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      VkFence fence;
      CHECK(vkCreateFence(dev, &fci, NULL, &fence));
      VkSubmitInfo si = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &cmd,
      };
      CHECK(vkQueueSubmit(queue, 1, &si, fence));
      r = vkWaitForFences(dev, 1, &fence, VK_TRUE, secs * 1000000000ull);
      if (r == VK_TIMEOUT) {
         printf("submission %d: TIMEOUT after %llu s\n", s + 1,
                (unsigned long long)secs);
         printf("pvk-resubmit: TIMEOUT\n");
         fflush(NULL);
         _Exit(2);
      }
      CHECK(r);
      vkDestroyFence(dev, fence, NULL);

      images[s] = malloc(readback.size);
      datas[s] = malloc(ssbo.size);
      memcpy(images[s], readback.map, readback.size);
      memcpy(datas[s], ssbo.map, ssbo.size);
      write_ppm(prefix, s + 1, images[s]);

      const unsigned top = covered_columns(images[s], 0);
      const unsigned bottom = covered_columns(images[s], 1);
      unsigned data_ok = 0;
      for (int i = 0; i < INVOCATIONS; i++)
         data_ok += datas[s][i] == (uint32_t)(3 * i + 7 + 1000 * 2);

      const bool image_written = !all_a5(images[s], readback.size);
      const bool data_written = !all_a5(datas[s], ssbo.size);
      const bool ok = top == 0x0c && bottom == 0xa0 &&
                      data_ok == INVOCATIONS;

      printf("submission %d: image %s, columns top 0x%02x (want 0x0c) "
             "bottom 0x%02x (want 0xa0); data %s, %u/%d right%s\n",
             s + 1, image_written ? "written" : "NOT WRITTEN", top, bottom,
             data_written ? "written" : "NOT WRITTEN", data_ok, INVOCATIONS,
             ok ? "" : "  <- WRONG");
      if (!ok)
         status = 1;

      if (s > 0) {
         const bool same_image = !memcmp(images[s], images[0], readback.size);
         const bool same_data = !memcmp(datas[s], datas[0], ssbo.size);
         if (!same_image || !same_data) {
            printf("submission %d differs from submission 1:%s%s\n", s + 1,
                   same_image ? "" : " image", same_data ? "" : " data");
            status = 1;
         }
      }
   }

   vkDeviceWaitIdle(dev);
   vkDestroyCommandPool(dev, pool, NULL);
   vkDestroyPipeline(dev, gfx, NULL);
   vkDestroyPipeline(dev, comp, NULL);
   vkDestroyShaderModule(dev, vs, NULL);
   vkDestroyShaderModule(dev, fs, NULL);
   vkDestroyShaderModule(dev, cs, NULL);
   vkDestroyPipelineLayout(dev, gfx_layout, NULL);
   vkDestroyPipelineLayout(dev, cs_layout, NULL);
   vkDestroyDescriptorPool(dev, dpool, NULL);
   vkDestroyDescriptorSetLayout(dev, dsl, NULL);
   vkDestroyFramebuffer(dev, fb, NULL);
   vkDestroyRenderPass(dev, rp, NULL);
   vkDestroyImageView(dev, view, NULL);
   vkDestroyImage(dev, img, NULL);
   vkFreeMemory(dev, img_mem, NULL);
   struct buf *bufs[] = {&vb, &ib_inst, &ib, &args, &ssbo, &readback};
   for (unsigned i = 0; i < sizeof(bufs) / sizeof(bufs[0]); i++) {
      vkDestroyBuffer(dev, bufs[i]->buf, NULL);
      vkFreeMemory(dev, bufs[i]->mem, NULL);
   }
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   printf("pvk-resubmit: %s\n", status ? "WRONG RESULT" : "OK");
   return status;
}
