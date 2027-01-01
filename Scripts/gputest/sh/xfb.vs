#version 460
layout(xfb_buffer=0, xfb_stride=32) out;
layout(location=0, xfb_buffer=0, xfb_offset=16) out vec3 color;
layout(location=1, xfb_buffer=1, xfb_offset=0, xfb_stride=8) flat out ivec2 ids;
layout(xfb_buffer=0) out gl_PerVertex { layout(xfb_offset=0) vec4 gl_Position; float gl_PointSize; };
float h(int i){ uint x=uint(i)*747796405u+2891336453u; x=((x>>((x>>28u)+4u))^x)*277803737u; x=(x>>22u)^x; return float(x&1023u)/1024.0; }
void main(){ int k = gl_VertexIndex + gl_InstanceIndex*37; gl_Position = vec4(h(k),h(k+1),h(k+2),1); gl_PointSize=1; color=vec3(k,h(k),2); ids=ivec2(gl_VertexIndex,gl_InstanceIndex); }
