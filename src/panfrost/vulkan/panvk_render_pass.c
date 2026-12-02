/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>

#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "vk_common_entrypoints.h"

#include "vk_util.h"

/* VK_EXT_subpass_merge_feedback: the runtime lowers a render pass to one
 * dynamic rendering instance per subpass (vk_render_pass.c), each of which
 * the backends render on its own. No subpass is merged with another one. */

static bool
merging_disallowed(const void *pNext)
{
   const VkRenderPassCreationControlEXT *control =
      vk_find_struct_const(pNext, RENDER_PASS_CREATION_CONTROL_EXT);

   return control && control->disallowMerging;
}

static void
set_subpass_feedback(VkRenderPassSubpassFeedbackInfoEXT *feedback,
                     VkSubpassMergeStatusEXT status, uint32_t post_merge_index,
                     const char *description)
{
   feedback->subpassMergeStatus = status;
   feedback->postMergeIndex = post_merge_index;
   snprintf(feedback->description, sizeof(feedback->description), "%s",
            description);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_CreateRenderPass2(VkDevice device,
                        const VkRenderPassCreateInfo2 *pCreateInfo,
                        const VkAllocationCallbacks *pAllocator,
                        VkRenderPass *pRenderPass)
{
   VkResult result = vk_common_CreateRenderPass2(device, pCreateInfo,
                                                 pAllocator, pRenderPass);
   if (result != VK_SUCCESS)
      return result;

   const VkRenderPassCreationFeedbackCreateInfoEXT *pass_feedback =
      vk_find_struct_const(pCreateInfo->pNext,
                           RENDER_PASS_CREATION_FEEDBACK_CREATE_INFO_EXT);
   if (pass_feedback) {
      pass_feedback->pRenderPassFeedback->postMergeSubpassCount =
         pCreateInfo->subpassCount;
   }

   const bool pass_disallows_merging = merging_disallowed(pCreateInfo->pNext);

   for (uint32_t i = 0; i < pCreateInfo->subpassCount; i++) {
      const VkSubpassDescription2 *subpass = &pCreateInfo->pSubpasses[i];
      const VkRenderPassSubpassFeedbackCreateInfoEXT *subpass_feedback =
         vk_find_struct_const(subpass->pNext,
                              RENDER_PASS_SUBPASS_FEEDBACK_CREATE_INFO_EXT);

      if (!subpass_feedback)
         continue;

      VkRenderPassSubpassFeedbackInfoEXT *feedback =
         subpass_feedback->pSubpassFeedback;

      if (pass_disallows_merging || merging_disallowed(subpass->pNext)) {
         set_subpass_feedback(feedback, VK_SUBPASS_MERGE_STATUS_DISALLOWED_EXT,
                              i, "Merging is disallowed");
      } else if (pCreateInfo->subpassCount == 1) {
         set_subpass_feedback(feedback,
                              VK_SUBPASS_MERGE_STATUS_NOT_MERGED_SINGLE_SUBPASS_EXT,
                              i, "The render pass has one subpass");
      } else {
         set_subpass_feedback(feedback,
                              VK_SUBPASS_MERGE_STATUS_NOT_MERGED_UNSPECIFIED_EXT,
                              i, "Each subpass is rendered on its own");
      }
   }

   return VK_SUCCESS;
}
