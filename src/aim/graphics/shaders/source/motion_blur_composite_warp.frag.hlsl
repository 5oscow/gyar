// Resolves the motion blur accumulation slots into the final image, turned onto a camera read
// after they were drawn (scanline sync's late camera warp): as motion_blur_composite, with each
// output texture coordinate first mapped by Warp to where its view direction is in the slots.
//
// Every slot holds linear light pre-multiplied by its sub-frame weights, with the total weight
// in alpha. Slots are combined with the weights of the sliding shutter window, normalized by
// the total weight, encoded back to sRGB and dithered below the 8 bit quantization step.
cbuffer UniformBlock : register(b0, space3) {
  // Shutter weight of slots 0-3.
  float4 SlotWeights0 : packoffset(c0);
  // x, y: shutter weight of slots 4 and 5, z: frame index (noise seed), w: unused.
  float4 SlotWeights1 : packoffset(c1);
  // xy: 1 / target size, zw: target size.
  float4 Size : packoffset(c2);
  // Rows of the homography from output texture coordinates (u, v, 1) to the slots'.
  float4 Warp0 : packoffset(c3);
  float4 Warp1 : packoffset(c4);
  float4 Warp2 : packoffset(c5);
};

Texture2D<float4> Slot0 : register(t0, space2);
Texture2D<float4> Slot1 : register(t1, space2);
Texture2D<float4> Slot2 : register(t2, space2);
Texture2D<float4> Slot3 : register(t3, space2);
Texture2D<float4> Slot4 : register(t4, space2);
Texture2D<float4> Slot5 : register(t5, space2);
SamplerState Sampler0 : register(s0, space2);
SamplerState Sampler1 : register(s1, space2);
SamplerState Sampler2 : register(s2, space2);
SamplerState Sampler3 : register(s3, space2);
SamplerState Sampler4 : register(s4, space2);
SamplerState Sampler5 : register(s5, space2);

float3 LinearToSrgb(float3 c) {
  float3 lo = c * 12.92;
  float3 hi = 1.055 * pow(c, 1.0 / 2.4) - 0.055;
  return lerp(hi, lo, step(c, 0.0031308));
}

float InterleavedGradientNoise(float2 pixel, float frame) {
  pixel += frame * 5.588238;
  return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

float4 main(float4 Position : SV_Position) : SV_Target0 {
  float3 q = float3(Position.xy * Size.xy, 1.0);
  float3 h = float3(dot(Warp0.xyz, q), dot(Warp1.xyz, q), dot(Warp2.xyz, q));
  // Past the edge of what was drawn the clamped samplers repeat the edge (a few pixels at most,
  // see kLateWarpMaxPixels).
  float2 uv = h.xy / h.z;
  // Weights are uniform, so these branches are coherent and skip slots outside the window.
  float4 acc = 0;
  if (SlotWeights0.x > 0) acc += SlotWeights0.x * Slot0.SampleLevel(Sampler0, uv, 0);
  if (SlotWeights0.y > 0) acc += SlotWeights0.y * Slot1.SampleLevel(Sampler1, uv, 0);
  if (SlotWeights0.z > 0) acc += SlotWeights0.z * Slot2.SampleLevel(Sampler2, uv, 0);
  if (SlotWeights0.w > 0) acc += SlotWeights0.w * Slot3.SampleLevel(Sampler3, uv, 0);
  if (SlotWeights1.x > 0) acc += SlotWeights1.x * Slot4.SampleLevel(Sampler4, uv, 0);
  if (SlotWeights1.y > 0) acc += SlotWeights1.y * Slot5.SampleLevel(Sampler5, uv, 0);

  float3 color = LinearToSrgb(saturate(acc.rgb / max(acc.a, 1e-8)));
  // +-0.4 of an 8 bit step: breaks up banding in smooth trails while leaving still images
  // bit exact (the decode/encode round trip error is far below the remaining 0.1 step).
  color += (InterleavedGradientNoise(Position.xy, SlotWeights1.z) - 0.5) * (0.8 / 255.0);
  return float4(color, 1.0);
}
