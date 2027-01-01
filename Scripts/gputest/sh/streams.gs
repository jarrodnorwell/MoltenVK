#version 460
layout(points) in; layout(points, max_vertices=4) out;
layout(location=0) in vec4 color[];
layout(location=1) flat in ivec2 ids[];
layout(location=2) in VBlk { vec2 a; float arr[2]; mat2 m; } vb[];
in gl_PerVertex { vec4 gl_Position; float gl_PointSize; } gl_in[];

layout(xfb_buffer=0, xfb_stride=16, stream=0) out;
layout(xfb_buffer=1, xfb_stride=12, stream=1) out;
layout(location=0, xfb_buffer=0, xfb_offset=0, stream=0) out vec4 c; layout(location=1, stream=0) flat out ivec3 d; layout(location=2, stream=0) out vec2 e;
layout(location=3, xfb_buffer=1, xfb_offset=0, stream=1) out vec3 q;
void main(){ c=color[0]; d=ivec3(ids[0],0); e=vec2(0); gl_Position=gl_in[0].gl_Position; gl_PrimitiveID=3; gl_PointSize=2.0;
 EmitStreamVertex(0); EndStreamPrimitive(0);
 for(int i=0;i<(ids[0].x%4);i++){ q=vec3(ids[0].x,i,ids[0].y); EmitStreamVertex(1); EndStreamPrimitive(1);} }
