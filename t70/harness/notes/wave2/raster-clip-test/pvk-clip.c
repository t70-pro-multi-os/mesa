/* Offscreen test of clip distances on PanVK: monolithic pipelines with and
 * without fragment shader, early fragment tests, a fragment shader that
 * reads fewer distances than are written, and pipeline libraries linked
 * without optimization (fragment shader compiled alone). A second pass does
 * the same on 4-sample targets: per-sample clip coverage, a fragment shader
 * with a sample mask of its own, sample shading, and fragment shader
 * libraries that do not know the sample count, linked for 1 and 4 samples.
 * Prints OK when
 * every submit completes; rendering is not checked.
 *
 *   ./build.sh && ./run.sh <builddir> [gpu id]
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "clip0_vert.h"
#include "clip2_vert.h"
#include "clip5_vert.h"
#include "clip8_vert.h"
#include "col_frag.h"
#include "early_frag.h"
#include "mask_frag.h"
#include "read_frag.h"

#define W 64
#define H 64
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
static VkPhysicalDeviceMemoryProperties mem_props;
static VkPipelineLayout layout;
static const VkFormat color_fmt = VK_FORMAT_R8G8B8A8_UNORM;
static const VkFormat depth_fmt = VK_FORMAT_D32_SFLOAT;

/* State of the pipelines and targets made next. */
static VkSampleCountFlagBits g_samples = VK_SAMPLE_COUNT_1_BIT;
static bool g_sample_shading;
/* A fragment shader library is made without multisample state. */
static bool g_fs_lib_no_ms;

static VkImageView
make_target(VkFormat fmt, VkImageUsageFlags usage, VkImageAspectFlags aspect)
{
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = fmt,
      .extent = {W, H, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = g_samples,
      .usage = usage,
   };
   VkImage img;
   CHECK(vkCreateImage(dev, &ici, NULL, &img));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(dev, img, &req);
   uint32_t type = 0;
   while (!(req.memoryTypeBits & (1u << type)))
      type++;
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = type,
   };
   VkDeviceMemory mem;
   CHECK(vkAllocateMemory(dev, &mai, NULL, &mem));
   CHECK(vkBindImageMemory(dev, img, mem, 0));
   VkImageViewCreateInfo vci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = img,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = fmt,
      .subresourceRange = {aspect, 0, 1, 0, 1},
   };
   VkImageView view;
   CHECK(vkCreateImageView(dev, &vci, NULL, &view));
   return view;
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

enum part {
   PART_VI = 1,
   PART_PRE = 2,
   PART_FS = 4,
   PART_OUT = 8,
   PART_ALL = 15,
};

/* A pipeline, or the library that holds the given parts of one. */
static VkPipeline
make_pipeline(unsigned parts, VkShaderModule vs, VkShaderModule fs,
              bool library, uint32_t lib_count, const VkPipeline *libs)
{
   VkPipelineShaderStageCreateInfo stages[2];
   uint32_t stage_count = 0;

   if ((parts & PART_PRE) && vs) {
      stages[stage_count++] = (VkPipelineShaderStageCreateInfo){
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vs,
         .pName = "main",
      };
   }
   if ((parts & PART_FS) && fs) {
      stages[stage_count++] = (VkPipelineShaderStageCreateInfo){
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = fs,
         .pName = "main",
      };
   }

   VkPipelineVertexInputStateCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
   };
   VkPipelineInputAssemblyStateCreateInfo ia = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   };
   VkViewport viewport = {0, 0, W, H, 0, 1};
   VkRect2D scissor = {{0, 0}, {W, H}};
   VkPipelineViewportStateCreateInfo vp = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .pViewports = &viewport,
      .scissorCount = 1,
      .pScissors = &scissor,
   };
   VkPipelineRasterizationStateCreateInfo rs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode = VK_CULL_MODE_NONE,
      .lineWidth = 1.0f,
   };
   VkPipelineMultisampleStateCreateInfo ms = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = g_samples,
      .sampleShadingEnable = g_sample_shading,
      .minSampleShading = 1.0f,
   };
   VkPipelineDepthStencilStateCreateInfo ds = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
      .depthTestEnable = VK_TRUE,
      .depthWriteEnable = VK_TRUE,
      .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL,
   };
   VkPipelineColorBlendAttachmentState att = {.colorWriteMask = 0xf};
   VkPipelineColorBlendStateCreateInfo cb = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &att,
   };
   VkPipelineLibraryCreateInfoKHR link = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR,
      .libraryCount = lib_count,
      .pLibraries = libs,
   };
   VkGraphicsPipelineLibraryCreateInfoEXT gpl = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT,
      .pNext = lib_count ? &link : NULL,
      .flags =
         ((parts & PART_VI) ? VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT : 0) |
         ((parts & PART_PRE) ? VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT : 0) |
         ((parts & PART_FS) ? VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT : 0) |
         ((parts & PART_OUT) ? VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT : 0),
   };
   VkPipelineRenderingCreateInfo ri = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
      .pNext = library ? (void *)&gpl : (lib_count ? (void *)&link : NULL),
      .colorAttachmentCount = 1,
      .pColorAttachmentFormats = &color_fmt,
      .depthAttachmentFormat = depth_fmt,
   };
   VkGraphicsPipelineCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .pNext = &ri,
      .flags = library ? VK_PIPELINE_CREATE_LIBRARY_BIT_KHR : 0,
      .stageCount = stage_count,
      .pStages = stages,
      .pVertexInputState = (parts & PART_VI) ? &vi : NULL,
      .pInputAssemblyState = (parts & PART_VI) ? &ia : NULL,
      .pViewportState = (parts & PART_PRE) ? &vp : NULL,
      .pRasterizationState = (parts & PART_PRE) ? &rs : NULL,
      .pMultisampleState =
         ((parts & PART_OUT) || ((parts & PART_FS) && !g_fs_lib_no_ms)) ? &ms
                                                                        : NULL,
      .pDepthStencilState = (parts & PART_FS) ? &ds : NULL,
      .pColorBlendState = (parts & PART_OUT) ? &cb : NULL,
      .layout = layout,
   };
   VkPipeline p;
   CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &p));
   return p;
}

int
main(void)
{
   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   VkInstance inst;
   CHECK(vkCreateInstance(&ici, NULL, &inst));
   uint32_t count = 1;
   vkEnumeratePhysicalDevices(inst, &count, &pdev);
   if (!count) {
      fprintf(stderr, "no device\n");
      return 3;
   }
   vkGetPhysicalDeviceMemoryProperties(pdev, &mem_props);

   VkPhysicalDeviceFeatures feats;
   vkGetPhysicalDeviceFeatures(pdev, &feats);
   const bool clip = feats.shaderClipDistance;
   if (!clip)
      printf("pvk-clip: shaderClipDistance is not supported, every vertex "
             "shader is the one without clip distances\n");

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gplf = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT,
      .graphicsPipelineLibrary = VK_TRUE,
   };
   VkPhysicalDeviceVulkan13Features f13 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
      .pNext = &gplf,
      .dynamicRendering = VK_TRUE,
   };
   VkPhysicalDeviceFeatures enabled = {
      .shaderClipDistance = clip,
      .sampleRateShading = feats.sampleRateShading,
   };
   const char *exts[] = {"VK_KHR_pipeline_library",
                         "VK_EXT_graphics_pipeline_library"};
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext = &f13,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
      .enabledExtensionCount = 2,
      .ppEnabledExtensionNames = exts,
      .pEnabledFeatures = &enabled,
   };
   CHECK(vkCreateDevice(pdev, &dci, NULL, &dev));
   VkQueue queue;
   vkGetDeviceQueue(dev, 0, 0, &queue);

   VkPipelineLayoutCreateInfo plci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
   };
   CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &layout));

#define MOD(n) make_module(n, sizeof(n))
   VkShaderModule clip0 = MOD(clip0_vert);
   VkShaderModule clip2 = clip ? MOD(clip2_vert) : clip0;
   VkShaderModule clip5 = clip ? MOD(clip5_vert) : clip0;
   VkShaderModule clip8 = clip ? MOD(clip8_vert) : clip0;
   VkShaderModule col = MOD(col_frag), early = MOD(early_frag);
   VkShaderModule rd = clip ? MOD(read_frag) : col;
   VkShaderModule smask = MOD(mask_frag);

   /* Monolithic: the fragment shader knows the stage in front of it. */
   VkPipeline mono[] = {
      make_pipeline(PART_ALL, clip2, col, false, 0, NULL),
      make_pipeline(PART_ALL, clip2, VK_NULL_HANDLE, false, 0, NULL),
      make_pipeline(PART_ALL, clip0, VK_NULL_HANDLE, false, 0, NULL),
      make_pipeline(PART_ALL, clip8, early, false, 0, NULL),
      make_pipeline(PART_ALL, clip5, rd, false, 0, NULL),
      make_pipeline(PART_ALL, clip8, VK_NULL_HANDLE, false, 0, NULL),
      make_pipeline(PART_ALL, clip0, col, false, 0, NULL),
      make_pipeline(PART_ALL, clip2, col, false, 0, NULL),
   };

   /* Libraries: each fragment shader is compiled alone. */
   VkPipeline vi_lib = make_pipeline(PART_VI, 0, 0, true, 0, NULL);
   VkPipeline out_lib = make_pipeline(PART_OUT, 0, 0, true, 0, NULL);
   VkShaderModule lib_vs[] = {clip0, clip2, clip5, clip8};
   VkShaderModule lib_fs[] = {col, early, rd};
   VkPipeline pre_libs[4], fs_libs[3], linked[12];
   for (unsigned i = 0; i < 4; i++)
      pre_libs[i] = make_pipeline(PART_PRE, lib_vs[i], 0, true, 0, NULL);
   for (unsigned i = 0; i < 3; i++)
      fs_libs[i] = make_pipeline(PART_FS, 0, lib_fs[i], true, 0, NULL);
   for (unsigned v = 0; v < 4; v++) {
      for (unsigned f = 0; f < 3; f++) {
         VkPipeline libs[] = {vi_lib, pre_libs[v], fs_libs[f], out_lib};
         linked[v * 3 + f] = make_pipeline(0, 0, 0, false, 4, libs);
      }
   }

   /* Fragment shader libraries that do not know the number of samples,
    * linked for one sample here and for four below. */
   VkPipeline fs_libs_any[4], linked_any1[8], linked_any4[8];
   VkShaderModule any_fs[] = {col, early, rd, smask};
   g_fs_lib_no_ms = true;
   for (unsigned i = 0; i < 4; i++)
      fs_libs_any[i] = make_pipeline(PART_FS, 0, any_fs[i], true, 0, NULL);
   g_fs_lib_no_ms = false;
   for (unsigned v = 0; v < 2; v++) {
      for (unsigned f = 0; f < 4; f++) {
         VkPipeline libs[] = {vi_lib, pre_libs[v * 3], fs_libs_any[f], out_lib};
         linked_any1[v * 4 + f] = make_pipeline(0, 0, 0, false, 4, libs);
      }
   }

   VkImageView color = make_target(color_fmt, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                   VK_IMAGE_ASPECT_COLOR_BIT);
   VkImageView depth = make_target(depth_fmt,
                                   VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                   VK_IMAGE_ASPECT_DEPTH_BIT);

   VkCommandPoolCreateInfo cpci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
   };
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &cpci, NULL, &pool));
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

   VkRenderingAttachmentInfo catt = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = color,
      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
   };
   VkRenderingAttachmentInfo datt = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = depth,
      .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .clearValue.depthStencil.depth = 1.0f,
   };
   VkRenderingInfo rinfo = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
      .renderArea = {{0, 0}, {W, H}},
      .layerCount = 1,
      .colorAttachmentCount = 1,
      .pColorAttachments = &catt,
      .pDepthAttachment = &datt,
   };
   vkCmdBeginRendering(cmd, &rinfo);
   for (unsigned i = 0; i < sizeof(mono) / sizeof(mono[0]); i++) {
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mono[i]);
      vkCmdDraw(cmd, 3, 1, 0, 0);
   }
   for (unsigned i = 0; i < 12; i++) {
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, linked[i]);
      vkCmdDraw(cmd, 3, 1, 0, 0);
   }
   /* Back to a draw without fragment shader after library pipelines. */
   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mono[1]);
   vkCmdDraw(cmd, 3, 1, 0, 0);
   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mono[2]);
   vkCmdDraw(cmd, 3, 1, 0, 0);
   for (unsigned i = 0; i < 8; i++) {
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, linked_any1[i]);
      vkCmdDraw(cmd, 3, 1, 0, 0);
   }
   vkCmdEndRendering(cmd);

   /* The same on four samples. */
   g_samples = VK_SAMPLE_COUNT_4_BIT;
   VkPipeline ms4[] = {
      make_pipeline(PART_ALL, clip2, col, false, 0, NULL),
      make_pipeline(PART_ALL, clip2, VK_NULL_HANDLE, false, 0, NULL),
      make_pipeline(PART_ALL, clip8, early, false, 0, NULL),
      make_pipeline(PART_ALL, clip5, rd, false, 0, NULL),
      make_pipeline(PART_ALL, clip8, smask, false, 0, NULL),
      make_pipeline(PART_ALL, clip0, smask, false, 0, NULL),
      make_pipeline(PART_ALL, clip0, col, false, 0, NULL),
      VK_NULL_HANDLE,
      VK_NULL_HANDLE,
   };
   unsigned ms4_count = 7;
   if (feats.sampleRateShading) {
      g_sample_shading = true;
      ms4[ms4_count++] = make_pipeline(PART_ALL, clip8, col, false, 0, NULL);
      ms4[ms4_count++] = make_pipeline(PART_ALL, clip5, rd, false, 0, NULL);
      g_sample_shading = false;
   }
   VkPipeline out_lib4 = make_pipeline(PART_OUT, 0, 0, true, 0, NULL);
   for (unsigned v = 0; v < 2; v++) {
      for (unsigned f = 0; f < 4; f++) {
         VkPipeline libs[] = {vi_lib, pre_libs[v * 3], fs_libs_any[f], out_lib4};
         linked_any4[v * 4 + f] = make_pipeline(0, 0, 0, false, 4, libs);
      }
   }
   catt.imageView = make_target(color_fmt, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                VK_IMAGE_ASPECT_COLOR_BIT);
   datt.imageView = make_target(depth_fmt,
                                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                VK_IMAGE_ASPECT_DEPTH_BIT);
   vkCmdBeginRendering(cmd, &rinfo);
   for (unsigned i = 0; i < ms4_count; i++) {
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ms4[i]);
      vkCmdDraw(cmd, 3, 1, 0, 0);
   }
   for (unsigned i = 0; i < 8; i++) {
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, linked_any4[i]);
      vkCmdDraw(cmd, 3, 1, 0, 0);
   }
   vkCmdEndRendering(cmd);
   CHECK(vkEndCommandBuffer(cmd));

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cmd,
   };
   for (unsigned i = 0; i < 2; i++) {
      CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(queue));
   }

   CHECK(vkDeviceWaitIdle(dev));
   for (unsigned i = 0; i < sizeof(mono) / sizeof(mono[0]); i++)
      vkDestroyPipeline(dev, mono[i], NULL);
   for (unsigned i = 0; i < 12; i++)
      vkDestroyPipeline(dev, linked[i], NULL);
   for (unsigned i = 0; i < 4; i++)
      vkDestroyPipeline(dev, pre_libs[i], NULL);
   for (unsigned i = 0; i < 3; i++)
      vkDestroyPipeline(dev, fs_libs[i], NULL);
   for (unsigned i = 0; i < ms4_count; i++)
      vkDestroyPipeline(dev, ms4[i], NULL);
   for (unsigned i = 0; i < 8; i++) {
      vkDestroyPipeline(dev, linked_any1[i], NULL);
      vkDestroyPipeline(dev, linked_any4[i], NULL);
   }
   for (unsigned i = 0; i < 4; i++)
      vkDestroyPipeline(dev, fs_libs_any[i], NULL);
   vkDestroyPipeline(dev, out_lib4, NULL);
   vkDestroyPipeline(dev, vi_lib, NULL);
   vkDestroyPipeline(dev, out_lib, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   printf("pvk-clip: OK\n");
   return 0;
}
