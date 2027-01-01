#version 450
layout(location=0) in vec4 c; layout(location=0) out vec4 o;
layout(set=0,binding=0) uniform U { vec4 k; } u;
layout(set=0,binding=1) uniform sampler2D a[4];
#define T(n) layout(set=0,binding=n) uniform sampler2D t##n;
T(2) T(3) T(4) T(5) T(6) T(7) T(8) T(9) T(10) T(11) T(12) T(13) T(14) T(15) T(16) T(17) T(18)
layout(std430,set=0,binding=19) readonly buffer S { float v[]; } s;
void main(){
  vec2 p=gl_FragCoord.xy/64.0; vec4 r=c*0.1;
#define A(t,n) r=r*0.9+texture(t,p)*(0.05+0.01*n);
  A(a[0],20) A(a[1],21) A(a[2],22) A(a[3],23) A(t2,2) A(t3,3) A(t4,4) A(t5,5) A(t6,6) A(t7,7) A(t8,8) A(t9,9) A(t10,10)
  A(t11,11) A(t12,12) A(t13,13) A(t14,14) A(t15,15) A(t16,16) A(t17,17) A(t18,18)
  o=r+u.k*0.2+s.v[s.v.length()-1]*0.1;
}
