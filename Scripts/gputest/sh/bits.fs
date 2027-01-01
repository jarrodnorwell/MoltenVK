#version 460
layout(location=0) in vec4 c; layout(location=0) out uvec4 o; void main(){ if(c.x>2.0) return; o=floatBitsToUint(c); }
