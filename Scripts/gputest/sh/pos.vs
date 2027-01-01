#version 460
layout(location=0) in vec4 p; layout(location=3) in vec3 col; layout(location=0) out vec4 c;
void main(){ gl_Position=vec4(p.xyz*vec3(1.8,1.8,1)-vec3(0.9,0.9,0),1); gl_PointSize=3.0; c=vec4(fract(col*0.1),1); }
