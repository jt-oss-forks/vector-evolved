// Direct3D 12: gpu/compile_d3d12.py puts this in front of vertex.glsl, pixel.glsl and composite.glsl, which stay the only place
// for the formulas, and turns their declarations into HLSL.
#define vec2 float2
#define vec3 float3
#define vec4 float4
#define mix lerp
#define fract frac

cbuffer Block : register(b0) {  // block.glsl
  row_major float4x4 m;  // m[i] are the same four numbers as in GLSL
  float4 scale0;
  float2 scale1;
  float2 step_;
};
static float4 v0, v1;  // from the vertex to the pixel shader

struct Between {
  float4 position : SV_Position;
  float4 v0 : V0;
  float4 v1 : V1;
};
