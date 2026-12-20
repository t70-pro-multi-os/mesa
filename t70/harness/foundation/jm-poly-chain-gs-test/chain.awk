# one line per job of a pandecode dump: index type SP deps and a few payload fields
/^ *Job Header|Job Header:/ { }
/ Type: (Compute|Malloc vertex|Write value|Fragment|Null|Not started|Cache flush)$/ { if (cur != "") print cur; type=$0; sub(/^ *Type: /,"",type); cur=""; injob=1; sp="";d1="";d2="";idx=""; next }
injob && /Suppress Prefetch:/ { sp=($3=="true")?"SP":"--" }
injob && /^ *Index: / { idx=$2 }
injob && /^ *Dependency 1:/ { d1=$3 }
injob && /^ *Dependency 2:/ { d2=$3; cur=sprintf("#%-3s %-13s %s d1=%-3s d2=%-3s", idx, type, sp, d1, d2); injob=0 }
/Workgroup count X:/ { cur = cur " wg=" $4 }
/Workgroup count Y:/ { cur = cur "x" $4 }
/Draw mode:/ { m=$0; sub(/^ *Draw mode: /,"",m); cur = cur " mode=" m }
/Index type:/ { cur = cur " idx=" $3 }
/Primitive restart:/ { cur = cur " restart=" $3 }
/Index count:/ { cur = cur " count=" $3 }
/Allow merging workgroups:/ { cur = cur " merge=" $4 }
END { if (cur != "") print cur }
