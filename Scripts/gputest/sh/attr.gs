#version 460
layout(triangles, invocations=2) in; layout(triangle_strip, max_vertices=4) out;
layout(location=0) in vec4 c0[];
layout(set=0,binding=1) uniform sampler2D t; layout(std430,set=0,binding=2) readonly buffer S { float s[]; };
layout(location=0) out vec4 c; layout(location=1) flat out ivec3 d; layout(location=2) out vec2 e;
void main(){ for(int i=0;i<3;i++){ gl_Position=gl_in[i].gl_Position*vec4(s[gl_InvocationID].xx,1,1); c=c0[i]*textureLod(t,vec2(0.25+0.5*float(gl_InvocationID),0.5),0)*float(s.length())*0.25; d=ivec3(i,gl_InvocationID,0); e=vec2(0); gl_PrimitiveID=gl_PrimitiveIDIn; EmitVertex(); } }
