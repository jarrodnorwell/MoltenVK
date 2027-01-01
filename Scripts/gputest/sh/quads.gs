#version 460
layout(points, invocations=2) in; layout(triangle_strip, max_vertices=4) out;
layout(location=0) in vec4 color[];
layout(location=1) flat in ivec2 ids[];
layout(location=2) in VBlk { vec2 a; float arr[2]; mat2 m; } vb[];
in gl_PerVertex { vec4 gl_Position; float gl_PointSize; } gl_in[];
 layout(location=0) out vec4 c; layout(location=1) flat out ivec3 d; layout(location=2) out vec2 e;

void main(){ vec4 p=gl_in[0].gl_Position; for(int i=0;i<4;i++){ gl_Position=p+vec4((i&1)*0.1+gl_InvocationID*0.05,(i>>1)*-0.1,0,0);
 c=color[0]; d=ivec3(ids[0],gl_InvocationID); e=vb[0].a+vec2(i,vb[0].arr[i&1]); gl_PrimitiveID=gl_PrimitiveIDIn*2+gl_InvocationID; EmitVertex(); } EndPrimitive(); }
