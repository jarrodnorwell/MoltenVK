#version 460
layout(lines_adjacency) in; layout(line_strip, max_vertices=4) out;
layout(location=0) in vec4 color[];
layout(location=1) flat in ivec2 ids[];
layout(location=2) in VBlk { vec2 a; float arr[2]; mat2 m; } vb[];
in gl_PerVertex { vec4 gl_Position; float gl_PointSize; } gl_in[];
 layout(location=0) out vec4 c; layout(location=1) flat out ivec3 d; layout(location=2) out vec2 e;

void main(){ for(int i=0;i<4;i++){ gl_Position=gl_in[i].gl_Position; c=color[3-i]; d=ivec3(ids[i],i); e=vb[i].m[0]; gl_PrimitiveID=gl_PrimitiveIDIn; EmitVertex(); } }
