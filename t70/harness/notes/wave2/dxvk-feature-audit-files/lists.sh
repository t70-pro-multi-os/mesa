cd "${1:?usage: lists.sh <outdir>}"
M=${DEQP_DIR:-${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}/deqp}/vk-master.txt
{ grep -E 'nested_command_buffers|nested_cmd_buffer|nested_.*_secondary_cmd_buff|^dEQP-VK\.api\.command_buffers|^dEQP-VK\.api\.info\.|^dEQP-VK\.info\.' $M
  grep 'secondary' $M | grep -vE 'nested_|^dEQP-VK\.api\.command_buffers' | awk 'NR%25==0'
  grep -E 'ycbcr.*2plane_444' $M | awk 'NR%8==0'
  grep -E 'ycbcr.*array' $M | grep -v 2plane_444 | awk 'NR%3==0'
} | sort -u > expose.txt
{ grep -E '^dEQP-VK\.pipeline\.monolithic\.(multisample|blend)\.' $M | awk 'NR%4==0'
  grep -E '^dEQP-VK\.pipeline\.monolithic\.logic_op\.' $M
  grep -E '^dEQP-VK\.query_pool\.occlusion' $M | awk 'NR%2==0'
  grep -E '^dEQP-VK\.pipeline\.monolithic\..*(dual_source|dual_src)' $M | awk 'NR%40==0'
} | sort -u > plan.txt
wc -l expose.txt plan.txt
grep -E '^dEQP-VK\.(api\.info|info|api\.version_check)\.' $M > info.txt
grep -E '^dEQP-VK\.ycbcr\..*12x4' $M | awk 'NR%6==0' > y12.txt
