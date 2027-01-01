#version 460
layout(location=0) in vec4 c; layout(location=0) out vec4 o; layout(set=0,binding=1) uniform sampler2D t;
void main(){ o=c*(textureGatherOffset(t,vec2(0.5),ivec2(-1),1)+textureLodOffset(t,vec2(0.25,0.5),0.0,ivec2(1,-1))); }
