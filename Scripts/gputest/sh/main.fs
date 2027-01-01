#version 460
layout(location=0) in vec4 c; layout(location=1) flat in ivec3 d; layout(location=2) in vec2 e;
layout(location=0) out vec4 o;
void main(){ o = vec4(c.rgb + vec3(e*0.01,0), float(d.x+d.y*7+d.z*3)*0.01 + float(gl_PrimitiveID)*0.001); }
