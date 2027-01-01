#version 460
layout(triangles) in; layout(triangle_strip, max_vertices=10) out;
layout(location=0) in vec4 color[];
layout(location=1) flat in ivec2 ids[];
layout(location=2) in VBlk { vec2 a; float arr[2]; mat2 m; } vb[];
in gl_PerVertex { vec4 gl_Position; float gl_PointSize; } gl_in[];
 layout(location=0) out vec4 c; layout(location=1) flat out ivec3 d; layout(location=2) out vec2 e;

layout(push_constant) uniform PC { float scale; } pc;
void main(){ for(int r=0;r<=(gl_PrimitiveIDIn%3);r++){ if(r==1) continue; for(int i=0;i<3+r;i++){ gl_Position=vec4(gl_in[i%3].gl_Position.xy*(1.0-0.2*r)*pc.scale+(i==3?0.2:0.0),gl_in[i%3].gl_Position.z,1);
 c=color[i%3]; d=ivec3(ids[i%3],r); e=vb[i%3].m[1]; gl_PrimitiveID=gl_PrimitiveIDIn; EmitVertex(); } EndPrimitive(); } }
