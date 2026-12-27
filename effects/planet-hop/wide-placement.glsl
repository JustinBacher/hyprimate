// Durable placement bits, SplitMix64 and solar slot centres for Planet Hop wide; Apache-2.0 license.
// A 64-bit value is uvec2(low, high). GLSL ES 3.00 has no 64-bit integers, so 32x32 products go through 16-bit halves.
uvec2 placement_bits(vec4 chunks){
 uvec4 c=uvec4(chunks+0.5);
 return uvec2(c.x|(c.y<<16u),c.z|(c.w<<16u));
}
uvec2 placement_mul32(uint a,uint b){
 uint al=a&0xFFFFu,ah=a>>16u,bl=b&0xFFFFu,bh=b>>16u;
 uint p0=al*bl,p1=al*bh,p2=ah*bl,p3=ah*bh;
 uint mid=(p0>>16u)+(p1&0xFFFFu)+(p2&0xFFFFu);
 return uvec2((p0&0xFFFFu)|((mid&0xFFFFu)<<16u),p3+(p1>>16u)+(p2>>16u)+(mid>>16u));
}
// Low 64 bits of the product.
uvec2 mul64(uvec2 a,uvec2 b){
 uvec2 p=placement_mul32(a.x,b.x);
 return uvec2(p.x,p.y+a.x*b.y+a.y*b.x);
}
uvec2 add64(uvec2 a,uvec2 b){
 uint lo=a.x+b.x;
 return uvec2(lo,a.y+b.y+uint(lo<a.x));
}
// 0 < bits < 64.
uvec2 shr64(uvec2 a,int bits){
 uint n=uint(bits);
 if(n<32u)return uvec2((a.x>>n)|(a.y<<(32u-n)),a.y>>n);
 return uvec2(a.y>>(n-32u),0u);
}
// SplitMix64: (value >> 11) * 2^-52 - 1, from both words.
float placement_variation(uvec2 bits){
 uvec2 v=add64(bits,uvec2(0x7F4A7C15u,0x9E3779B9u));
 v=mul64(v^shr64(v,30),uvec2(0x1CE4E5B9u,0xBF58476Du));
 v=mul64(v^shr64(v,27),uvec2(0x133111EBu,0x94D049BBu));
 v^=shr64(v,31);
 return float(v.y)/2147483648.0+float(v.x>>11u)/4503599627370496.0-1.0;
}
// ((placement * 11400714819323198485) >> 56) / 255 - 0.5
float placement_phase(uvec2 bits){
 return float(shr64(mul64(bits,uvec2(0x7F4A7C15u,0x9E3779B9u)),56).x)/255.0-0.5;
}
// 65536 % 9 == 7, so 2^16, 2^32, 2^48 are 7, 4, 1 mod 9.
int placement_mod9(vec4 chunks){
 ivec4 c=ivec4(chunks+0.5);
 return (c.x+7*c.y+4*c.z+c.w)%9;
}
// Taylor series for |r| <= pi/4. Relative accuracy holds near zero, where the solar checks are tightest.
float placement_sin_small(float r){
 float r2=r*r;
 return r*(1.0+r2*(-1.0/6.0+r2*(1.0/120.0+r2*(-1.0/5040.0+r2*(1.0/362880.0+r2*(-1.0/39916800.0))))));
}
float placement_cos_small(float r){
 float r2=r*r;
 return 1.0+r2*(-0.5+r2*(1.0/24.0+r2*(-1.0/720.0+r2*(1.0/40320.0+r2*(-1.0/3628800.0+r2*(1.0/479001600.0))))));
}
// (sin, cos) of 2pi * turn / 2^64 + 0.65 rad, where turn is a 64-bit fraction of a turn as uvec2(low, high).
// The quadrant and the remainder are integers, so the float argument stays small and exact near zero.
vec2 placement_sincos(uvec2 turn){
 uvec2 t=add64(turn,uvec2(0x1feb103du,0x1a7bbef5u)); // 0.65 / (2 pi) * 2^64
 uint q=(t.y+0x20000000u)&0xC0000000u;               // nearest quarter turn
 uint d=t.y-q;                                       // remainder in 2^-32 turn, signed
 float r=d<0x80000000u?float(d):-float(0u-d);
 r=(r+float(t.x)/4294967296.0)*1.4629180792671596e-9; // 2pi / 2^32
 float s=placement_sin_small(r),c=placement_cos_small(r);
 uint k=q>>30u;
 if(k==0u)return vec2(s,c);
 if(k==1u)return vec2(c,-s);
 if(k==2u)return vec2(-s,-c);
 return vec2(-c,s);
}
// Cell is the base spacing before the solar orbit's 1.12 factor.
// The low 64 bits of slot * (2 - phi) * 2^64 give the fraction of a turn for the angle.
vec3 solar_center(vec4 monitor,vec4 chunks,float cell,float vertical_spread){
 uvec2 bits=placement_bits(chunks);
 vec2 sc=placement_sincos(mul64(bits,uvec2(0x80B583EBu,0x61C88646u)));
 float slot=float(bits.y)*4294967296.0+float(bits.x);
 float c=cell*1.12;
 float radius=c*sqrt(slot+1.0);
 float orbital=radius*sc.x;
 float height=max(0.001,monitor.w);
 float depth=tanh(monitor.x/height)-tanh(monitor.y/height);
 return vec3(radius*sc.y,orbital*0.6*(1.0+vertical_spread),1.2*orbital+c*(1.55*placement_variation(bits)+0.3*depth));
}
