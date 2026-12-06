// Scanline sync's late camera warp: the finished frame (the motion blur composite, resolved into
// the scene texture before the camera was read again) turned onto the newer camera.
cbuffer UniformBlock : register(b0, space3) {
  float4 Size : packoffset(c0);
  // Rows of the homography from output texture coordinates (u, v, 1) to the frame's.
  float4 Warp0 : packoffset(c1);
  float4 Warp1 : packoffset(c2);
  float4 Warp2 : packoffset(c3);
};

Texture2D<float4> Frame : register(t0, space2);
SamplerState FrameSampler : register(s0, space2);

float4 main(float4 Position : SV_Position) : SV_Target0 {
  float3 q = float3(Position.xy * Size.xy, 1.0);
  float3 h = float3(dot(Warp0.xyz, q), dot(Warp1.xyz, q), dot(Warp2.xyz, q));
  // The scene is drawn past each edge of the screen by more than the turn's limit
  // (kLateWarpGuardPixels): every tap lands on drawn scene.
  return float4(Frame.SampleLevel(FrameSampler, h.xy / h.z, 0).rgb, 1.0);
}
