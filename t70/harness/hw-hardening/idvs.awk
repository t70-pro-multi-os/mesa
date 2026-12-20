# One line per MALLOC_VERTEX job of pandecode dumps: the fields that decide
# the vertex packet layout and the point size, the vertex packet attribute
# descriptors printed with the job, what the varying shader stores
# (STORE ... estream: bytes@offset) and what the fragment shader loads
# (LD_VAR_BUF: components x bits@offset).
#   awk -f idvs.awk <dumps in submission order>
function flush() {
   if (!job)
      return
   printf "mode=%s psz=%s secondary=%s packet=%s attrib=%s fixed=%s descs=[%s] vs_stores=[%s] fs_loads=[%s]\n",
          mode, psz, sec, pkt, att, fixed, vary, stores, loads
   job = 0
}
function add(list, item) { return list (list == "" ? "" : " ") item }
/^ *Job Header/ { flush(); hdr = 1; next }
hdr && /^ *Type:/ {
   hdr = 0
   if ($0 ~ /Malloc vertex/) {
      job = 1; mode = psz = sec = pkt = att = fixed = vary = stores = loads = ""
      inattr = 0; stage = ""
   }
   next
}
!job { next }
/^ *Draw mode:/ && mode == "" { sub(/.*Draw mode: /, ""); mode = $0 }
/^ *Point size array format:/ && psz == "" { sub(/.*format: /, ""); psz = $0 }
/^ *Secondary Shader:/ && sec == "" { sec = $3 }
/^ *Vertex packet stride:/ && pkt == "" { pkt = $4 }
/^ *Vertex attribute stride:/ && att == "" { att = $4 }
/^ *Fixed Sized:/ && fixed == "" { fixed = $3 }
/^ *Stage: / { stage = $2 }
/Attribute type: Vertex packet/ { inattr = 1; afmt = aoff = ""; next }
inattr && /^ *Format/ { sub(/.*Format[^:]*: /, ""); gsub(/ /, "_"); afmt = $0 }
inattr && /^ *Offset:/ { aoff = $2 }
inattr && /^ *Attribute stride:/ { aatt = $3 }
inattr && /^ *Packet stride:/ {
   vary = add(vary, sprintf("off=%s,fmt=%s,attrib=%s,packet=%s", aoff, afmt, aatt, $3))
   inattr = 0
}
stage == "Vertex" && /STORE\.i[0-9]+\..*estream/ {
   match($0, /STORE\.i[0-9]+/); sz = substr($0, RSTART + 7, RLENGTH - 7) / 8
   match($0, /#0x[0-9a-f]+/); off = substr($0, RSTART + 1, RLENGTH - 1)
   stores = add(stores, sz "@" off)
}
stage == "Fragment" && /LD_VAR_BUF/ {
   n = 1
   if (match($0, /\.v[234]\./)) n = substr($0, RSTART + 2, 1)
   bits = ($0 ~ /src_[fsu]16/) ? 16 : 32
   match($0, /#0x[0-9a-f]+/); off = substr($0, RSTART + 1, RLENGTH - 1)
   loads = add(loads, n "x" bits "@" off)
}
END { flush() }
