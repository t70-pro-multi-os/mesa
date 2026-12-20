/* One tessellated draw on PanVK, offscreen, with the pieces CTS does not
 * combine: transform feedback captured from the evaluation shader of an
 * indirect draw, and a primitives generated query around a tessellated draw
 * without a geometry shader under conditional rendering.
 *
 *   pvk-tess-xfb <tri|iso|pt> [xfb] [indirect] [indexed] [cond] [query]
 *
 *   tri|iso|pt  triangles, isolines, triangles in point mode
 *   xfb         the evaluation shader captures, transform feedback is active
 *   indirect    vkCmdDrawIndirect (vkCmdDrawIndexedIndirect with indexed)
 *   cond        the draw is inside a conditional rendering block whose
 *               predicate fails
 *   query       the draw is inside a primitives generated query
 *
 * Prints OK when the submit completes; nothing is read back.
 *
 *   ./build.sh && ./run.sh <builddir> <outdir> tri xfb indirect
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "iso_tese.h"
#include "iso_xfb_tese.h"
#include "pt_tese.h"
#include "pt_xfb_tese.h"
#include "t_frag.h"
#include "t_tesc.h"
#include "t_vert.h"
#include "tri_tese.h"
#include "tri_xfb_tese.h"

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
static const VkFormat color_fmt = VK_FORMAT_R8G8B8A8_UNORM;

static VkDeviceMemory
alloc(VkMemoryRequirements req, VkMemoryPropertyFlags want)
{
   uint32_t type = 0;
   for (; type < mem_props.memoryTypeCount; type++) {
      if ((req.memoryTypeBits & (1u << type)) &&
          (mem_props.memoryTypes[type].propertyFlags & want) == want)
         break;
   }
   if (type == mem_props.memoryTypeCount) {
      fprintf(stderr, "no memory type\n");
      exit(3);
   }
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = type,
   };
   VkDeviceMemory mem;
   CHECK(vkAllocateMemory(dev, &mai, NULL, &mem));
   return mem;
}

static VkBuffer
make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, const void *data,
            size_t data_size)
{
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = usage,
   };
   VkBuffer buf;
   CHECK(vkCreateBuffer(dev, &bci, NULL, &buf));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(dev, buf, &req);
   VkDeviceMemory mem = alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   CHECK(vkBindBufferMemory(dev, buf, mem, 0));
   void *map;
   CHECK(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &map));
   memset(map, 0, size);
   if (data)
      memcpy(map, data, data_size);
   vkUnmapMemory(dev, mem);
   return buf;
}

static VkImageView
make_target(void)
{
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = color_fmt,
      .extent = {W, H, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
   };
   VkImage img;
   CHECK(vkCreateImage(dev, &ici, NULL, &img));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(dev, img, &req);
   CHECK(vkBindImageMemory(dev, img, alloc(req, 0), 0));
   VkImageViewCreateInfo vci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = img,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = color_fmt,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
   };
   VkImageView view;
   CHECK(vkCreateImageView(dev, &vci, NULL, &view));
   return view;
}

static VkPipelineShaderStageCreateInfo
stage(VkShaderStageFlagBits s, const uint32_t *code, size_t size)
{
   VkShaderModuleCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = size,
      .pCode = code,
   };
   VkShaderModule m;
   CHECK(vkCreateShaderModule(dev, &ci, NULL, &m));
   return (VkPipelineShaderStageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = s,
      .module = m,
      .pName = "main",
   };
}

int
main(int argc, char **argv)
{
   enum { TRI, ISO, PT } domain = TRI;
   bool xfb = false, indirect = false, indexed = false, cond = false,
        query = false;

   for (int i = 1; i < argc; i++) {
      if (!strcmp(argv[i], "tri"))
         domain = TRI;
      else if (!strcmp(argv[i], "iso"))
         domain = ISO;
      else if (!strcmp(argv[i], "pt"))
         domain = PT;
      else if (!strcmp(argv[i], "xfb"))
         xfb = true;
      else if (!strcmp(argv[i], "indirect"))
         indirect = true;
      else if (!strcmp(argv[i], "indexed"))
         indexed = true;
      else if (!strcmp(argv[i], "cond"))
         cond = true;
      else if (!strcmp(argv[i], "query"))
         query = true;
      else {
         fprintf(stderr, "unknown argument %s\n", argv[i]);
         return 2;
      }
   }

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

   VkPhysicalDevicePrimitivesGeneratedQueryFeaturesEXT pgq = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVES_GENERATED_QUERY_FEATURES_EXT,
   };
   VkPhysicalDeviceConditionalRenderingFeaturesEXT crf = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT,
      .pNext = &pgq,
   };
   VkPhysicalDeviceTransformFeedbackFeaturesEXT xfbf = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT,
      .pNext = &crf,
   };
   VkPhysicalDeviceVulkan13Features f13 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
      .pNext = &xfbf,
   };
   VkPhysicalDeviceFeatures2 f2 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
      .pNext = &f13,
   };
   vkGetPhysicalDeviceFeatures2(pdev, &f2);
   if (!f2.features.tessellationShader || !xfbf.transformFeedback ||
       !crf.conditionalRendering || !pgq.primitivesGeneratedQuery) {
      printf("pvk-tess-xfb: SKIP (tessellationShader %d, transformFeedback "
             "%d, conditionalRendering %d, primitivesGeneratedQuery %d)\n",
             f2.features.tessellationShader, xfbf.transformFeedback,
             crf.conditionalRendering, pgq.primitivesGeneratedQuery);
      return 77;
   }

   /* Only what is used is enabled. */
   f2.features = (VkPhysicalDeviceFeatures){.tessellationShader = VK_TRUE};
   f13 = (VkPhysicalDeviceVulkan13Features){
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
      .pNext = &xfbf,
      .dynamicRendering = VK_TRUE,
   };
   xfbf.geometryStreams = VK_FALSE;
   crf.inheritedConditionalRendering = VK_FALSE;
   pgq.primitivesGeneratedQueryWithRasterizerDiscard = VK_FALSE;
   pgq.primitivesGeneratedQueryWithNonZeroStreams = VK_FALSE;

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   const char *exts[] = {"VK_EXT_transform_feedback",
                         "VK_EXT_conditional_rendering",
                         "VK_EXT_primitives_generated_query"};
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext = &f2,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
      .enabledExtensionCount = 3,
      .ppEnabledExtensionNames = exts,
   };
   CHECK(vkCreateDevice(pdev, &dci, NULL, &dev));
   VkQueue queue;
   vkGetDeviceQueue(dev, 0, 0, &queue);

#define PROC(n) PFN_vk##n n = (PFN_vk##n)vkGetDeviceProcAddr(dev, "vk" #n)
   PROC(CmdBindTransformFeedbackBuffersEXT);
   PROC(CmdBeginTransformFeedbackEXT);
   PROC(CmdEndTransformFeedbackEXT);
   PROC(CmdBeginConditionalRenderingEXT);
   PROC(CmdEndConditionalRenderingEXT);

   VkPipelineLayoutCreateInfo plci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
   };
   VkPipelineLayout layout;
   CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &layout));

#define TES(n) stage(VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, n, sizeof(n))
   VkPipelineShaderStageCreateInfo tes;
   switch (domain) {
   case TRI:
      tes = xfb ? TES(tri_xfb_tese) : TES(tri_tese);
      break;
   case ISO:
      tes = xfb ? TES(iso_xfb_tese) : TES(iso_tese);
      break;
   default:
      tes = xfb ? TES(pt_xfb_tese) : TES(pt_tese);
      break;
   }
   VkPipelineShaderStageCreateInfo stages[] = {
      stage(VK_SHADER_STAGE_VERTEX_BIT, t_vert, sizeof(t_vert)),
      stage(VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, t_tesc, sizeof(t_tesc)),
      tes,
      stage(VK_SHADER_STAGE_FRAGMENT_BIT, t_frag, sizeof(t_frag)),
   };

   VkPipelineVertexInputStateCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
   };
   VkPipelineInputAssemblyStateCreateInfo ia = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
   };
   VkPipelineTessellationStateCreateInfo ts = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO,
      .patchControlPoints = 3,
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
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   };
   VkPipelineColorBlendAttachmentState att = {.colorWriteMask = 0xf};
   VkPipelineColorBlendStateCreateInfo cb = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &att,
   };
   VkPipelineRenderingCreateInfo ri = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
      .colorAttachmentCount = 1,
      .pColorAttachmentFormats = &color_fmt,
   };
   VkGraphicsPipelineCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .pNext = &ri,
      .stageCount = 4,
      .pStages = stages,
      .pVertexInputState = &vi,
      .pInputAssemblyState = &ia,
      .pTessellationState = &ts,
      .pViewportState = &vp,
      .pRasterizationState = &rs,
      .pMultisampleState = &ms,
      .pColorBlendState = &cb,
      .layout = layout,
   };
   VkPipeline pipeline;
   CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &pci, NULL,
                                   &pipeline));

   /* Two patches of three vertices. */
   const VkDrawIndirectCommand draw = {6, 1, 0, 0};
   const VkDrawIndexedIndirectCommand idraw = {6, 1, 0, 0, 0};
   const uint16_t indices[] = {0, 1, 2, 3, 4, 5};
   const uint32_t predicate = 0;
   VkBuffer draw_buf =
      indexed ? make_buffer(sizeof(idraw), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                            &idraw, sizeof(idraw))
              : make_buffer(sizeof(draw), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                            &draw, sizeof(draw));
   VkBuffer index_buf = make_buffer(
      sizeof(indices), VK_BUFFER_USAGE_INDEX_BUFFER_BIT, indices,
      sizeof(indices));
   VkBuffer pred_buf = make_buffer(
      sizeof(predicate), VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT,
      &predicate, sizeof(predicate));
   const VkDeviceSize xfb_size = 4096;
   VkBuffer xfb_buf = make_buffer(
      xfb_size, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT, NULL, 0);

   VkQueryPoolCreateInfo qpci = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT,
      .queryCount = 1,
   };
   VkQueryPool qpool;
   CHECK(vkCreateQueryPool(dev, &qpci, NULL, &qpool));

   VkImageView color = make_target();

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
   vkCmdResetQueryPool(cmd, qpool, 0, 1);

   VkRenderingAttachmentInfo catt = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = color,
      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
   };
   VkRenderingInfo rinfo = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
      .renderArea = {{0, 0}, {W, H}},
      .layerCount = 1,
      .colorAttachmentCount = 1,
      .pColorAttachments = &catt,
   };
   vkCmdBeginRendering(cmd, &rinfo);
   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
   if (indexed)
      vkCmdBindIndexBuffer(cmd, index_buf, 0, VK_INDEX_TYPE_UINT16);
   if (xfb) {
      const VkDeviceSize zero = 0;
      CmdBindTransformFeedbackBuffersEXT(cmd, 0, 1, &xfb_buf, &zero,
                                         &xfb_size);
      CmdBeginTransformFeedbackEXT(cmd, 0, 0, NULL, NULL);
   }
   if (cond) {
      VkConditionalRenderingBeginInfoEXT cbi = {
         .sType = VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT,
         .buffer = pred_buf,
      };
      CmdBeginConditionalRenderingEXT(cmd, &cbi);
   }
   if (query)
      vkCmdBeginQuery(cmd, qpool, 0, 0);

   if (indirect && indexed)
      vkCmdDrawIndexedIndirect(cmd, draw_buf, 0, 1, sizeof(idraw));
   else if (indirect)
      vkCmdDrawIndirect(cmd, draw_buf, 0, 1, sizeof(draw));
   else if (indexed)
      vkCmdDrawIndexed(cmd, 6, 1, 0, 0, 0);
   else
      vkCmdDraw(cmd, 6, 1, 0, 0);

   if (query)
      vkCmdEndQuery(cmd, qpool, 0);
   if (cond)
      CmdEndConditionalRenderingEXT(cmd);
   if (xfb)
      CmdEndTransformFeedbackEXT(cmd, 0, 0, NULL, NULL);
   vkCmdEndRendering(cmd);
   CHECK(vkEndCommandBuffer(cmd));

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cmd,
   };
   CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));
   CHECK(vkDeviceWaitIdle(dev));

   printf("pvk-tess-xfb: OK (%s%s%s%s%s%s)\n",
          domain == TRI ? "tri" : domain == ISO ? "iso" : "pt",
          xfb ? " xfb" : "", indirect ? " indirect" : "",
          indexed ? " indexed" : "", cond ? " cond" : "",
          query ? " query" : "");
   return 0;
}
