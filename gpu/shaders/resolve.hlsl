// Direct3D 12: the same as resolve.glsl.
Texture2D<float4> source : register(t0);
RWTexture2D<float4> dest : register(u0);
cbuffer Block : register(b0) {
  uint2 size;
  float factor;
  uint swap;
};
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= size)) return;
  float4 c = source.Load(int3(id.xy, 0)) * factor;
  dest[id.xy] = swap ? c.bgra : c;
}
