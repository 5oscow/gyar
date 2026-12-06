// The motion blur composite of a shown frame whose own pieces are not in their slots yet.
//
// A shown frame followed by frames that only accumulate (scanline sync, paced vsync) leaves its
// accumulate passes to the next frame, off its path to the screen: this pass computes each of
// its pieces exactly as motion_blur_accumulate would write it, adds it to its slot's value as
// the slot's blend would, and composites as motion_blur_composite does, so the frame shown is
// the same.
struct Piece {
  // As motion_blur_accumulate's uniforms (see there). Options.y: the slot it goes into,
  // Options.z: 1 when it clears the slot first.
  float4 Axial0;
  float4 Axial1;
  float4 Axial2;
  float4 Tangential0;
  float4 Tangential1;
  float4 Tangential2;
  float4 Params;
  float4 Step;
  float4 Size;
  float4 Options;
};

cbuffer UniformBlock : register(b0, space3) {
  // As motion_blur_composite.
  float4 SlotWeights0 : packoffset(c0);
  float4 SlotWeights1 : packoffset(c1);
  float4 Size : packoffset(c2);
  // x: how many of Pieces are live (0 to 2), oldest first.
  float4 Live : packoffset(c3);
  Piece Pieces[2] : packoffset(c4);
};

Texture2D<float4> Slot0 : register(t0, space2);
Texture2D<float4> Slot1 : register(t1, space2);
Texture2D<float4> Slot2 : register(t2, space2);
Texture2D<float4> Slot3 : register(t3, space2);
Texture2D<float4> Slot4 : register(t4, space2);
Texture2D<float4> Slot5 : register(t5, space2);
Texture2D<float4> SceneTexture : register(t6, space2);
Texture2D<float4> SceneLinear : register(t7, space2);
SamplerState Sampler0 : register(s0, space2);
SamplerState Sampler1 : register(s1, space2);
SamplerState Sampler2 : register(s2, space2);
SamplerState Sampler3 : register(s3, space2);
SamplerState Sampler4 : register(s4, space2);
SamplerState Sampler5 : register(s5, space2);
SamplerState SceneSampler : register(s6, space2);
SamplerState SceneLinearSampler : register(s7, space2);

float3 SrgbToLinear(float3 c) {
  float3 lo = c * (1.0 / 12.92);
  float3 hi = pow((c + 0.055) * (1.0 / 1.055), 2.4);
  return lerp(hi, lo, step(c, 0.04045));
}

float3 LinearToSrgb(float3 c) {
  float3 lo = c * 12.92;
  float3 hi = 1.055 * pow(c, 1.0 / 2.4) - 0.055;
  return lerp(hi, lo, step(c, 0.0031308));
}

float InterleavedGradientNoise(float2 pixel, float frame) {
  pixel += frame * 5.588238;
  return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

// What motion_blur_accumulate writes for this pixel (see there).
float4 SmearPiece(Piece P, float2 pixel) {
  float2 uv = pixel * P.Size.xy;
  float3 q = float3(uv, 1.0);
  int taps = (int)P.Params.y;

  float3 sum = 0;
  float count = 0;
  if (P.Params.w > 0.0 || taps > 1) {
    float3 a = float3(dot(P.Axial0.xyz, q), dot(P.Axial1.xyz, q), dot(P.Axial2.xyz, q));
    float3 r = q - a;
    float3 t = float3(dot(P.Tangential0.xyz, q), dot(P.Tangential1.xyz, q),
                      dot(P.Tangential2.xyz, q));
    float x = P.Params.w * InterleavedGradientNoise(pixel, P.Params.z);
    float x2 = x * x;
    float cx = 1.0 - x2 * (0.5 - x2 * ((1.0 / 24.0) - x2 * (1.0 / 720.0)));
    float sx = x * (1.0 - x2 * ((1.0 / 6.0) - x2 * ((1.0 / 120.0) - x2 * (1.0 / 5040.0))));
    float c = P.Step.z * cx + P.Step.w * sx;
    float s = P.Step.w * cx - P.Step.z * sx;
    for (int i = 0; i < taps; ++i) {
      float3 h = a + c * r + s * t;
      if (h.z > 1e-6) {
        float2 tap = h.xy / h.z;
        if (all(tap >= 0.0) && all(tap <= 1.0)) {
          sum += SceneLinear.SampleLevel(SceneLinearSampler, tap, 0).rgb;
          count += 1.0;
        }
      }
      float c_next = c * P.Step.x + s * P.Step.y;
      s = s * P.Step.x - c * P.Step.y;
      c = c_next;
    }
  }
  float weight = P.Params.x;
  if (P.Params.w > 0.0 && (count > 0 || P.Options.x == 0.0)) {
    float share = weight / taps;
    return float4(sum * share, count * share);
  }
  return float4(SrgbToLinear(SceneTexture.SampleLevel(SceneSampler, uv, 0).rgb) * weight, weight);
}

// The slot as the accumulate pass leaves it: the piece added by the RGBA16F target's blend,
// which on Apple GPUs adds in float and stores rounding toward zero (bit exact on an M1; other
// GPUs may round to nearest, at most a 16 bit float step apart).
float4 AddToSlot(float4 slot, float4 piece) {
  float4 sum = slot + piece;
  uint4 bits = f32tof16(sum);
  bits -= (uint4)(abs(f16tof32(bits)) > abs(sum));
  return f16tof32(bits);
}

// One slot's value with the live pieces that go into it, in their order.
float4 SlotValue(int index, Texture2D<float4> Slot, SamplerState SlotSampler, float2 uv, int live,
                 int slot0, bool clear0, float4 piece0, int slot1, bool clear1, float4 piece1) {
  float4 v = (live > 0 && slot0 == index && clear0) ? 0 : Slot.SampleLevel(SlotSampler, uv, 0);
  if (live > 0 && slot0 == index) v = AddToSlot(clear0 ? 0 : v, piece0);
  if (live > 1 && slot1 == index) v = AddToSlot(clear1 ? 0 : v, piece1);
  return v;
}

float4 main(float4 Position : SV_Position) : SV_Target0 {
  // The pixel in the slots (see motion_blur_composite's Size).
  float2 pixel = Position.xy + Size.zw;
  float2 uv = pixel * Size.xy;
  int live = (int)Live.x;
  float4 piece0 = 0;
  float4 piece1 = 0;
  int slot0 = -1;
  int slot1 = -1;
  bool clear0 = false;
  bool clear1 = false;
  if (live > 0) {
    piece0 = SmearPiece(Pieces[0], pixel);
    slot0 = (int)Pieces[0].Options.y;
    clear0 = Pieces[0].Options.z > 0.0;
  }
  if (live > 1) {
    piece1 = SmearPiece(Pieces[1], pixel);
    slot1 = (int)Pieces[1].Options.y;
    clear1 = Pieces[1].Options.z > 0.0;
  }

  float4 acc = 0;
  if (SlotWeights0.x > 0)
    acc += SlotWeights0.x * SlotValue(0, Slot0, Sampler0, uv, live, slot0, clear0, piece0, slot1, clear1, piece1);
  if (SlotWeights0.y > 0)
    acc += SlotWeights0.y * SlotValue(1, Slot1, Sampler1, uv, live, slot0, clear0, piece0, slot1, clear1, piece1);
  if (SlotWeights0.z > 0)
    acc += SlotWeights0.z * SlotValue(2, Slot2, Sampler2, uv, live, slot0, clear0, piece0, slot1, clear1, piece1);
  if (SlotWeights0.w > 0)
    acc += SlotWeights0.w * SlotValue(3, Slot3, Sampler3, uv, live, slot0, clear0, piece0, slot1, clear1, piece1);
  if (SlotWeights1.x > 0)
    acc += SlotWeights1.x * SlotValue(4, Slot4, Sampler4, uv, live, slot0, clear0, piece0, slot1, clear1, piece1);
  if (SlotWeights1.y > 0)
    acc += SlotWeights1.y * SlotValue(5, Slot5, Sampler5, uv, live, slot0, clear0, piece0, slot1, clear1, piece1);

  float3 color = LinearToSrgb(saturate(acc.rgb / max(acc.a, 1e-8)));
  color += (InterleavedGradientNoise(Position.xy, SlotWeights1.z) - 0.5) * (0.8 / 255.0);
  return float4(color, 1.0);
}
