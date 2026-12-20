# One line per job of a pandecode dump: index, type, flags, dependencies.
#   awk -f chain.awk pandecode.dump.*
/^ *Job Header/ { h = 1; t = ""; next }
h && /^ *Type:/ { sub(/.*Type: /, ""); t = $0 }
h && /^ *Barrier:/ { b = ($2 == "true") ? " barrier" : "" }
h && /^ *Suppress Prefetch:/ { sp = ($3 == "true") ? " SP" : "" }
h && /^ *Index:/ { i = $2 }
h && /^ *Dependency 1:/ { d1 = $3 }
h && /^ *Dependency 2:/ {
   d2 = $3
   printf "%s #%s %s%s%s deps %s,%s\n", FILENAME, i, t, b, sp, d1, d2
   h = 0
}
