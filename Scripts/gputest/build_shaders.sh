set -e; cd "$(dirname "$0")/sh"; rm -f ../shaders.inc
for f in *.vs *.gs *.fs; do case $f in *.vs) s=vert;; *.gs) s=geom;; *) s=frag;; esac
 glslangValidator -V --target-env vulkan1.1 -S $s $f -o /tmp/x.spv >/dev/null || glslangValidator -V -S $s $f; n=${f/./_}
 echo "static const uint32_t $n[]={$(od -An -v -tx4 /tmp/x.spv | sed 's/ \([0-9a-f]\{8\}\)/0x\1,/g')};" >> ../shaders.inc; done
