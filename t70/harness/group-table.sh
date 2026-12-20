#!/bin/bash
# Per-group status table of a deqp-runner results.csv.
#   group-table.sh <results.csv> [depth]     depth = name components (default 2: dEQP-VK.<group>)
set -euo pipefail
RES=${1:?usage: group-table.sh <results.csv> [depth]}
awk -F, -v depth="${2:-2}" '
   {
      n = split($1, c, ".")
      g = c[1]
      for (i = 2; i <= depth && i <= n; i++) g = g "." c[i]
      cnt[g, $2]++; groups[g] = 1; st[$2] = 1; tot[g]++
   }
   END {
      ns = split("Pass Fail Skip Crash Timeout Warn Flake Missing ExpectedFail UnexpectedImprovement(Pass) UnexpectedImprovement(Skip)", order, " ")
      printf "%-44s %7s", "group", "total"
      for (i = 1; i <= ns; i++) if (order[i] in st) printf " %8s", substr(order[i], 1, 8)
      printf "\n"
      ng = asorti(groups, sorted)
      for (k = 1; k <= ng; k++) {
         g = sorted[k]
         printf "%-44s %7d", g, tot[g]
         for (i = 1; i <= ns; i++) if (order[i] in st) printf " %8d", cnt[g, order[i]]
         printf "\n"
      }
   }' "$RES"
