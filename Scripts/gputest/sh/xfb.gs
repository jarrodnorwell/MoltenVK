#version 460
layout(triangles) in; layout(triangle_strip, max_vertices=5) out;
layout(location=0) in vec4 color[];
layout(location=1) flat in ivec2 ids[];
layout(location=2) in VBlk { vec2 a; float arr[2]; mat2 m; } vb[];
in gl_PerVertex { vec4 gl_Position; float gl_PointSize; } gl_in[];

layout(xfb_buffer=2, xfb_stride=20) out;
layout(xfb_buffer=0, xfb_stride=48) out;
layout(location=0, xfb_buffer=0, xfb_offset=16) out vec4 c; layout(location=1, xfb_buffer=2, xfb_offset=4) flat out ivec3 d; layout(location=2) out vec2 e;
layout(xfb_buffer=0) out gl_PerVertex { layout(xfb_offset=0) vec4 gl_Position; };
layout(location=5) out Z { layout(xfb_buffer=0, xfb_offset=32) float z[3]; } zz;
void main(){ for(int i=0;i<3+(gl_PrimitiveIDIn%3);i++){ gl_Position=gl_in[i%3].gl_Position+vec4(i/3)*0.2; c=color[i%3]; d=ivec3(ids[i%3],i); e=vb[i%3].a; zz.z[0]=i; zz.z[1]=vb[i%3].arr[1]; zz.z[2]=7; gl_PrimitiveID=gl_PrimitiveIDIn; EmitVertex(); } }
