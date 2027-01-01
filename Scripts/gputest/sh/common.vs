#version 460
// generic vertex shader
layout(location=0) out vec4 color;
layout(location=1) flat out ivec2 ids;
layout(location=2) out VBlk { vec2 a; float arr[2]; mat2 m; } vb;
out gl_PerVertex { vec4 gl_Position; float gl_PointSize; };
float h(int i){ uint x=uint(i)*747796405u+2891336453u; x=((x>>((x>>28u)+4u))^x)*277803737u; x=(x>>22u)^x; return float(x&1023u)/1024.0; }
void main(){
  int k = gl_VertexIndex + gl_InstanceIndex*37;
  gl_Position = vec4(h(k)*1.8-0.9, h(k+100)*1.8-0.9, h(k+200), 1.0);
  gl_PointSize = 3.0;
  color = vec4(h(k+300),h(k+400),h(k+500),1.0);
  ids = ivec2(gl_VertexIndex, gl_InstanceIndex);
  vb.a = vec2(k, k*2); vb.arr[0]=float(k)*0.5; vb.arr[1]=-float(k); vb.m = mat2(k,1,2,k);
}
