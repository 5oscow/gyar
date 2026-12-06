#pragma once

#include <array>

#include <glm/gtc/quaternion.hpp>
#include <glm/mat3x3.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>

namespace aim {

// Shutter accurate motion blur planning.
//
// gyar renders far faster than the display refreshes (often 1000+ fps on a 60hz panel), so
// the renderer produces many sub-frames for every image the display actually shows. Real
// motion blur is what a camera with an open shutter records: the average of the light arriving
// over the exposure. We reproduce that with a sliding box filter over the last
// `shutter_seconds`, averaged in linear light.
//
// Time is cut into cells of a fixed grid, and the light of each cell is summed into its own
// accumulation "slot" (a small ring of them). Every sub-frame stands for the time since the
// previous one; that interval is split exactly at cell boundaries and each piece is added to its
// cell's slot, smeared along the camera rotation of just that piece (see SubFrameSmear). The
// composite then averages every slot that overlaps the window, weighting the one that straddles
// the window start by the fraction of it still inside.
//
// The grid period divides the display refresh period. Displayed images are a whole number of
// refreshes apart, so the window start always lands at the same point of a cell and every
// displayed image is made with exactly the same temporal kernel. A free running grid would beat
// against the refresh and make the tail of every streak shimmer.
//
// When frames arrive at a steady phase of the grid (vsync, or a frame cap that is a multiple of
// the cell rate) the grid is shifted onto the frame times, so cell boundaries coincide with frame
// boundaries and the window of every frame is an exact box.
//
// A frame that comes slower than the display refreshes stays on screen for longer than a refresh.
// It is exposed in the same proportion (the whole of its interval for a full shutter), so motion
// stays continuous at any frame rate instead of leaving gaps between short streaks.
//
// This class is pure CPU book keeping so that it can be unit tested.
class MotionBlurTimeline {
 public:
  // Cells per shutter (about).
  static constexpr int kNumBuckets = 4;
  // The window touches at most kNumBuckets + 1 cells; one spare keeps the oldest of them alive
  // while the newest one is being filled.
  static constexpr int kNumSlots = kNumBuckets + 2;
  // A sub-frame interval inside the window touches at most kNumBuckets + 1 cells.
  static constexpr int kMaxSegments = kNumBuckets + 1;

  // A frame interval at least this fraction of the shutter is exposed as one piece (see AddFrame).
  static constexpr double kWholeWindowFraction = 0.9;

  // Larger frame gaps than this are treated as a cut (pause, menu, load hitch).
  static constexpr double kMaxFrameGapSeconds = 0.25;
  // Larger single frame camera rotations than this are treated as a cut (respawn, teleport).
  static constexpr float kCutRotationDegrees = 60.0f;

  // One piece of a sub-frame's interval, lying inside a single cell (give or take merged slivers,
  // see SetSliverCells).
  struct Segment {
    // Slot the piece is accumulated into.
    int slot = 0;
    // The slot holds stale data and must be cleared before accumulating.
    bool clear_slot = true;
    // Weight of the piece, in units of the shutter duration. Stored in alpha so the composite
    // can normalize exactly.
    float weight = 1.0f;
    // The piece, as fractions of the sub-frame interval [previous frame, this frame]: the sub-frame
    // is smeared back along the camera rotation from `begin` to `end`. begin == end == 1 means the
    // sub-frame as rendered, without smear.
    float begin = 1.0f;
    float end = 1.0f;
  };

  struct FramePlan {
    // Pieces to accumulate, oldest first. Can be empty for a degenerate interval.
    std::array<Segment, kMaxSegments> segments{};
    int num_segments = 0;
    // Composite weight for every slot. 0 for slots outside the window or holding stale data.
    std::array<float, kNumSlots> slot_weights{};
    // History was discarded on this frame.
    bool reset = false;
  };

  // Discards all history. The next frame starts from a clean slate.
  void Reset();

  // Plans the work for a new sub-frame that represents time `now_seconds` (monotonic).
  // `refresh_seconds` is the display refresh period and `rotation_degrees` how far the camera
  // rotated since the previous sub-frame.
  FramePlan AddFrame(double now_seconds,
                     double shutter_seconds,
                     double refresh_seconds,
                     float rotation_degrees);

  // Boundaries closer than this many cells to either end of a sub-frame's interval are not split
  // at (see AddFrame). 0 splits at every boundary (but while frames are phase locked onto the
  // grid, slivers of timer jitter always merge). Merging saves the full screen pass a sliver
  // would cost, and slot boundaries then follow frame times (within this many cells of the grid),
  // which on average brings the kernel closer to the box. But a frame shown at a fixed phase of
  // every refresh no longer gets exactly the same kernel each time.
  void SetSliverCells(double cells) {
    sliver_cells_ = cells;
  }

  // Frames come at exactly this many per refresh, locked to the refreshes (RefreshLockedCadence).
  // 0: unknown.
  void SetFrameCadence(int frames_per_refresh) {
    frames_per_refresh_ = frames_per_refresh;
  }

  // Period of the cell grid: refresh / m for the integer m that gives about kNumBuckets cells per
  // shutter, and never more; and with a known frame cadence, never fewer frames than cells.
  static double CellSeconds(double shutter_seconds,
                            double refresh_seconds,
                            int frames_per_refresh = 0);

 private:
  struct Slot {
    bool valid = false;
    double start = 0;
    double end = 0;
  };

  long long CellAt(double seconds) const;
  void TrackFramePhase(double now_seconds);

  std::array<Slot, kNumSlots> slots_{};
  int current_slot_ = 0;
  long long current_cell_ = 0;
  bool has_last_frame_ = false;
  double last_frame_seconds_ = 0;
  double cell_seconds_ = 0;
  // Start of cell 0. Moved onto the frame phase when frames are phase locked.
  double grid_offset_seconds_ = 0;
  // Running mean of the frame phase on the grid, as a unit vector (its length is the locking).
  double phase_x_ = 0;
  double phase_y_ = 0;
  bool phase_locked_ = false;
  double sliver_cells_ = 0;
  int frames_per_refresh_ = 0;
};

// Maps a homogeneous output texture coordinate (u, v, 1), as seen with the camera rotation
// `exposure_rotation`, to the homogeneous texture coordinate of the same view direction in the
// sub-frame that was rendered with `frame_rotation`. Translation is ignored, which is exact for
// camera rotation and a very good approximation over a sub-frame interval.
//
// Rotations are world to view rotations (the upper 3x3 of the view matrix). `projection` is the
// projection matrix used to render the sub-frame. Texture coordinates have (0, 0) at the top
// left.
glm::mat3 ComputeRotationReprojection(const glm::mat4& projection,
                                      const glm::mat3& frame_rotation,
                                      const glm::mat3& exposure_rotation);

// Largest on screen displacement, in pixels, that `reprojection` applies to any of a set of
// probe points spread over the screen. Returns a very large value if a probe would land behind
// the camera.
float MaxReprojectionDisplacementPixels(const glm::mat3& reprojection, glm::vec2 screen_size);

// The homography turning a frame drawn with camera rotation `drawn` onto the newer rotation
// `late` (see ComputeRotationReprojection), going only part of the way from `drawn` to `late` if
// the whole turn would move any point of the screen by more than `max_pixels`.
glm::mat3 ComputeLimitedRotationWarp(const glm::mat4& projection,
                                     const glm::quat& drawn,
                                     const glm::quat& late,
                                     glm::vec2 screen_size,
                                     float max_pixels);

// Angle between two camera rotations, in degrees.
float RotationDegrees(const glm::quat& a, const glm::quat& b);

struct SubFrameSmear {
  // Between the start of its exposure and the moment it was rendered, the camera of a sub-frame
  // turns about a fixed axis (slerp). The view direction an output texel saw at angle `phi`
  // before the sub-frame is, by Rodrigues' rotation formula, found in the sub-frame at the
  // homogeneous texture coordinate
  //
  //   h(phi) = a + cos(phi) * (q - a) + sin(phi) * t,  with  a = axial * q,  t = tangential * q
  //
  // where q = (u, v, 1) is the output texture coordinate. This traces the exact (curved, non
  // uniformly paced) path that the rotation takes across the screen, so even large per frame
  // rotations streak correctly. phi runs from `start_angle` down to `end_angle` (radians); both
  // are 0 when there is nothing to smear and the sub-frame is used as rendered.
  glm::mat3 axial{0.0f};
  glm::mat3 tangential{0.0f};
  float start_angle = 0;
  float end_angle = 0;
  // Number of jittered taps along the path.
  int taps = 1;
};

// Plans the camera rotation smear of the piece [begin, end] (see MotionBlurTimeline::Segment) of
// a sub-frame rendered with `rotation`, whose interval started at `previous_rotation`. Taps are
// spaced about `tap_spacing_pixels` apart along the longest on screen path, up to `max_taps`.
SubFrameSmear PlanSubFrameSmear(const glm::mat4& projection,
                                const glm::quat& previous_rotation,
                                const glm::quat& rotation,
                                float begin,
                                float end,
                                glm::vec2 screen_size,
                                float tap_spacing_pixels,
                                int max_taps);

// Maps the smear of `smear` at angle `phi` (see SubFrameSmear) for the output texture
// coordinate `uv`. Returns the homogeneous sub-frame texture coordinate. Mirrors the shader.
glm::vec3 SmearTap(const SubFrameSmear& smear, glm::vec2 uv, float phi);

// How many smear taps a segment of weight `weight` may use. The total over all segments in one
// shutter window is bounded by about `taps_per_shutter`, so the cost of the smear per displayed
// frame stays constant no matter how fast the camera turns or how many sub-frames are rendered.
// Every segment still gets at least 2 taps: jittered taps turn what would otherwise be discrete
// copies of a fast moving image into a fine, temporally varying grain that averages out.
int SmearTapLimit(float weight, int taps_per_shutter, int max_taps);

}  // namespace aim
