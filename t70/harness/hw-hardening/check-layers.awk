# Check the per-layer tiler contexts of the Valhall job manager backend in
# pandecode dumps (one file per submission). PanVK gives each layer (or view)
# a tiler context of its own and replays the draws per layer, so for each
# batch:
#   - every tiler context has Layer count 1 and Layer offset 0;
#   - every fragment job's framebuffer descriptor selects primitive list 0
#     (Internal layer index 0) of a tiler context no other framebuffer
#     descriptor of the batch uses, and passes a frame argument (the layer
#     the fragment shaders see) no other one passes;
#   - every MALLOC_VERTEX job feeds a tiler context that a framebuffer
#     descriptor of the batch reads (otherwise its primitives are lost).
# Prints one line per batch with fragment jobs, then "check-layers: clean"
# or the problems; exit status 1 if there are any.
#   awk -f check-layers.awk <dumps>
function report(   t, n, args) {
   if (frags == 0)
      return
   args = ""
   for (t in frame_of_ctx)
      args = args " " frame_of_ctx[t]
   printf "%s: %d fragment job(s), %d MALLOC_VERTEX job(s), frame arguments:%s\n",
          file, frags, nmv, args
   for (t in mv_ctx)
      if (!(t in frame_of_ctx)) {
         printf "  PROBLEM %s: MALLOC_VERTEX jobs feed tiler context %s that no framebuffer descriptor reads\n", file, t
         bad = 1
      }
}
function reset() {
   delete frame_of_ctx; delete seen_frame; delete mv_ctx
   frags = 0; nmv = 0; injob = ""; infbd = 0
}
FNR == 1 { if (file != "") report(); file = FILENAME; sub(/.*\//, "", file); reset() }
/^ *Type: / && !/Descriptor|Buffer|Shader|Depth/ { injob = $2 " " $3 }
injob ~ /^Malloc vertex/ && /^Tiler:/ { want_addr = 1; next }
want_addr && /^ *Address:/ { mv_ctx[$2] = 1; nmv++; want_addr = 0 }
/^ *Tiler Context @/ { inctx = 1 }
inctx && /^ *Layer count:/ && $3 != 1 { printf "  PROBLEM %s: tiler context with layer count %s\n", file, $3; bad = 1 }
inctx && /^ *Layer offset:/ { if ($3 != 0) { printf "  PROBLEM %s: tiler context with layer offset %s\n", file, $3; bad = 1 } inctx = 0 }
/^Framebuffer @/ { infbd = 1; frags++; next }
infbd && /^ *Internal layer index:/ { if ($4 != 0) { printf "  PROBLEM %s: internal layer index %s\n", file, $4; bad = 1 } }
infbd && /^ *Frame argument:/ { frame = $3 }
infbd && /^ *Tiler: / {
   t = $2
   if (t in frame_of_ctx) { printf "  PROBLEM %s: tiler context %s read by two framebuffer descriptors\n", file, t; bad = 1 }
   if (frame in seen_frame) { printf "  PROBLEM %s: frame argument %s twice\n", file, frame; bad = 1 }
   frame_of_ctx[t] = frame; seen_frame[frame] = 1
   infbd = 0
}
END { report(); print (bad ? "check-layers: PROBLEMS" : "check-layers: clean"); exit bad }
