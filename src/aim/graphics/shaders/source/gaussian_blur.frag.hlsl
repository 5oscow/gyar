// One direction of a separable Gaussian blur (see Renderer::BlurTexture).
// Direction.xy: step between taps in uv, Direction.z: sigma in taps. Size.xy: 1 / target size.
cbuffer UniformBlock : register(b0, space3) {
  float4 Direction;
  float4 Size;
};

Texture2D<float4> Source : register(t0, space2);
SamplerState SourceSampler : register(s0, space2);

float4 main(float4 position : SV_Position) : SV_Target0 {
  float2 uv = position.xy * Size.xy;
  float sigma = max(Direction.z, 0.5);
  float4 acc = Source.SampleLevel(SourceSampler, uv, 0);
  float total = 1.0;
  for (int i = 1; i <= 12; ++i) {
    float w = exp(-float(i * i) / (2.0 * sigma * sigma));
    float2 o = Direction.xy * float(i);
    acc += w * (Source.SampleLevel(SourceSampler, uv + o, 0) + Source.SampleLevel(SourceSampler, uv - o, 0));
    total += 2.0 * w;
  }
  return float4(acc.rgb / total, 1.0);
}
