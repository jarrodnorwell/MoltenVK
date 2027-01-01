set -e; cd "$(dirname "$0")/sh"; rm -f ../shaders.inc
for f in *.vs *.gs *.fs; do case $f in *.vs) s=vert;; *.gs) s=geom;; *) s=frag;; esac
 glslangValidator -V --target-env vulkan1.1 -S $s $f -o /tmp/x.spv >/dev/null || glslangValidator -V -S $s $f; n=${f/./_}
 [ $f = gather.fs ] && spirv-dis /tmp/x.spv | python3 -c "
import re,sys
s=sys.stdin.read().replace('OpTypeInt 32 1','OpTypeInt 32 0'); assert s.count('OpTypeInt')==1
print(re.sub(r'(OpConstant %int) -(\\d+)',lambda m:m[1]+' '+str(2**32-int(m[2])),s))" | spirv-as --target-env spv1.3 - -o /tmp/x.spv
 echo "static const uint32_t $n[]={$(od -An -v -tx4 /tmp/x.spv | sed 's/ \([0-9a-f]\{8\}\)/0x\1,/g')};" >> ../shaders.inc; done
