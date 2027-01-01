#version 460
layout(lines) in; layout(points, max_vertices=3) out;
layout(location=0) in vec4 color[];
layout(location=1) flat in ivec2 ids[];
layout(location=2) in VBlk { vec2 a; float arr[2]; mat2 m; } vb[];
in gl_PerVertex { vec4 gl_Position; float gl_PointSize; } gl_in[];
 layout(location=0) out vec4 c; layout(location=1) flat out ivec3 d; layout(location=2) out vec2 e;

out gl_PerVertex { vec4 gl_Position; float gl_PointSize; float gl_ClipDistance[1]; };
void main(){ for(int i=0;i<3;i++){ gl_Position=i<2?gl_in[i].gl_Position:mix(gl_in[0].gl_Position,gl_in[1].gl_Position,0.5); gl_PointSize=gl_in[0].gl_PointSize+i; gl_ClipDistance[0]=gl_Position.x+0.5; c=color[i%2]; d=ivec3(ids[i%2],i); e=vec2(0); gl_PrimitiveID=i; EmitVertex(); EndPrimitive(); } }
