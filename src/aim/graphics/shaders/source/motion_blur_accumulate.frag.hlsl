// Adds one rendered sub-frame into a motion blur accumulation slot (additive blending).
//
// The sub-frame is converted to linear light and smeared back along the camera rotation that
// happened during its own exposure interval, so consecutive sub-frames join into a continuous
// streak instead of leaving discrete copies. Output alpha carries the sub-frame weight so the
// composite pass can normalize exactly.
//
// The camera turns about a fixed axis during the interval, so by Rodrigues' rotation formula the
// view direction an output texel saw at angle phi before the sub-frame lies in the sub-frame at
// the homogeneous texture coordinate
//   h(phi) = a + cos(phi) * (q - a) + sin(phi) * t,  a = Axial * q,  t = Tangential * q
// which is the exact, curved and non uniformly paced path of the rotation (see motion_blur.h).
cbuffer UniformBlock : register(b0, space3) {
  float4 Axial0 : packoffset(c0);
  float4 Axial1 : packoffset(c1);
  float4 Axial2 : packoffset(c2);
  float4 Tangential0 : packoffset(c3);
  float4 Tangential1 : packoffset(c4);
  float4 Tangential2 : packoffset(c5);
  // x: sub-frame weight, y: tap count, z: frame index (noise seed),
  // w: step = start angle / taps (radians).
  float4 Params : packoffset(c6);
  // x: cos(step), y: sin(step), z: cos(start angle), w: sin(start angle).
  float4 Step : packoffset(c7);
  // xy: 1 / target size, zw: target size.
  float4 Size : packoffset(c8);
  // x: 1 for the newest piece of a sub-frame, which falls back to the sub-frame as rendered when
  // none of its taps were seen (so every pixel always has some weight).
  float4 Options : packoffset(c9);
};

Texture2D<float4> SceneTexture : register(t0, space2);
// The same texture read through a view in the sRGB variant of its format: the texture unit
// decodes to linear light before it filters, for free (decoding each tap here took a fifth of
// the pass).
Texture2D<float4> SceneLinear : register(t1, space2);
SamplerState SceneSampler : register(s0, space2);
SamplerState SceneLinearSampler : register(s1, space2);

float3 SrgbToLinear(float3 c) {
  float3 lo = c * (1.0 / 12.92);
  float3 hi = pow((c + 0.055) * (1.0 / 1.055), 2.4);
  return lerp(hi, lo, step(c, 0.04045));
}

float InterleavedGradientNoise(float2 pixel, float frame) {
  pixel += frame * 5.588238;
  return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

float4 main(float4 Position : SV_Position) : SV_Target0 {
  float2 uv = Position.xy * Size.xy;
  float3 q = float3(uv, 1.0);
  int taps = (int)Params.y;

  float3 sum = 0;
  float count = 0;
  // No rotation (step 0) and one tap: the sub-frame as rendered, texel exact. Paced frames take
  // the same taps every frame, so a still frame costs what a moving one does: they all read
  // the same texel then.
  if (Params.w > 0.0 || taps > 1) {
    float3 a = float3(dot(Axial0.xyz, q), dot(Axial1.xyz, q), dot(Axial2.xyz, q));
    float3 r = q - a;
    float3 t = float3(dot(Tangential0.xyz, q), dot(Tangential1.xyz, q), dot(Tangential2.xyz, q));
    // Stratified taps with a per pixel, per frame offset: consecutive sub-frames sample
    // different points of the path, so the average converges to the continuous integral.
    // The first tap is at phi = angle - x with x = step * jitter, found with the angle difference
    // identity. x < step <= 0.53 radians, where these series are accurate to 2e-7.
    float x = Params.w * InterleavedGradientNoise(Position.xy, Params.z);
    float x2 = x * x;
    float cx = 1.0 - x2 * (0.5 - x2 * ((1.0 / 24.0) - x2 * (1.0 / 720.0)));
    float sx = x * (1.0 - x2 * ((1.0 / 6.0) - x2 * ((1.0 / 120.0) - x2 * (1.0 / 5040.0))));
    float c = Step.z * cx + Step.w * sx;
    float s = Step.w * cx - Step.z * sx;
    for (int i = 0; i < taps; ++i) {
      float3 h = a + c * r + s * t;
      if (h.z > 1e-6) {
        float2 tap = h.xy / h.z;
        if (all(tap >= 0.0) && all(tap <= 1.0)) {
          sum += SceneLinear.SampleLevel(SceneLinearSampler, tap, 0).rgb;
          count += 1.0;
        }
      }
      // phi -= step
      float c_next = c * Step.x + s * Step.y;
      s = s * Step.x - c * Step.y;
      c = c_next;
    }
  }
  float weight = Params.x;
  if (Params.w > 0.0 && (count > 0 || Options.x == 0.0)) {
    // Every tap carries an equal share of the piece. Directions the sub-frame never saw carry
    // nothing; the composite normalizes by the alpha that was actually seen.
    float share = weight / taps;
    return float4(sum * share, count * share);
  }
  // No rotation (whatever the taps), or nothing of the newest piece was seen: the sub-frame as
  // rendered, decoded exactly (the texture unit's decode is within 1.2e-4, not exact), so a
  // still image stays bit exact.
  return float4(SrgbToLinear(SceneTexture.SampleLevel(SceneSampler, uv, 0).rgb) * weight, weight);
}
