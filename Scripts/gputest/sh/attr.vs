#version 460
layout(location=0) in vec2 p; layout(location=3) in vec4 col;
layout(set=0,binding=0) uniform U { vec4 offs; } u;
layout(location=0) out vec4 c;
void main(){ gl_Position=vec4(p*0.5+u.offs.xy+vec2(0.3,0.1)*float(gl_InstanceIndex),0.5,1); c=col; }
