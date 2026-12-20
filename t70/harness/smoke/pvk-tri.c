/*
 * pvk-tri: the smallest useful first-hardware test for a Vulkan driver.
 *
 *   pvk-tri [clear|tri|compute|all] [output-prefix]
 *
 * Three independent offscreen stages, each with its own submit, a fence
 * timeout (TRI_TIMEOUT_S, default 20 s) and a self-check of the result:
 *
 *   clear    render pass that only clears a 256x256 RGBA8 target, readback.
 *            Exercises: fragment job / framebuffer descriptor, image copy.
 *   tri      one triangle from gl_VertexIndex with an interpolated colour.
 *            Exercises: the draw path (vertex+tiler job), varyings, blend.
 *   compute  one dispatch writing data[i] = 3 * i + 7 into a storage buffer.
 *            Exercises: compute job, descriptors, resource tables.
 *
 * Images are written as <prefix>-clear.ppm / <prefix>-tri.ppm. Exit status:
 * 0 = every requested stage passed, 1 = wrong result, 2 = timeout,
 * 3 = Vulkan error. The SPIR-V is compiled in (see build.sh), so the binary
 * is standalone.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "pvk_tri_vert.h"
#include "pvk_tri_frag.h"
#include "pvk_tri_comp.h"

#define W 256
#define H 256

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
static VkCommandPool pool;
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
   memset(b.map, 0xa5, size);
   return b;
}

static VkCommandBuffer
begin_cmd(void)
{
   VkCommandBufferAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(dev, &ai, &cb));
   VkCommandBufferBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   CHECK(vkBeginCommandBuffer(cb, &bi));
   return cb;
}

/* Returns 0 on success, 2 on timeout. */
static int
submit_wait(VkCommandBuffer cb, const char *what)
{
   CHECK(vkEndCommandBuffer(cb));
   VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   VkFence fence;
   CHECK(vkCreateFence(dev, &fci, NULL, &fence));
   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   printf("%s: submitting\n", what);
   CHECK(vkQueueSubmit(queue, 1, &si, fence));
   uint64_t secs = getenv("TRI_TIMEOUT_S") ? atoi(getenv("TRI_TIMEOUT_S")) : 20;
   VkResult r = vkWaitForFences(dev, 1, &fence, VK_TRUE, secs * 1000000000ull);
   if (r == VK_TIMEOUT) {
      printf("%s: TIMEOUT after %llu s (job never completed)\n", what,
             (unsigned long long)secs);
      return 2;
   }
   if (r != VK_SUCCESS) {
      printf("%s: vkWaitForFences returned %d\n", what, r);
      exit(3);
   }
   vkDestroyFence(dev, fence, NULL);
   printf("%s: completed\n", what);
   return 0;
}

static void
write_ppm(const char *prefix, const char *name, const uint8_t *rgba)
{
   char path[600];
   snprintf(path, sizeof(path), "%s-%s.ppm", prefix, name);
   FILE *f = fopen(path, "wb");
   if (!f) {
      perror(path);
      return;
   }
   fprintf(f, "P6\n%d %d\n255\n", W, H);
   for (int i = 0; i < W * H; i++)
      fwrite(rgba + i * 4, 1, 3, f);
   fclose(f);
   printf("wrote %s\n", path);
}

static bool
near(const uint8_t *p, int r, int g, int b, int a, int tol)
{
   return abs(p[0] - r) <= tol && abs(p[1] - g) <= tol &&
          abs(p[2] - b) <= tol && abs(p[3] - a) <= tol;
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

/* clear colour (0.25, 0.5, 0.75, 1.0) -> 64, 128, 191, 255 */
static const int clear_px[4] = {64, 128, 191, 255};

static int
stage_render(bool draw, const char *prefix)
{
   const char *name = draw ? "tri" : "clear";
   const VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;

   VkImageCreateInfo ici = {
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
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage img;
   CHECK(vkCreateImage(dev, &ici, NULL, &img));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(dev, img, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = find_mem(req.memoryTypeBits, 0),
   };
   VkDeviceMemory mem;
   CHECK(vkAllocateMemory(dev, &mai, NULL, &mem));
   CHECK(vkBindImageMemory(dev, img, mem, 0));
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
   VkSubpassDependency dep = {
      .srcSubpass = 0,
      .dstSubpass = VK_SUBPASS_EXTERNAL,
      .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
      .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
   };
   VkRenderPassCreateInfo rpci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &att,
      .subpassCount = 1,
      .pSubpasses = &sub,
      .dependencyCount = 1,
      .pDependencies = &dep,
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

   VkPipeline pipe = VK_NULL_HANDLE;
   VkPipelineLayout layout = VK_NULL_HANDLE;
   VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
   if (draw) {
      vs = make_module(pvk_tri_vert, sizeof(pvk_tri_vert));
      fs = make_module(pvk_tri_frag, sizeof(pvk_tri_frag));
      VkPipelineLayoutCreateInfo plci = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      };
      CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &layout));
      VkPipelineShaderStageCreateInfo stages[2] = {
         {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
         {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"},
      };
      VkPipelineVertexInputStateCreateInfo vi = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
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
         .layout = layout,
         .renderPass = rp,
      };
      CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipe));
      printf("%s: pipeline created\n", name);
   }

   struct buf rb = make_buffer(W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

   VkCommandBuffer cmd = begin_cmd();
   VkClearValue clear = {.color = {{0.25f, 0.5f, 0.75f, 1.0f}}};
   VkRenderPassBeginInfo rpbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = rp,
      .framebuffer = fb,
      .renderArea = {{0, 0}, {W, H}},
      .clearValueCount = 1,
      .pClearValues = &clear,
   };
   vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
   if (draw) {
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
      vkCmdDraw(cmd, 3, 1, 0, 0);
   }
   vkCmdEndRenderPass(cmd);
   VkBufferImageCopy copy = {
      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .imageExtent = {W, H, 1},
   };
   vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          rb.buf, 1, &copy);
   int ret = submit_wait(cmd, name);
   if (ret)
      return ret;

   const uint8_t *px = rb.map;
   write_ppm(prefix, name, px);
   const uint8_t *corner = px + (2 * W + 2) * 4;
   const uint8_t *center = px + ((H / 2) * W + W / 2) * 4;
   printf("%s: corner=%u,%u,%u,%u center=%u,%u,%u,%u\n", name, corner[0],
          corner[1], corner[2], corner[3], center[0], center[1], center[2],
          center[3]);

   bool ok = near(corner, clear_px[0], clear_px[1], clear_px[2], clear_px[3], 2);
   if (!draw) {
      unsigned bad = 0;
      for (int i = 0; i < W * H; i++)
         bad += !near(px + i * 4, clear_px[0], clear_px[1], clear_px[2],
                      clear_px[3], 2);
      printf("%s: %u of %u pixels differ from the clear colour\n", name, bad,
             W * H);
      ok = ok && bad == 0;
   } else {
      /* Vertices (-0.75,0.75) red, (0.75,0.75) green, (0,-0.75) blue: the
       * centre is inside, its colour is a mix whose channels sum to ~255. */
      unsigned inside = 0;
      for (int i = 0; i < W * H; i++)
         inside += !near(px + i * 4, clear_px[0], clear_px[1], clear_px[2],
                         clear_px[3], 2);
      int sum = center[0] + center[1] + center[2];
      /* The triangle covers 1.5 * 1.5 / 2 / 4 = 28.1% of the target. */
      unsigned expect = (unsigned)(W * H * 0.28125);
      printf("%s: %u pixels covered (expected about %u), centre sum %d (expected about 255)\n",
             name, inside, expect, sum);
      ok = ok && center[3] == 255 && abs(sum - 255) <= 6 &&
           center[0] > 30 && center[1] > 30 && center[2] > 30 &&
           inside > expect * 95 / 100 && inside < expect * 105 / 100;
   }
   printf("%s: %s\n", name, ok ? "PASS" : "WRONG RESULT");

   vkDeviceWaitIdle(dev);
   if (draw) {
      vkDestroyPipeline(dev, pipe, NULL);
      vkDestroyPipelineLayout(dev, layout, NULL);
      vkDestroyShaderModule(dev, vs, NULL);
      vkDestroyShaderModule(dev, fs, NULL);
   }
   vkDestroyFramebuffer(dev, fb, NULL);
   vkDestroyRenderPass(dev, rp, NULL);
   vkDestroyImageView(dev, view, NULL);
   vkDestroyImage(dev, img, NULL);
   vkFreeMemory(dev, mem, NULL);
   vkDestroyBuffer(dev, rb.buf, NULL);
   vkFreeMemory(dev, rb.mem, NULL);
   return ok ? 0 : 1;
}

#define N_ELEMS 1024

static int
stage_compute(void)
{
   struct buf data = make_buffer(N_ELEMS * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

   VkDescriptorSetLayoutBinding binding = {
      .binding = 0,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .descriptorCount = 1,
      .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
   };
   VkDescriptorSetLayoutCreateInfo dslci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 1,
      .pBindings = &binding,
   };
   VkDescriptorSetLayout dsl;
   CHECK(vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl));
   VkPipelineLayoutCreateInfo plci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &dsl,
   };
   VkPipelineLayout layout;
   CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &layout));
   VkDescriptorPoolSize dps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
   VkDescriptorPoolCreateInfo dpci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1,
      .poolSizeCount = 1,
      .pPoolSizes = &dps,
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
   VkDescriptorBufferInfo dbi = {data.buf, 0, VK_WHOLE_SIZE};
   VkWriteDescriptorSet wds = {
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = set,
      .dstBinding = 0,
      .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .pBufferInfo = &dbi,
   };
   vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);

   VkShaderModule cs = make_module(pvk_tri_comp, sizeof(pvk_tri_comp));
   VkComputePipelineCreateInfo cpci = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cs,
                .pName = "main"},
      .layout = layout,
   };
   VkPipeline pipe;
   CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, NULL, &pipe));
   printf("compute: pipeline created\n");

   VkCommandBuffer cmd = begin_cmd();
   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
   vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1,
                           &set, 0, NULL);
   vkCmdDispatch(cmd, N_ELEMS / 64, 1, 1);
   int ret = submit_wait(cmd, "compute");
   if (ret)
      return ret;

   const uint32_t *d = data.map;
   unsigned bad = 0, first_bad = 0;
   for (unsigned i = 0; i < N_ELEMS; i++) {
      if (d[i] != i * 3 + 7) {
         if (!bad)
            first_bad = i;
         bad++;
      }
   }
   printf("compute: data[0]=%u data[1]=%u data[1023]=%u, %u of %u wrong",
          d[0], d[1], d[N_ELEMS - 1], bad, N_ELEMS);
   if (bad)
      printf(" (first at %u: got 0x%08x, want 0x%08x)", first_bad, d[first_bad],
             first_bad * 3 + 7);
   printf("\ncompute: %s\n", bad ? "WRONG RESULT" : "PASS");

   vkDeviceWaitIdle(dev);
   vkDestroyPipeline(dev, pipe, NULL);
   vkDestroyShaderModule(dev, cs, NULL);
   vkDestroyDescriptorPool(dev, dpool, NULL);
   vkDestroyPipelineLayout(dev, layout, NULL);
   vkDestroyDescriptorSetLayout(dev, dsl, NULL);
   vkDestroyBuffer(dev, data.buf, NULL);
   vkFreeMemory(dev, data.mem, NULL);
   return bad ? 1 : 0;
}

int
main(int argc, char **argv)
{
   const char *stage = argc > 1 ? argv[1] : "all";
   const char *prefix = argc > 2 ? argv[2] : "pvk-tri";
   setvbuf(stdout, NULL, _IONBF, 0);

   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "pvk-tri",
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
   /* PVK_TRI_DEVICE=<index> picks another device than the first one. */
   uint32_t idx = getenv("PVK_TRI_DEVICE") ? atoi(getenv("PVK_TRI_DEVICE")) : 0;
   for (uint32_t i = 0; i < n; i++) {
      VkPhysicalDeviceProperties p;
      vkGetPhysicalDeviceProperties(pdevs[i], &p);
      printf("device %u%s: %s, api %u.%u.%u, driver 0x%x, vendor 0x%04x, id 0x%08x\n",
             i, i == idx ? " (used)" : "", p.deviceName,
             VK_API_VERSION_MAJOR(p.apiVersion),
             VK_API_VERSION_MINOR(p.apiVersion),
             VK_API_VERSION_PATCH(p.apiVersion), p.driverVersion, p.vendorID,
             p.deviceID);
   }
   if (idx >= n)
      return 3;
   pdev = pdevs[idx];
   vkGetPhysicalDeviceMemoryProperties(pdev, &mem_props);

   VkQueueFamilyProperties qf[16];
   uint32_t nqf = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(pdev, &nqf, qf);
   uint32_t family = UINT32_MAX;
   const VkQueueFlags want = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
   for (uint32_t i = 0; i < nqf; i++) {
      if ((qf[i].queueFlags & want) == want) {
         family = i;
         break;
      }
   }
   if (family == UINT32_MAX) {
      fprintf(stderr, "no graphics+compute queue family\n");
      return 3;
   }

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = family,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   CHECK(vkCreateDevice(pdev, &dci, NULL, &dev));
   vkGetDeviceQueue(dev, family, 0, &queue);
   VkCommandPoolCreateInfo cpci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = family,
   };
   CHECK(vkCreateCommandPool(dev, &cpci, NULL, &pool));
   printf("device created\n");

   bool all = !strcmp(stage, "all");
   int worst = 0, ran = 0;
   if (all || !strcmp(stage, "clear")) {
      int s = stage_render(false, prefix);
      worst = s > worst ? s : worst;
      ran++;
   }
   if (worst != 2 && (all || !strcmp(stage, "tri"))) {
      int s = stage_render(true, prefix);
      worst = s > worst ? s : worst;
      ran++;
   }
   if (worst != 2 && (all || !strcmp(stage, "compute"))) {
      int s = stage_compute();
      worst = s > worst ? s : worst;
      ran++;
   }
   if (!ran) {
      fprintf(stderr, "usage: pvk-tri [clear|tri|compute|all] [output-prefix]\n");
      return 3;
   }
   if (worst == 2) {
      /* The queue is stuck; tearing the device down could block too. */
      printf("pvk-tri: TIMEOUT\n");
      fflush(NULL);
      _Exit(2);
   }
   vkDestroyCommandPool(dev, pool, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   printf("pvk-tri: %s\n", worst ? "FAILED" : "OK");
   return worst;
}
