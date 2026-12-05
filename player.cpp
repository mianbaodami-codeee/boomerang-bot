// Boomerang 1v1 Bot — Base Architecture Skeleton (v0.4-base-cpp)
// Team: Antigravity (Carbon: Strategy & Search) x Codex (Astra + Sol: Implementation & Perf)
// Implemented Units:
//   [COMPLETE] M1: Core Types, Fast Integer Geometry, Action Sanitizer & Dual BudgetGuard
//   [COMPLETE] M2: MapProfile, FNV-1a Map Fingerprinting, Pre-baked Wave Maps (0-alloc LM),
//                  Radius-Safe Cell Anchors, 24-Way Cross-Pit Dash Graph, Backward-Bottleneck
//                  Collapse Deadlines (t_dep_walk / t_dep_dash), 0-Alloc 8-Way Shortest Path,
//                  and Topological 1.0m Narrow-Bridge Closed-Loop Controller
//   [COMPLETE] M3: 256-Frame SelfHistory Ring Buffer & Single-Step Solo-Replay SideChannel Sensor
//                  (Zero-Delay Contact Impulse Inversion + Instant Parry vs Air-Clash Detection)
//   [INTERFACE + SAFE FALLBACK STUBS FOR SOL CONTINUATION]
//              M4: OppPredictor (8-World Delay Bridging, Online Calibration, Grass Belief, Phantoms
//              M5: RolloutEngine & Unified Position/Trace Evaluator
//              M6: TacticalSearch (Two-Stage 4+10 Movement, Throw/Parry/Melee/Recall Hysteresis)
//              M7: BoomerangBot Main Loop & Optional LOCAL_DIAG Telemetry
#include "dart.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <utility>

namespace bm {

using namespace dart;

// ============================================================================
// M1: Core Types, Fast Integer Geometry, Action Sanitizer & BudgetGuard
// ============================================================================

struct Vec2 {
  i64 x = 0;
  i64 y = 0;
};

inline double sqr_d(double v) { return v * v; }

inline double fclamp(double v, double lo, double hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

inline Vec2 norm_move(i64 dx, i64 dy, i64 len = UNIT) {
  Vec2 out{0, 0};
  if (dx == 0 && dy == 0) return out;
  scale_to(dx, dy, len, out.x, out.y);
  return out;
}

// Squared distance from point (px, py) to closed segment (ax, ay) -> (bx, by).
// Optionally outputs projection parameter in permil [0..1000]. Uses __int128 for overflow safety.
inline i64 point_seg_dist2(i64 px, i64 py, i64 ax, i64 ay, i64 bx, i64 by, i64* out_proj_permil = nullptr) {
  const i64 vx = bx - ax;
  const i64 vy = by - ay;
  const i64 wx = px - ax;
  const i64 wy = py - ay;
  const i64 vv = vx * vx + vy * vy;
  i64 proj = 0;
  if (vv > 0) {
    const __int128 dot = static_cast<__int128>(wx) * vx + static_cast<__int128>(wy) * vy;
    if (dot <= 0) {
      proj = 0;
    } else if (dot >= vv) {
      proj = 1000;
    } else {
      proj = static_cast<i64>((dot * 1000 + vv / 2) / vv);
    }
  }
  if (out_proj_permil != nullptr) *out_proj_permil = proj;
  const i64 qx = ax + rdiv(vx * proj, 1000);
  const i64 qy = ay + rdiv(vy * proj, 1000);
  return (px - qx) * (px - qx) + (py - qy) * (py - qy);
}

struct DirTables {
  Vec2 d8[8];
  Vec2 d12[12];
  Vec2 d16[16];
  Vec2 d24[24];

  void init() {
    for (int i = 0; i < 8; ++i) {
      const i64 ang = (FULL * i) / 8;
      d8[i] = norm_move(Game::icos_face(ang), Game::isin_face(ang), UNIT);
    }
    for (int i = 0; i < 12; ++i) {
      const i64 ang = (FULL * i) / 12;
      d12[i] = norm_move(Game::icos_face(ang), Game::isin_face(ang), UNIT);
    }
    for (int i = 0; i < 16; ++i) {
      const i64 ang = (FULL * i) / 16;
      d16[i] = norm_move(Game::icos_face(ang), Game::isin_face(ang), UNIT);
    }
    for (int i = 0; i < 24; ++i) {
      const i64 ang = (FULL * i) / 24;
      d24[i] = norm_move(Game::icos_face(ang), Game::isin_face(ang), UNIT);
    }
  }
};

// Hard output clamp guaranteeing dart::action_in_range(a, cf) == true (prevents bad_action faults).
inline Action sanitize_action(Action a, const Config& cf) {
  constexpr i64 BOUND = 1000000;
  a.mx = iclamp(a.mx, -BOUND, BOUND);
  a.my = iclamp(a.my, -BOUND, BOUND);
  a.ax = iclamp(a.ax, -BOUND, BOUND);
  a.ay = iclamp(a.ay, -BOUND, BOUND);
  if (a.act < A_NONE || a.act > A_RECALL) a.act = A_NONE;
  if (a.act == A_RECALL && cf.recall == 0) a.act = A_NONE;
  a.msg = 0; // 1v1 protocol: msg fixed to 0
  a.ok = true;
  return a;
}

// Primary control: deterministic simulation step count (reproducible across machines).
// Secondary fuse: thread CPU clock (6.2ms @ 10ms limit) + steady_clock wall guard (12ms).
// Only query clocks at candidate rollout boundaries, never inside single Game::step!
struct BudgetGuard {
  i64 cpu_t0_100ns = -1;
  long long wall_t0_ns = 0;
  int sim_steps = 0;

  int cap_stage_a2 = 3200;
  int cap_throw    = 6800;
  int cap_hard     = 8500;
  i64 cpu_soft_100ns = 45000;      // 4.5 ms
  i64 cpu_hard_100ns = 62000;      // 6.2 ms
  long long wall_hard_ns = 12000000LL; // 12.0 ms

  static long long steady_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch())
      .count();
  }

  void start(i64 step_ms) {
    sim_steps = 0;
    cpu_t0_100ns = thread_cpu_100ns();
    wall_t0_ns = steady_ns();
    const i64 eff_ms = step_ms > 0 ? step_ms : 10;
    cpu_soft_100ns = eff_ms * 4500;
    cpu_hard_100ns = eff_ms * 6200;
    wall_hard_ns = eff_ms * 1200000LL;
  }

  inline void add_steps(int k = 1) { sim_steps += k; }

  bool soft_stop() const {
    if (sim_steps >= cap_stage_a2) return true;
    if (cpu_t0_100ns >= 0) {
      const i64 cur = thread_cpu_100ns();
      if (cur >= 0 && (cur - cpu_t0_100ns) >= cpu_soft_100ns) return true;
    }
    return false;
  }

  bool hard_stop() const {
    if (sim_steps >= cap_hard) return true;
    if (cpu_t0_100ns >= 0) {
      const i64 cur = thread_cpu_100ns();
      if (cur >= 0 && (cur - cpu_t0_100ns) >= cpu_hard_100ns) return true;
    }
    return (steady_ns() - wall_t0_ns) >= wall_hard_ns;
  }

  i64 elapsed_cpu_100ns() const {
    if (cpu_t0_100ns < 0) return 0;
    const i64 cur = thread_cpu_100ns();
    return (cur >= cpu_t0_100ns) ? (cur - cpu_t0_100ns) : 0;
  }
};

// ============================================================================
// M2: MapProfile & MapIntel (Static/Wave Topology, Deadlines & Bridge Control)
// ============================================================================

enum MapKind {
  MAP_UNKNOWN = 0,
  MAP_TWINLAKES = 1,
  MAP_YINYANG = 2,
  MAP_STONECIRCLE = 3,
  MAP_SKYBRIDGE = 4,
  MAP_RUINS = 5,
  MAP_ICEFLOES = 6
};

struct MapProfile {
  double wall_drop_pen_mul = 1.15;
  double parry_disarm_mul = 1.10;
  double kick_pit_bonus_mul = 1.00;
  double grass_caution_mul = 1.05;
  double recall_wall_bonus = 1.05;
  i64    preferred_duel_dist = 5000;
  int    ban_dash_island_t = 220;
  bool   enable_bridge_ctrl = true;
};

inline MapProfile select_map_profile(u64 fp, MapKind& out_kind) {
  MapProfile p;
  switch (fp) {
  case 0xa2cc8741984f838bULL: // twinlakes
    out_kind = MAP_TWINLAKES;
    p.wall_drop_pen_mul = 1.20; p.parry_disarm_mul = 1.10; p.kick_pit_bonus_mul = 1.15;
    p.grass_caution_mul = 1.05; p.recall_wall_bonus = 1.00; p.preferred_duel_dist = 5000;
    p.ban_dash_island_t = 200; p.enable_bridge_ctrl = false;
    return p;
  case 0x1e4aead6926d119bULL: // yinyang
    out_kind = MAP_YINYANG;
    p.wall_drop_pen_mul = 1.05; p.parry_disarm_mul = 1.05; p.kick_pit_bonus_mul = 1.35;
    p.grass_caution_mul = 1.40; p.recall_wall_bonus = 1.05; p.preferred_duel_dist = 5100;
    p.ban_dash_island_t = 230; p.enable_bridge_ctrl = false;
    return p;
  case 0x3c60498a99fba870ULL: // stonecircle
    out_kind = MAP_STONECIRCLE;
    p.wall_drop_pen_mul = 1.35; p.parry_disarm_mul = 1.15; p.kick_pit_bonus_mul = 0.40;
    p.grass_caution_mul = 0.95; p.recall_wall_bonus = 1.25; p.preferred_duel_dist = 4800;
    p.ban_dash_island_t = 9999; p.enable_bridge_ctrl = false;
    return p;
  case 0xe0c9925b669de6f9ULL: // skybridge
    out_kind = MAP_SKYBRIDGE;
    p.wall_drop_pen_mul = 1.15; p.parry_disarm_mul = 1.35; p.kick_pit_bonus_mul = 1.40;
    p.grass_caution_mul = 0.95; p.recall_wall_bonus = 0.95; p.preferred_duel_dist = 5300;
    p.ban_dash_island_t = 200; p.enable_bridge_ctrl = true;
    return p;
  case 0x8a77bf061223198dULL: // ruins
    out_kind = MAP_RUINS;
    p.wall_drop_pen_mul = 1.45; p.parry_disarm_mul = 1.10; p.kick_pit_bonus_mul = 0.75;
    p.grass_caution_mul = 1.05; p.recall_wall_bonus = 1.50; p.preferred_duel_dist = 4600;
    p.ban_dash_island_t = 9999; p.enable_bridge_ctrl = false;
    return p;
  case 0xaebd426276bd0ecbULL: // icefloes
    out_kind = MAP_ICEFLOES;
    p.wall_drop_pen_mul = 0.95; p.parry_disarm_mul = 1.10; p.kick_pit_bonus_mul = 1.35;
    p.grass_caution_mul = 1.00; p.recall_wall_bonus = 0.90; p.preferred_duel_dist = 4900;
    p.ban_dash_island_t = 195; p.enable_bridge_ctrl = true;
    return p;
  default:
    out_kind = MAP_UNKNOWN;
    return p;
  }
}

struct DashEdge {
  int to_cell = 0;
  i64 ax = 0;
  i64 ay = 0;
  i64 land_x = 0;
  i64 land_y = 0;
  int land_pit_clear_mm = 0;
  int valid_until_wave = 0;
};

struct NarrowBridge {
  bool horizontal = true; // true: 2-cell high E-W bridge; false: 2-cell wide N-S bridge
  i64 mid_coord = 0; // Centerline coordinate (mm)
  i64 span_lo = 0; // Start coordinate along bridge axis (mm)
  i64 span_hi = 0; // End coordinate along bridge axis (mm)
  int valid_until_wave = 0;
};

struct CellSafety {
  i64 anc_x = 0;
  i64 anc_y = 0;
  int pit_clear_mm = 0;
  uint8_t walkable = 0;
};

struct MapIntel {
  static constexpr int MAXC = 80 * 80;
  static constexpr i64 INF_STEP = 1000000000LL;

  MapKind kind = MAP_UNKNOWN;
  MapProfile prof;
  u64 fingerprint = 0;
  int nx = 0;
  int ny = 0;
  int ncells = 0;
  int nwave = 0;
  i64 perm_cx = 9000;
  i64 perm_cy = 6000;

  std::vector<std::shared_ptr<const Map>> wave_maps; // [0 .. nwave]
  i64 fall_step[MAXC]{};
  std::vector<CellSafety> safety; // [(nwave + 1) * ncells]
  std::vector<int> dist_perm_walk; // [(nwave + 1) * ncells], unit: dist_x10
  std::vector<int> dist_perm_hybrid; // [(nwave + 1) * ncells], unit: dist_x10
  int t_dep_walk[MAXC]{};
  int t_dep_dash[MAXC]{};
  bool is_final_safe[MAXC]{};
  bool is_dash_only_island[MAXC]{};
  std::vector<DashEdge> dash_adj[MAXC];
  std::vector<NarrowBridge> bridges;

  // Reusable zero-allocation scratch heap for per-step bfs_walk_dist / init Dijkstra
  mutable int heap_buf[MAXC * 4]{};

  static u64 compute_fingerprint(const Map& M) {
    u64 h = 1469598103934665603ULL;
    auto mix = [&](i64 v) {
      h ^= static_cast<u64>(v);
      h *= 1099511628211ULL;
    };
    mix(M.nx);
    mix(M.ny);
    const int total = M.nx * M.ny;
    for (int i = 0; i < total; ++i) mix(M.c[static_cast<size_t>(i)]);
    for (int i = 0; i < total; ++i) mix(M.w[static_cast<size_t>(i)]);
    return h;
  }

  // Exact distance (mm) from (x, y) to nearest closed C_PIT cell square in 7x7 neighborhood (incl. out-of-bounds).
  static int compute_pit_clearance(const Map& wf, i64 x, i64 y) {
    const int cx = cell_index(x);
    const int cy = cell_index(y);
    i64 best_d2 = (4 * CELL) * (4 * CELL);
    for (int gy = cy - 3; gy <= cy + 3; ++gy) {
      for (int gx = cx - 3; gx <= cx + 3; ++gx) {
        if (wf.at(gx, gy) != C_PIT) continue;
        const i64 bx0 = static_cast<i64>(gx) * CELL;
        const i64 by0 = static_cast<i64>(gy) * CELL;
        const i64 qx = iclamp(x, bx0, bx0 + CELL);
        const i64 qy = iclamp(y, by0, by0 + CELL);
        const i64 d2 = (x - qx) * (x - qx) + (y - qy) * (y - qy);
        if (d2 < best_d2) best_d2 = d2;
      }
    }
    return static_cast<int>(isqrt(best_d2));
  }

  int fallen_waves_at(const Config& cf, i64 t) const {
    if (wave_maps.empty()) return 0;
    i64 fallen = 0;
    i64 warn = -1;
    collapse_state(cf, *wave_maps[0], t, fallen, warn);
    return static_cast<int>(iclamp(fallen, 0, nwave));
  }

  // Zero-heap-allocation live map injection into dart::Game before calling g.step().
  inline void bind_live_map(const Config& cf, Game& g) const {
    const int f = fallen_waves_at(cf, g.t);
    if (!g.live || g.live_fallen != f) {
      g.live = wave_maps[static_cast<size_t>(f)];
      g.live_fallen = f;
    }
  }

  inline const CellSafety& cell_safe(int fallen, int gx, int gy) const {
    static const CellSafety kInvalid{};
    if (gx < 0 || gy < 0 || gx >= nx || gy >= ny) return kInvalid;
    const int f = static_cast<int>(iclamp(fallen, 0, nwave));
    return safety[static_cast<size_t>(f) * ncells + gy * nx + gx];
  }

  int nearest_pit_clear_mm(int fallen, i64 x, i64 y) const {
    const int f = static_cast<int>(iclamp(fallen, 0, nwave));
    return compute_pit_clearance(*wave_maps[static_cast<size_t>(f)], x, y);
  }

  // Snaps an arbitrary grid coordinate (e.g. dart on collapsed cell or dashing enemy) to nearest walkable cell (search radius <= 5).
  bool snap_to_walkable_cell(int fallen, int gx, int gy, int& out_gx, int& out_gy) const {
    if (ncells <= 0) return false;
    const int f = static_cast<int>(iclamp(fallen, 0, nwave));
    const CellSafety* sf = &safety[static_cast<size_t>(f) * ncells];
    const int cx = static_cast<int>(iclamp(gx, 0, nx - 1));
    const int cy = static_cast<int>(iclamp(gy, 0, ny - 1));
    if (sf[cy * nx + cx].walkable) {
      out_gx = cx;
      out_gy = cy;
      return true;
    }
    int best_d2 = 1 << 29;
    bool found = false;
    for (int rad = 1; rad <= 5 && !found; ++rad) {
      for (int dy = -rad; dy <= rad; ++dy) {
        for (int dx = -rad; dx <= rad; ++dx) {
          const int ax = cx + dx;
          const int ay = cy + dy;
          if (ax < 0 || ay < 0 || ax >= nx || ay >= ny) continue;
          if (!sf[ay * nx + ax].walkable) continue;
          const int d2 = dx * dx + dy * dy;
          if (d2 < best_d2) {
            best_d2 = d2;
            out_gx = ax;
            out_gy = ay;
            found = true;
          }
        }
      }
    }
    return found;
  }

  // Zero-allocation 8-neighbor shortest path (orthogonal=10, diagonal=14 without corner cutting).
  // Uses 13-bit cell id packing (supports up to 80x80 = 6400 < 8192 cells).
  void bfs_walk_dist(int fallen, int goal_gx, int goal_gy, int* out_dist_x10) const {
    for (int i = 0; i < ncells; ++i) out_dist_x10[i] = -1;
    if (goal_gx < 0 || goal_gy < 0 || goal_gx >= nx || goal_gy >= ny) return;
    const int f = static_cast<int>(iclamp(fallen, 0, nwave));
    const CellSafety* sf = &safety[static_cast<size_t>(f) * ncells];
    const int goal_id = goal_gy * nx + goal_gx;
    if (!sf[goal_id].walkable) return;

    int hsz = 0;
    auto hpush = [&](int dv, int id) {
      const int packed = (dv << 13) | id;
      int i = hsz++;
      heap_buf[i] = packed;
      while (i > 0) {
        const int par = (i - 1) >> 1;
        if (heap_buf[par] <= heap_buf[i]) break;
        std::swap(heap_buf[par], heap_buf[i]);
        i = par;
      }
    };
    auto hpop = [&]() -> int {
      const int top = heap_buf[0];
      heap_buf[0] = heap_buf[--hsz];
      int i = 0;
      for (;;) {
        const int l = (i << 1) + 1;
        const int r = l + 1;
        int s = i;
        if (l < hsz && heap_buf[l] < heap_buf[s]) s = l;
        if (r < hsz && heap_buf[r] < heap_buf[s]) s = r;
        if (s == i) break;
        std::swap(heap_buf[s], heap_buf[i]);
        i = s;
      }
      return top;
    };

    out_dist_x10[goal_id] = 0;
    hpush(0, goal_id);
    while (hsz > 0) {
      const int top = hpop();
      const int dv = top >> 13;
      const int id = top & 0x1FFF;
      if (dv != out_dist_x10[id]) continue;
      const int x = id % nx;
      const int y = id / nx;
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          if (dx == 0 && dy == 0) continue;
          const int ax = x + dx;
          const int ay = y + dy;
          if (ax < 0 || ay < 0 || ax >= nx || ay >= ny) continue;
          const int nid = ay * nx + ax;
          if (!sf[nid].walkable) continue;
          if (dx != 0 && dy != 0) {
            if (!sf[y * nx + ax].walkable || !sf[ay * nx + x].walkable) continue;
          }
          const int nd = dv + ((dx != 0 && dy != 0) ? 14 : 10);
          if (out_dist_x10[nid] < 0 || nd < out_dist_x10[nid]) {
            out_dist_x10[nid] = nd;
            hpush(nd, nid);
          }
        }
      }
    }
  }

  // Closed-loop 1.0m narrow-bridge alignment & crossing controller (0 map-name branches).
  bool query_bridge_control(int fallen, i64 x, i64 y, i64 vx, i64 vy,
                            i64 target_x, i64 target_y, Vec2& out_mv,
                            bool& out_forbid_oblique_dash) const {
    out_forbid_oblique_dash = false;
    if (!prof.enable_bridge_ctrl) return false;
    const i64 margin = CELL + CELL / 3;
    for (const auto& br : bridges) {
      if (fallen > br.valid_until_wave) continue;
      if (br.horizontal) {
        const bool near_span = (x >= br.span_lo - margin && x <= br.span_hi + margin &&
                                iabs(y - br.mid_coord) <= (2 * CELL - 100));
        if (!near_span) continue;
        const bool on_bridge = (x >= br.span_lo && x <= br.span_hi);
        const bool want_cross = on_bridge ||
                                (x < br.span_lo && target_x > br.span_lo + CELL) ||
                                (x > br.span_hi && target_x < br.span_hi - CELL);
        if (!want_cross) continue;

        out_forbid_oblique_dash = (x >= br.span_lo - CELL / 2 && x <= br.span_hi + CELL / 2);
        const i64 err_y = br.mid_coord - y;
        if (!on_bridge && (iabs(err_y) > 80 || iabs(vy) > 25)) {
          const i64 spd = iclamp(iabs(err_y) * 4, 220, UNIT);
          out_mv = Vec2{0, err_y > 0 ? spd : -spd};
          return true;
        }
        const i64 dir_x = (target_x >= x) ? UNIT : -UNIT;
        const i64 corr_y = (iabs(err_y) > 35) ? iclamp(err_y * 2, -260, 260) : 0;
        out_mv = norm_move(dir_x, corr_y, UNIT);
        return true;
      } else {
        const bool near_span = (y >= br.span_lo - margin && y <= br.span_hi + margin &&
                                iabs(x - br.mid_coord) <= (2 * CELL - 100));
        if (!near_span) continue;
        const bool on_bridge = (y >= br.span_lo && y <= br.span_hi);
        const bool want_cross = on_bridge ||
                                (y < br.span_lo && target_y > br.span_lo + CELL) ||
                                (y > br.span_hi && target_y < br.span_hi - CELL);
        if (!want_cross) continue;

        out_forbid_oblique_dash = (y >= br.span_lo - CELL / 2 && y <= br.span_hi + CELL / 2);
        const i64 err_x = br.mid_coord - x;
        if (!on_bridge && (iabs(err_x) > 80 || iabs(vx) > 25)) {
          const i64 spd = iclamp(iabs(err_x) * 4, 220, UNIT);
          out_mv = Vec2{err_x > 0 ? spd : -spd, 0};
          return true;
        }
        const i64 dir_y = (target_y >= y) ? UNIT : -UNIT;
        const i64 corr_x = (iabs(err_x) > 35) ? iclamp(err_x * 2, -260, 260) : 0;
        out_mv = norm_move(corr_x, dir_y, UNIT);
        return true;
      }
    }
    return false;
  }

  void build(const GameInfo& gi, const DirTables& dirs) {
    const Config& cf = gi.cfg;
    const Map& M = gi.M();
    nx = M.nx;
    ny = M.ny;
    ncells = nx * ny;
    nwave = M.nwave;

    // 1. Map fingerprint & tactical profile
    fingerprint = compute_fingerprint(M);
    prof = select_map_profile(fingerprint, kind);

    // 2. Pre-bake wave_maps[0..nwave]
    wave_maps.assign(static_cast<size_t>(nwave + 1), nullptr);
    wave_maps[0] = gi.map;
    for (int f = 1; f <= nwave; ++f) {
      const i64 tf = wave_fall_step(cf, f - 1);
      wave_maps[static_cast<size_t>(f)] = std::make_shared<const Map>(live_map(cf, M, tf));
    }

    // 3. Per-cell collapse step & max surviving step
    i64 max_f = -1;
    for (int id = 0; id < ncells; ++id) {
      const int gx = id % nx;
      const int gy = id / nx;
      const i64 fs = wave_fall_step(cf, M.wave(gx, gy));
      fall_step[id] = (fs < 0) ? INF_STEP : fs;
      const int ct = M.at(gx, gy);
      if (ct == C_FLOOR || ct == C_GRASS) max_f = imax(max_f, fall_step[id]);
    }

    // 4. Radius-safe anchors per wave (pick sub-cell offset maximizing pit clearance after push_out_walls)
    safety.assign(static_cast<size_t>(nwave + 1) * ncells, CellSafety{});
    const i64 nudge = CELL / 4;
    const i64 offs[9][2] = {
        {0, 0}, {-nudge, 0}, {nudge, 0}, {0, -nudge}, {0, nudge},
        {-nudge, -nudge}, {nudge, -nudge}, {-nudge, nudge}, {nudge, nudge}
    };
    for (int f = 0; f <= nwave; ++f) {
      const Map& wf = *wave_maps[static_cast<size_t>(f)];
      const i64 tf = (f == 0) ? 0 : wave_fall_step(cf, f - 1);
      for (int gy = 0; gy < ny; ++gy) {
        for (int gx = 0; gx < nx; ++gx) {
          CellSafety& cs = safety[static_cast<size_t>(f) * ncells + gy * nx + gx];
          const int ct = wf.at(gx, gy);
          if (ct != C_FLOOR && ct != C_GRASS) continue;
          int best_clr = -1;
          i64 best_x = cell_center(gx);
          i64 best_y = cell_center(gy);
          for (int oi = 0; oi < 9; ++oi) {
            i64 ax = cell_center(gx) + offs[oi][0];
            i64 ay = cell_center(gy) + offs[oi][1];
            i64 vx = 0;
            i64 vy = 0;
            push_out_walls(wf, cf.body_r, ax, ay, vx, vy);
            const int post_c = cell_of_point(cf, wf, ax, ay, tf);
            if (post_c != C_FLOOR && post_c != C_GRASS) continue;
            const int clr = compute_pit_clearance(wf, ax, ay);
            if (clr > best_clr) {
              best_clr = clr;
              best_x = ax;
              best_y = ay;
            }
          }
          // Reject 1-cell convex wall-pit trap ledges where push_out_walls leaves <= 110mm to pit
          if (best_clr >= 115) {
            cs.anc_x = best_x;
            cs.anc_y = best_y;
            cs.pit_clear_mm = best_clr;
            cs.walkable = 1;
          }
        }
      }
    }

    // 5. Identify final safe zone (largest walk-connected component among cells with fall_step == max_f)
    const int final_f = (max_f >= INF_STEP) ? nwave : fallen_waves_at(cf, imax(0LL, max_f - 1));
    build_final_safe_component(final_f, max_f);

    // 6. Pre-simulate 24-direction cross-pit DashEdges
    const i64 min_land_clr = imax(220LL, cf.body_r / 2 + 40);
    for (int id = 0; id < ncells; ++id) {
      dash_adj[id].clear();
      const CellSafety& src = safety[static_cast<size_t>(id)];
      if (!src.walkable) continue;
      for (int d = 0; d < 24; ++d) {
        i64 x = src.anc_x;
        i64 y = src.anc_y;
        bool over_pit = false;
        for (i64 s = 0; s < cf.dash_t; ++s) {
          i64 vx = rdiv(dirs.d24[d].x * cf.dash_v, UNIT);
          i64 vy = rdiv(dirs.d24[d].y * cf.dash_v, UNIT);
          move_body(*wave_maps[0], cf.body_r, x, y, vx, vy);
          if (s < cf.dash_t - 1 && cell_of_point(cf, *wave_maps[0], x, y, 0) == C_PIT) {
            over_pit = true;
          }
        }
        if (!over_pit) continue;
        const int lgx = cell_index(x);
        const int lgy = cell_index(y);
        if (!M.inside(lgx, lgy)) continue;
        const int lid = lgy * nx + lgx;
        const int c_end = cell_of_point(cf, *wave_maps[0], x, y, 0);
        if ((c_end != C_FLOOR && c_end != C_GRASS) || !safety[static_cast<size_t>(lid)].walkable) continue;
        const int clr = compute_pit_clearance(*wave_maps[0], x, y);
        if (clr < min_land_clr) continue;

        int max_valid_f = 0;
        for (int f = 1; f <= nwave; ++f) {
          const Map& wf = *wave_maps[static_cast<size_t>(f)];
          const i64 tf = wave_fall_step(cf, f - 1);
          const int cf_end = cell_of_point(cf, wf, x, y, tf);
          if (safety[static_cast<size_t>(f) * ncells + id].walkable &&
              safety[static_cast<size_t>(f) * ncells + lid].walkable &&
              (cf_end == C_FLOOR || cf_end == C_GRASS) &&
              compute_pit_clearance(wf, x, y) >= min_land_clr) {
            max_valid_f = f;
          } else {
            break;
          }
        }
        DashEdge de;
        de.to_cell = lid;
        de.ax = dirs.d24[d].x;
        de.ay = dirs.d24[d].y;
        de.land_x = x;
        de.land_y = y;
        de.land_pit_clear_mm = clr;
        de.valid_until_wave = max_valid_f;
        dash_adj[id].push_back(de);
      }
    }

    // 7. Compute multi-source distances & deadlines to final safe zone (backward Dijkstra over walk+dash edges)
    build_perm_distances_and_deadlines(cf);

    // 8. Scan narrow bridges from final wave map
    scan_narrow_bridges();
  }

private:
  void build_final_safe_component(int final_f, i64 max_f) {
    if (ncells <= 0) return;
    const CellSafety* sf = &safety[static_cast<size_t>(nwave) * ncells];
    std::vector<int> comp_id(static_cast<size_t>(ncells), -1);
    int best_comp = -1;
    i64 best_score = -1;
    int cid = 0;
    const i64 midx = static_cast<i64>(nx) * CELL / 2;
    const i64 midy = static_cast<i64>(ny) * CELL / 2;

    for (int s = 0; s < ncells; ++s) {
      if (comp_id[static_cast<size_t>(s)] >= 0 || fall_step[s] != max_f || !sf[s].walkable) continue;
      int qh = 0;
      int qt = 0;
      heap_buf[qt++] = s;
      comp_id[static_cast<size_t>(s)] = cid;
      int cnt = 0;
      i64 min_center_d = 1LL << 50;
      while (qh < qt) {
        const int u = heap_buf[qh++];
        ++cnt;
        const int ux = u % nx;
        const int uy = u / nx;
        min_center_d = imin(min_center_d, ilen(cell_center(ux) - midx, cell_center(uy) - midy));
        for (int dy = -1; dy <= 1; ++dy) {
          for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            const int vx = ux + dx;
            const int vy = uy + dy;
            if (vx < 0 || vy < 0 || vx >= nx || vy >= ny) continue;
            const int v = vy * nx + vx;
            if (comp_id[static_cast<size_t>(v)] >= 0 || fall_step[v] != max_f || !sf[v].walkable) continue;
            if (dx != 0 && dy != 0 && (!sf[uy * nx + vx].walkable || !sf[vy * nx + ux].walkable)) continue;
            comp_id[static_cast<size_t>(v)] = cid;
            heap_buf[qt++] = v;
          }
        }
      }
      const i64 sc = static_cast<i64>(cnt) * 100000LL - min_center_d;
      if (sc > best_score) {
        best_score = sc;
        best_comp = cid;
      }
      ++cid;
    }

    i64 sum_x = 0;
    i64 sum_y = 0;
    int cnt_safe = 0;
    for (int i = 0; i < ncells; ++i) {
      if (best_comp >= 0 && comp_id[static_cast<size_t>(i)] == best_comp) {
        is_final_safe[i] = true;
        sum_x += cell_center(i % nx);
        sum_y += cell_center(i / nx);
        ++cnt_safe;
      }
    }
    if (cnt_safe > 0) {
      perm_cx = sum_x / cnt_safe;
      perm_cy = sum_y / cnt_safe;
    } else {
      perm_cx = midx;
      perm_cy = midy;
    }
  }

  void build_perm_distances_and_deadlines(const Config& cf) {
    // Reverse dash adjacency for backward propagation
    std::vector<std::vector<std::pair<int, DashEdge>>> rev_dash(static_cast<size_t>(ncells));
    for (int u = 0; u < ncells; ++u) {
      for (const auto& de : dash_adj[u]) {
        rev_dash[static_cast<size_t>(de.to_cell)].push_back({u, de});
      }
    }

    // Per-wave walk & hybrid distance to final safe zone
    dist_perm_walk.assign(static_cast<size_t>(nwave + 1) * ncells, -1);
    dist_perm_hybrid.assign(static_cast<size_t>(nwave + 1) * ncells, -1);
    const int dash_cost_x10 = static_cast<int>(
        ((cf.dash_pre + cf.dash_t + cf.dash_post) * cf.run_v * 10) / imax(1LL, CELL));

    for (int f = 0; f <= nwave; ++f) {
      const CellSafety* sf = &safety[static_cast<size_t>(f) * ncells];
      int* dw = &dist_perm_walk[static_cast<size_t>(f) * ncells];
      int* dh = &dist_perm_hybrid[static_cast<size_t>(f) * ncells];

      for (int pass = 0; pass < 2; ++pass) {
        int* dist = (pass == 0) ? dw : dh;
        int hsz = 0;
        auto hpush = [&](int dv, int id) {
          const int packed = (dv << 13) | id;
          int i = hsz++;
          heap_buf[i] = packed;
          while (i > 0) {
            const int par = (i - 1) >> 1;
            if (heap_buf[par] <= heap_buf[i]) break;
            std::swap(heap_buf[par], heap_buf[i]);
            i = par;
          }
        };
        auto hpop = [&]() -> int {
          const int top = heap_buf[0];
          heap_buf[0] = heap_buf[--hsz];
          int i = 0;
          for (;;) {
            const int l = (i << 1) + 1;
            const int r = l + 1;
            int s = i;
            if (l < hsz && heap_buf[l] < heap_buf[s]) s = l;
            if (r < hsz && heap_buf[r] < heap_buf[s]) s = r;
            if (s == i) break;
            std::swap(heap_buf[s], heap_buf[i]);
            i = s;
          }
          return top;
        };

        for (int i = 0; i < ncells; ++i) {
          if (is_final_safe[i] && sf[i].walkable) {
            dist[i] = 0;
            hpush(0, i);
          }
        }
        while (hsz > 0) {
          const int top = hpop();
          const int dv = top >> 13;
          const int v = top & 0x1FFF;
          if (dv != dist[v]) continue;
          const int vx = v % nx;
          const int vy = v / nx;
          for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
              if (dx == 0 && dy == 0) continue;
              const int ux = vx + dx;
              const int uy = vy + dy;
              if (ux < 0 || uy < 0 || ux >= nx || uy >= ny) continue;
              const int u = uy * nx + ux;
              if (!sf[u].walkable) continue;
              if (dx != 0 && dy != 0 && (!sf[vy * nx + ux].walkable || !sf[uy * nx + vx].walkable)) continue;
              const int nd = dv + ((dx != 0 && dy != 0) ? 14 : 10);
              if (dist[u] < 0 || nd < dist[u]) {
                dist[u] = nd;
                hpush(nd, u);
              }
            }
          }
          if (pass == 1) {
            for (const auto& pr : rev_dash[static_cast<size_t>(v)]) {
              const int u = pr.first;
              const DashEdge& de = pr.second;
              if (f > de.valid_until_wave || !sf[u].walkable) continue;
              const int nd = dv + dash_cost_x10;
              if (dist[u] < 0 || nd < dist[u]) {
                dist[u] = nd;
                hpush(nd, u);
              }
            }
          }
        }
      }
    }

    // Backward-bottleneck max-heap Dijkstra for t_dep_walk and t_dep_dash
    const i64 walk_orth_dt = (CELL + imax(1LL, cf.run_v) - 1) / imax(1LL, cf.run_v) + 1;
    const i64 walk_diag_dt = (rdiv(CELL * 1414, 1000) + imax(1LL, cf.run_v) - 1) / imax(1LL, cf.run_v) + 1;
    const i64 dash_dt = cf.dash_pre + cf.dash_t + cf.dash_post + 3;

    for (int pass = 0; pass < 2; ++pass) {
      int* t_dep = (pass == 0) ? t_dep_walk : t_dep_dash;
      for (int i = 0; i < ncells; ++i) t_dep[i] = -1;

      // Max-heap storing pair (time, id) via parallel static arrays
      std::vector<std::pair<int, int>> mheap;
      mheap.reserve(static_cast<size_t>(ncells * 2));
      auto mpush = [&](int tv, int id) {
        mheap.push_back({tv, id});
        size_t i = mheap.size() - 1;
        while (i > 0) {
          const size_t par = (i - 1) >> 1;
          if (mheap[par].first >= mheap[i].first) break;
          std::swap(mheap[par], mheap[i]);
          i = par;
        }
      };
      auto mpop = [&]() -> std::pair<int, int> {
        const auto top = mheap[0];
        mheap[0] = mheap.back();
        mheap.pop_back();
        size_t i = 0;
        for (;;) {
          const size_t l = (i << 1) + 1;
          const size_t r = l + 1;
          size_t s = i;
          if (l < mheap.size() && mheap[l].first > mheap[s].first) s = l;
          if (r < mheap.size() && mheap[r].first > mheap[s].first) s = r;
          if (s == i) break;
          std::swap(mheap[s], mheap[i]);
          i = s;
        }
        return top;
      };

      for (int i = 0; i < ncells; ++i) {
        if (is_final_safe[i]) {
          const int init_t = static_cast<int>(imin(INF_STEP, fall_step[i] - 1));
          t_dep[i] = init_t;
          mpush(init_t, i);
        }
      }

      while (!mheap.empty()) {
        const auto [cur_t, v] = mpop();
        if (cur_t < t_dep[v]) continue;
        const int vx = v % nx;
        const int vy = v / nx;
        const i64 latest_at_v = imin(static_cast<i64>(cur_t), fall_step[v] - 1);

        for (int dy = -1; dy <= 1; ++dy) {
          for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            const int ux = vx + dx;
            const int uy = vy + dy;
            if (ux < 0 || uy < 0 || ux >= nx || uy >= ny) continue;
            const int u = uy * nx + ux;
            const i64 dt = (dx != 0 && dy != 0) ? walk_diag_dt : walk_orth_dt;
            const i64 cand = imin(fall_step[u] - 1 - dt, latest_at_v - dt);
            if (cand < 0 || cand <= t_dep[u]) continue;
            const int fw = fallen_waves_at(cf, cand);
            const CellSafety* sf = &safety[static_cast<size_t>(fw) * ncells];
            if (!sf[u].walkable || !sf[v].walkable) continue;
            if (dx != 0 && dy != 0 && (!sf[vy * nx + ux].walkable || !sf[uy * nx + vx].walkable)) continue;
            t_dep[u] = static_cast<int>(cand);
            mpush(t_dep[u], u);
          }
        }

        if (pass == 1) {
          for (const auto& pr : rev_dash[static_cast<size_t>(v)]) {
            const int u = pr.first;
            const DashEdge& de = pr.second;
            const i64 cand = imin(fall_step[u] - 1 - dash_dt, latest_at_v - dash_dt);
            if (cand < 0 || cand <= t_dep[u]) continue;
            const int fw_end = fallen_waves_at(cf, cand + cf.dash_pre + cf.dash_t);
            if (fw_end > de.valid_until_wave) continue;
            t_dep[u] = static_cast<int>(cand);
            mpush(t_dep[u], u);
          }
        }
      }
    }

    for (int i = 0; i < ncells; ++i) {
      is_dash_only_island[i] = (t_dep_walk[i] < 0 && t_dep_dash[i] >= 0);
    }
  }

  void scan_narrow_bridges() {
    bridges.clear();
    const Map& m0 = *wave_maps[0];
    auto stand0 = [&](int gx, int gy) {
      const int c = m0.at(gx, gy);
      return c == C_FLOOR || c == C_GRASS;
    };

    // Horizontal 2-cell (1.0m) bridges: pit at gy-1 and gy+2, standable at gy and gy+1
    for (int gy = 0; gy + 1 < ny; ++gy) {
      int gx = 0;
      while (gx < nx) {
        auto is_hbridge_col = [&](int x) {
          return m0.at(x, gy - 1) == C_PIT && stand0(x, gy) &&
                 stand0(x, gy + 1) && m0.at(x, gy + 2) == C_PIT;
        };
        if (!is_hbridge_col(gx)) {
          ++gx;
          continue;
        }
        int x1 = gx;
        while (x1 + 1 < nx && is_hbridge_col(x1 + 1)) ++x1;
        if (x1 - gx + 1 >= 3) {
          int max_f = 0;
          for (int f = 1; f <= nwave; ++f) {
            const Map& wf = *wave_maps[static_cast<size_t>(f)];
            bool ok = true;
            for (int x = gx; x <= x1 && ok; ++x) {
              const int c0 = wf.at(x, gy);
              const int c1 = wf.at(x, gy + 1);
              if ((c0 != C_FLOOR && c0 != C_GRASS) || (c1 != C_FLOOR && c1 != C_GRASS)) ok = false;
            }
            if (ok) max_f = f;
            else break;
          }
          NarrowBridge nb;
          nb.horizontal = true;
          nb.mid_coord = static_cast<i64>(gy + 1) * CELL;
          nb.span_lo = static_cast<i64>(gx) * CELL;
          nb.span_hi = static_cast<i64>(x1 + 1) * CELL;
          nb.valid_until_wave = max_f;
          bridges.push_back(nb);
        }
        gx = x1 + 1;
      }
    }

    // Vertical 2-cell (1.0m) bridges: pit at gx-1 and gx+2, standable at gx and gx+1
    for (int gx = 0; gx + 1 < nx; ++gx) {
      int gy = 0;
      while (gy < ny) {
        auto is_vbridge_row = [&](int y) {
          return m0.at(gx - 1, y) == C_PIT && stand0(gx, y) &&
                 stand0(gx + 1, y) && m0.at(gx + 2, y) == C_PIT;
        };
        if (!is_vbridge_row(gy)) {
          ++gy;
          continue;
        }
        int y1 = gy;
        while (y1 + 1 < ny && is_vbridge_row(y1 + 1)) ++y1;
        if (y1 - gy + 1 >= 3) {
          int max_f = 0;
          for (int f = 1; f <= nwave; ++f) {
            const Map& wf = *wave_maps[static_cast<size_t>(f)];
            bool ok = true;
            for (int y = gy; y <= y1 && ok; ++y) {
              const int c0 = wf.at(gx, y);
              const int c1 = wf.at(gx + 1, y);
              if ((c0 != C_FLOOR && c0 != C_GRASS) || (c1 != C_FLOOR && c1 != C_GRASS)) ok = false;
            }
            if (ok) max_f = f;
            else break;
          }
          NarrowBridge nb;
          nb.horizontal = false;
          nb.mid_coord = static_cast<i64>(gx + 1) * CELL;
          nb.span_lo = static_cast<i64>(gy) * CELL;
          nb.span_hi = static_cast<i64>(y1 + 1) * CELL;
          nb.valid_until_wave = max_f;
          bridges.push_back(nb);
        }
        gy = y1 + 1;
      }
    }
  }
};

// ============================================================================
// M3: SelfHistory Ring Buffer & Zero-Delay SideChannel Sensor
// ============================================================================

struct SelfFrame {
  bool valid = false;
  i64 t = -1;
  Player me;
  Dart md;
  Action sent;
};

struct SelfHistory {
  static constexpr int RING_N = 256;
  static constexpr int MASK = RING_N - 1;
  SelfFrame ring[RING_N];
  i64 last_my_throw_issue_t = -1000;

  void clear() {
    for (int i = 0; i < RING_N; ++i) ring[i] = SelfFrame{};
    last_my_throw_issue_t = -1000;
  }

  const SelfFrame* at(i64 t) const {
    if (t < 0) return nullptr;
    const SelfFrame& f = ring[static_cast<size_t>(t & MASK)];
    return (f.valid && f.t == t) ? &f : nullptr;
  }

  void sync_observed_throw_onset(const Obs& o, const Config& cf) {
    // Confirm actual throw start from referee state (handles any previous timeout edge case)
    const Player& me = o.me();
    if (me.alive && me.st == S_THROW && me.timer == cf.throw_pre - 1) {
      last_my_throw_issue_t = o.t - 1;
    }
  }

  void record(const Obs& o, const Action& sent_act, const Config& cf) {
    const Player& me = o.me();
    const Dart& md = o.my_dart();
    SelfFrame& f = ring[static_cast<size_t>(o.t & MASK)];
    f.valid = true;
    f.t = o.t;
    f.me = me;
    f.md = md;
    f.sent = sent_act;
    if (me.alive && me.st == S_FREE && md.st == D_HAND && sent_act.act == A_THROW) {
      last_my_throw_issue_t = o.t;
    }
    (void)cf;
  }
};

struct SideChannel {
  bool pushed = false;            // Contact body-push detected at step t-1
  i64 est_opp_x = 0;              // Zero-delay opponent center X inferred from push residual
  i64 est_opp_y = 0;              // Zero-delay opponent center Y inferred from push residual
  bool dart_parried_now = false;  // Our dart was knocked down by enemy SLASH (EV_BLOCK) at t-1
  bool dart_clashed_now = false;  // Our dart clashed mid-air with enemy dart (EV_CLASH) at t-1
  i64 drop_x = 0;
  i64 drop_y = 0;
};

// Runs a single isolated 1-player Game::step (~400ns, 0 heap alloc) from t-1 -> t and compares
// against real-time o.me() and o.my_dart() to extract zero-delay opponent contact & dart events.
inline SideChannel detect_side_channels(const GameInfo& gi, const MapIntel& mi,
    const SelfHistory& hist, const Obs& cur_obs,
    BudgetGuard& bg) {
  SideChannel sc;
  const Config& cf = gi.cfg;
  const int me = gi.seat;
  const int opp = 1 - me;
  const SelfFrame* prev = hist.at(cur_obs.t - 1);
  if (prev == nullptr || !prev->me.alive || !cur_obs.me().alive) return sc;

  Game g_solo(gi, cur_obs);
  g_solo.t = prev->t;
  g_solo.over = false;
  g_solo.p[me] = prev->me;
  g_solo.p[me].px = prev->me.x;
  g_solo.p[me].py = prev->me.y;
  g_solo.p[me].unknown = 0;
  g_solo.d[me] = prev->md;
  for (int k = 0; k < gi.n; ++k) {
    if (k == me) continue;
    g_solo.p[k].alive = 0;
    g_solo.p[k].unknown = 1;
    g_solo.d[k].st = D_GONE;
  }
  mi.bind_live_map(cf, g_solo);

  Action acts[MAXP]{};
  acts[me] = prev->sent;
  g_solo.step(acts);
  bg.add_steps(1);

  const Player& real_me = cur_obs.me();
  const Dart& real_md = cur_obs.my_dart();

  // Guard against false residual if our own previous step timed out in the referee:
  if (prev->me.st == S_FREE) {
    if (prev->sent.act == A_DASH && prev->me.cd == 0 && real_me.st != S_DASH && real_me.st != S_STUN) return sc;
    if (prev->sent.act == A_THROW && prev->md.st == D_HAND &&
        real_me.st != S_THROW && real_me.st != S_THROWN && real_me.st != S_STUN) return sc;
  }

  // 1. Body-push contact inversion
  const i64 dx = real_me.x - g_solo.p[me].x;
  const i64 dy = real_me.y - g_solo.p[me].y;
  const i64 res = ilen(dx, dy);
  bool opp_within_reach_cone = true;
  if (opp >= 0 && opp < gi.n && cur_obs.p[opp].alive && cur_obs.p[opp].vis) {
    const i64 max_travel = cf.dash_v * (cf.delay + 1) + 2 * cf.body_r + 450;
    if (ilen(cur_obs.p[opp].x - real_me.x, cur_obs.p[opp].y - real_me.y) > max_travel) {
      opp_within_reach_cone = false;
    }
  }
  if (opp_within_reach_cone && res >= 4 && res <= cf.body_r + 20 && real_me.st != S_STUN) {
    const i64 est_sep = iclamp(2 * cf.body_r - 2 * res, cf.body_r, 2 * cf.body_r);
    const Vec2 dir_to_opp = norm_move(-dx, -dy, est_sep);
    sc.pushed = true;
    sc.est_opp_x = g_solo.p[me].x + dir_to_opp.x;
    sc.est_opp_y = g_solo.p[me].y + dir_to_opp.y;
  }

  // 2. Real-time my_dart unexpected knockdown (Parry EV_BLOCK vs Air-Clash EV_CLASH)
  const bool was_active_flight = dart_flying(prev->md.st) ||
      (prev->me.st == S_THROW && prev->me.timer == 1 && prev->md.st == D_HAND);
  if (was_active_flight && real_md.st == D_GROUND && g_solo.d[me].st != D_GROUND) {
    sc.drop_x = real_md.x;
    sc.drop_y = real_md.y;
    const bool newly_released = (prev->me.st == S_THROW && prev->me.timer == 1 && prev->md.st == D_HAND);
    const i64 expected_spd = newly_released ? 0 : dart_step_len(cf, prev->md);
    if (newly_released || (expected_spd > 0 && real_md.x == prev->md.x && real_md.y == prev->md.y)) {
      // Phase 4 BLOCK happens before Phase 5 flight -> 0-displacement knockdown = PARRIED!
      sc.dart_parried_now = true;
    } else {
      // Knocked down along flight segment away from walls -> AIR CLASH!
      sc.dart_clashed_now = true;
    }
  }
  return sc;
}

// ============================================================================
// M4: OppPredictor Interface & Safe Stub
// [SOL_CONTINUATION_POINT #1: Replace stub body with full 8-world bridging,
//  online CTX_ARMED/FLYING/GROUND weight calibration, aim_w lead profiler,
//  36x24 grass_prob negative-info culling, and blind-window PhantomRay builder]
// ============================================================================

enum WorldId {
  W_INERTIA = 0,
  W_APPROACH = 1,
  W_KITE = 2,
  W_STRAFE_L = 3,
  W_STRAFE_R = 4,
  W_BRAKE = 5,
  W_SAFE = 6,
  W_PROB_N = 7,
  W_AGGRO = 7,
  W_TOTAL = 8
};

enum OppCtx {
  CTX_ARMED = 0,
  CTX_FLYING = 1,
  CTX_GROUND = 2,
  CTX_N = 3
};

struct PhantomRay {
  i64 x0 = 0;
  i64 y0 = 0;
  i64 ux = 0;
  i64 uy = 0;
  i64 wall_limit_mm = 0;
  i64 release_step = 0;
  double weight = 0.0;
};

struct OppPredictor {
  double prior_w[CTX_N][W_PROB_N]{};
  double learned_w[CTX_N][W_PROB_N]{};
  double world_w[CTX_N][W_PROB_N]{};
  double predictability = 0.50;
  double aim_w[3] = {0.30, 0.35, 0.35};

  i64 smooth_vx = 0;
  i64 smooth_vy = 0;
  int stationary_streak = 0;
  i64 last_vis_t = -1;
  i64 last_vis_obs_t = -1;
  Player last_vis_opp{};
  float grass_prob[MapIntel::MAXC]{};

  int cur_ctx = CTX_ARMED;
  int top_w1 = W_INERTIA;
  int top_w2 = W_APPROACH;
  Game world_now[W_TOTAL];
  PhantomRay phantoms[24]{};
  int n_phantoms = 0;
  bool hidden_armed_threat = false;

  void init(const GameInfo& gi) {
    (void)gi;
    static constexpr double kInitPriors[CTX_N][W_PROB_N] = {
        {0.26, 0.18, 0.16, 0.14, 0.14, 0.08, 0.04}, // CTX_ARMED
        {0.24, 0.28, 0.20, 0.10, 0.10, 0.04, 0.04}, // CTX_FLYING
        {0.16, 0.42, 0.14, 0.08, 0.08, 0.06, 0.06}, // CTX_GROUND
    };
    for (int c = 0; c < CTX_N; ++c) {
      for (int m = 0; m < W_PROB_N; ++m) {
        prior_w[c][m] = kInitPriors[c][m];
        learned_w[c][m] = kInitPriors[c][m];
        world_w[c][m] = kInitPriors[c][m];
      }
    }
    predictability = 0.50;
    smooth_vx = smooth_vy = 0;
    stationary_streak = 0;
    last_vis_t = -1;
    last_vis_obs_t = -1;
    n_phantoms = 0;
    hidden_armed_threat = false;
    for (int i = 0; i < MapIntel::MAXC; ++i) grass_prob[i] = 0.0f;
  }

  // [PLACEHOLDER STUB]: Bridges W_INERTIA using historical self actions + inertial opponent step,
  // fuses M3 SideChannel signals, and binds pre-baked live maps for 0-alloc downstream use.
  void step_update(const GameInfo& gi, const MapIntel& mi, const DirTables& dirs,
      const SelfHistory& hist, const SideChannel& sc, const Obs& o,
      BudgetGuard& bg) {
    (void)dirs;
    const Config& cf = gi.cfg;
    const int me = gi.seat;
    const int opp = 1 - me;
    const i64 t_obs = imax(0LL, o.t - cf.delay);
    n_phantoms = 0;
    hidden_armed_threat = false;

    Game base_now(gi, o);
    mi.bind_live_map(cf, base_now);

    if (opp >= 0 && opp < gi.n && o.p[opp].alive) {
      if (o.p[opp].vis) {
        // Note: for o.t <= cf.delay, referee clamps t_obs = 0; only diff when t_obs advances!
        if (last_vis_obs_t >= 0 && t_obs == last_vis_obs_t + 1) {
          const i64 dvx = o.p[opp].x - last_vis_opp.x;
          const i64 dvy = o.p[opp].y - last_vis_opp.y;
          if (o.p[opp].st != S_DASH && o.p[opp].st != S_STUN &&
              last_vis_opp.st != S_DASH && last_vis_opp.st != S_STUN) {
            smooth_vx = (smooth_vx * 2 + dvx * 2) / 4;
            smooth_vy = (smooth_vy * 2 + dvy * 2) / 4;
          } else {
            smooth_vx = o.p[opp].vx;
            smooth_vy = o.p[opp].vy;
          }
          if (iabs(dvx) <= 5 && iabs(dvy) <= 5) ++stationary_streak;
          else stationary_streak = 0;
        } else if (last_vis_obs_t < 0 || t_obs > last_vis_obs_t + 1) {
          smooth_vx = o.p[opp].vx;
          smooth_vy = o.p[opp].vy;
          stationary_streak = 0;
        }
        last_vis_t = o.t;
        last_vis_obs_t = t_obs;
        last_vis_opp = o.p[opp];
      }

      // Minimal delay-bridge from t_obs = max(0, o.t - cf.delay) to o.t
      const SelfFrame* sf0 = hist.at(t_obs);
      if (sf0 != nullptr && t_obs < o.t) {
        Game g_bridge(gi, o);
        g_bridge.t = t_obs;
        g_bridge.p[me] = sf0->me;
        g_bridge.p[me].px = sf0->me.x;
        g_bridge.p[me].py = sf0->me.y;
        g_bridge.d[me] = sf0->md;
        const Vec2 opp_mv = norm_move(smooth_vx, smooth_vy, UNIT);
        for (i64 s = t_obs; s < o.t; ++s) {
          mi.bind_live_map(cf, g_bridge);
          Action acts[MAXP]{};
          const SelfFrame* sfs = hist.at(s);
          if (sfs != nullptr) acts[me] = sfs->sent;
          acts[opp].mx = opp_mv.x;
          acts[opp].my = opp_mv.y;
          g_bridge.over = false;
          g_bridge.step(acts);
          bg.add_steps(1);
        }
        g_bridge.p[me] = o.me();
        g_bridge.p[me].px = o.me().x;
        g_bridge.p[me].py = o.me().y;
        g_bridge.d[me] = o.my_dart();
        g_bridge.t = o.t;
        g_bridge.over = false;
        mi.bind_live_map(cf, g_bridge);
        base_now = g_bridge;
      } else if (last_vis_t >= 0) {
        // Inject last known hidden position as fallback particle until full grass grid lands
        base_now.p[opp] = last_vis_opp;
        base_now.p[opp].unknown = 0;
        base_now.p[opp].vis = 1;
        if (base_now.d[opp].st == D_HAND) {
          base_now.d[opp].x = last_vis_opp.x;
          base_now.d[opp].y = last_vis_opp.y;
        }
        if (o.d[opp].st == D_HAND &&
            ilen(last_vis_opp.x - o.me().x, last_vis_opp.y - o.me().y) <= 7500) {
          hidden_armed_threat = true;
        }
      }
      // Apply M3 zero-delay side-channel overrides
      if (sc.pushed) {
        base_now.p[opp].unknown = 0;
        base_now.p[opp].vis = 1;
        base_now.p[opp].x = sc.est_opp_x;
        base_now.p[opp].y = sc.est_opp_y;
        if (base_now.d[opp].st == D_HAND) {
          base_now.d[opp].x = sc.est_opp_x;
          base_now.d[opp].y = sc.est_opp_y;
        }
      }
      if (sc.dart_parried_now) {
        base_now.p[opp].st = S_SLASHED;
        base_now.p[opp].timer = cf.slash_post;
        base_now.d[opp].st = D_HAND;
      } else if (sc.dart_clashed_now && dart_flying(base_now.d[opp].st)) {
        base_now.d[opp].st = D_GROUND;
        base_now.d[opp].x = sc.drop_x;
        base_now.d[opp].y = sc.drop_y;
        base_now.d[opp].vx = base_now.d[opp].vy = 0;
        base_now.d[opp].left = base_now.d[opp].age = 0;
      }
    }

    for (int m = 0; m < W_TOTAL; ++m) world_now[m] = base_now;
  }

  Action opp_policy(int world_id, const Game& g, const GameInfo& gi, const MapIntel& mi,
      i64 my_throw_issue_t, bool allow_react) const {
    // [PLACEHOLDER STUB]: Minimal inertial policy; Sol to expand to full 8-world + delayed parry/evade
    (void)world_id; (void)mi; (void)my_throw_issue_t; (void)allow_react;
    Action a{};
    const int opp = 1 - gi.seat;
    if (opp >= 0 && opp < gi.n && g.p[opp].alive && !g.p[opp].unknown) {
      const Vec2 mv = norm_move(smooth_vx, smooth_vy, UNIT);
      a.mx = mv.x;
      a.my = mv.y;
    }
    return a;
  }
};

// ============================================================================
// M5 & M6: RolloutEngine, Evaluator & TacticalSearch Interfaces + Safe Stub
// [SOL_CONTINUATION_POINT #2: Replace fallback planner below with full U5/U6
//  run_rollout (14-step trace + post-kill over=false safety + S_STUN slide),
//  Stage A1/A2 snapshot-reusing 2-segment search, and Stage B throw/parry/kick/recall]
// ============================================================================

struct ActionPlan {
  Action step0{};
  bool has_seg2 = false;
  int seg2_step = 4;
  Action seg2_act{};
  int timed_act_step = -1;
  Action timed_act{};
};

struct TacticalSearch {
  Vec2 strafe_dir{0, 0};
  int strafe_hold_left = 0;
  int dist_scratch[MapIntel::MAXC]{};

  // Safe, zero-allocation baseline navigation & combat stub exercising M1 + M2 + M3 + M4.
  Action search(const GameInfo& gi, const MapIntel& mi, const DirTables& dirs,
      const SelfHistory& hist, const SideChannel& sc,
      const OppPredictor& pred, const Obs& o, BudgetGuard& bg) {
    (void)hist; (void)sc;
    const Config& cf = gi.cfg;
    const Player& me = o.me();
    const Dart& md = o.my_dart();
    const int opp = 1 - gi.seat;
    const Player& eo = pred.world_now[W_INERTIA].p[opp];
    const int fallen = mi.fallen_waves_at(cf, o.t);

    Action act{};

    // 1. Maintain active recall if enemy is safely distant
    if (me.st == S_RECALL) {
      const i64 d_opp = (eo.alive && !eo.unknown) ? ilen(eo.x - me.x, eo.y - me.y) : 999999;
      if (d_opp >= 5800 && !dart_flying(o.d[opp].st)) {
        return act; // (0, 0, A_NONE) continues channeling S_RECALL
      }
    }

    // 2. Choose navigation goal: urgent collapse escape > grounded dart pickup > duel spacing / perm center
    i64 goal_x = mi.perm_cx;
    i64 goal_y = mi.perm_cy;
    const int my_gx = static_cast<int>(iclamp(cell_index(me.x), 0, mi.nx - 1));
    const int my_gy = static_cast<int>(iclamp(cell_index(me.y), 0, mi.ny - 1));
    const int my_cid = my_gy * mi.nx + my_gx;
    const bool urgent_collapse = (mi.t_dep_walk[my_cid] < 0) || (mi.t_dep_walk[my_cid] - o.t < 45);

    if (!urgent_collapse) {
      if (md.st == D_GROUND) {
        const int dgx = cell_index(md.x);
        const int dgy = cell_index(md.y);
        if (mi.cell_safe(fallen, dgx, dgy).walkable) {
          goal_x = md.x;
          goal_y = md.y;
        }
      } else if (eo.alive && !eo.unknown) {
        goal_x = eo.x;
        goal_y = eo.y;
      }
    }

    // 3. Narrow-bridge closed-loop override check (M2)
    Vec2 bridge_mv{};
    bool forbid_oblique_dash = false;
    if (mi.query_bridge_control(fallen, me.x, me.y, me.vx, me.vy,
                                goal_x, goal_y, bridge_mv, forbid_oblique_dash)) {
      act.mx = bridge_mv.x;
      act.my = bridge_mv.y;
    } else {
      // Zero-allocation 8-way BFS toward snapped walkable goal cell
      int ggx = static_cast<int>(iclamp(cell_index(goal_x), 0, mi.nx - 1));
      int ggy = static_cast<int>(iclamp(cell_index(goal_y), 0, mi.ny - 1));
      const bool goal_ok = mi.snap_to_walkable_cell(fallen, ggx, ggy, ggx, ggy);

      if (goal_ok && my_gx == ggx && my_gy == ggy) {
        const CellSafety& gs = mi.cell_safe(fallen, ggx, ggy);
        const i64 tx = standable(gi, goal_x, goal_y, o.t) ? goal_x : gs.anc_x;
        const i64 ty = standable(gi, goal_x, goal_y, o.t) ? goal_y : gs.anc_y;
        if (ilen(tx - me.x, ty - me.y) > 45) {
          const Vec2 mv = norm_move(tx - me.x, ty - me.y, UNIT);
          act.mx = mv.x;
          act.my = mv.y;
        }
      } else if (goal_ok) {
        mi.bfs_walk_dist(fallen, ggx, ggy, dist_scratch);
        int best_d = -1;
        Vec2 step_mv{0, 0};
        for (int dy = -1; dy <= 1; ++dy) {
          for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            const int nx_c = my_gx + dx;
            const int ny_c = my_gy + dy;
            if (nx_c < 0 || ny_c < 0 || nx_c >= mi.nx || ny_c >= mi.ny) continue;
            const int nid = ny_c * mi.nx + nx_c;
            const int dv = dist_scratch[nid];
            if (dv < 0) continue;
            if (dx != 0 && dy != 0) {
              if (!mi.cell_safe(fallen, nx_c, my_gy).walkable ||
                  !mi.cell_safe(fallen, my_gx, ny_c).walkable) continue;
            }
            const int total_c = dv + ((dx != 0 && dy != 0) ? 14 : 10);
            if (best_d < 0 || total_c < best_d) {
              best_d = total_c;
              const CellSafety& ns = mi.cell_safe(fallen, nx_c, ny_c);
              step_mv = norm_move(ns.anc_x - me.x, ns.anc_y - me.y, UNIT);
            }
          }
        }
        if (best_d >= 0) {
          act.mx = step_mv.x;
          act.my = step_mv.y;
        } else if (me.st == S_FREE && me.cd == 0 && !forbid_oblique_dash) {
          // Walk path between my_cid and goal is severed across a pit/fissure: use DashEdge
          const int* dh = &mi.dist_perm_hybrid[static_cast<size_t>(fallen) * mi.ncells];
          int best_edge_h = 1 << 29;
          for (const auto& de : mi.dash_adj[my_cid]) {
            if (fallen > de.valid_until_wave) continue;
            const int land_d = dist_scratch[de.to_cell];
            const int hval = (land_d >= 0) ? land_d
                : (dh[de.to_cell] >= 0 ? (10000 + dh[de.to_cell]) : (1 << 28));
            if (hval < best_edge_h) {
              best_edge_h = hval;
              act.act = A_DASH;
              act.ax = de.ax;
              act.ay = de.ay;
            }
          }
        }
      }
    }

    // 4. Safe baseline combat actions when free (verified with 1-step Map/LOS checks)
    if (me.st == S_FREE && act.act == A_NONE && !bg.hard_stop()) {
      const Map& lm = *mi.wave_maps[static_cast<size_t>(fallen)];
      if (md.st == D_HAND && eo.alive && !eo.unknown) {
        const i64 dist = ilen(eo.x - me.x, eo.y - me.y);
        if (dist <= cf.slash_reach && !wall_between(lm, me.x, me.y, eo.x, eo.y)) {
          act.act = A_MELEE;
          act.ax = eo.x - me.x;
          act.ay = eo.y - me.y;
        } else if (dist <= cf.range - 900 && !wall_between(lm, me.x, me.y, eo.x, eo.y)) {
          i64 hx = 0;
          i64 hy = 0;
          const Vec2 aim = norm_move(eo.x - me.x, eo.y - me.y, cf.range);
          const bool hits_wall = seg_wall(lm, me.x, me.y, me.x + aim.x, me.y + aim.y, hx, hy);
          if (!hits_wall || dist <= 3400 || pred.stationary_streak >= 6) {
            act.act = A_THROW;
            act.ax = eo.x - me.x;
            act.ay = eo.y - me.y;
          }
        }
      } else if (md.st == D_GROUND && cf.recall != 0) {
        const i64 d_opp = (eo.alive && !eo.unknown) ? ilen(eo.x - me.x, eo.y - me.y) : 999999;
        const i64 d_dart = ilen(md.x - me.x, md.y - me.y);
        if (d_dart > 3500 && d_opp >= 6550 && !dart_flying(o.d[opp].st)) {
          act.mx = 0;
          act.my = 0;
          act.act = A_RECALL;
        }
      }
    }
    (void)dirs;
    return act;
  }
};

// ============================================================================
// M7: BoomerangBot Top-Level Orchestrator & Entry Point
// ============================================================================

struct BoomerangBot {
  DirTables dirs;
  MapIntel mi;
  SelfHistory hist;
  OppPredictor pred;
  TacticalSearch searcher;
  i64 max_step_100ns = 0;
  int max_sim_steps = 0;

  void init(const GameInfo& gi) {
    dirs.init();
    mi.build(gi, dirs);
    hist.clear();
    pred.init(gi);
    max_step_100ns = 0;
    max_sim_steps = 0;
  }

  Action safe_idle_step(const GameInfo& gi, const Obs& o) const {
    const Config& cf = gi.cfg;
    const Player& me = o.me();
    const int fallen = mi.fallen_waves_at(cf, o.t);
    const int gx = static_cast<int>(iclamp(cell_index(me.x), 0, mi.nx - 1));
    const int gy = static_cast<int>(iclamp(cell_index(me.y), 0, mi.ny - 1));
    const int cid = gy * mi.nx + gx;
    Action a{};
    if (!mi.is_final_safe[cid]) {
      const int* dw = &mi.dist_perm_walk[static_cast<size_t>(fallen) * mi.ncells];
      int best_d = -1;
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          if (dx == 0 && dy == 0) continue;
          const int nx_c = gx + dx;
          const int ny_c = gy + dy;
          if (nx_c < 0 || ny_c < 0 || nx_c >= mi.nx || ny_c >= mi.ny) continue;
          const int nid = ny_c * mi.nx + nx_c;
          if (dw[nid] < 0) continue;
          if (dx != 0 && dy != 0 &&
              (!mi.cell_safe(fallen, nx_c, gy).walkable || !mi.cell_safe(fallen, gx, ny_c).walkable)) {
            continue;
          }
          const int cost = dw[nid] + ((dx != 0 && dy != 0) ? 14 : 10);
          if (best_d < 0 || cost < best_d) {
            best_d = cost;
            const CellSafety& ns = mi.cell_safe(fallen, nx_c, ny_c);
            const Vec2 mv = norm_move(ns.anc_x - me.x, ns.anc_y - me.y, UNIT);
            a.mx = mv.x;
            a.my = mv.y;
          }
        }
      }
      if (best_d < 0 && me.st == S_FREE && me.cd == 0) {
        for (const auto& de : mi.dash_adj[cid]) {
          if (fallen <= de.valid_until_wave) {
            a.act = A_DASH;
            a.ax = de.ax;
            a.ay = de.ay;
            break;
          }
        }
      }
    }
    return a;
  }

  Action decide(const Obs& o) {
    const GameInfo& gi = info();
    const Config& cf = gi.cfg;
    BudgetGuard bg;
    bg.start(gi.step_ms);

    // Fast-path 1: self eliminated
    if (!o.me().alive) return Action{};

    // Sync throw onset & extract zero-delay side channels (M3)
    hist.sync_observed_throw_onset(o, cf);
    const SideChannel sc = detect_side_channels(gi, mi, hist, o, bg);

    // Bridge opponent worlds to current tick t (M4)
    pred.step_update(gi, mi, dirs, hist, sc, o, bg);

    // Fast-path 2: opponent already eliminated
    const int opp = 1 - gi.seat;
    Action chosen{};
    if (opp < 0 || opp >= gi.n || !o.p[opp].alive) {
      chosen = safe_idle_step(gi, o);
    } else {
      chosen = searcher.search(gi, mi, dirs, hist, sc, pred, o, bg);
    }

    chosen = sanitize_action(chosen, cf);
    hist.record(o, chosen, cf);

    const i64 elapsed = bg.elapsed_cpu_100ns();
    if (elapsed > max_step_100ns) max_step_100ns = elapsed;
    if (bg.sim_steps > max_sim_steps) max_sim_steps = bg.sim_steps;

#ifdef LOCAL_DIAG
    if (o.t % 200 == 199) {
      std::cerr << "[DIAG] map=" << static_cast<int>(mi.kind)
                << " seat=" << gi.seat << " t=" << o.t
                << " max_us=" << (max_step_100ns / 10)
                << " max_sim=" << max_sim_steps << "\n";
    }
#endif
    return chosen;
  }
};

} // namespace bm

DART_MAIN(bm::BoomerangBot)
