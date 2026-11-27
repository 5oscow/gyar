cbuffer UniformBlock : register(b0, space3) {
  // x: weight of the incoming frame, encoded into output alpha for fixed-function blending.
  float4 Weights : packoffset(c0);
};

Texture2D<float4> SrcTexture : register(t0, space2);
SamplerState Sampler : register(s0, space2);

float4 main(float2 TexCoord : TEXCOORD0) : SV_Target0 {
  float4 col = SrcTexture.Sample(Sampler, TexCoord);
  return float4(col.rgb, Weights.x);
}
