// Boomerang 1v1 Bot — v0.8n1c-neon (Audit Step-2 Neutral Baseline: Protected v0.6 Dispatch + Open-Map Complete-Batch Det Scheduler)
// Team: Antigravity (Carbon: Strategy & Search) x Codex (Astra + Sol: Implementation & Perf)
// Implemented Units:
//   [COMPLETE / FROZEN] M1: Core Types, Fast Integer Geometry, Action Sanitizer & Dual BudgetGuard
//   [COMPLETE / FROZEN] M2: MapProfile, FNV-1a Map Fingerprinting, Pre-baked Wave Maps (0-alloc LM),
//                           Radius-Safe Cell Anchors, 24-Way Cross-Pit Dash Graph, Backward-Bottleneck
//                           Collapse Deadlines (t_dep_walk / t_dep_dash), 0-Alloc 8-Way Shortest Path,
//                           and Topological 1.0m Narrow-Bridge Closed-Loop Controller
//   [COMPLETE / FROZEN] M3: 256-Frame SelfHistory Ring Buffer & Single-Step Solo-Replay SideChannel Sensor
//                           (Zero-Delay Contact Impulse Inversion + Instant Parry vs Air-Clash Detection)
//   [COMPLETE]          M4: OppPredictor (8-World Delay Bridge and Forward Trajectories,
//                           3-Context Multi-Horizon Online Likelihood Calibration, Aim-Lead Habit Profiler,
//                           36x24 Grass Stealth Belief Grid + 3-Peak Particle Injection, Blind-Window PhantomRays)
// Search and evaluation
//   [COMPLETE]          M5: RolloutEvaluator
//   [COMPLETE]          M6: TacticalSearch (4+10 movement, throw, parry, melee, recall)
//                       M7: Decision loop and opt-in telemetry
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
// M4: OppPredictor — Complete 8-World Delay Bridge, Multi-Horizon Online
//     Calibration, Aim-Lead Profiler, Grass Stealth Grid & PhantomRay Builder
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
  W_COUNT = 8,
  W_TOTAL = 8
};

enum OppCtx {
  CTX_ARMED = 0,
  CTX_FLYING = 1,
  CTX_GROUND = 2,
  CTX_COUNT = 3,
  CTX_N = 3
};

struct BeliefParticle {
  i64 x = 0;
  i64 y = 0;
  int gx = 0;
  int gy = 0;
  double weight = 0.0;
};

struct PhantomRay {
  i64 x0 = 0;
  i64 y0 = 0;
  i64 ux = 0;
  i64 uy = 0;
  i64 max_dist = 0;     // Wall-truncated max outbound travel distance (mm) via seg_wall
  i64 release_t = 0;    // Tick where S_THROW finishes windup (fresh=true); flies on t >= release_t + 1
  double weight = 0.0;  // Threat probability weight
};

struct OppFuturePoint {
  i64 x = 0;
  i64 y = 0;
  i64 vx = 0;
  i64 vy = 0;
  i64 st = S_FREE;
  i64 timer = 0;
  i64 cd = 0;
  i64 dart_st = D_HAND;
  i64 dart_x = 0;
  i64 dart_y = 0;
  uint8_t alive = 0;
  uint8_t valid = 0;
};

struct OppPredRecord {
  bool valid = false;
  i64 target_t = -1;
  int ctx = CTX_ARMED;
  bool usable[W_PROB_N]{};
  i64 px[W_PROB_N]{};
  i64 py[W_PROB_N]{};
};

struct OppPredictor {
  static constexpr int MAX_PHANTOMS = 3 * 3 * (MAX_DELAY + 3);
  static constexpr int FUTURE_H = MAX_DELAY;
  static constexpr double kEta4 = 0.22;
  static constexpr double kEta8 = 0.11;
  static constexpr double kPriorFloor = 0.20;

  // Context-dependent online movement priors & calibrated weights (W0..W6)
  double prior_w[CTX_COUNT][W_PROB_N]{};
  double learned_w[CTX_COUNT][W_PROB_N]{};
  double base_world_w[CTX_COUNT][W_PROB_N]{};
  double world_w[CTX_COUNT][W_PROB_N]{}; // Effective normalized weights for current turn
  double w_aggro = 0.35;                 // Independent defense weight for W7 (W_AGGRO)
  double predictability = 0.50;

  // Opponent aim-lead habit distribution over lead factors alpha = {0.0, 0.5, 1.0}
  double aim_lead_weights[3] = {0.34, 0.33, 0.33};

  // 4-frame sliding velocity smoother & stationary streak tracker
  i64 disp_vx_ring[4]{};
  i64 disp_vy_ring[4]{};
  int disp_count = 0;
  int disp_head = 0;
  i64 smooth_vx = 0;
  i64 smooth_vy = 0;
  Vec2 last_move_dir{0, 0};
  int stationary_streak = 0;

  // Observation & calibration tracking
  i64 last_turn_t = -1;
  i64 last_vis_t = -1;
  i64 last_vis_obs_t = -1;
  i64 last_calibrated_obs_t = -1;
  i64 last_profiled_throw_issue_t = -1000;
  i64 last_grass_obs_t = -1;
  struct AimPosition { i64 t = -1; i64 x = 0, y = 0; };
  AimPosition aim_history[SelfHistory::RING_N]{};
  Player last_vis_opp{};
  Config cached_cfg{};
  i64 cached_my_throw_issue_t = -1000;

  // Multi-horizon prediction verification ring buffers (4-step = delay, 8-step = 2*delay)
  OppPredRecord pred4_ring[SelfHistory::RING_N]{};
  OppPredRecord pred8_ring[SelfHistory::RING_N]{};

  // Grass stealth belief grid (active mi.nx * mi.ny inside MAXC = 80x80 static storage)
  float grass_prob[MapIntel::MAXC]{};
  float grass_tmp[MapIntel::MAXC]{};
  int comp_mark[MapIntel::MAXC]{};
  int bfs_queue[MapIntel::MAXC]{};
  BeliefParticle hidden_particles[3]{};
  int n_hidden = 0;
  bool hidden_armed_threat = false;

  // Reuse the field only on its own topology and for its own dart.
  i64 opp_dart_goal_x = 0;
  i64 opp_dart_goal_y = 0;
  int opp_dart_goal_wave = -1;
  int opp_dart_dist[MapIntel::MAXC]{};
  bool has_opp_dart_dist = false;

  // Current turn outputs: 8 independent bridged Game worlds + 16-step forward rollouts + PhantomRays
  int cur_ctx = CTX_ARMED;
  int top_w1 = W_INERTIA;
  int top_w2 = W_APPROACH;
  Game world_now[W_COUNT];
  OppFuturePoint future_traj[W_COUNT][FUTURE_H + 1]{};
  OppFuturePoint bridge_traj[W_COUNT][MAX_DELAY + 1]{};
  i64 bridge_start_t = 0;
  PhantomRay phantoms[MAX_PHANTOMS]{};
  int n_phantoms = 0;
  bool recall_safe_in_w1 = false;

  // Per-turn M4 simulation step telemetry
  int last_bridge_sim_steps = 0;
  int last_forward_sim_steps = 0;

  static int classify_opp_ctx(const Dart& od) {
    if (od.st == D_HAND) return CTX_ARMED;
    if (dart_flying(od.st)) return CTX_FLYING;
    return CTX_GROUND;
  }

  // Smallest signed angular difference in dart.hpp centidegrees [-18000..18000]
  static i64 angle_diff_cdeg(i64 a, i64 b) {
    i64 d = norm_angle(a - b);
    if (d > FULL / 2) d -= FULL;
    return d;
  }

  // Helper for U5/U6: computes the outbound [x0,y0]->[x1,y1] flight segment of a PhantomRay on step_t.
  // Returns false if the phantom dart is not actively flying on step_t or already hit wall / turned.
  static bool phantom_seg_at_step(const Config& cf, const PhantomRay& pr, i64 step_t,
      i64& out_x0, i64& out_y0, i64& out_x1, i64& out_y1) {
    if (step_t <= pr.release_t || pr.max_dist <= 0) return false;
    const i64 fly_steps = step_t - pr.release_t; // 1 on first flying step
    if (fly_steps > pr.max_dist / imax(1LL, cf.dart_vmin) + 1) return false;
    Dart d{};
    d.st = D_OUT;
    d.left = cf.range;
    d.age = 0;
    i64 dist_so_far = 0;
    i64 x = pr.x0, y = pr.y0;
    for (i64 s = 1; s < fly_steps; ++s) {
      const i64 spd = imin(dart_step_len(cf, d), d.left);
      dist_so_far += spd;
      x += rdiv(pr.ux * spd, UNIT);
      y += rdiv(pr.uy * spd, UNIT);
      d.left -= spd;
      ++d.age;
      if (dist_so_far >= pr.max_dist || d.left <= 0) return false;
    }
    const i64 step_spd = imin(dart_step_len(cf, d), imin(d.left, pr.max_dist - dist_so_far));
    if (step_spd <= 0) return false;
    out_x0 = x;
    out_y0 = y;
    out_x1 = x + rdiv(pr.ux * step_spd, UNIT);
    out_y1 = y + rdiv(pr.uy * step_spd, UNIT);
    return true;
  }

  void reset(const GameInfo& gi) {
    cached_cfg = gi.cfg;
    static constexpr double kInitPriors[CTX_COUNT][W_PROB_N] = {
        {0.26, 0.18, 0.16, 0.14, 0.14, 0.08, 0.04}, // CTX_ARMED
        {0.24, 0.28, 0.20, 0.10, 0.10, 0.04, 0.04}, // CTX_FLYING
        {0.16, 0.42, 0.14, 0.08, 0.08, 0.06, 0.06}, // CTX_GROUND
    };
    for (int c = 0; c < CTX_COUNT; ++c) {
      for (int m = 0; m < W_PROB_N; ++m) {
        prior_w[c][m] = kInitPriors[c][m];
        learned_w[c][m] = kInitPriors[c][m];
        base_world_w[c][m] = kInitPriors[c][m];
        world_w[c][m] = kInitPriors[c][m];
      }
    }
    w_aggro = 0.35;
    predictability = 0.50;
    aim_lead_weights[0] = 0.34;
    aim_lead_weights[1] = 0.33;
    aim_lead_weights[2] = 0.33;

    for (int i = 0; i < 4; ++i) {
      disp_vx_ring[i] = 0;
      disp_vy_ring[i] = 0;
    }
    disp_count = 0;
    disp_head = 0;
    smooth_vx = 0;
    smooth_vy = 0;
    last_move_dir = Vec2{0, 0};
    stationary_streak = 0;

    last_turn_t = -1;
    last_vis_t = -1;
    last_vis_obs_t = -1;
    last_calibrated_obs_t = -1;
    last_profiled_throw_issue_t = -1000;
    last_grass_obs_t = -1;
    last_vis_opp = Player{};
    cached_my_throw_issue_t = -1000;

    for (int i = 0; i < SelfHistory::RING_N; ++i) {
      pred4_ring[i] = OppPredRecord{};
      pred8_ring[i] = OppPredRecord{};
      aim_history[i] = AimPosition{};
    }
    for (int i = 0; i < MapIntel::MAXC; ++i) {
      grass_prob[i] = 0.0f;
      opp_dart_dist[i] = -1;
    }
    has_opp_dart_dist = false;
    n_hidden = 0;
    hidden_armed_threat = false;
    n_phantoms = 0;
    recall_safe_in_w1 = false;
    cur_ctx = CTX_ARMED;
    top_w1 = W_INERTIA;
    top_w2 = W_APPROACH;
    last_bridge_sim_steps = 0;
    last_forward_sim_steps = 0;
  }

  inline void init(const GameInfo& gi) { reset(gi); }

  void update_and_bridge(const GameInfo& gi, const MapIntel& mi, const DirTables& dirs,
      const SelfHistory& hist, const SideChannel& sc, const Obs& o,
      BudgetGuard& bg) {
    (void)dirs;
    const Config& cf = gi.cfg;
    cached_cfg = cf;

    // Reset transient round state if referee started a new round on the same bot instance
    if (o.t == 0 || (last_turn_t >= 0 && o.t < last_turn_t)) {
      reset(gi);
    }
    last_turn_t = o.t;
    cached_my_throw_issue_t = hist.last_my_throw_issue_t;

    const int me = gi.seat;
    const int opp = 1 - me;
    const i64 t_obs = imax(0LL, o.t - cf.delay);
    bridge_start_t = t_obs;
    const int fallen_obs = mi.fallen_waves_at(cf, t_obs);
    const int fallen_now = mi.fallen_waves_at(cf, o.t);

    n_phantoms = 0;
    hidden_armed_threat = false;
    recall_safe_in_w1 = false;
    last_bridge_sim_steps = 0;
    last_forward_sim_steps = 0;
    const int sim_start = bg.sim_steps;

    Game fallback_now(gi, o);
    fallback_now.p[me] = o.me();
    mi.bind_live_map(cf, fallback_now);

    if (opp < 0 || opp >= gi.n || !o.p[opp].alive) {
      for (int m = 0; m < W_COUNT; ++m) {
        world_now[m] = fallback_now;
        for (int h = 0; h <= FUTURE_H; ++h) future_traj[m][h] = OppFuturePoint{};
      }
      return;
    }

    // ------------------------------------------------------------------------
    // 1. Precompute enemy grounded-dart shortest path field (0-alloc, ~0.11us)
    // ------------------------------------------------------------------------
    has_opp_dart_dist = false;
    if (o.d[opp].st == D_GROUND) {
      opp_dart_goal_x = o.d[opp].x;
      opp_dart_goal_y = o.d[opp].y;
      opp_dart_goal_wave = fallen_obs;
      int dgx = static_cast<int>(iclamp(cell_index(opp_dart_goal_x), 0, mi.nx - 1));
      int dgy = static_cast<int>(iclamp(cell_index(opp_dart_goal_y), 0, mi.ny - 1));
      if (!bg.soft_stop() && mi.snap_to_walkable_cell(fallen_obs, dgx, dgy, dgx, dgy)) {
        mi.bfs_walk_dist(fallen_obs, dgx, dgy, opp_dart_dist);
        has_opp_dart_dist = true;
      }
    }

    // ------------------------------------------------------------------------
    // 2. Visible Observation Processing: Smoother, Online Calibration & Aim Profiler
    // ------------------------------------------------------------------------
    if (o.p[opp].vis) {
      if (t_obs > last_calibrated_obs_t) {
        calibrate_from_observation(o.p[opp], t_obs);
        last_calibrated_obs_t = t_obs;
      }
      update_velocity_smoother(cf, o.p[opp], t_obs);
      const Player& observed = o.p[opp];
      const Dart& dart = o.d[opp];
      aim_history[t_obs & SelfHistory::MASK] = {t_obs, observed.x, observed.y};
      if (observed.st == S_THROW) {
        const i64 issue = t_obs - imax(1LL, cf.throw_pre - observed.timer);
        update_aim_profiler(cf, mi, hist, {observed.ax, observed.ay}, issue);
      } else if (dart.st == D_OUT && dart.age == 0) {
        update_aim_profiler(cf, mi, hist, {dart.vx, dart.vy}, t_obs - cf.throw_pre);
      }
      seed_grass_from_visible(mi, fallen_obs, o.p[opp], t_obs);
      last_vis_t = o.t;
      last_vis_obs_t = t_obs;
      last_vis_opp = o.p[opp];
    } else {
      // Stealth observation (vis == 0): propagate 36x24 grass grid & extract <= 3 belief peaks
      update_grass_belief(gi, mi, hist, o, t_obs, fallen_obs);
    }

    // ------------------------------------------------------------------------
    // 3.Genuine 8-World Delay Bridging (t_obs -> o.t) via independent Game::step
    // ------------------------------------------------------------------------
    const SelfFrame* sf_obs = hist.at(t_obs);
    Game base_past(gi, o);
    base_past.t = t_obs;
    base_past.over = false;
    if (sf_obs != nullptr) {
      base_past.p[me] = sf_obs->me;
      base_past.p[me].px = sf_obs->me.x;
      base_past.p[me].py = sf_obs->me.y;
      base_past.p[me].unknown = 0;
      base_past.d[me] = sf_obs->md;
    }
    mi.bind_live_map(cf, base_past);

    // The bridge uses only actions known as of each replayed step.
    i64 issue_at[MAX_DELAY + 1]{};
    i64 active_issue = -1000;
    for (i64 t = imax(0LL, t_obs - SelfHistory::RING_N + cf.delay); t < o.t; ++t) {
      const SelfFrame* frame = hist.at(t);
      if (frame && frame->me.alive && frame->me.st == S_FREE &&
          frame->md.st == D_HAND && frame->sent.act == A_THROW) active_issue = t;
      if (t >= t_obs) issue_at[t - t_obs] = active_issue;
    }
    if (hist.last_my_throw_issue_t < t_obs && active_issue == -1000) {
      for (i64 t = t_obs; t < o.t; ++t) issue_at[t - t_obs] = hist.last_my_throw_issue_t;
    }
    bool bridge_complete[W_COUNT]{};
    for (int m = 0; m < W_COUNT; ++m) {
      Game gm = base_past;
      if (!o.p[opp].vis) {
        inject_hidden_particle_for_world(cf, m, opp, o, gm);
      } else {
        gm.p[opp].unknown = 0;
        gm.p[opp].vis = 1;
      }

      for (auto& point : bridge_traj[m]) point = OppFuturePoint{};
      record_future_point(gm, opp, bridge_traj[m][0]);
      if ((m == W_INERTIA || !bg.soft_stop()) && !gm.p[opp].unknown) {
        for (i64 s = t_obs; s < o.t && !bg.hard_stop(); ++s) {
          mi.bind_live_map(cf, gm);
          Action acts[MAXP]{};
          const SelfFrame* sfs = hist.at(s);
          if (sfs != nullptr) {
            acts[me] = sfs->sent;
          }
          acts[opp] = opp_policy(m, gm, gi, mi, issue_at[s - t_obs], true);
          gm.over = false;
          gm.step(acts);
          bg.add_steps(1);
          record_future_point(gm, opp, bridge_traj[m][s - t_obs + 1]);
        }
      }
      bridge_complete[m] = gm.t == o.t && !gm.p[opp].unknown;
      gm.p[me] = o.me();
      gm.d[me] = o.my_dart();
      gm.t = o.t;
      gm.over = false;
      mi.bind_live_map(cf, gm);
      world_now[m] = gm;
    }
    last_bridge_sim_steps = bg.sim_steps - sim_start;

    if (o.p[opp].vis && t_obs < o.t) {
      OppPredRecord& rec = pred4_ring[static_cast<size_t>(o.t & SelfHistory::MASK)];
      rec = OppPredRecord{};
      rec.valid = true;
      rec.target_t = o.t;
      rec.ctx = classify_opp_ctx(o.d[opp]);
      for (int m = 0; m < W_PROB_N; ++m) {
        rec.usable[m] = bridge_complete[m] && world_now[m].p[opp].alive;
        rec.px[m] = world_now[m].p[opp].x;
        rec.py[m] = world_now[m].p[opp].y;
      }
    }

    // ------------------------------------------------------------------------
    // 4. Survival-Consistent Pruning (1v1 Zero-Delay Non-Termination Invariant)
    //    & M3 Side-Channel Real-Time State Fusion
    // ------------------------------------------------------------------------
    bool surv_mask[W_COUNT]{};
    int first_surv = -1;
    if (cf.mode == M_DUEL) {
      // Since decide(o) was invoked at o.t in 1v1, opponent definitely did NOT die in [t_obs..o.t-1]!
      for (int m = 0; m < W_COUNT; ++m) {
        surv_mask[m] = bridge_complete[m] && world_now[m].p[opp].alive;
        if (surv_mask[m] && first_surv < 0) first_surv = m;
      }
      if (first_surv >= 0) {
        int best_donor = first_surv;
        double best_donor_w = -1.0;
        const int obs_ctx = classify_opp_ctx(o.d[opp]);
        for (int m = 0; m < W_PROB_N; ++m) {
          if (surv_mask[m] && base_world_w[obs_ctx][m] > best_donor_w) {
            best_donor_w = base_world_w[obs_ctx][m];
            best_donor = m;
          }
        }
        for (int m = 0; m < W_COUNT; ++m) {
          if (!surv_mask[m]) {
            world_now[m].p[opp] = world_now[best_donor].p[opp];
            world_now[m].d[opp] = world_now[best_donor].d[opp];
          }
        }
      } else {
        // Fallback if all 8 trajectories died: keep opponent alive at nearest safe standable cell
        for (int m = 0; m < W_COUNT; ++m) {
          Player& po = world_now[m].p[opp];
          po.alive = 1;
          po.st = S_FREE;
          po.timer = 0;
          po.unknown = 0;
          po.vis = 1;
          int sgx = static_cast<int>(iclamp(cell_index(po.x), 0, mi.nx - 1));
          int sgy = static_cast<int>(iclamp(cell_index(po.y), 0, mi.ny - 1));
          if (mi.snap_to_walkable_cell(fallen_now, sgx, sgy, sgx, sgy)) {
            const CellSafety& cs = mi.cell_safe(fallen_now, sgx, sgy);
            po.x = cs.anc_x;
            po.y = cs.anc_y;
            po.px = po.x;
            po.py = po.y;
          }
          if (world_now[m].d[opp].st == D_GONE) {
            world_now[m].d[opp].st = D_HAND;
            world_now[m].d[opp].x = po.x;
            world_now[m].d[opp].y = po.y;
          }
        }
      }
    } else {
      for (int m = 0; m < W_COUNT; ++m) surv_mask[m] = true;
    }

    // Fuse M3 zero-delay side-channel overrides across all 8 worlds
    for (int m = 0; m < W_COUNT; ++m) {
      Player& po = world_now[m].p[opp];
      Dart& do_d = world_now[m].d[opp];
      if (sc.pushed) {
        po.unknown = 0;
        po.vis = 1;
        po.alive = 1;
        po.x = sc.est_opp_x;
        po.y = sc.est_opp_y;
        po.px = po.x;
        po.py = po.y;
        if (do_d.st == D_HAND) {
          do_d.x = po.x;
          do_d.y = po.y;
        }
      }
      if (sc.dart_parried_now) {
        po.unknown = 0;
        po.vis = 1;
        po.alive = 1;
        po.st = S_SLASHED;
        po.timer = cf.slash_post;
        po.vx = rdiv(po.vx, 2);
        po.vy = rdiv(po.vy, 2);
        do_d.st = D_HAND;
        do_d.x = po.x;
        do_d.y = po.y;
      } else if (sc.dart_clashed_now) {
        const i64 clash_r = 2 * cf.dart_r;
        const bool nearby_drop = do_d.st == D_GROUND &&
            ilen(do_d.x - sc.drop_x, do_d.y - sc.drop_y) <= clash_r;
        if (!nearby_drop) {
          do_d.x = sc.drop_x;
          do_d.y = sc.drop_y;
        }
        const i64 dx = po.x - do_d.x;
        const i64 dy = po.y - do_d.y;
        const bool picked = !po.unknown && dx * dx + dy * dy <= cf.pick_r * cf.pick_r;
        do_d.st = picked ? D_HAND : D_GROUND;
        if (picked) {
          do_d.x = po.x;
          do_d.y = po.y;
        }
        if (po.st == S_RECALL) {
          po.st = S_FREE;
          po.timer = 0;
        }
        do_d.vx = 0;
        do_d.vy = 0;
        do_d.left = 0;
        do_d.age = 0;
      }
    }

    // Update current context, effective world weights & dynamic w_aggro
    cur_ctx = classify_opp_ctx(world_now[W_INERTIA].d[opp]);
    refresh_effective_weights(cf, mi, o, opp, surv_mask, sc);
    if (!o.p[opp].vis && sc.pushed) {
      hidden_armed_threat = cur_ctx == CTX_ARMED &&
          ilen(sc.est_opp_x - o.me().x, sc.est_opp_y - o.me().y) <= cf.range + cf.body_r;
    }

    // ------------------------------------------------------------------------
    // 5. Genuine 8-World Forward Rollout (o.t -> o.t + FUTURE_H)
    //    Produces exact opponent space-time trajectories for:
    //      (a) 8-step (2*delay) multi-horizon online calibration,
    //      (b) Stage B exact analytical aim-fan interception, and
    //      (c) W1 13-step S_RECALL safety verification when unarmed.
    // ------------------------------------------------------------------------
    const int fwd_start = bg.sim_steps;
    rollout_future_trajectories(gi, mi, o, opp, surv_mask, bg);
    if (o.my_dart().st == D_GROUND && cf.recall != 0 && surv_mask[W_APPROACH] && !bg.soft_stop()) {
      recall_safe_in_w1 = simulate_w1_recall_safety(gi, mi, opp, bg);
    }
    last_forward_sim_steps = bg.sim_steps - fwd_start;

    // Record 8-step predictions (o.t + cf.delay) for multi-horizon verification
    const int h_delay = static_cast<int>(cf.delay);
    if (o.p[opp].vis && h_delay > 0 && h_delay <= FUTURE_H) {
      const i64 target8 = o.t + cf.delay;
      OppPredRecord& rec8 = pred8_ring[static_cast<size_t>(target8 & SelfHistory::MASK)];
      rec8.valid = true;
      rec8.target_t = target8;
      rec8.ctx = classify_opp_ctx(o.d[opp]);

      for (int m = 0; m < W_PROB_N; ++m) {
        rec8.usable[m] = future_traj[m][h_delay].valid && future_traj[m][h_delay].alive;
        rec8.px[m] = future_traj[m][h_delay].x;
        rec8.py[m] = future_traj[m][h_delay].y;
      }
    }

    // ------------------------------------------------------------------------
    // 6. Blind-Window PhantomRay Envelope Builder (tau in [t - delay .. t + 2])
    // ------------------------------------------------------------------------
    if (!bg.soft_stop()) build_blind_window_phantoms(gi, mi, hist, sc, o, opp, t_obs, bg);
  }

  inline void step_update(const GameInfo& gi, const MapIntel& mi, const DirTables& dirs,
      const SelfHistory& hist, const SideChannel& sc, const Obs& o,
      BudgetGuard& bg) {
    update_and_bridge(gi, mi, dirs, hist, sc, o, bg);
  }

  // Primary opponent single-step policy across W0..W7 with exact delayed reaction gating:
  //   can_perceive_my_dart <=> allow_react && dart_flying(md.st) && (g.t >= my_throw_issue_t + cf.delay + 1)
  Action opp_policy(int world_id, const Game& g, const GameInfo& gi, const MapIntel& mi,
      i64 my_throw_issue_t, bool allow_react) const {
    return opp_policy_impl(world_id, g, gi.cfg, 1 - gi.seat, gi.seat, mi, my_throw_issue_t, allow_react);
  }

  // Exact U4 handoff signature overload (uses cached Config & my_throw_issue_t from update_and_bridge)
  Action predict_opp_step(int world_id, const Game& g, int opp_seat, int my_seat,
      const MapIntel& mi, bool allow_react_to_my_dart) const {
    if (my_seat < 0 || my_seat >= g.n) return Action{};
    i64 issue = cached_my_throw_issue_t;
    const Dart& md = g.d[my_seat];
    // Outbound age is zero in the first snapshot after release, before flight.
    if (md.st == D_OUT) issue = g.t - cached_cfg.throw_pre - md.age;
    // The legacy signature carries no provenance for a new branch's return/call.
    // Search callers use opp_policy with the branch's actual origin tick.
    else if (g.t > last_turn_t) allow_react_to_my_dart = false;
    return opp_policy_impl(world_id, g, cached_cfg, opp_seat, my_seat, mi,
        issue, allow_react_to_my_dart);
  }

private:
  // Simulates whether starting S_SLASH at g.t safely parries md at g.t + (cf.slash_pre - 1) Phase 4
  static bool can_safely_parry_my_dart(const Config& cf, const Map& m,
      const Player& P, const Dart& md, const Player& M, Vec2& out_aim) {
    if (!cf.block || P.st != S_FREE || !dart_flying(md.st)) return false;
    const int pre_steps = static_cast<int>(imax(0LL, cf.slash_pre - 1));
    Player p_sim = P;
    Dart d_sim = md;
    const i64 hit_r = cf.body_r + cf.dart_r;

    for (int s = 0; s < pre_steps; ++s) {
      const i64 p_px = p_sim.x;
      const i64 p_py = p_sim.y;
      i64 dvx = -p_sim.vx;
      i64 dvy = -p_sim.vy;
      cap_len(dvx, dvy, cf.acc);
      i64 vx = p_sim.vx + dvx;
      i64 vy = p_sim.vy + dvy;
      move_body(m, cf.body_r, p_sim.x, p_sim.y, vx, vy);
      p_sim.vx = vx;
      p_sim.vy = vy;

      if (!dart_flying(d_sim.st)) return false;
      const bool is_call = (d_sim.st == D_CALL);
      const i64 spd = dart_step_len(cf, d_sim);
      const i64 x0 = d_sim.x;
      const i64 y0 = d_sim.y;
      i64 x1 = x0;
      i64 y1 = y0;
      ++d_sim.age;
      if (d_sim.st == D_OUT) {
        const i64 m1 = imin(spd, d_sim.left);
        x1 = x0 + rdiv(d_sim.vx * m1, UNIT);
        y1 = y0 + rdiv(d_sim.vy * m1, UNIT);
        d_sim.left -= m1;
      } else if (spd > 0) {
        const i64 gx = M.x - x0;
        const i64 gy = M.y - y0;
        const i64 gl = ilen(gx, gy);
        if (gl <= spd) return false; // Caught by owner before parry fires
        x1 = x0 + rdiv(gx * spd, gl);
        y1 = y0 + rdiv(gy * spd, gl);
      }
      i64 hx = 0;
      i64 hy = 0;
      if (!(is_call && cf.recall_wall) && seg_wall(m, x0, y0, x1, y1, hx, hy)) {
        return false; // Hits wall on its own before parry fires
      }
      // Fatal check: if dart hits P during S_SLASH windup, parrying is suicide!
      if (seg_near_origin(x0 - p_px, y0 - p_py, x1 - p_sim.x, y1 - p_sim.y, hit_r)) {
        return false;
      }
      d_sim.x = x1;
      d_sim.y = y1;
      if (d_sim.st == D_OUT && d_sim.left <= 0) {
        d_sim.st = D_BACK;
        d_sim.left = 0;
        d_sim.age = 0;
        d_sim.vx = 0;
        d_sim.vy = 0;
      }
    }

    const i64 dx = d_sim.x - p_sim.x;
    const i64 dy = d_sim.y - p_sim.y;
    const i64 dist = ilen(dx, dy);
    if (dist > cf.slash_reach || wall_between(m, p_sim.x, p_sim.y, d_sim.x, d_sim.y)) {
      return false;
    }
    out_aim = (dist > 0) ? norm_move(dx, dy, UNIT) : Vec2{Game::icos_face(p_sim.face), Game::isin_face(p_sim.face)};
    return true;
  }

  // Checks if flying dart md passes dangerously close to P within the next 4 ticks
  static bool dart_threatens_player(const Config& cf, const Map& m,
      const Dart& md, const Player& owner, const Player& P, Vec2& out_dart_dir) {
    if (!dart_flying(md.st)) return false;
    Dart d_sim = md;
    if (d_sim.st == D_OUT) {
      out_dart_dir = norm_move(d_sim.vx, d_sim.vy, UNIT);
    } else {
      out_dart_dir = norm_move(owner.x - d_sim.x, owner.y - d_sim.y, UNIT);
    }
    const i64 danger_r = cf.body_r + cf.dart_r + 2 * cf.run_v;
    for (int s = 0; s < 4; ++s) {
      if (!dart_flying(d_sim.st)) break;
      const bool is_call = (d_sim.st == D_CALL);
      const i64 spd = dart_step_len(cf, d_sim);
      const i64 x0 = d_sim.x;
      const i64 y0 = d_sim.y;
      i64 x1 = x0;
      i64 y1 = y0;
      ++d_sim.age;
      if (d_sim.st == D_OUT) {
        const i64 m1 = imin(spd, d_sim.left);
        x1 = x0 + rdiv(d_sim.vx * m1, UNIT);
        y1 = y0 + rdiv(d_sim.vy * m1, UNIT);
        d_sim.left -= m1;
      } else if (spd > 0) {
        const i64 gx = owner.x - x0;
        const i64 gy = owner.y - y0;
        const i64 gl = ilen(gx, gy);
        if (gl <= spd) {
          x1 = owner.x;
          y1 = owner.y;
        } else {
          x1 = x0 + rdiv(gx * spd, gl);
          y1 = y0 + rdiv(gy * spd, gl);
        }
      }
      i64 hx = 0;
      i64 hy = 0;
      const bool hit_w = !(is_call && cf.recall_wall) && seg_wall(m, x0, y0, x1, y1, hx, hy);
      if (hit_w) {
        x1 = hx;
        y1 = hy;
      }
      if (seg_near_origin(x0 - P.x, y0 - P.y, x1 - P.x, y1 - P.y, danger_r)) {
        return true;
      }
      if (hit_w) break;
      d_sim.x = x1;
      d_sim.y = y1;
      if (d_sim.st == D_OUT && d_sim.left <= 0) {
        d_sim.st = D_BACK;
        d_sim.left = 0;
        d_sim.age = 0;
      }
    }
    return false;
  }

  static bool two_step_walk_pit_safe(const Config& cf, const Map& m, i64 t,
      const Player& P, Vec2 mv, i64& out_end_x, i64& out_end_y) {
    i64 x = P.x;
    i64 y = P.y;
    i64 vx = P.vx;
    i64 vy = P.vy;
    for (int s = 0; s < 2; ++s) {
      i64 tvx = 0;
      i64 tvy = 0;
      if (mv.x != 0 || mv.y != 0) {
        const i64 L = ilen(mv.x, mv.y);
        const i64 sp = rdiv(cf.run_v * imin(L, UNIT), UNIT);
        scale_to(mv.x, mv.y, sp, tvx, tvy);
      }
      i64 dvx = tvx - vx;
      i64 dvy = tvy - vy;
      cap_len(dvx, dvy, cf.acc);
      vx += dvx;
      vy += dvy;
      move_body(m, cf.body_r, x, y, vx, vy);
      if (cell_of_point(cf, m, x, y, t + s) == C_PIT) return false;
    }
    out_end_x = x;
    out_end_y = y;
    return true;
  }

  static bool dash_landing_pit_safe(const Config& cf, const Map& m, i64 t,
      const Player& P, Vec2 ddir) {
    i64 x = P.x;
    i64 y = P.y;
    i64 vx = P.vx;
    i64 vy = P.vy;
    // Windup steps: decelerate and check pit
    for (i64 s = 0; s < cf.dash_pre; ++s) {
      i64 dvx = -vx;
      i64 dvy = -vy;
      cap_len(dvx, dvy, cf.acc);
      vx += dvx;
      vy += dvy;
      move_body(m, cf.body_r, x, y, vx, vy);
      if (cell_of_point(cf, m, x, y, t + s) == C_PIT) return false;
    }
    // Dash travel steps: pit only checked on final dash_t step
    for (i64 s = 0; s < cf.dash_t; ++s) {
      i64 dvx = rdiv(ddir.x * cf.dash_v, UNIT);
      i64 dvy = rdiv(ddir.y * cf.dash_v, UNIT);
      move_body(m, cf.body_r, x, y, dvx, dvy);
    }
    const i64 land_t = t + cf.dash_pre + cf.dash_t - 1;
    if (cell_of_point(cf, m, x, y, land_t) == C_PIT) return false;
    return MapIntel::compute_pit_clearance(m, x, y) >= imax(180LL, cf.body_r / 2);
  }

  static Vec2 best_perpendicular_evade(const Config& cf, const Map& m, i64 t,
      const Player& P, const Dart& md, Vec2 dart_dir) {
    if (dart_dir.x == 0 && dart_dir.y == 0) dart_dir = Vec2{UNIT, 0};
    const Vec2 n1{-dart_dir.y, dart_dir.x};
    const Vec2 n2{dart_dir.y, -dart_dir.x};
    const Vec2 cands[4] = {
        n1,
        n2,
        norm_move(n1.x + dart_dir.x / 2, n1.y + dart_dir.y / 2, UNIT),
        norm_move(n2.x + dart_dir.x / 2, n2.y + dart_dir.y / 2, UNIT),
    };
    const i64 seg_bx = md.x + dart_dir.x * 4;
    const i64 seg_by = md.y + dart_dir.y * 4;
    Vec2 best = n1;
    i64 best_score = -(1LL << 60);
    for (int i = 0; i < 4; ++i) {
      i64 ex = P.x;
      i64 ey = P.y;
      if (!two_step_walk_pit_safe(cf, m, t, P, cands[i], ex, ey)) continue;
      const i64 d2 = point_seg_dist2(ex, ey, md.x, md.y, seg_bx, seg_by);
      const int clr = MapIntel::compute_pit_clearance(m, ex, ey);
      const i64 sc = d2 + static_cast<i64>(imin(clr, 800)) * 250LL;
      if (sc > best_score) {
        best_score = sc;
        best = cands[i];
      }
    }
    return best;
  }

  static Vec2 steer_avoid_pit(const Config& cf, const Map& m, i64 t, const Player& P, Vec2 mv) {
    i64 ex = P.x;
    i64 ey = P.y;
    if (two_step_walk_pit_safe(cf, m, t, P, mv, ex, ey)) return mv;
    const i64 base_ang = (mv.x != 0 || mv.y != 0) ? iatan2(mv.y, mv.x) : P.face;
    static constexpr i64 kOffsets[7] = {4500, -4500, 9000, -9000, 13500, -13500, 18000};
    for (int i = 0; i < 7; ++i) {
      const i64 ang = base_ang + kOffsets[i];
      const Vec2 alt = norm_move(Game::icos_face(ang), Game::isin_face(ang), UNIT);
      if (two_step_walk_pit_safe(cf, m, t, P, alt, ex, ey)) return alt;
    }
    Vec2 stop{0, 0};
    if (two_step_walk_pit_safe(cf, m, t, P, stop, ex, ey)) return stop;
    return mv;
  }

  Vec2 follow_bfs_gradient(const MapIntel& mi, int fallen, i64 px, i64 py,
      const int* field, i64 fallback_tx, i64 fallback_ty) const {
    const int gx = static_cast<int>(iclamp(cell_index(px), 0, mi.nx - 1));
    const int gy = static_cast<int>(iclamp(cell_index(py), 0, mi.ny - 1));
    int best_cost = -1;
    Vec2 best_mv{0, 0};
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        if (dx == 0 && dy == 0) continue;
        const int nx_c = gx + dx;
        const int ny_c = gy + dy;
        if (nx_c < 0 || ny_c < 0 || nx_c >= mi.nx || ny_c >= mi.ny) continue;
        const int nid = ny_c * mi.nx + nx_c;
        const int dv = field[nid];
        if (dv < 0) continue;
        if (dx != 0 && dy != 0) {
          if (!mi.cell_safe(fallen, nx_c, gy).walkable ||
              !mi.cell_safe(fallen, gx, ny_c).walkable) continue;
        }
        const int cost = dv + ((dx != 0 && dy != 0) ? 14 : 10);
        if (best_cost < 0 || cost < best_cost) {
          best_cost = cost;
          const CellSafety& ns = mi.cell_safe(fallen, nx_c, ny_c);
          best_mv = norm_move(ns.anc_x - px, ns.anc_y - py, UNIT);
        }
      }
    }
    if (best_cost >= 0) return best_mv;
    return norm_move(fallback_tx - px, fallback_ty - py, UNIT);
  }

  Action opp_policy_impl(int world_id, const Game& g, const Config& cf,
      int opp, int me, const MapIntel& mi,
      i64 my_throw_issue_t, bool allow_react) const {
    Action a{};
    if (opp < 0 || opp >= g.n || me < 0 || me >= g.n) return a;
    const Player& P = g.p[opp];
    const Player& M = g.p[me];
    const Dart& od = g.d[opp];
    const Dart& md = g.d[me];
    if (!P.alive || P.unknown) return a;

    const int fallen = mi.fallen_waves_at(cf, g.t);
    const Map& lm = g.live ? *g.live : *mi.wave_maps[static_cast<size_t>(fallen)];

    // 1. Mid-dash melee cancel (W_AGGRO adversarial dash-slash / dash-kick threat)
    if (P.st == S_DASH) {
      if (world_id == W_AGGRO && cf.dash_slash && g.dash_moving(P) && M.alive && !M.unknown) {
        const i64 d = ilen(M.x - P.x, M.y - P.y);
        const bool is_slash = (od.st == D_HAND);
        const bool kick_immune = (M.st == S_STUN || (M.st == S_FREE && M.timer > 0));
        const i64 reach = is_slash ? cf.slash_reach : cf.kick_reach;
        if ((is_slash || !kick_immune) && d <= reach + cf.run_v && !wall_between(lm, P.x, P.y, M.x, M.y)) {
          a.act = A_MELEE;
          a.ax = M.x - P.x;
          a.ay = M.y - P.y;
        }
      }
      return a;
    }
    if (P.st == S_RECALL) {
      // Interrupt recall only if an incoming visible dart is about to hit P
      const bool can_see_dart = allow_react && dart_flying(md.st) && (g.t >= my_throw_issue_t + cf.delay + 1);
      Vec2 ddir{};
      if (can_see_dart && dart_threatens_player(cf, lm, md, M, P, ddir)) {
        const Vec2 ev = best_perpendicular_evade(cf, lm, g.t, P, md, ddir);
        a.mx = ev.x;
        a.my = ev.y;
      }
      return a;
    }

    // 2. Exact Delayed Reaction Gate to our flying dart:
    //    Opponent can ONLY react once g.t >= my_throw_issue_t + cf.delay + 1!
    const bool can_perceive_my_dart =
        allow_react && dart_flying(md.st) && (g.t >= my_throw_issue_t + cf.delay + 1);
    if (can_perceive_my_dart) {
      Vec2 dart_dir{};
      const bool threatens = dart_threatens_player(cf, lm, md, M, P, dart_dir);
      if (P.st == S_FREE && od.st == D_HAND && cf.block && world_id != W_BRAKE) {
        Vec2 parry_aim{};
        if ((threatens || world_id == W_AGGRO) &&
            can_safely_parry_my_dart(cf, lm, P, md, M, parry_aim)) {
          if (world_id == W_AGGRO || world_id == W_INERTIA ||
              world_id == W_APPROACH || world_id == W_KITE) {
            a.act = A_MELEE;
            a.ax = parry_aim.x;
            a.ay = parry_aim.y;
            return a;
          }
        }
      }
      if (threatens) {
        const Vec2 ev = best_perpendicular_evade(cf, lm, g.t, P, md, dart_dir);
        a.mx = ev.x;
        a.my = ev.y;
        if (world_id == W_AGGRO && P.st == S_FREE && P.cd == 0 &&
            dash_landing_pit_safe(cf, lm, g.t, P, ev)) {
          a.act = A_DASH;
          a.ax = ev.x;
          a.ay = ev.y;
        }
        return a;
      }
    }

    // 3. W_AGGRO active burst rush (close slash / non-immune kick / gap-closing dash)
    if (world_id == W_AGGRO && P.st == S_FREE && M.alive && !M.unknown) {
      const i64 dist = ilen(M.x - P.x, M.y - P.y);
      const bool is_slash = (od.st == D_HAND);
      const bool kick_immune = (M.st == S_STUN || (M.st == S_FREE && M.timer > 0));
      const i64 reach = is_slash ? cf.slash_reach : cf.kick_reach;
      if ((is_slash || !kick_immune) && dist <= reach + cf.run_v / 2 &&
          !wall_between(lm, P.x, P.y, M.x, M.y)) {
        a.act = A_MELEE;
        a.ax = M.x - P.x;
        a.ay = M.y - P.y;
        const Vec2 chase = steer_avoid_pit(cf, lm, g.t, P, norm_move(M.x - P.x, M.y - P.y, UNIT));
        a.mx = chase.x;
        a.my = chase.y;
        return a;
      }
      const i64 max_rush_dist = cf.dash_v * cf.dash_t + reach;
      if (P.cd == 0 && dist > reach && dist <= max_rush_dist && (is_slash || !kick_immune)) {
        const Vec2 ddir = norm_move(M.x - P.x, M.y - P.y, UNIT);
        if (dash_landing_pit_safe(cf, lm, g.t, P, ddir)) {
          a.act = A_DASH;
          a.ax = ddir.x;
          a.ay = ddir.y;
          a.mx = ddir.x;
          a.my = ddir.y;
          return a;
        }
      }
    }

    // 4. World-specific movement intent across W0..W7
    Vec2 mv{0, 0};
    const int pgx = static_cast<int>(iclamp(cell_index(P.x), 0, mi.nx - 1));
    const int pgy = static_cast<int>(iclamp(cell_index(P.y), 0, mi.ny - 1));
    const int pcid = pgy * mi.nx + pgx;

    switch (world_id) {
    case W_INERTIA: {
      if (ilen(smooth_vx, smooth_vy) > 8) {
        mv = norm_move(smooth_vx, smooth_vy, UNIT);
      } else if (ilen(P.vx, P.vy) > 12) {
        mv = norm_move(P.vx, P.vy, UNIT);
      } else if (last_move_dir.x != 0 || last_move_dir.y != 0) {
        mv = last_move_dir;
      } else {
        mv = Vec2{Game::icos_face(P.face), Game::isin_face(P.face)};
      }
      break;
    }
    case W_APPROACH:
    case W_AGGRO: {
      if (od.st == D_GROUND) {
        if (has_opp_dart_dist && fallen == opp_dart_goal_wave &&
            od.x == opp_dart_goal_x && od.y == opp_dart_goal_y) {
          mv = follow_bfs_gradient(mi, fallen, P.x, P.y, opp_dart_dist, od.x, od.y);
          // Cross-pit dash to recover grounded dart if walking path is severed
          if (P.st == S_FREE && P.cd == 0 && opp_dart_dist[pcid] < 0) {
            for (const auto& de : mi.dash_adj[pcid]) {
              if (fallen <= de.valid_until_wave && opp_dart_dist[de.to_cell] >= 0) {
                a.act = A_DASH;
                a.ax = de.ax;
                a.ay = de.ay;
                return a;
              }
            }
          }
        } else {
          mv = norm_move(od.x - P.x, od.y - P.y, UNIT);
        }
      } else if (od.st == D_BACK || od.st == D_CALL) {
        mv = norm_move(od.x - P.x, od.y - P.y, UNIT);
      } else if (M.alive && !M.unknown) {
        bool forbid_dash = false;
        if (!mi.query_bridge_control(fallen, P.x, P.y, P.vx, P.vy, M.x, M.y, mv, forbid_dash)) {
          mv = norm_move(M.x - P.x, M.y - P.y, UNIT);
        }
      }
      break;
    }
    case W_KITE: {
      if (M.alive && !M.unknown) {
        const Vec2 away = norm_move(P.x - M.x, P.y - M.y, UNIT);
        const Vec2 to_mid = norm_move(mi.perm_cx - P.x, mi.perm_cy - P.y, UNIT);
        mv = norm_move(away.x * 3 + to_mid.x, away.y * 3 + to_mid.y, UNIT);
      }
      break;
    }
    case W_STRAFE_L:
    case W_STRAFE_R: {
      if (M.alive && !M.unknown) {
        const i64 ang_to_me = iatan2(M.y - P.y, M.x - P.x);
        const i64 offset = (world_id == W_STRAFE_L) ? 7500 : -7500; // +/-75 deg
        const i64 ang = ang_to_me + offset;
        mv = norm_move(Game::icos_face(ang), Game::isin_face(ang), UNIT);
      }
      break;
    }
    case W_BRAKE: {
      mv = Vec2{0, 0};
      break;
    }
    case W_SAFE: {
      if (!mi.is_final_safe[pcid]) {
        const int* dw = &mi.dist_perm_walk[static_cast<size_t>(fallen) * mi.ncells];
        mv = follow_bfs_gradient(mi, fallen, P.x, P.y, dw, mi.perm_cx, mi.perm_cy);
        if (P.st == S_FREE && P.cd == 0 && dw[pcid] < 0) {
          const int* dh = &mi.dist_perm_hybrid[static_cast<size_t>(fallen) * mi.ncells];
          int best_h = 1 << 29;
          for (const auto& de : mi.dash_adj[pcid]) {
            if (fallen <= de.valid_until_wave && dh[de.to_cell] >= 0 && dh[de.to_cell] < best_h) {
              best_h = dh[de.to_cell];
              a.act = A_DASH;
              a.ax = de.ax;
              a.ay = de.ay;
            }
          }
          if (a.act == A_DASH) return a;
        }
      } else {
        mv = norm_move(mi.perm_cx - P.x, mi.perm_cy - P.y, UNIT);
      }
      break;
    }
    default:
      break;
    }

    if (mv.x != 0 || mv.y != 0) {
      mv = steer_avoid_pit(cf, lm, g.t, P, mv);
    }
    a.mx = mv.x;
    a.my = mv.y;
    return a;
  }

  void update_velocity_smoother(const Config& cf, const Player& cur_opp, i64 t_obs) {
    (void)cf;
    // Only advance smoother when t_obs genuinely increments (avoids t <= delay clamp duplicates)
    if (last_vis_obs_t >= 0 && t_obs == last_vis_obs_t + 1) {
      const i64 dvx = cur_opp.x - last_vis_opp.x;
      const i64 dvy = cur_opp.y - last_vis_opp.y;
      const bool impulse_state = (cur_opp.st == S_DASH || cur_opp.st == S_STUN ||
                                  last_vis_opp.st == S_DASH || last_vis_opp.st == S_STUN);
      if (impulse_state) {
        disp_count = 0;
        disp_head = 0;
        smooth_vx = cur_opp.vx;
        smooth_vy = cur_opp.vy;
      } else {
        disp_vx_ring[disp_head] = dvx;
        disp_vy_ring[disp_head] = dvy;
        disp_head = (disp_head + 1) & 3;
        if (disp_count < 4) ++disp_count;
        i64 sx = 0;
        i64 sy = 0;
        for (int i = 0; i < disp_count; ++i) {
          sx += disp_vx_ring[i];
          sy += disp_vy_ring[i];
        }
        smooth_vx = rdiv(sx, imax(1, disp_count));
        smooth_vy = rdiv(sy, imax(1, disp_count));
      }
      if (ilen(smooth_vx, smooth_vy) > 15) {
        last_move_dir = norm_move(smooth_vx, smooth_vy, UNIT);
      }
      if (iabs(dvx) <= 5 && iabs(dvy) <= 5) {
        ++stationary_streak;
      } else {
        stationary_streak = 0;
      }
    } else if (last_vis_obs_t < 0 || t_obs > last_vis_obs_t + 1) {
      disp_count = 0;
      disp_head = 0;
      smooth_vx = cur_opp.vx;
      smooth_vy = cur_opp.vy;
      if (ilen(smooth_vx, smooth_vy) > 15) {
        last_move_dir = norm_move(smooth_vx, smooth_vy, UNIT);
      }
      stationary_streak = 0;
    }
  }

  void apply_record_calibration(const OppPredRecord& rec, const Player& true_opp,
      double eta, double err_scale_mm, i64 min_spread_mm) {
    if (!rec.valid || rec.ctx < 0 || rec.ctx >= CTX_COUNT) return;
    i64 err[W_PROB_N]{};
    i64 e_min = 1LL << 50;
    i64 e_max = 0;
    double usable_mass = 0.0;
    for (int m = 0; m < W_PROB_N; ++m) {
      if (!rec.usable[m]) continue;
      usable_mass += learned_w[rec.ctx][m];
      err[m] = ilen(rec.px[m] - true_opp.x, rec.py[m] - true_opp.y);
      e_min = imin(e_min, err[m]);
      e_max = imax(e_max, err[m]);
    }
    // Skip locked frames where all 7 worlds produced nearly identical positions
    if (e_max - e_min < min_spread_mm) return;

    double lik[W_PROB_N]{};
    double lsum = 0.0;
    for (int m = 0; m < W_PROB_N; ++m) {
      if (!rec.usable[m]) continue;
      lik[m] = std::exp(-static_cast<double>(err[m] - e_min) / err_scale_mm);
      lsum += lik[m];
    }
    if (lsum <= 1e-12) return;

    double wsum = 0.0;
    for (int m = 0; m < W_PROB_N; ++m) {
      if (rec.usable[m]) {
        const double evidence = usable_mass * lik[m] / lsum;
        learned_w[rec.ctx][m] = (1.0 - eta) * learned_w[rec.ctx][m] + eta * evidence;
      }
      wsum += learned_w[rec.ctx][m];
    }
    if (wsum > 1e-12) {
      for (int m = 0; m < W_PROB_N; ++m) {
        learned_w[rec.ctx][m] /= wsum;
        base_world_w[rec.ctx][m] =
            (1.0 - kPriorFloor) * learned_w[rec.ctx][m] + kPriorFloor * prior_w[rec.ctx][m];
      }
    }

    // Update opponent predictability EMA in [0.0, 1.0]
    double weighted_err = 0.0, active_mass = 0.0;
    double max_w = 0.0;
    for (int m = 0; m < W_PROB_N; ++m) {
      world_w[rec.ctx][m] = base_world_w[rec.ctx][m];
      if (rec.usable[m]) {
        weighted_err += base_world_w[rec.ctx][m] * static_cast<double>(err[m]);
        active_mass += base_world_w[rec.ctx][m];
        if (base_world_w[rec.ctx][m] > max_w) max_w = base_world_w[rec.ctx][m];
      }
    }
    const double instant_pred =
        fclamp(0.65 * std::exp(-weighted_err / (err_scale_mm * std::max(active_mass, 1e-9))) +
            0.35 * max_w, 0.05, 0.98);
    predictability = 0.82 * predictability + 0.18 * instant_pred;
  }

  void calibrate_from_observation(const Player& true_opp, i64 t_obs) {
    const OppPredRecord& rec4 = pred4_ring[static_cast<size_t>(t_obs & SelfHistory::MASK)];
    if (rec4.valid && rec4.target_t == t_obs) {
      apply_record_calibration(rec4, true_opp, kEta4, 650.0, 20);
    }
    const OppPredRecord& rec8 = pred8_ring[static_cast<size_t>(t_obs & SelfHistory::MASK)];
    if (rec8.valid && rec8.target_t == t_obs) {
      apply_record_calibration(rec8, true_opp, kEta8, 950.0, 35);
    }
  }

  // Profiles opponent's aim-lead preference {alpha = 0.0, 0.5, 1.0} when S_THROW is observed
  void update_aim_profiler(const Config& cf, const MapIntel& mi, const SelfHistory& hist,
      Vec2 aim, i64 t_opp_issue) {
    if ((!aim.x && !aim.y) || t_opp_issue <= last_profiled_throw_issue_t || t_opp_issue < 0) return;
    const i64 t_seen = imax(0LL, t_opp_issue - cf.delay);
    const SelfFrame* sf_seen = hist.at(t_seen);
    const AimPosition& observer = aim_history[t_seen & SelfHistory::MASK];
    const AimPosition& thrower = aim_history[t_opp_issue & SelfHistory::MASK];
    if (!sf_seen || !sf_seen->me.alive || thrower.t != t_opp_issue) return;

    // Ensure opponent could actually see us at t_seen (not stealthed in grass outside see_r)
    const int f_seen = mi.fallen_waves_at(cf, t_seen);
    const Map& m_seen = *mi.wave_maps[static_cast<size_t>(f_seen)];
    const Player& me_seen = sf_seen->me;
    const bool me_in_grass = (cell_of_point(cf, m_seen, me_seen.x, me_seen.y, t_seen) == C_GRASS);
    const bool can_hide = me_in_grass && me_seen.expose <= 0 &&
        !dart_flying(sf_seen->md.st) && sf_seen->md.st != D_RISE;
    const bool me_stealthed = can_hide && (observer.t != t_seen ||
        ilen(me_seen.x - observer.x, me_seen.y - observer.y) > cf.see_r);
    if (me_stealthed) return;

    last_profiled_throw_issue_t = t_opp_issue;

    const i64 dist = ilen(me_seen.x - thrower.x, me_seen.y - thrower.y);
    const i64 avg_dart_spd = imax(cf.dart_vmin, cf.dart_v - 3 * cf.dart_dec);
    const i64 fly_steps = iclamp(rdiv(dist, imax(1LL, avg_dart_spd)), 1LL, 12LL);
    const i64 total_lead_steps = iclamp(cf.delay + (cf.throw_pre - 1) + fly_steps, 1LL, 15LL);

    static constexpr int kAlphaPermil[3] = {0, 500, 1000};
    i64 cand_ang[3]{};
    for (int k = 0; k < 3; ++k) {
      const i64 tx = me_seen.x + rdiv(me_seen.vx * total_lead_steps * kAlphaPermil[k], 1000);
      const i64 ty = me_seen.y + rdiv(me_seen.vy * total_lead_steps * kAlphaPermil[k], 1000);
      cand_ang[k] = iatan2(ty - thrower.y, tx - thrower.x);
    }

    // Only update when direct-aim and full-lead differ by >= 4 deg (400 centidegrees)
    if (iabs(angle_diff_cdeg(cand_ang[0], cand_ang[2])) < 400) return;

    const i64 actual_ang = iatan2(aim.y, aim.x);
    double lik[3]{};
    double lsum = 0.0;
    for (int k = 0; k < 3; ++k) {
      const double err_deg = static_cast<double>(iabs(angle_diff_cdeg(actual_ang, cand_ang[k]))) / 100.0;
      lik[k] = std::exp(-err_deg / 11.0);
      lsum += lik[k];
    }
    if (lsum <= 1e-12) return;

    static constexpr double kAimEta = 0.28;
    double wsum = 0.0;
    for (int k = 0; k < 3; ++k) {
      aim_lead_weights[k] = (1.0 - kAimEta) * aim_lead_weights[k] + kAimEta * (lik[k] / lsum);
      aim_lead_weights[k] = fclamp(aim_lead_weights[k], 0.08, 0.84);
      wsum += aim_lead_weights[k];
    }
    for (int k = 0; k < 3; ++k) aim_lead_weights[k] /= wsum;
  }

  void seed_grass_from_visible(const MapIntel& mi, int fallen_obs, const Player& opp_obs, i64 t_obs) {
    (void)fallen_obs;
    for (int i = 0; i < mi.ncells; ++i) grass_prob[i] = 0.0f;
    const int gx = static_cast<int>(iclamp(cell_index(opp_obs.x), 0, mi.nx - 1));
    const int gy = static_cast<int>(iclamp(cell_index(opp_obs.y), 0, mi.ny - 1));
    grass_prob[gy * mi.nx + gx] = 1.0f;
    last_grass_obs_t = t_obs;
    n_hidden = 0;
  }

  // Propagates 36x24 grass stealth probability grid, applies exact negative-info culling,
  // and extracts up to K=3 BeliefParticles strictly on live C_GRASS cells.
  void update_grass_belief(const GameInfo& gi, const MapIntel& mi, const SelfHistory& hist,
      const Obs& o, i64 t_obs, int fallen_obs) {
    const Config& cf = gi.cfg;
    const int opp = 1 - gi.seat;
    const Map& wf = *mi.wave_maps[static_cast<size_t>(fallen_obs)];

    // Seed initial probability if opponent spawned in grass and was never seen yet
    float cur_mass = 0.0f;
    for (int i = 0; i < mi.ncells; ++i) cur_mass += grass_prob[i];
    if (cur_mass <= 1e-9f) {
      if (last_vis_obs_t >= 0) {
        const int gx = static_cast<int>(iclamp(cell_index(last_vis_opp.x), 0, mi.nx - 1));
        const int gy = static_cast<int>(iclamp(cell_index(last_vis_opp.y), 0, mi.ny - 1));
        grass_prob[gy * mi.nx + gx] = 1.0f;
        last_grass_obs_t = last_vis_obs_t;
      } else if (gi.spx[opp] >= 0 && gi.spy[opp] >= 0) {
        const i64 jit = cf.spawn_jit + CELL;
        for (int gy = 0; gy < mi.ny; ++gy) {
          for (int gx = 0; gx < mi.nx; ++gx) {
            if (wf.at(gx, gy) != C_GRASS) continue;
            if (iabs(cell_center(gx) - gi.spx[opp]) <= jit &&
                iabs(cell_center(gy) - gi.spy[opp]) <= jit) {
              grass_prob[gy * mi.nx + gx] = 1.0f;
            }
          }
        }
        last_grass_obs_t = t_obs;
      } else {
        for (int i = 0; i < mi.ncells; ++i) {
          if (wf.at(i % mi.nx, i / mi.nx) == C_GRASS) grass_prob[i] = 1.0f;
        }
        last_grass_obs_t = t_obs;
      }
    }

    // Morphological dilation over C_GRASS for each newly advanced observation tick
    const int steps_adv = (last_grass_obs_t >= 0 && t_obs > last_grass_obs_t)
        ? static_cast<int>(imin(t_obs - last_grass_obs_t, cf.delay + 2))
        : 0;
    const int rad_cells = static_cast<int>(iclamp((cf.run_v + CELL - 1) / imax(1LL, CELL), 1LL, 2LL));

    for (int step = 0; step < steps_adv; ++step) {
      for (int i = 0; i < mi.ncells; ++i) grass_tmp[i] = 0.0f;
      for (int gy = 0; gy < mi.ny; ++gy) {
        for (int gx = 0; gx < mi.nx; ++gx) {
          const float p = grass_prob[gy * mi.nx + gx];
          if (p <= 1e-7f) continue;
          for (int dy = -rad_cells; dy <= rad_cells; ++dy) {
            for (int dx = -rad_cells; dx <= rad_cells; ++dx) {
              const int nx_c = gx + dx;
              const int ny_c = gy + dy;
              if (nx_c < 0 || ny_c < 0 || nx_c >= mi.nx || ny_c >= mi.ny) continue;
              if (wf.at(nx_c, ny_c) != C_GRASS) continue;
              if (dx != 0 && dy != 0) {
                if (wf.at(gx + (dx > 0 ? 1 : -1), gy) == C_WALL &&
                    wf.at(gx, gy + (dy > 0 ? 1 : -1)) == C_WALL) continue;
              }
              const float w = (dx == 0 && dy == 0) ? 0.44f
                  : ((dx == 0 || dy == 0) ? 0.10f : 0.04f);
              const int nid = ny_c * mi.nx + nx_c;
              const float blended = grass_tmp[nid] + p * w;
              const float dilated = p * ((dx == 0 && dy == 0) ? 0.85f : 0.58f);
              grass_tmp[nid] = (blended > dilated * 0.35f)
                  ? (0.72f * blended + 0.28f * dilated)
                  : dilated * 0.5f;
            }
          }
          // Only if cf.expose <= 0 can an opponent dash into grass without revealing themselves!
          if (cf.expose <= 0) {
            for (const auto& de : mi.dash_adj[gy * mi.nx + gx]) {
              if (fallen_obs <= de.valid_until_wave &&
                  wf.at(de.to_cell % mi.nx, de.to_cell / mi.nx) == C_GRASS) {
                grass_tmp[de.to_cell] += p * 0.03f;
              }
            }
          }
        }
      }
      for (int i = 0; i < mi.ncells; ++i) grass_prob[i] = grass_tmp[i];
    }
    last_grass_obs_t = t_obs;

    // Exact Negative-Information Culling at t_obs:
    //  1) Collapsed / non-grass cells -> 0
    //  2) Cells within cf.see_r of our own historical position at t_obs -> strictly 0!
    //  3) Cells well inside cf.pick_r of an unpicked grounded enemy dart -> 0!
    const SelfFrame* sf_obs = hist.at(t_obs);
    const i64 me_obs_x = (sf_obs != nullptr) ? sf_obs->me.x : o.me().x;
    const i64 me_obs_y = (sf_obs != nullptr) ? sf_obs->me.y : o.me().y;
    const i64 see_r2 = cf.see_r * cf.see_r;
    const bool opp_dart_ground = (o.d[opp].st == D_GROUND);
    // A whole square cell is excluded only if all four corners are within pick_r.
    const i64 strict_pick_r = imax(0LL, cf.pick_r - isqrt(CELL * CELL / 2) - 1);
    const i64 strict_pick_r2 = strict_pick_r * strict_pick_r;

    auto admissible = [&](int gx, int gy) {
      if (wf.at(gx, gy) != C_GRASS) return false;
      const i64 cx = cell_center(gx), cy = cell_center(gy);
      const i64 dx = cx - me_obs_x, dy = cy - me_obs_y;
      if (dx * dx + dy * dy <= see_r2) return false;
      if (!opp_dart_ground || strict_pick_r == 0) return true;
      const i64 ddx = cx - o.d[opp].x, ddy = cy - o.d[opp].y;
      return ddx * ddx + ddy * ddy > strict_pick_r2;
    };
    double sum_p = 0.0;
    for (int id = 0; id < mi.ncells; ++id) {
      if (!admissible(id % mi.nx, id / mi.nx)) grass_prob[id] = 0.0f;
      sum_p += grass_prob[id];
    }
    if (sum_p <= 1e-12) {
      for (int id = 0; id < mi.ncells; ++id) {
        if (admissible(id % mi.nx, id / mi.nx)) {
          grass_prob[id] = 1.0f;
          sum_p += 1.0;
        }
      }
    }
    if (sum_p > 1e-12) {
      const float inv_s = static_cast<float>(1.0 / sum_p);
      for (int i = 0; i < mi.ncells; ++i) grass_prob[i] *= inv_s;
    }

    // Connected-component + greedy NMS peak clustering (extracts up to K = 3 C_GRASS particles)
    extract_grass_particles(mi, wf);

    // Flag hidden_armed_threat if enemy holds dart and any belief particle is within 7.5m (range + 300)
    const i64 threat_dist = cf.range + cf.body_r;
    if (o.d[opp].st == D_HAND) {
      for (int k = 0; k < n_hidden; ++k) {
        if (ilen(hidden_particles[k].x - o.me().x, hidden_particles[k].y - o.me().y) <= threat_dist) {
          hidden_armed_threat = true;
          break;
        }
      }
    }
  }

  void extract_grass_particles(const MapIntel& mi, const Map& wf) {
    n_hidden = 0;
    for (int i = 0; i < mi.ncells; ++i) comp_mark[i] = -1;

    struct CompPeak {
      int best_id = -1;
      float peak_p = 0.0f;
      double mass = 0.0;
    };
    CompPeak comps[16]{};
    int n_comps = 0;

    for (int s = 0; s < mi.ncells; ++s) {
      if (comp_mark[s] >= 0 || grass_prob[s] <= 1e-6f || wf.at(s % mi.nx, s / mi.nx) != C_GRASS) {
        continue;
      }
      const int cid = (n_comps < 16) ? n_comps++ : 15;
      int qh = 0;
      int qt = 0;
      bfs_queue[qt++] = s;
      comp_mark[s] = cid;
      while (qh < qt) {
        const int u = bfs_queue[qh++];
        const float pu = grass_prob[u];
        comps[cid].mass += static_cast<double>(pu);
        if (pu > comps[cid].peak_p) {
          comps[cid].peak_p = pu;
          comps[cid].best_id = u;
        }
        const int ux = u % mi.nx;
        const int uy = u / mi.nx;
        for (int dy = -1; dy <= 1; ++dy) {
          for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            const int vx = ux + dx;
            const int vy = uy + dy;
            if (vx < 0 || vy < 0 || vx >= mi.nx || vy >= mi.ny) continue;
            const int v = vy * mi.nx + vx;
            if (comp_mark[v] >= 0 || grass_prob[v] <= 1e-6f || wf.at(vx, vy) != C_GRASS) continue;
            comp_mark[v] = cid;
            bfs_queue[qt++] = v;
          }
        }
      }
    }

    // Sort connected components by total probability mass descending
    for (int i = 0; i < n_comps; ++i) {
      for (int j = i + 1; j < n_comps; ++j) {
        if (comps[j].mass > comps[i].mass) std::swap(comps[i], comps[j]);
      }
    }

    int chosen_ids[3] = {-1, -1, -1};
    double chosen_w[3] = {0.0, 0.0, 0.0};
    for (int i = 0; i < n_comps && n_hidden < 3; ++i) {
      if (comps[i].best_id >= 0 && comps[i].mass >= 0.04) {
        chosen_ids[n_hidden] = comps[i].best_id;
        chosen_w[n_hidden] = comps[i].mass;
        ++n_hidden;
      }
    }
    if (n_hidden == 0 && n_comps > 0 && comps[0].best_id >= 0) {
      chosen_ids[0] = comps[0].best_id;
      chosen_w[0] = comps[0].mass;
      n_hidden = 1;
    }

    // On maps with one giant grass sea (e.g. yinyang 138-cell left grass sea), split via NMS (>= 4 cells apart)
    while (n_hidden > 0 && n_hidden < 3) {
      int best_extra = -1;
      float best_p = 0.0f;
      for (int id = 0; id < mi.ncells; ++id) {
        const float p = grass_prob[id];
        if (p <= 1e-5f || wf.at(id % mi.nx, id / mi.nx) != C_GRASS) continue;
        const int gx = id % mi.nx;
        const int gy = id / mi.nx;
        bool far_enough = true;
        for (int k = 0; k < n_hidden; ++k) {
          const int dx = gx - (chosen_ids[k] % mi.nx);
          const int dy = gy - (chosen_ids[k] / mi.nx);
          if (dx * dx + dy * dy < 16) { // < 4 cells (2.0m)
            far_enough = false;
            break;
          }
        }
        if (far_enough && p > best_p) {
          best_p = p;
          best_extra = id;
        }
      }
      if (best_extra < 0) break;
      chosen_ids[n_hidden++] = best_extra;
    }

    if (n_hidden <= 0) return;

    // Partition probability mass across chosen Voronoi peaks so weights sum strictly to 1.0
    for (int k = 0; k < n_hidden; ++k) chosen_w[k] = 0.0;
    double total_w = 0.0;
    for (int id = 0; id < mi.ncells; ++id) {
      const float p = grass_prob[id];
      if (p <= 1e-7f) continue;
      const int gx = id % mi.nx;
      const int gy = id / mi.nx;
      int nearest_k = 0;
      int best_d2 = 1 << 29;
      for (int k = 0; k < n_hidden; ++k) {
        const int dx = gx - (chosen_ids[k] % mi.nx);
        const int dy = gy - (chosen_ids[k] / mi.nx);
        const int d2 = dx * dx + dy * dy;
        if (d2 < best_d2) {
          best_d2 = d2;
          nearest_k = k;
        }
      }
      chosen_w[nearest_k] += static_cast<double>(p);
      total_w += static_cast<double>(p);
    }

    // Sort particles by Voronoi mass descending
    for (int i = 0; i < n_hidden; ++i) {
      for (int j = i + 1; j < n_hidden; ++j) {
        if (chosen_w[j] > chosen_w[i]) {
          std::swap(chosen_w[i], chosen_w[j]);
          std::swap(chosen_ids[i], chosen_ids[j]);
        }
      }
    }

    const double inv_tot = (total_w > 1e-12) ? (1.0 / total_w) : (1.0 / n_hidden);
    for (int k = 0; k < n_hidden; ++k) {
      const int gx = chosen_ids[k] % mi.nx;
      const int gy = chosen_ids[k] / mi.nx;
      hidden_particles[k].gx = gx;
      hidden_particles[k].gy = gy;
      hidden_particles[k].x = cell_center(gx);
      hidden_particles[k].y = cell_center(gy);
      hidden_particles[k].weight = (total_w > 1e-12) ? (chosen_w[k] * inv_tot) : inv_tot;
    }
  }

  // Injects grass stealth belief particles into world_now[m] at t_obs so hidden opponent is actively simulated!
  void inject_hidden_particle_for_world(const Config& cf, int world_id, int opp, const Obs& o, Game& gm) const {
    (void)cf;
    Player& po = gm.p[opp];
    Dart& do_d = gm.d[opp];
    if (n_hidden > 0) {
      int p_idx = 0;
      if (n_hidden >= 2 && (world_id == W_STRAFE_L || world_id == W_KITE)) p_idx = 1;
      if (n_hidden >= 3 && (world_id == W_STRAFE_R || world_id == W_SAFE)) p_idx = 2;
      po.alive = 1;
      po.unknown = 0;
      po.vis = 1;
      po.st = S_FREE;
      po.timer = 0;
      po.x = hidden_particles[p_idx].x;
      po.y = hidden_particles[p_idx].y;
      po.px = po.x;
      po.py = po.y;
      po.vx = 0;
      po.vy = 0;
      po.face = iatan2(o.me().y - po.y, o.me().x - po.x);
      do_d = o.d[opp];
      if (do_d.st == D_HAND) {
        do_d.x = po.x;
        do_d.y = po.y;
      }
    } else if (last_vis_t >= 0) {
      po = last_vis_opp;
      po.unknown = 0;
      po.vis = 1;
      do_d = o.d[opp];
      if (do_d.st == D_HAND) {
        do_d.x = po.x;
        do_d.y = po.y;
      }
    }
  }

  void refresh_effective_weights(const Config& cf, const MapIntel& mi, const Obs& o,
      int opp, const bool* surv_mask, const SideChannel& sc) {
    double w[W_PROB_N]{};
    const Player& eo = world_now[W_INERTIA].p[opp];
    const int egx = static_cast<int>(iclamp(cell_index(eo.x), 0, mi.nx - 1));
    const int egy = static_cast<int>(iclamp(cell_index(eo.y), 0, mi.ny - 1));
    const int ecid = egy * mi.nx + egx;
    const bool opp_collapse_urgent =
        (!eo.unknown && eo.alive) &&
        (mi.t_dep_walk[ecid] < 0 || mi.t_dep_walk[ecid] - o.t < 50);

    double wsum = 0.0;
    for (int m = 0; m < W_PROB_N; ++m) {
      w[m] = base_world_w[cur_ctx][m];
      if (!surv_mask[m]) w[m] *= 0.05; // Falsified by 1v1 survival invariant
      if (stationary_streak >= 6 && m == W_BRAKE) {
        w[m] += 0.38 * imin(stationary_streak - 4, 6);
      }
      if (opp_collapse_urgent && m == W_SAFE) {
        w[m] += 0.30;
      }
      wsum += w[m];
    }
    if (wsum <= 1e-12) {
      for (int m = 0; m < W_PROB_N; ++m) world_w[cur_ctx][m] = prior_w[cur_ctx][m];
    } else {
      for (int m = 0; m < W_PROB_N; ++m) world_w[cur_ctx][m] = w[m] / wsum;
    }

    // Select top-2 probability worlds (W0..W6)
    top_w1 = W_INERTIA;
    top_w2 = W_APPROACH;
    for (int m = 0; m < W_PROB_N; ++m) {
      if (world_w[cur_ctx][m] > world_w[cur_ctx][top_w1]) top_w1 = m;
    }
    double second_best = -1.0;
    for (int m = 0; m < W_PROB_N; ++m) {
      if (m == top_w1) continue;
      if (world_w[cur_ctx][m] > second_best) {
        second_best = world_w[cur_ctx][m];
        top_w2 = m;
      }
    }

    // Independent adversarial W_AGGRO weight (baseline 0.35, elevated when enemy is in burst range)
    w_aggro = 0.35;
    if (sc.pushed) {
      w_aggro = 0.48;
    } else if (!eo.unknown && eo.alive && eo.cd == 0 &&
               ilen(eo.x - o.me().x, eo.y - o.me().y) <= cf.dash_v * cf.dash_t + cf.slash_reach) {
      w_aggro = 0.42;
    }
  }

  // Genuinely rolls all 8 worlds forward FUTURE_H = 16 steps via Game::step
  void rollout_future_trajectories(const GameInfo& gi, const MapIntel& mi,
      const Obs& o, int opp, const bool* survived, BudgetGuard& bg) {
    const Config& cf = gi.cfg;
    const int me = gi.seat;
    const Vec2 my_cont = norm_move(o.me().vx, o.me().vy, UNIT);

    for (int m = 0; m < W_COUNT; ++m) {
      Game gm = world_now[m];
      record_future_point(gm, opp, future_traj[m][0]);
      future_traj[m][0].valid = survived[m] || !gm.p[opp].unknown;
      for (int h = 1; h <= FUTURE_H; ++h) future_traj[m][h] = OppFuturePoint{};
      if (!survived[m] || !gm.p[opp].alive || gm.p[opp].unknown || bg.soft_stop()) continue;
      const int horizon = static_cast<int>(imax(16LL, cf.delay));
      for (int h = 1; h <= horizon && !bg.hard_stop(); ++h) {
        mi.bind_live_map(cf, gm);
        Action acts[MAXP]{};
        if (gm.p[me].alive && gm.p[me].st == S_FREE) {
          const Vec2 safe_mv = steer_avoid_pit(cf, *gm.live, gm.t, gm.p[me], my_cont);
          acts[me].mx = safe_mv.x;
          acts[me].my = safe_mv.y;
        }
        acts[opp] = opp_policy(m, gm, gi, mi, cached_my_throw_issue_t, /*allow_react=*/true);
        gm.over = false;
        gm.step(acts);
        bg.add_steps(1);
        record_future_point(gm, opp, future_traj[m][h]);
        if (!gm.p[opp].alive) break;
      }
    }
  }

  static void record_future_point(const Game& g, int opp, OppFuturePoint& out) {
    const Player& P = g.p[opp];
    const Dart& D = g.d[opp];
    out.x = P.x;
    out.y = P.y;
    out.vx = P.vx;
    out.vy = P.vy;
    out.st = P.st;
    out.timer = P.timer;
    out.cd = P.cd;
    out.dart_st = D.st;
    out.dart_x = D.x;
    out.dart_y = D.y;
    out.alive = P.alive ? 1 : 0;
    out.valid = (!P.unknown) ? 1 : 0;
  }

  // Simulates cf.recall_pre + 1 steps in W_APPROACH (with reactive enemy throw/slash) to test if channeling S_RECALL is safe
  bool simulate_w1_recall_safety(const GameInfo& gi, const MapIntel& mi, int opp, BudgetGuard& bg) const {
    const Config& cf = gi.cfg;
    const int me = gi.seat;
    Game g = world_now[W_APPROACH];
    if (!g.p[me].alive || g.p[me].st != S_FREE || g.d[me].st != D_GROUND ||
        cf.recall_pre >= bg.cap_hard - bg.sim_steps) return false;
    const i64 sim_h = cf.recall_pre + 1;
    bool released = false;
    for (i64 s = 0; s < sim_h; ++s) {
      if (bg.hard_stop()) return false;
      mi.bind_live_map(cf, g);
      Action acts[MAXP]{};
      if (s == 0 && g.p[me].st == S_FREE) {
        acts[me].act = A_RECALL;
      }
      acts[opp] = opp_policy(W_AGGRO, g, gi, mi, cached_my_throw_issue_t, /*allow_react=*/true);
      // Allow opponent in recall-safety probe to throw at stationary recalling player once recall is visible!
      if (s >= cf.delay + 1 && g.p[opp].alive && !g.p[opp].unknown &&
          g.p[opp].st == S_FREE && g.d[opp].st == D_HAND) {
        const i64 dist = ilen(g.p[me].x - g.p[opp].x, g.p[me].y - g.p[opp].y);
        if (dist <= cf.range + cf.body_r &&
            !wall_between(*g.live, g.p[opp].x, g.p[opp].y, g.p[me].x, g.p[me].y)) {
          acts[opp].act = A_THROW;
          acts[opp].ax = g.p[me].x - g.p[opp].x;
          acts[opp].ay = g.p[me].y - g.p[opp].y;
        }
      }
      g.over = false;
      g.step(acts);
      bg.add_steps(1);
      if (!g.p[me].alive || g.p[me].st == S_STUN) return false;
      if (g.d[me].st == D_CALL || g.d[me].st == D_HAND) released = true;
      if (!released && (g.p[me].st != S_RECALL || g.d[me].st != D_RISE)) return false;
    }
    return released;
  }

  void append_phantom_ray(const PhantomRay& cand) {
    if (cand.max_dist <= 0 || cand.weight <= 1e-4) return;
    // Rays are appended in release order, so only the current tick can merge.
    for (int i = n_phantoms - 1; i >= 0 && phantoms[i].release_t == cand.release_t; --i) {
      PhantomRay& ex = phantoms[i];
      if (ex.x0 == cand.x0 && ex.y0 == cand.y0 &&
          ex.ux == cand.ux && ex.uy == cand.uy) {
        ex.weight += cand.weight;
        return;
      }
    }
    if (n_phantoms < MAX_PHANTOMS) phantoms[n_phantoms++] = cand;
  }

  const OppFuturePoint* point_at(int world, i64 tick, i64 now) const {
    if (tick < now) {
      const i64 h = tick - bridge_start_t;
      if (h < 0 || h > MAX_DELAY) return nullptr;
      return &bridge_traj[world][h];
    }
    if (tick - now > FUTURE_H) return nullptr;
    return &future_traj[world][tick - now];
  }

  void build_blind_window_phantoms(const GameInfo& gi, const MapIntel& mi,
      const SelfHistory& hist, const SideChannel& sc, const Obs& o, int opp, i64 t_obs,
      BudgetGuard& bg) {
    const Config& cf = gi.cfg;
    if (o.p[opp].vis && o.p[opp].st == S_THROW) {
      const i64 rel_t = t_obs + imax(0LL, o.p[opp].timer - 1);
      const int world = top_w1;
      const OppFuturePoint* before = point_at(world, rel_t, o.t);
      const OppFuturePoint* after = point_at(world, rel_t + 1, o.t);
      if (before && after && before->valid && after->valid && before->st == S_THROW &&
          after->dart_st == D_OUT && before->dart_st == D_HAND) {
        const Vec2 u{o.p[opp].ax, o.p[opp].ay};
        emit_phantom_ray(cf, mi, after->dart_x, after->dart_y, u, rel_t, 1.0);
      }
      return;
    }

    const bool armed_then = o.d[opp].st == D_HAND;
    if (!armed_then && !sc.dart_parried_now) return;
    const i64 max_threat_r = cf.range + 1500;
    const int learned_alpha = static_cast<int>(
        aim_lead_weights[1] * 500.0 + aim_lead_weights[2] * 1000.0 + 0.5);
    const int alphas[3] = {0, 1000, learned_alpha};
    const double probs[3] = {aim_lead_weights[0], aim_lead_weights[2], aim_lead_weights[1]};
    for (i64 tau = t_obs; tau <= o.t + 2 && !bg.soft_stop(); ++tau) {
      const i64 rel_t = tau + cf.throw_pre - 1;
      if (tau >= o.t && sc.dart_clashed_now) continue;
      if (tau >= o.t && (sc.pushed || sc.dart_parried_now)) {
        const auto* pos = point_at(top_w1, tau, o.t);
        if (pos && pos->valid && pos->alive && pos->st == S_FREE && pos->dart_st == D_HAND) {
          emit_three_lead_rays_at_tau(cf, mi, hist, o, pos->x, pos->y,
              tau, rel_t, 0.26, alphas, probs);
        }
        continue;
      }
      if (!armed_then) continue;
      if (o.p[opp].vis) {
        const auto* issue = point_at(top_w1, tau, o.t);
        const auto* release = point_at(top_w1, rel_t + 1, o.t);
        if (!issue || !issue->valid || !issue->alive ||
            issue->st != S_FREE || issue->dart_st != D_HAND) continue;
        const auto* pos = release && release->valid ? release : issue;
        emit_three_lead_rays_at_tau(cf, mi, hist, o, pos->x, pos->y,
            tau, rel_t, 0.22, alphas, probs);
      } else {
        for (int k = 0; k < n_hidden; ++k) {
          const BeliefParticle& bp = hidden_particles[k];
          if (ilen(bp.x - o.me().x, bp.y - o.me().y) >= max_threat_r) continue;
          emit_three_lead_rays_at_tau(cf, mi, hist, o, bp.x, bp.y,
              tau, rel_t, 0.26 * bp.weight, alphas, probs);
        }
      }
    }
  }

  void emit_phantom_ray(const Config& cf, const MapIntel& mi, i64 ox, i64 oy,
      Vec2 u, i64 rel_t, double weight) {
    if (u.x == 0 && u.y == 0) return;
    const Map& map = *mi.wave_maps[mi.fallen_waves_at(cf, rel_t)];
    i64 hx = 0, hy = 0;
    const i64 end_x = ox + rdiv(u.x * cf.range, UNIT);
    const i64 end_y = oy + rdiv(u.y * cf.range, UNIT);
    const bool hit = seg_wall(map, ox, oy, end_x, end_y, hx, hy);
    const i64 max_dist = hit ? ilen(hx - ox, hy - oy) : cf.range;
    append_phantom_ray(PhantomRay{ox, oy, u.x, u.y, max_dist, rel_t, weight});
  }

  void emit_three_lead_rays_at_tau(const Config& cf, const MapIntel& mi, const SelfHistory& hist,
      const Obs& o, i64 ox, i64 oy, i64 tau_issue, i64 rel_t, double base_tau_w,
      const int ray_alphas[3], const double ray_probs[3]) {
    const i64 t_seen = imax(0LL, tau_issue - cf.delay);
    const SelfFrame* sf_seen = hist.at(t_seen);
    const Player& me_seen = (sf_seen != nullptr) ? sf_seen->me : o.me();
    const Dart& md_seen = (sf_seen != nullptr) ? sf_seen->md : o.my_dart();

    const int f_seen = mi.fallen_waves_at(cf, t_seen);
    const Map& m_seen = *mi.wave_maps[static_cast<size_t>(f_seen)];
    const bool me_stealthed =
        (cell_of_point(cf, m_seen, me_seen.x, me_seen.y, t_seen) == C_GRASS) &&
        (me_seen.expose <= 0) && !dart_flying(md_seen.st) && (md_seen.st != D_RISE) &&
        (ilen(me_seen.x - ox, me_seen.y - oy) > cf.see_r);
    const double vis_mul = me_stealthed ? 0.18 : 1.0;

    const int f_rel = mi.fallen_waves_at(cf, rel_t);
    const Map& m_rel = *mi.wave_maps[static_cast<size_t>(f_rel)];

    const i64 dist = ilen(me_seen.x - ox, me_seen.y - oy);
    const i64 avg_spd = imax(cf.dart_vmin, cf.dart_v - 3 * cf.dart_dec);
    const i64 fly_steps = iclamp(rdiv(dist, imax(1LL, avg_spd)), 1LL, 12LL);
    const i64 lead_steps = iclamp(cf.delay + imax(0LL, cf.throw_pre - 1) + fly_steps, 1LL, 14LL);

    for (int r = 0; r < 3; ++r) {
      i64 tx = me_seen.x + rdiv(me_seen.vx * lead_steps * ray_alphas[r], 1000);
      i64 ty = me_seen.y + rdiv(me_seen.vy * lead_steps * ray_alphas[r], 1000);
      tx = iclamp(tx, cf.body_r, m_rel.width() - cf.body_r);
      ty = iclamp(ty, cf.body_r, m_rel.height() - cf.body_r);

      const Vec2 u = norm_move(tx - ox, ty - oy, UNIT);
      emit_phantom_ray(cf, mi, ox, oy, u, rel_t, base_tau_w * vis_mul * ray_probs[r]);
    }
  }
};

// ============================================================================
// M5: Read-only rollout evaluation
// ============================================================================

struct RolloutResult {
  double score = 0.0;
  bool me_dead = false;
  bool opp_dead = false;
  int dead_step = -1;
  int kill_step = -1;
  int n_block = 0, n_clash = 0, n_drop = 0;
};

struct RolloutEvaluator {
  struct Sweep {
    i64 x0, y0, x1, y1;
    double weight;
  };

  static int cell_id(const MapIntel& mi, i64 x, i64 y) {
    const int gx = static_cast<int>(iclamp(cell_index(x), 0, mi.nx - 1));
    const int gy = static_cast<int>(iclamp(cell_index(y), 0, mi.ny - 1));
    return gy * mi.nx + gx;
  }

  static double outcome(const RolloutResult& r, int world) {
    if (r.me_dead && r.opp_dead) return 0.0;
    if (r.me_dead) return world == W_AGGRO ? -35000.0 : -100000.0 + 500 * r.dead_step;
    if (r.opp_dead) return 85000.0 - 300 * r.kill_step;
    return 0.0;
  }

  static double phantom_cost(const Config& cf, const Player& old, const Player& now,
      const Sweep& ray) {
    const i64 radius = cf.body_r + cf.dart_r;
    if (now.x < imin(ray.x0, ray.x1) - radius - cf.dash_v ||
        now.x > imax(ray.x0, ray.x1) + radius + cf.dash_v ||
        now.y < imin(ray.y0, ray.y1) - radius - cf.dash_v ||
        now.y > imax(ray.y0, ray.y1) + radius + cf.dash_v) return 0.0;
    if (!seg_near_origin(ray.x0 - old.x, ray.y0 - old.y,
        ray.x1 - now.x, ray.y1 - now.y, radius)) return 0.0;
    const i64 lock = now.st == S_FREE ? 0 : imin(now.timer, 12LL);
    return ray.weight * (210.0 + 28.0 * lock);
  }

  static double proximity(const Config& cf, const Player& me, const Dart& od) {
    if (!dart_flying(od.st)) return 0.0;
    const i64 outer = cf.body_r + cf.dart_r + 350;
    const i64 dx = me.x - od.x, dy = me.y - od.y;
    if (iabs(dx) >= outer || iabs(dy) >= outer) return 0.0;
    const double penetration = static_cast<double>(imax(0LL, outer - ilen(dx, dy))) / outer;
    return -180.0 * penetration * penetration;
  }

  static double corridor(const Player& target, const Dart& dart, const Player& owner,
      i64 radius) {
    if (dart.st != D_BACK && dart.st != D_CALL) return 0.0;
    const i64 dx = owner.x - dart.x, dy = owner.y - dart.y;
    const i64 len2 = dx * dx + dy * dy;
    const i64 projection = (target.x - dart.x) * dx + (target.y - dart.y) * dy;
    if (projection < 0 || projection > len2 || len2 <= radius * radius) return 0.0;
    const i64 width = radius + ilen(dx, dy) / 8;
    const i64 d = isqrt(point_seg_dist2(target.x, target.y, dart.x, dart.y, owner.x, owner.y));
    return static_cast<double>(imax(0LL, width - d)) / width;
  }

  static double position(const GameInfo& gi, const MapIntel& mi, const Game& g,
      const OppPredictor& pred) {
    const Config& cf = gi.cfg;
    const int me_seat = gi.seat, op_seat = 1 - me_seat;
    const Player& me = g.p[me_seat];
    const Player& op = g.p[op_seat];
    const Dart& md = g.d[me_seat];
    const Dart& od = g.d[op_seat];
    const int wave = mi.fallen_waves_at(cf, g.t);
    const Map& map = *mi.wave_maps[wave];
    const int cid = cell_id(mi, me.x, me.y);
    const i64 dep = me.cd == 0 ? imax(mi.t_dep_walk[cid], mi.t_dep_dash[cid]) : mi.t_dep_walk[cid];
    const i64 remaining = dep < 0 ? -20 : dep - g.t;
    const double urgency = remaining < 45 ?
        std::exp(static_cast<double>(45 - imax(-20LL, remaining)) / 16.0) : 0.0;
    const int hybrid = mi.dist_perm_hybrid[static_cast<size_t>(wave) * mi.ncells + cid];
    const int walk = mi.dist_perm_walk[static_cast<size_t>(wave) * mi.ncells + cid];
    const int escape = walk >= 0 ? walk : (hybrid >= 0 ? hybrid + 12 : 240);
    double score = -urgency * (18.0 + 0.35 * escape) - 0.26 * escape;
    const i64 pit = MapIntel::compute_pit_clearance(map, me.x, me.y);
    score -= 0.16 * imax(0LL, cf.body_r + 100 - pit);
    if (mi.is_dash_only_island[cid] && g.t >= mi.prof.ban_dash_island_t) score -= 210.0;
    if (me.st == S_RECALL) score += pred.recall_safe_in_w1 ? 45.0 : -45.0;
    if (!op.alive || op.unknown) return score;

    const i64 d = ilen(op.x - me.x, op.y - me.y);
    const i64 radius = cf.body_r + cf.dart_r;
    const bool cover = wall_between(map, me.x, me.y, op.x, op.y);
    if (md.st == D_HAND && od.st == D_HAND) {
      score += 105.0 - 0.065 * iabs(d - mi.prof.preferred_duel_dist);
      if (cover && d > cf.slash_reach) score -= 75.0;
    } else if (md.st == D_HAND && od.st == D_GROUND) {
      const Vec2 v = norm_move(op.x - od.x, op.y - od.y, 2500);
      const i64 miss = ilen(me.x - od.x - v.x, me.y - od.y - v.y);
      score += 175.0 - 0.07 * miss;
    } else if (md.st != D_HAND && od.st == D_HAND) {
      score += cover ? 100.0 : -0.055 * imax(0LL, 6600 - d);
    }
    if (md.st == D_HAND && od.st != D_HAND) score += 130.0;
    if (md.st == D_GROUND) score -= 0.035 * ilen(md.x - me.x, md.y - me.y);
    if (md.st == D_RISE) score += 3.0 * (cf.recall_pre - md.left);
    score -= 150.0 * corridor(me, od, op, radius);
    score += 120.0 * corridor(op, md, me, radius);
    if (dart_flying(md.st)) score -= 0.02 * ilen(md.x - me.x, md.y - me.y);
    return score;
  }

  double score_step(const GameInfo& gi, const MapIntel& mi, const Game& g,
      const Game& prev, const OppPredictor& pred, int world_id) const {
    const int me = gi.seat, opp = 1 - me;
    if (!g.p[me].alive || !prev.p[me].alive) return 0.0;
    double score = proximity(gi.cfg, g.p[me], g.d[opp]);
    for (int i = 0; i < pred.n_phantoms; ++i) {
      Sweep ray{};
      const PhantomRay& phantom = pred.phantoms[i];
      if (!OppPredictor::phantom_seg_at_step(gi.cfg, phantom, prev.t,
          ray.x0, ray.y0, ray.x1, ray.y1)) continue;
      ray.weight = phantom.weight;
      score -= mi.prof.grass_caution_mul * phantom_cost(gi.cfg, prev.p[me], g.p[me], ray);
    }
    (void)world_id;
    return score;
  }

  RolloutResult evaluate(const GameInfo& gi, const MapIntel& mi, const Game* trace,
      int horizon, const OppPredictor& pred, int world_id) const {
    RolloutResult r;
    const int me = gi.seat, opp = 1 - me;
    for (int i = 0; i <= horizon; ++i) {
      if (!r.me_dead && !trace[i].p[me].alive) {
        r.me_dead = true;
        r.dead_step = i;
      }
      if (!r.opp_dead && !trace[i].p[opp].alive) {
        r.opp_dead = true;
        r.kill_step = i;
      }
      if (i > 0) r.score += score_step(gi, mi, trace[i], trace[i - 1], pred, world_id);
    }
    r.n_block = static_cast<int>(trace[horizon].p[me].n_block - trace[0].p[me].n_block);
    r.n_clash = static_cast<int>(trace[horizon].p[me].n_clash - trace[0].p[me].n_clash);
    r.n_drop = static_cast<int>(trace[horizon].p[me].n_drop - trace[0].p[me].n_drop);
    if (r.me_dead || r.opp_dead) r.score = outcome(r, world_id);
    else r.score += position(gi, mi, trace[horizon], pred);
    return r;
  }
};

// ============================================================================
// M6: Two-stage movement, attack search and recall hysteresis
// ============================================================================

struct SearchController {
  i64 strafe_dir_x = 0, strafe_dir_y = 0;
  int strafe_hold_left = 0;
  bool recall_active = false;
  i64 recall_start_t = -1;

  static constexpr int H = 14, L1 = 4, THROW_H = 16, MAX_A1 = 36, MAX_BEAM = 6;
  static constexpr int RAY_H = 18;
  static constexpr int DET_A2_COMBAT_CAP = 1060;
  static constexpr int DET_A2_NAV_CAP = 1360;
  static constexpr int DET_CAP_ATTACK = 1280;
  static constexpr int DET_CAP_HARD = 1420;
  static constexpr int DET_CAP_RET_FINISH = DET_CAP_HARD;
  static constexpr int DET_THROW_BATCH = 2;
  static constexpr int THROW_RET_MAX_H = 30;
  static constexpr int RET_NOM_MAX = 2;
  int diag_open_throw_turns = 0, diag_ret_gen = 0, diag_ret_done = 0, diag_ret_picked = 0;

  struct Plan {
    Action start{};
    Action follow{};
    int timed_melee = -1;
    bool dash_cancel = false;
    bool route_follow = false;
  };

  struct Path {
    Game game;
    RolloutResult events;
    i64 throw_issue = -1000;
    i64 recall_issue = -1000;
    int step = 0;
    double danger = 0.0;
    double p_parry = 0.0;
    bool kick_started = false;
    bool kick_interrupt = false;
    bool hit = false;
    bool wall_drop = false;
    bool finished = false;
    bool incomplete = false;
  };

  struct Candidate {
    Plan plan;
    Path snap4[2];
    double score = -1e18;
  };

  struct ThreatFrame {
    RolloutEvaluator::Sweep rays[OppPredictor::MAX_PHANTOMS];
    int count = 0;
  };

  struct Turn {
    const GameInfo& gi;
    const MapIntel& mi;
    const DirTables& dirs;
    const OppPredictor& pred;
    const Obs& o;
    BudgetGuard& bg;
    int me, opp, wave;
    int main, second;
    i64 throw_issue;
    i64 goal_x, goal_y;
    int root_cell;
    i64 enemy_dist;
    bool urgent = false;
    bool in_endgame = false;
    bool protected_v06 = true;
    bool forced_bridge = false;
    bool hybrid = false;
    bool pressing = false;
    Vec2 guide{};
    const int* nav = nullptr;
    ThreatFrame phantom[RAY_H]{};
  };

  struct IncomingDash { int from; int until_wave; };
  std::vector<IncomingDash> reverse_dash[MapIntel::MAXC];
  int route[MapIntel::MAXC]{};
  int route_heap[MapIntel::MAXC]{};
  int route_pos[MapIntel::MAXC]{};
  Candidate candidates[MAX_A1]{};
  int last_a1_sim = 0, last_a2_sim = 0, last_melee_sim = 0, last_throw_sim = 0;

  void init(const MapIntel& mi) {
    for (int id = 0; id < mi.ncells; ++id) reverse_dash[id].clear();
    for (int from = 0; from < mi.ncells; ++from) {
      for (const DashEdge& edge : mi.dash_adj[from]) {
        reverse_dash[edge.to_cell].push_back({from, edge.valid_until_wave});
      }
    }
  }

  static Action move(Vec2 v) {
    Action a{};
    a.mx = v.x;
    a.my = v.y;
    return a;
  }

  static Action attack(Action a, i64 kind, Vec2 v) {
    a.act = kind;
    a.ax = v.x;
    a.ay = v.y;
    return a;
  }

  static i64 distance(const Player& a, const Player& b) {
    return ilen(a.x - b.x, a.y - b.y);
  }

  static bool dash_allowed(const Turn& q, const Player& p, int cell) {
    return p.st == S_FREE && p.cd == 0 && q.gi.cfg.dash_v > 0 &&
        !(q.mi.is_dash_only_island[cell] && q.o.t >= q.mi.prof.ban_dash_island_t);
  }

  static i64 deadline(const Turn& q, int cell, const Player& p) {
    return p.cd > 0 ? q.mi.t_dep_walk[cell] :
        imax(q.mi.t_dep_walk[cell], q.mi.t_dep_dash[cell]);
  }

  static bool is_protected_frame(const GameInfo& gi, const MapIntel& mi, const Obs& o) {
    // Frozen M2 select_map_profile lists 0x3c60498a99fba870ULL instead of stonecircle's actual
    // 0x03c60498a99fba87ULL (leading zero), so stonecircle arrives as MAP_UNKNOWN; match its
    // exact fingerprint here in M6 while keeping true MAP_UNKNOWN protected (Sol P2-5).
    const bool is_stonecircle = (mi.kind == MAP_STONECIRCLE ||
        mi.fingerprint == 0x03c60498a99fba87ULL);
    const bool open_known = (mi.kind == MAP_TWINLAKES || mi.kind == MAP_YINYANG ||
        is_stonecircle || mi.kind == MAP_SKYBRIDGE);
    if (!open_known) return true; // protects ruins, icefloes, and true MAP_UNKNOWN
    const int wave = mi.fallen_waves_at(gi.cfg, o.t);
    const Player& me = o.me();
    const int root_cell = RolloutEvaluator::cell_id(mi, me.x, me.y);
    const i64 dep = me.cd > 0 ? mi.t_dep_walk[root_cell]
        : imax(mi.t_dep_walk[root_cell], mi.t_dep_dash[root_cell]);
    const bool root_urgent = dep < 0 || dep - o.t < 45;
    return (wave >= 1) || (o.t >= gi.cfg.col_start - gi.cfg.col_warn) || root_urgent;
  }

  static void configure_open_det_budget(i64 step_ms, BudgetGuard& bg) {
    const i64 eff_ms = step_ms > 0 ? step_ms : 10;
    bg.cap_stage_a2 = DET_CAP_HARD;
    bg.cap_throw = DET_CAP_ATTACK;
    bg.cap_hard = DET_CAP_HARD;
    bg.cpu_soft_100ns = eff_ms * 6200;     // 6.20 ms emergency soft fuse (above normal 1420-step peak)
    bg.cpu_hard_100ns = eff_ms * 6500;     // 6.50 ms emergency hard fuse (~8.5-9.0 ms on slow host)
    bg.wall_hard_ns = eff_ms * 80000000LL; // 800 ms emergency wall fuse
  }

  static bool emergency_stop(const BudgetGuard& bg) {
    return bg.sim_steps >= bg.cap_hard || bg.hard_stop() ||
        bg.elapsed_cpu_100ns() >= bg.cpu_soft_100ns;
  }

  static bool bridge_move(const Turn& q, const Player& p, int wave, Vec2& v) {
    bool forbid = false;
    return q.mi.query_bridge_control(wave, p.x, p.y, p.vx, p.vy, q.goal_x, q.goal_y, v, forbid);
  }

  static Vec2 gradient(const Turn& q, const Player& p, int wave, const int* field) {
    const MapIntel& mi = q.mi;
    const int id = RolloutEvaluator::cell_id(mi, p.x, p.y);
    const int gx = id % mi.nx, gy = id / mi.nx;
    Vec2 best{};
    int best_cost = field[id] < 0 ? 1 << 29 : field[id];
    for (int y = -1; y <= 1; ++y) {
      for (int x = -1; x <= 1; ++x) {
        if ((!x && !y) || gx + x < 0 || gx + x >= mi.nx || gy + y < 0 || gy + y >= mi.ny) continue;
        const CellSafety& cell = mi.cell_safe(wave, gx + x, gy + y);
        const int d = field[id + y * mi.nx + x];
        if (d < 0 || d >= best_cost || !cell.walkable) continue;
        if (x && y && (!mi.cell_safe(wave, gx + x, gy).walkable ||
                       !mi.cell_safe(wave, gx, gy + y).walkable)) continue;
        best_cost = d;
        best = norm_move(cell.anc_x - p.x, cell.anc_y - p.y, UNIT);
      }
    }
    return best;
  }

  // Reverse Dijkstra with one heap slot per cell. Reverse dash edges are baked in init().
  bool hybrid_route(Turn& q, int target) {
    const MapIntel& mi = q.mi;
    const Config& cf = q.gi.cfg;
    std::fill_n(route, mi.ncells, -1);
    std::fill_n(route_pos, mi.ncells, -1);
    int size = 0;
    auto lower = [&](int v, int cost) {
      if (route[v] >= 0 && route[v] <= cost) return;
      int i = route_pos[v];
      route[v] = cost;
      if (i < 0) i = size++;
      while (i > 0) {
        const int par = (i - 1) / 2;
        if (route[route_heap[par]] <= cost) break;
        route_heap[i] = route_heap[par];
        route_pos[route_heap[i]] = i;
        i = par;
      }
      route_heap[i] = v;
      route_pos[v] = i;
    };
    auto pop = [&]() {
      const int v = route_heap[0];
      route_pos[v] = -1;
      const int last = route_heap[--size];
      if (size == 0) return v;
      int i = 0;
      while (2 * i + 1 < size) {
        int child = 2 * i + 1;
        if (child + 1 < size && route[route_heap[child + 1]] < route[route_heap[child]]) ++child;
        if (route[last] <= route[route_heap[child]]) break;
        route_heap[i] = route_heap[child];
        route_pos[route_heap[i]] = i;
        i = child;
      }
      route_heap[i] = last;
      route_pos[last] = i;
      return v;
    };
    const CellSafety* field = &mi.safety[static_cast<size_t>(q.wave) * mi.ncells];
    const int dash_cost = static_cast<int>(imax(15LL,
        (cf.dash_pre + cf.dash_t + cf.dash_post) * cf.run_v * 10 / CELL));
    lower(target, 0);
    int count = 0;
    while (size > 0) {
      if ((++count & 31) == 0 && q.bg.soft_stop()) return false;
      const int v = pop();
      const int gx = v % mi.nx, gy = v / mi.nx;
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          if ((!dx && !dy) || gx + dx < 0 || gx + dx >= mi.nx || gy + dy < 0 || gy + dy >= mi.ny) continue;
          const int u = v + dy * mi.nx + dx;
          if (!field[u].walkable || (dx && dy &&
              (!field[v + dx].walkable || !field[v + dy * mi.nx].walkable))) continue;
          lower(u, route[v] + (dx && dy ? 14 : 10));
        }
      }
      for (const IncomingDash& edge : reverse_dash[v]) {
        if (q.wave <= edge.until_wave && field[edge.from].walkable) lower(edge.from, route[v] + dash_cost);
      }
    }
    return true;
  }

  static int dash_route_edge(const Turn& q, const Player& p, int wave, const int* field) {
    if (!field) return -1;
    const int id = RolloutEvaluator::cell_id(q.mi, p.x, p.y);
    if (!dash_allowed(q, p, id)) return -1;
    const auto& edges = q.mi.dash_adj[id];
    const Config& cf = q.gi.cfg;
    const int dash_cost = static_cast<int>(imax(15LL,
        (cf.dash_pre + cf.dash_t + cf.dash_post) * cf.run_v * 10 / CELL));
    int best = -1;
    int threshold = field[id] < 0 ? 1 << 28 : field[id] + 1;
    for (int i = 0; i < static_cast<int>(edges.size()); ++i) {
      const auto& edge = edges[i];
      if (wave > edge.valid_until_wave || field[edge.to_cell] < 0) continue;
      const int cost = field[edge.to_cell] + dash_cost;
      if (cost < threshold) {
        threshold = cost;
        best = i;
      }
    }
    return best;
  }

  static Action route_action(const Turn& q, const Player& p, int wave) {
    Vec2 v{};
    if (bridge_move(q, p, wave, v)) return move(v);
    if (!q.nav || wave != q.wave) return move(norm_move(q.goal_x - p.x, q.goal_y - p.y, UNIT));
    const int id = RolloutEvaluator::cell_id(q.mi, p.x, p.y);
    if (q.nav[id] == 0) return move(norm_move(q.goal_x - p.x, q.goal_y - p.y, UNIT));
    v = gradient(q, p, wave, q.nav);
    if (!v.x && !v.y) {
      const int edge = dash_route_edge(q, p, wave, q.nav);
      if (edge >= 0) {
        const DashEdge& dash = q.mi.dash_adj[id][edge];
        return attack(move({dash.ax, dash.ay}), A_DASH, {dash.ax, dash.ay});
      }
      // Align to the anchor used when constructing the outgoing dash edge.
      if (q.hybrid && q.nav[id] > 0) {
        const CellSafety& cell = q.mi.cell_safe(wave, id % q.mi.nx, id / q.mi.nx);
        v = norm_move(cell.anc_x - p.x, cell.anc_y - p.y, UNIT);
      }
    }
    return move(v);
  }

  Action navigation(Turn& q) {
    const MapIntel& mi = q.mi;
    const Player& p = q.o.me();
    const Dart& d = q.o.my_dart();
    const Map& lm = *mi.wave_maps[q.wave];
    const Player& op = q.pred.world_now[q.main].p[q.opp];
    const i64 dep = deadline(q, q.root_cell, p);
    q.urgent = dep < 0 || dep - q.o.t < 45;
    if (!q.urgent && d.st == D_GROUND && standable(q.gi, d.x, d.y, q.o.t)) {
      q.goal_x = d.x;
      q.goal_y = d.y;
    } else if (!q.urgent && op.alive && !op.unknown) {
      q.goal_x = op.x;
      q.goal_y = op.y;
      // Aim toward the catch point when doing so shortens the unarmed window.
      if ((d.st == D_BACK || d.st == D_CALL) && !wall_between(lm, p.x, p.y, d.x, d.y)) {
        q.goal_x = d.x;
        q.goal_y = d.y;
      }
    }
    q.pressing = op.alive && !op.unknown && d.st == D_HAND &&
        (q.pred.stationary_streak >= 6 || q.enemy_dist > q.gi.cfg.range) &&
        q.pred.world_now[q.main].d[q.opp].st == D_HAND;
    q.forced_bridge = bridge_move(q, p, q.wave, q.guide);
    if (q.forced_bridge) return move(q.guide);

    if (q.urgent) {
      const size_t offset = static_cast<size_t>(q.wave) * mi.ncells;
      const int* walk = &mi.dist_perm_walk[offset];
      q.hybrid = walk[q.root_cell] < 0;
      q.nav = q.hybrid ? &mi.dist_perm_hybrid[offset] : walk;
    } else if (!q.bg.soft_stop()) {
      int gx = cell_index(q.goal_x), gy = cell_index(q.goal_y);
      if (mi.snap_to_walkable_cell(q.wave, gx, gy, gx, gy)) {
        mi.bfs_walk_dist(q.wave, gx, gy, route);
        q.nav = route;
        if (route[q.root_cell] < 0) {
          if (hybrid_route(q, gy * mi.nx + gx) && route[q.root_cell] >= 0) {
            q.hybrid = true;
          } else {
            q.nav = &mi.dist_perm_hybrid[static_cast<size_t>(q.wave) * mi.ncells];
            q.hybrid = true;
            q.goal_x = mi.perm_cx;
            q.goal_y = mi.perm_cy;
          }
        }
      }
    }
    Action a = route_action(q, p, q.wave);
    if (a.act == A_DASH && !can_land_dash(q, a)) {
      const CellSafety& cell = mi.cell_safe(q.wave, q.root_cell % mi.nx, q.root_cell / mi.nx);
      a = move(norm_move(cell.anc_x - p.x, cell.anc_y - p.y, UNIT));
    }
    q.guide = {a.mx, a.my};
    return a;
  }

  static bool recall_policy(const Turn& q, bool maintain) {
    const Config& cf = q.gi.cfg;
    const Player& me = q.o.me();
    const Player& op = q.pred.world_now[W_APPROACH].p[q.opp];
    const Dart& od = q.pred.world_now[W_APPROACH].d[q.opp];
    const Dart& md = q.o.my_dart();
    if (q.urgent || !cf.recall || dart_flying(od.st) ||
        (maintain ? me.st != S_RECALL : (me.st != S_FREE || md.st != D_GROUND))) return false;
    const Map& permanent = *q.mi.wave_maps[q.mi.nwave];
    const bool cover = op.alive && !op.unknown && wall_between(permanent, me.x, me.y, op.x, op.y);
    const i64 limit = maintain ? (cover ? 3300 : 6000) : (cover ? 4200 : 6600);
    const i64 range = op.alive && !op.unknown ? distance(me, op) : q.enemy_dist;
    if (maintain) return range >= limit;
    const int path = q.nav ? q.nav[q.root_cell] : -1;
    const i64 travel = path >= 0 ? path * CELL / 10 : ilen(md.x - me.x, md.y - me.y);
    const bool guarded = op.alive && !op.unknown && ilen(op.x - md.x, op.y - md.y) <= cf.slash_reach;
    const bool better_than_pickup = travel > 18 * cf.run_v || (q.nav && path < 0) || guarded;
    return q.pred.recall_safe_in_w1 && better_than_pickup && (range >= limit || guarded || (q.nav && path < 0));
  }

  static void prepare_phantoms(Turn& q) {
    for (int h = 0; h < RAY_H && !q.bg.soft_stop(); ++h) {
      ThreatFrame& frame = q.phantom[h];
      for (int i = 0; i < q.pred.n_phantoms; ++i) {
        const PhantomRay& p = q.pred.phantoms[i];
        RolloutEvaluator::Sweep ray{};
        if (!OppPredictor::phantom_seg_at_step(q.gi.cfg, p, q.o.t + h,
            ray.x0, ray.y0, ray.x1, ray.y1)) continue;
        const i64 reach = q.gi.cfg.body_r + q.gi.cfg.dart_r +
            (h + 1) * imax(q.gi.cfg.run_v, q.gi.cfg.dash_v);
        if (point_seg_dist2(q.o.me().x, q.o.me().y, ray.x0, ray.y0, ray.x1, ray.y1) > reach * reach) continue;
        ray.weight = p.weight * q.mi.prof.grass_caution_mul;
        frame.rays[frame.count++] = ray;
      }
    }
  }

  static bool unstable(const Turn& q, const Game& g) {
    const Player& p = g.p[q.me];
    if (!p.alive) return false;
    if (p.st == S_DASH || p.st == S_STUN) return true;
    if (p.vx == 0 && p.vy == 0) return false;
    const Map& lm = *q.mi.wave_maps[q.mi.fallen_waves_at(q.gi.cfg, g.t)];
    return MapIntel::compute_pit_clearance(lm, p.x, p.y) <= q.gi.cfg.body_r + ilen(p.vx, p.vy);
  }

  static Path root_path(const Turn& q, int world) {
    Path p;
    p.game = q.pred.world_now[world];
    p.throw_issue = q.throw_issue;
    return p;
  }

  static Vec2 extrapolate_dart(const Game& g, int who, i64 ticks) {
    const Dart& d = g.d[who];
    Dart ray = d;
    Vec2 p{d.x, d.y};
    for (i64 i = 0; i < ticks && dart_flying(ray.st); ++i) {
      const i64 speed = dart_step_len(g.cf, ray);
      const Vec2 delta = ray.st == D_OUT ?
          norm_move(ray.vx, ray.vy, imin(ray.left, speed)) :
          norm_move(g.p[who].x - p.x, g.p[who].y - p.y,
                    imin(speed, ilen(g.p[who].x - p.x, g.p[who].y - p.y)));
      p.x += delta.x;
      p.y += delta.y;
      if (ray.st == D_OUT) ray.left = imax(0LL, ray.left - speed);
      ++ray.age;
      if (ray.st == D_OUT && ray.left == 0) {
        ray.st = D_BACK;
        ray.age = 0;
      }
    }
    return p;
  }

  static Action planned_move(const Turn& q, const Path& p, const Plan& plan,
      Action follow, bool tactical_tail) {
    const int step = p.step;
    const Player& player = p.game.p[q.me];
    Action chosen = step == 0 ? plan.start : (step < L1 ? plan.follow : follow);
    if (p.finished || !player.alive) return Action{};
    if (step > 0 && plan.route_follow && chosen.act == A_NONE) {
      const int wave = q.mi.fallen_waves_at(q.gi.cfg, p.game.t);
      return route_action(q, player, wave);
    }
    if (step > L1 && chosen.act == A_MELEE) chosen.act = A_NONE;
    if (step == plan.timed_melee && plan.dash_cancel && p.game.dash_moving(player)) {
      const Player& enemy = p.game.p[q.opp];
      chosen = attack(chosen, A_MELEE, {enemy.x - player.x, enemy.y - player.y});
    } else if (step == plan.timed_melee && tactical_tail && !plan.dash_cancel &&
        p.game.d[q.me].st == D_HAND && dart_flying(p.game.d[q.opp].st)) {
      const Vec2 point = extrapolate_dart(p.game, q.opp,
          iclamp(q.gi.cfg.slash_pre - 1, 0LL, H));
      chosen = attack(chosen, A_MELEE, {point.x - player.x, point.y - player.y});
    }
    if (chosen.act == A_NONE && (chosen.mx || chosen.my)) {
      const int wave = q.mi.fallen_waves_at(q.gi.cfg, p.game.t);
      Vec2 v{};
      if (bridge_move(q, player, wave, v)) return move(v);
    }
    return chosen;
  }

  static double parry_probability(const Game& g, int me, int opp) {
    const Player& p = g.p[opp];
    const Vec2 toward = norm_move(g.p[me].x - p.x, g.p[me].y - p.y, UNIT);
    const i64 alignment = toward.x * Game::icos_face(p.face) + toward.y * Game::isin_face(p.face);
    return ilen(p.vx, p.vy) <= g.cf.run_v / 3 && alignment >= 850LL * UNIT ? 0.90 : 0.75;
  }

  static void advance(Turn& q, Path& p, int world, const Plan& plan, const Action& follow,
      int limit, bool finish, bool suppress_parry = false, bool extend_kick = false) {
    Game& g = p.game;
    const Config& cf = q.gi.cfg;
    const Game& root = q.pred.world_now[world];
    const int me = q.me, opp = q.opp;
    while (!p.finished && (p.step < limit || (finish && (g.p[me].st == S_STUN ||
        (g.over && unstable(q, g)) || (extend_kick && p.kick_started && g.p[opp].st == S_STUN))))) {
      if (q.bg.sim_steps >= q.bg.cap_hard || ((p.step & 3) == 0 &&
          (q.bg.hard_stop() || q.bg.elapsed_cpu_100ns() >= 58000))) {
        p.incomplete = true;
        return;
      }
      q.mi.bind_live_map(cf, g);
      const Player old_me = g.p[me];
      const Player& op = g.p[opp];
      const i64 old_kick_hits = old_me.kick_hits;
      const i64 old_opp_blocks = op.n_block;
      const i64 old_drop = old_me.n_drop;
      const i64 old_opp_st = op.st;
      const i64 old_opp_dead = !op.alive;
      const i64 hit_count = g.d[me].hits;
      const i64 old_opp_dart = g.d[opp].st;
      Action acts[MAXP]{};
      if (p.step < limit && !(g.over && p.events.opp_dead)) {
        acts[me] = planned_move(q, p, plan, follow, true);
      }
      if (old_me.st == S_FREE && g.d[me].st == D_HAND && acts[me].act == A_THROW) {
        p.throw_issue = g.t;
      } else if (old_me.st == S_FREE && g.d[me].st == D_GROUND && acts[me].act == A_RECALL) {
        p.recall_issue = g.t;
      }
      const i64 issue = g.d[me].st == D_CALL && p.recall_issue >= 0 ? p.recall_issue : p.throw_issue;
      acts[opp] = q.pred.opp_policy(world, g, q.gi, q.mi, issue, true);
      const Dart& thrown = g.d[me];
      if (plan.start.act == A_THROW && op.st == S_FREE && cf.block &&
          g.d[opp].st == D_HAND && dart_flying(thrown.st) && g.t >= p.throw_issue + cf.delay + 1 &&
          ilen(thrown.x - op.x, thrown.y - op.y) <=
              cf.slash_reach + imin(cf.slash_pre, 4LL) * imax(cf.dart_v, cf.ret_v)) {
        const Action defensive = q.pred.opp_policy(W_AGGRO, g, q.gi, q.mi, issue, true);
        if (defensive.act == A_MELEE) {
          const Action natural = q.pred.opp_policy(W_AGGRO, g, q.gi, q.mi, issue, false);
          const bool reactive = natural.act != A_MELEE || natural.ax != defensive.ax ||
              natural.ay != defensive.ay;
          if (reactive) {
            p.p_parry = std::max(p.p_parry, parry_probability(g, me, opp));
            if (!suppress_parry) acts[opp] = defensive;
            else if (acts[opp].act == A_MELEE) {
              acts[opp] = q.pred.opp_policy(W_STRAFE_L, g, q.gi, q.mi, issue, true);
            }
          }
        }
      }
      g.over = false;
      g.step(acts);
      q.bg.add_steps(1);
      ++p.step;

      const Player& now = g.p[me];
      const Player& enemy = g.p[opp];
      const Dart& od = g.d[opp];
      p.events.n_block = static_cast<int>(now.n_block - root.p[me].n_block);
      p.events.n_clash = static_cast<int>(now.n_clash - root.p[me].n_clash);
      p.events.n_drop = static_cast<int>(now.n_drop - root.p[me].n_drop);
      if (now.kick_hits > old_kick_hits) {
        p.kick_started = true;
        p.kick_interrupt = p.kick_interrupt || old_opp_st == S_RECALL || old_opp_st == S_THROW;
      }
      if (!enemy.alive && !old_opp_dead && g.d[me].hits > hit_count) p.hit = true;
      if (now.n_drop > old_drop && enemy.n_block == old_opp_blocks) p.wall_drop = true;
      if (!p.events.me_dead && !now.alive) {
        p.events.me_dead = true;
        p.events.dead_step = p.step;
      }
      if (!p.events.opp_dead && !enemy.alive) {
        p.events.opp_dead = true;
        p.events.kill_step = p.step;
      }
      if (now.alive && enemy.alive) {
        p.danger -= RolloutEvaluator::proximity(cf, now, od);
        const int tick = static_cast<int>(g.t - q.o.t - 1);
        if (tick >= 0 && tick < RAY_H && !dart_flying(old_opp_dart)) {
          const ThreatFrame& frame = q.phantom[tick];
          for (int i = 0; i < frame.count; ++i) {
            p.danger += RolloutEvaluator::phantom_cost(cf, old_me, now, frame.rays[i]);
          }
        }
      }
      if (!now.alive || (g.over && !unstable(q, g))) p.finished = true;
    }
  }

  static double value(const Turn& q, const Path& p, int world) {
    if (p.incomplete) return -1e12;
    if (p.events.me_dead || p.events.opp_dead) return RolloutEvaluator::outcome(p.events, world);
    double result = RolloutEvaluator::position(q.gi, q.mi, p.game, q.pred) - p.danger;
    const int id = RolloutEvaluator::cell_id(q.mi, p.game.p[q.me].x, p.game.p[q.me].y);
    if (q.nav && q.mi.fallen_waves_at(q.gi.cfg, p.game.t) == q.wave) {
      const int here = q.nav[id];
      const int from = q.nav[q.root_cell];
      if (here >= 0 && from >= 0) {
        result += (q.urgent ? 5.2 : (q.pressing ? 4.2 : 1.05)) * (from - here);
      }
      else if (here >= 0) result += 145.0;
      else if (from >= 0) result -= 250.0;
      else if (q.forced_bridge) result -= 150.0;
    }
    if (q.pressing && q.enemy_dist < q.gi.cfg.range && p.game.p[q.opp].alive &&
        distance(p.game.p[q.me], p.game.p[q.opp]) < q.enemy_dist) {
      result += 0.06 * (q.enemy_dist - distance(p.game.p[q.me], p.game.p[q.opp]));
    }
    if (p.game.d[q.me].st == D_HAND && q.o.my_dart().st != D_HAND) result += 185.0;
    return result;
  }

  static double combined(const Turn& q, const Path& main, const Path& threat) {
    return value(q, main, q.main) + q.pred.w_aggro * value(q, threat, W_AGGRO);
  }

  static bool can_land_dash(const Turn& q, const Action& a) {
    const Config& cf = q.gi.cfg;
    const Player& me = q.o.me();
    i64 x = me.x, y = me.y, vx = me.vx, vy = me.vy;
    for (i64 h = 0; h < cf.dash_pre + cf.dash_t; ++h) {
      const i64 t = q.o.t + h;
      const Map& map = *q.mi.wave_maps[q.mi.fallen_waves_at(cf, t)];
      if (h < cf.dash_pre) {
        i64 ax = -vx, ay = -vy;
        cap_len(ax, ay, cf.acc);
        vx += ax;
        vy += ay;
      } else {
        vx = rdiv(a.ax * cf.dash_v, UNIT);
        vy = rdiv(a.ay * cf.dash_v, UNIT);
      }
      move_body(map, cf.body_r, x, y, vx, vy);
      if ((h < cf.dash_pre || h + 1 == cf.dash_pre + cf.dash_t) &&
          cell_of_point(cf, map, x, y, t) == C_PIT) return false;
    }
    return true;
  }

  int build_movement(Turn& q, Action fallback) {
    int n = 0;
    auto add = [&](Action first, Action follow, int timed_melee = -1) {
      if (n == MAX_A1) return;
      for (int i = 0; i < n; ++i) {
        const Plan& p = candidates[i].plan;
        if (p.start.act == first.act && p.start.mx == first.mx && p.start.my == first.my &&
            p.start.ax == first.ax && p.start.ay == first.ay && p.timed_melee == timed_melee) return;
      }
      Candidate& c = candidates[n++];
      c.plan = Plan{first, follow, timed_melee};
      c.score = -1e18;
    };

    const Config& cf = q.gi.cfg;
    const Player& me = q.o.me();
    const Game& main = q.pred.world_now[q.main];
    const Dart& od = main.d[q.opp];
    const Dart& md = q.o.my_dart();
    add(fallback, move({fallback.mx, fallback.my}));
    candidates[0].plan.route_follow = q.nav != nullptr || q.forced_bridge;
    add(Action{}, Action{});
    if (q.forced_bridge) {
      const Map& map = *q.mi.wave_maps[q.wave];
      // On the narrow centerline, only compare stopping if an actual dart threatens.
      if (!dart_flying(od.st) && q.pred.n_phantoms == 0 &&
          !wall_between(map, me.x, me.y, me.x + q.guide.x, me.y + q.guide.y)) return 1;
      return n;
    }

    const bool may_move = me.st == S_FREE || me.st == S_THROW || me.st == S_THROWN || me.st == S_RECALL;
    if (may_move) {
      for (const Vec2& v : q.dirs.d16) add(move(v), move(v));
      const Vec2 direct = norm_move(q.goal_x - me.x, q.goal_y - me.y, UNIT);
      add(move(direct), move(direct));
    }
    if (dash_allowed(q, me, q.root_cell)) {
      int ndash = fallback.act == A_DASH ? 1 : 0;
      auto add_dash = [&](Vec2 direction) {
        if (ndash >= 12 || q.bg.soft_stop() || (!direction.x && !direction.y)) return;
        const Action a = attack(move(direction), A_DASH, direction);
        if (!can_land_dash(q, a)) return;
        const int before = n;
        add(a, move(direction));
        ndash += n != before;
      };
      if (md.st == D_BACK || md.st == D_CALL) {
        const Player& op = main.p[q.opp];
        add_dash(norm_move(2 * op.x - md.x - me.x, 2 * op.y - md.y - me.y, UNIT));
      }
      for (const DashEdge& edge : q.mi.dash_adj[q.root_cell]) {
        if (q.wave <= edge.valid_until_wave &&
            (q.urgent || (q.nav && q.nav[q.root_cell] < 0))) add_dash({edge.ax, edge.ay});
      }
      for (const Vec2& v : q.dirs.d12) add_dash(v);
    }
    if (recall_policy(q, false)) add(attack(Action{}, A_RECALL, {}), Action{});
    if (me.st == S_FREE && md.st == D_HAND && cf.block && dart_flying(od.st) &&
        ilen(me.x - od.x, me.y - od.y) <= cf.slash_reach + 4 * imax(cf.dart_v, cf.ret_v)) {
      const Vec2 now = extrapolate_dart(main, q.opp, iclamp(cf.slash_pre - 1, 0LL, H));
      const Vec2 approach = norm_move(od.x - me.x, od.y - me.y, UNIT);
      add(attack(Action{}, A_MELEE, {now.x - me.x, now.y - me.y}), move(q.guide));
      for (int delay = 1; delay <= 2; ++delay) add(move(approach), move(q.guide), delay);
    }
    return n;
  }

  double strafe_penalty(const Turn& q, const Action& a) const {
    if (q.urgent || q.forced_bridge || a.act != A_NONE || (!a.mx && !a.my)) return 0.0;
    const Dart& od = q.pred.world_now[q.main].d[q.opp];
    if ((od.st != D_HAND && !q.pred.hidden_armed_threat) || q.enemy_dist > q.gi.cfg.range + q.gi.cfg.body_r) return 0.0;
    const Vec2 mv = norm_move(a.mx, a.my, UNIT);
    const i64 dot = mv.x * strafe_dir_x + mv.y * strafe_dir_y;
    if (strafe_dir_x == 0 && strafe_dir_y == 0) return 0.0;
    if (strafe_hold_left > 0) return dot < 707LL * UNIT ? 42.0 : 0.0;
    return (dot > 174LL * UNIT || dot < -643LL * UNIT) ? 18.0 : 0.0;
  }

  void remember(const Turn& q, const Action& a) {
    const Dart& od = q.pred.world_now[q.main].d[q.opp];
    const bool armed_threat = od.st == D_HAND || q.pred.hidden_armed_threat;
    if (q.urgent || q.forced_bridge || !armed_threat ||
        q.enemy_dist > q.gi.cfg.range + q.gi.cfg.body_r || a.act == A_DASH) {
      strafe_hold_left = 0;
      strafe_dir_x = strafe_dir_y = 0;
    } else if (a.act == A_NONE && (a.mx || a.my)) {
      const Vec2 v = norm_move(a.mx, a.my, UNIT);
      const i64 dot = v.x * strafe_dir_x + v.y * strafe_dir_y;
      if (strafe_hold_left > 0 && dot >= 707LL * UNIT) {
        --strafe_hold_left;
      } else {
        strafe_dir_x = v.x;
        strafe_dir_y = v.y;
        strafe_hold_left = q.mi.kind == MAP_YINYANG ? 10 : 7;
      }
    }
    const bool maintain = q.o.me().st == S_RECALL && a.act == A_NONE && !a.mx && !a.my;
    if (a.act == A_RECALL) recall_start_t = q.o.t;
    recall_active = a.act == A_RECALL || maintain;
    if (!recall_active) recall_start_t = -1;
  }

  double disarm_advantage(Turn& q, const Path& path) {
    const Game& g = path.game;
    const Game& root = q.pred.world_now[q.main];
    const Dart& od = g.d[q.opp];
    const Dart& incoming = root.d[q.opp];
    const i64 x = od.st == D_GROUND ? od.x : incoming.x;
    const i64 y = od.st == D_GROUND ? od.y : incoming.y;
    const Player& me = g.p[q.me], &op = g.p[q.opp];
    const int wave = q.mi.fallen_waves_at(q.gi.cfg, g.t);
    const Map& map = *q.mi.wave_maps[wave];
    if (!wall_between(map, x, y, me.x, me.y) && !wall_between(map, x, y, op.x, op.y)) {
      return ilen(x - op.x, y - op.y) - ilen(x - me.x, y - me.y);
    }
    int gx = cell_index(x), gy = cell_index(y);
    if (q.bg.soft_stop() || !q.mi.snap_to_walkable_cell(wave, gx, gy, gx, gy)) return 0.0;
    int field[MapIntel::MAXC];
    q.mi.bfs_walk_dist(wave, gx, gy, field);
    const int my_cost = field[RolloutEvaluator::cell_id(q.mi, me.x, me.y)];
    const int op_cost = field[RolloutEvaluator::cell_id(q.mi, op.x, op.y)];
    if (my_cost < 0) return -2500.0;
    if (op_cost < 0) return 2500.0;
    return static_cast<double>((op_cost - my_cost) * CELL) / 10;
  }

  Action movement_search(Turn& q, Action fallback, double& best_score) {
    const int a1_start = q.bg.sim_steps;
    const int n = build_movement(q, fallback);
    const int worlds[2] = {q.main, W_AGGRO};
    int top[MAX_BEAM]{}, count = 0;
    Action best = fallback;
    for (int i = 0; i < n && !q.bg.soft_stop() && !q.bg.hard_stop(); ++i) {
      Candidate& c = candidates[i];
      Path finals[2];
      for (int j = 0; j < 2; ++j) {
        c.snap4[j] = root_path(q, worlds[j]);
        advance(q, c.snap4[j], worlds[j], c.plan, c.plan.follow, L1, false);
        finals[j] = c.snap4[j];
        advance(q, finals[j], worlds[j], c.plan, c.plan.follow, H, true);
      }
      if (finals[0].incomplete || finals[1].incomplete) break;
      c.score = combined(q, finals[0], finals[1]) - strafe_penalty(q, c.plan.start);
      if (q.pressing && i == 0 && !finals[0].events.me_dead && !finals[1].events.me_dead &&
          (c.plan.start.mx || c.plan.start.my)) c.score += 125.0;
      if (q.forced_bridge && c.plan.start.mx == 0 && c.plan.start.my == 0) c.score -= 240.0;
      if (c.plan.start.act == A_RECALL && !finals[0].events.me_dead && !finals[1].events.me_dead) {
        c.score += 370.0 * q.mi.prof.recall_wall_bonus;
      }
      if (c.plan.start.act == A_MELEE || c.plan.timed_melee >= 0) {
        if (finals[0].events.n_block > 0) {
          const double adv = disarm_advantage(q, finals[0]);
          if (adv >= 1500) c.score += 500.0 * q.mi.prof.parry_disarm_mul;
          else if (adv < -500 && best_score > -10000.0 && !finals[0].events.opp_dead) c.score -= 900.0;
          else c.score += 85.0;
        } else if (!finals[0].events.opp_dead) {
          c.score -= 100.0;
        }
      }
      if (c.score > best_score) {
        best_score = c.score;
        best = c.plan.start;
      }
      int pos = count;
      while (pos > 0 && c.score > candidates[top[pos - 1]].score) --pos;
      if (pos < MAX_BEAM) {
        if (count < MAX_BEAM) ++count;
        for (int k = count - 1; k > pos; --k) top[k] = top[k - 1];
        top[pos] = i;
      }
    }
    last_a1_sim = q.bg.sim_steps - a1_start;
    if (q.forced_bridge || q.bg.soft_stop()) return best;
    const int a2_start = q.bg.sim_steps;

    const i64 t0 = q.bg.elapsed_cpu_100ns();
    const bool trim = t0 > 35000;
    double best_extension = -1e18;
    Action refined = best;
    const double w1 = q.pred.world_w[q.pred.cur_ctx][q.main];
    const double w2 = q.pred.world_w[q.pred.cur_ctx][q.second];
    const double blend = w2 / std::max(1e-9, w1 + w2);
    const Dart& my_dart = q.o.my_dart();
    // Let Stage B use the remaining soft budget on frames with a plausible attack.
    const bool combat = q.enemy_dist <= q.gi.cfg.range + 2 * q.gi.cfg.run_v &&
        (my_dart.st == D_HAND || q.enemy_dist <= q.gi.cfg.kick_reach + 3 * q.gi.cfg.run_v);
    const i64 a2_cutoff = combat ? 32000 : q.bg.cpu_soft_100ns;
    for (int rank = 0; rank < count && rank < (trim ? 4 : MAX_BEAM); ++rank) {
      if (q.bg.soft_stop() || q.bg.elapsed_cpu_100ns() >= a2_cutoff) break;
      const Candidate& c = candidates[top[rank]];
      Path secondary = root_path(q, q.second);
      advance(q, secondary, q.second, c.plan, c.plan.follow, L1, false);
      const bool melee_cancel = q.gi.cfg.dash_slash && c.snap4[0].game.dash_moving(c.snap4[0].game.p[q.me]);
      for (int d = -1; d < (trim ? 6 : 8) + static_cast<int>(melee_cancel); ++d) {
        if (q.bg.soft_stop() || q.bg.elapsed_cpu_100ns() >= a2_cutoff) break;
        const int ndir = trim ? 6 : 8;
        Action follow = c.plan.start.act == A_RECALL ? Action{} :
            (d < 0 ? c.plan.follow : move(trim && d < ndir ? q.dirs.d12[2 * d] : q.dirs.d8[d % 8]));
        if (d == ndir && melee_cancel) {
          const Game& g = c.snap4[0].game;
          follow = attack(c.plan.follow, A_MELEE,
              {g.p[q.opp].x - g.p[q.me].x, g.p[q.opp].y - g.p[q.me].y});
        }
        if (c.plan.start.act == A_RECALL && d >= 0) break;
        Path p0 = c.snap4[0], p7 = c.snap4[1], p1 = secondary;
        Plan extension = c.plan;
        if (d >= 0) extension.route_follow = false;
        advance(q, p0, q.main, extension, follow, H, true);
        advance(q, p7, W_AGGRO, extension, follow, H, true);
        advance(q, p1, q.second, extension, follow, H, true);
        if (p0.incomplete || p7.incomplete || p1.incomplete) break;
        const double base = value(q, p0, q.main);
        double score = combined(q, p0, p7) + blend * (value(q, p1, q.second) - base) -
            strafe_penalty(q, c.plan.start);
        if (q.pressing && c.plan.route_follow && !p0.events.me_dead && !p7.events.me_dead &&
            (c.plan.start.mx || c.plan.start.my)) score += 125.0;
        if (c.plan.start.act == A_RECALL && !p0.events.me_dead && !p7.events.me_dead && !p1.events.me_dead) {
          score += 370.0 * q.mi.prof.recall_wall_bonus;
        }
        if (c.plan.start.act == A_MELEE || c.plan.timed_melee >= 0) {
          if (p0.events.n_block > 0) {
            const double adv = disarm_advantage(q, p0);
            score += adv >= 1500 ? 500.0 * q.mi.prof.parry_disarm_mul : (adv < -500 ? -900.0 : 85.0);
          } else if (!p0.events.opp_dead) score -= 100.0;
        }
        if (score > best_extension) {
          best_extension = score;
          refined = c.plan.start;
        }
      }
    }
    last_a2_sim = q.bg.sim_steps - a2_start;
    if (best_extension > -1e17) {
      best_score = best_extension;
      return refined;
    }
    return best;
  }

  struct Aim {
    i64 angle = 0;
    Action move{};
    double rank = -1.0;
  };

  static Vec2 predicted_throw_origin(const Turn& q, const Action& walk) {
    const Config& cf = q.gi.cfg;
    const Player& p = q.o.me();
    i64 x = p.x, y = p.y, vx = p.vx, vy = p.vy;
    const i64 speed = cf.run_v * cf.throw_move / 100;
    const Vec2 target = norm_move(walk.mx, walk.my, speed);
    for (i64 h = 0; h < cf.throw_pre; ++h) {
      i64 dvx = target.x - vx, dvy = target.y - vy;
      cap_len(dvx, dvy, cf.acc);
      vx += dvx;
      vy += dvy;
      const Map& map = *q.mi.wave_maps[q.mi.fallen_waves_at(cf, q.o.t + h)];
      move_body(map, cf.body_r, x, y, vx, vy);
    }
    return {x, y};
  }

  static int build_aim_fan(const Turn& q, Vec2 origin, i64* angles) {
    const Config& cf = q.gi.cfg;
    const double* weights = q.pred.world_w[q.pred.cur_ctx];
    const Player& op = q.pred.world_now[q.main].p[q.opp];
    int n = 0;
    auto add = [&](i64 angle) {
      if (n >= 16) return;
      angle = norm_angle(angle);
      for (int i = 0; i < n; ++i) {
        const i64 delta = iabs(angle - angles[i]);
        if (imin(delta, FULL - delta) < 100) return;
      }
      angles[n++] = angle;
    };
    const i64 direct = iatan2(op.y - origin.y, op.x - origin.x);
    add(direct);
    double sum_x = 0.0, sum_y = 0.0, sum_w = 0.0;
    for (int w = 0; w < W_PROB_N; ++w) {
      Dart d{};
      d.st = D_OUT;
      d.left = cf.range;
      i64 flown = 0;
      for (i64 h = cf.throw_pre; h < THROW_H && d.left > 0; ++h) {
        const i64 length = imin(d.left, dart_step_len(cf, d));
        const OppFuturePoint& point = q.pred.future_traj[w][h + 1];
        if (!point.valid || !point.alive) break;
        const i64 dx = point.x - origin.x, dy = point.y - origin.y;
        const i64 r = ilen(dx, dy);
        if (r <= flown + length + cf.body_r + cf.dart_r) {
          add(iatan2(dy, dx));
          sum_x += weights[w] * dx;
          sum_y += weights[w] * dy;
          sum_w += weights[w];
          break;
        }
        flown += length;
        d.left -= length;
        ++d.age;
      }
    }
    const i64 center = sum_w > 0.0 ? iatan2(static_cast<i64>(sum_y / sum_w),
        static_cast<i64>(sum_x / sum_w)) : direct;
    add(center);
    for (const i64 offset : {600LL, 1200LL, 1800LL}) {
      add(center + offset);
      add(center - offset);
    }
    for (i64 offset = 300; n < 16 && offset <= 3300; offset += 300) {
      add(direct + offset);
      add(direct - offset);
    }
    return n;
  }

  static double analytical_cover(const Turn& q, const Aim& aim, Vec2 start) {
    const Config& cf = q.gi.cfg;
    const Vec2 unit{Game::icos_face(aim.angle), Game::isin_face(aim.angle)};
    const double* weights = q.pred.world_w[q.pred.cur_ctx];
    bool hit[W_PROB_N]{};
    Dart d{};
    d.st = D_OUT;
    d.left = cf.range;
    i64 x = start.x, y = start.y;
    double rank = 0.0;
    const i64 radius = cf.body_r + cf.dart_r;
    for (i64 h = cf.throw_pre; h < THROW_H && d.left > 0; ++h) {
      const i64 length = imin(d.left, dart_step_len(cf, d));
      i64 ex = x + rdiv(unit.x * length, UNIT), ey = y + rdiv(unit.y * length, UNIT);
      const int wave = q.mi.fallen_waves_at(cf, q.o.t + h);
      i64 hx = 0, hy = 0;
      const bool wall = seg_wall(*q.mi.wave_maps[wave], x, y, ex, ey, hx, hy);
      if (wall) {
        ex = hx;
        ey = hy;
      }
      for (int w = 0; w < W_PROB_N; ++w) {
        if (hit[w]) continue;
        const OppFuturePoint& a = q.pred.future_traj[w][h];
        const OppFuturePoint& b = q.pred.future_traj[w][h + 1];
        if (!a.valid || !b.valid || !b.alive) continue;
        if (seg_near_origin(x - a.x, y - a.y, ex - b.x, ey - b.y, radius)) {
          hit[w] = true;
          rank += weights[w] * (h < cf.delay + 1 ? 1.4 : 1.0);
        }
      }
      if (wall) return rank - 0.12;
      x = ex;
      y = ey;
      d.left -= length;
      ++d.age;
    }
    return rank;
  }

  static double score_throw_world(const Turn& q, const Path& p, int world) {
    double score = value(q, p, world);
    if (!p.events.me_dead && !p.events.opp_dead) {
      if (p.events.n_clash > 0) score += 170.0;
      if (p.game.d[q.me].st == D_GROUND) {
        const Dart& d = p.game.d[q.me];
        const Player& me = p.game.p[q.me], &op = p.game.p[q.opp];
        const i64 delta = ilen(d.x - me.x, d.y - me.y) - ilen(d.x - op.x, d.y - op.y);
        score -= q.mi.prof.wall_drop_pen_mul * (430.0 + 0.22 * imax(0LL, delta));
      }
    }
    return score;
  }

  static bool attack_stop(const BudgetGuard& bg) {
    return bg.sim_steps >= bg.cap_throw || bg.elapsed_cpu_100ns() >= bg.cpu_soft_100ns ||
        bg.hard_stop();
  }

  void search_throw(Turn& q, Action walk, double& best_score, Action& best) {
    const Config& cf = q.gi.cfg;
    const Game& root = q.pred.world_now[q.main];
    const Player& me = q.o.me(), &op = root.p[q.opp];
    const bool locked = op.st != S_FREE && !root.dash_moving(op);
    const bool unarmed = root.d[q.opp].st != D_HAND;
    const double gate = locked ? 0.30 :
        (unarmed ? 0.34 : fclamp(0.46 + 0.16 * (0.50 - q.pred.predictability), 0.38, 0.58));
    const double* weights = q.pred.world_w[q.pred.cur_ctx];
    if (me.st != S_FREE || q.o.my_dart().st != D_HAND || cf.throw_pre >= THROW_H ||
        op.unknown || q.enemy_dist > cf.range + 2 * cf.run_v || attack_stop(q.bg)) return;

    const Vec2 toward = norm_move(op.x - me.x, op.y - me.y, UNIT);
    Action base_walk = move({walk.mx, walk.my});
    if (q.forced_bridge) base_walk = move(q.guide);
    const Action variants[3] = {base_walk, move(toward), move({-toward.x, -toward.y})};
    const int variant_count = q.enemy_dist >= 3000 && q.enemy_dist <= 4800 && !q.forced_bridge ? 3 : 1;
    Aim list[24]{};
    int n = 0;
    auto add = [&](i64 angle, const Action& movement, Vec2 origin) {
      for (int i = 0; i < n; ++i) {
        if (list[i].angle == angle && list[i].move.mx == movement.mx && list[i].move.my == movement.my) return;
      }
      if (n == 24 || attack_stop(q.bg)) return;
      Aim a{angle, movement, 0.0};
      a.rank = analytical_cover(q, a, origin);
      list[n++] = a;
    };
    i64 fan[16]{};
    const Vec2 base = predicted_throw_origin(q, base_walk);
    const int fan_n = build_aim_fan(q, base, fan);
    for (int i = 0; i < fan_n; ++i) add(fan[i], base_walk, base);
    for (int v = 1; v < variant_count; ++v) {
      const Vec2 origin = predicted_throw_origin(q, variants[v]);
      i64 variant_fan[16]{};
      const int dims = build_aim_fan(q, origin, variant_fan);
      for (int i = 0; i < dims && i < 4; ++i) add(variant_fan[i], variants[v], origin);
    }
    for (int i = 0; i < n && i < 10; ++i) {
      int jbest = i;
      for (int j = i + 1; j < n; ++j) if (list[j].rank > list[jbest].rank) jbest = j;
      std::swap(list[i], list[jbest]);
    }
    for (int i = 0; i < n && i < 10 && !attack_stop(q.bg); ++i) {
      const Aim& a = list[i];
      const Vec2 direction{Game::icos_face(a.angle), Game::isin_face(a.angle)};
      const Plan plan{attack(a.move, A_THROW, direction), a.move, -1};
      double cover = 0.0, score = 0.0, wall = 0.0;
      bool complete = true;
      for (int w = 0; w < W_PROB_N; ++w) {
        Path path = root_path(q, w);
        advance(q, path, w, plan, a.move, THROW_H, true);
        if (path.incomplete) { complete = false; break; }
        const double block_p = path.p_parry;
        double hit = path.hit && !path.events.me_dead;
        double dropped = path.wall_drop;
        double utility = score_throw_world(q, path, w);
        if (block_p > 0.0) {
          Path evade = root_path(q, w);
          advance(q, evade, w, plan, a.move, THROW_H, true, true);
          if (evade.incomplete) { complete = false; break; }
          const double no_block = 1.0 - block_p;
          hit = block_p * hit + no_block * (evade.hit && !evade.events.me_dead);
          dropped = block_p * dropped + no_block * evade.wall_drop;
          utility = block_p * utility + no_block * score_throw_world(q, evade, w);
        }
        cover += weights[w] * hit;
        wall += weights[w] * dropped;
        score += weights[w] * utility;
      }
      if (!complete) break;
      if (cover < (wall >= 0.10 ? 0.72 : gate)) continue;
      Path threat = root_path(q, W_AGGRO);
      advance(q, threat, W_AGGRO, plan, a.move, THROW_H, true);
      if (threat.incomplete) break;
      if (threat.events.me_dead) score += q.pred.w_aggro * value(q, threat, W_AGGRO);
      if (score > best_score) {
        best_score = score;
        best = plan.start;
      }
    }
  }

  void search_melee(Turn& q, Action walk, double& best_score, Action& best) {
    const Config& cf = q.gi.cfg;
    const Game& root = q.pred.world_now[q.main];
    const Player& me = q.o.me(), &op = root.p[q.opp];
    const bool slash = q.o.my_dart().st == D_HAND;
    const i64 reach = slash ? cf.slash_reach : cf.kick_reach;
    const i64 pre = slash ? cf.slash_pre : cf.kick_pre;
    const bool in_dash = cf.dash_slash && root.dash_moving(me);
    const bool dash_start = dash_allowed(q, me, q.root_cell) && cf.dash_slash &&
        !q.forced_bridge && q.enemy_dist > reach + cf.run_v;
    if ((!in_dash && me.st != S_FREE) || op.unknown ||
        q.enemy_dist > reach + (dash_start ? cf.dash_t * cf.dash_v : 3 * cf.run_v) ||
        pre >= H || attack_stop(q.bg)) return;

    const OppFuturePoint& first = q.pred.future_traj[q.main][pre];
    const Vec2 direct{op.x - me.x, op.y - me.y};
    const Vec2 intercept = first.valid ? Vec2{first.x - me.x, first.y - me.y} : direct;
    const i64 angle = iatan2(intercept.y, intercept.x);
    const Vec2 aim[4] = {direct, intercept,
        {Game::icos_face(angle + 2600), Game::isin_face(angle + 2600)},
        {Game::icos_face(angle - 2600), Game::isin_face(angle - 2600)}};
    const double* w = q.pred.world_w[q.pred.cur_ctx];
    const Dart& md = q.o.my_dart();
    const bool real_dart = dart_flying(root.d[q.opp].st);
    const Action walking = move({walk.mx, walk.my});
    const int dash_windup = static_cast<int>(cf.dash_pre);
    for (int k = 0; k < 4 && !attack_stop(q.bg); ++k) {
      const Vec2 dir = norm_move(aim[k].x, aim[k].y, UNIT);
      const bool dash = dash_start && k >= 2;
      Plan plan{attack(walking, A_MELEE, dir), walking, -1};
      if (dash) {
        plan.start = attack(move(dir), A_DASH, dir);
        if (!can_land_dash(q, plan.start)) continue;
        const i64 gap = imax(0LL, q.enemy_dist - reach + cf.run_v / 2);
        const int travel = static_cast<int>(iclamp((gap + cf.dash_v - 1) / cf.dash_v, 1LL,
            imax(1LL, cf.dash_t - 1)));
        plan.timed_melee = dash_windup + travel;
        plan.dash_cancel = true;
        if (plan.timed_melee >= H || travel >= cf.dash_t) continue;
      }
      const int settle = static_cast<int>(imin(32LL, (dash ? plan.timed_melee : 0) +
          pre + (slash ? cf.slash_post : cf.kick_post)));
      const int horizon = imax(H, settle);
      double kill = 0.0, pit = 0.0, combo = 0.0, interrupt = 0.0, score = 0.0;
      bool unsafe = false, complete = true;
      for (int model = 0; model < W_PROB_N; ++model) {
        Path p = root_path(q, model);
        advance(q, p, model, plan, walking, horizon, true, false, !slash);
        if (p.incomplete) { complete = false; break; }
        unsafe = unsafe || p.events.me_dead;
        const bool won = p.events.opp_dead && !p.events.me_dead;
        if (won) kill += w[model];
        if (won && p.kick_started && p.game.p[q.opp].cause == K_FALL &&
            p.game.p[q.opp].killer == q.me) pit += w[model];
        if (won && p.kick_started && p.hit && (md.st == D_BACK || md.st == D_CALL)) combo += w[model];
        if (p.kick_interrupt && !p.events.me_dead) interrupt += w[model];
        score += w[model] * value(q, p, model);
      }
      if (!complete) break;
      const bool legal = slash ? (kill >= (dash || in_dash ? 0.58 : 0.48)) :
          (pit >= 0.32 || combo >= 0.32 || (!real_dart && interrupt >= 0.48));
      if (!legal || ((dash || in_dash) && unsafe)) continue;
      Path threat = root_path(q, W_AGGRO);
      advance(q, threat, W_AGGRO, plan, walking, horizon, true, false, !slash);
      if (threat.incomplete) break;
      if (threat.events.me_dead && (dash || in_dash)) continue;
      score += q.pred.w_aggro * (threat.events.me_dead ? value(q, threat, W_AGGRO) : 0.0);
      score += pit * 650.0 * q.mi.prof.kick_pit_bonus_mul + 180.0 * interrupt;
      if (score > best_score) {
        best_score = score;
        best = plan.start;
      }
    }
  }

  // Open-map deterministic rollout helper isolated from verbatim v0.6 advance() (Sol P1-2).
  static void advance_open_det(Turn& q, Path& p, int world, const Plan& plan, const Action& follow,
      int limit, bool finish, bool suppress_parry = false, bool extend_kick = false) {
    Game& g = p.game;
    const Config& cf = q.gi.cfg;
    const Game& root = q.pred.world_now[world];
    const int me = q.me, opp = q.opp;
    while (!p.finished && (p.step < limit || (finish && (g.p[me].st == S_STUN ||
        (g.over && unstable(q, g)) || (extend_kick && p.kick_started && g.p[opp].st == S_STUN))))) {
      if (q.bg.sim_steps >= q.bg.cap_hard || ((p.step & 3) == 0 && q.bg.hard_stop())) {
        p.incomplete = true;
        return;
      }
      q.mi.bind_live_map(cf, g);
      const Player old_me = g.p[me];
      const Player& op = g.p[opp];
      const i64 old_kick_hits = old_me.kick_hits;
      const i64 old_opp_blocks = op.n_block;
      const i64 old_drop = old_me.n_drop;
      const i64 old_opp_st = op.st;
      const i64 old_opp_dead = !op.alive;
      const i64 hit_count = g.d[me].hits;
      const i64 old_opp_dart = g.d[opp].st;
      Action acts[MAXP]{};
      if (p.step < limit && !(g.over && p.events.opp_dead)) {
        acts[me] = planned_move(q, p, plan, follow, true);
      }
      if (old_me.st == S_FREE && g.d[me].st == D_HAND && acts[me].act == A_THROW) {
        p.throw_issue = g.t;
      } else if (old_me.st == S_FREE && g.d[me].st == D_GROUND && acts[me].act == A_RECALL) {
        p.recall_issue = g.t;
      }
      const i64 issue = g.d[me].st == D_CALL && p.recall_issue >= 0 ? p.recall_issue : p.throw_issue;
      acts[opp] = q.pred.opp_policy(world, g, q.gi, q.mi, issue, true);
      const Dart& thrown = g.d[me];
      if (plan.start.act == A_THROW && op.st == S_FREE && cf.block &&
          g.d[opp].st == D_HAND && dart_flying(thrown.st) && g.t >= p.throw_issue + cf.delay + 1 &&
          ilen(thrown.x - op.x, thrown.y - op.y) <=
              cf.slash_reach + imin(cf.slash_pre, 4LL) * imax(cf.dart_v, cf.ret_v)) {
        const Action defensive = q.pred.opp_policy(W_AGGRO, g, q.gi, q.mi, issue, true);
        if (defensive.act == A_MELEE) {
          const Action natural = q.pred.opp_policy(W_AGGRO, g, q.gi, q.mi, issue, false);
          const bool reactive = natural.act != A_MELEE || natural.ax != defensive.ax ||
              natural.ay != defensive.ay;
          if (reactive) {
            p.p_parry = std::max(p.p_parry, parry_probability(g, me, opp));
            if (!suppress_parry) acts[opp] = defensive;
            else if (acts[opp].act == A_MELEE) {
              acts[opp] = q.pred.opp_policy(W_STRAFE_L, g, q.gi, q.mi, issue, true);
            }
          }
        }
      }
      g.over = false;
      g.step(acts);
      q.bg.add_steps(1);
      ++p.step;

      const Player& now = g.p[me];
      const Player& enemy = g.p[opp];
      const Dart& od = g.d[opp];
      p.events.n_block = static_cast<int>(now.n_block - root.p[me].n_block);
      p.events.n_clash = static_cast<int>(now.n_clash - root.p[me].n_clash);
      p.events.n_drop = static_cast<int>(now.n_drop - root.p[me].n_drop);
      if (now.kick_hits > old_kick_hits) {
        p.kick_started = true;
        p.kick_interrupt = p.kick_interrupt || old_opp_st == S_RECALL || old_opp_st == S_THROW;
      }
      if (!enemy.alive && !old_opp_dead && g.d[me].hits > hit_count) p.hit = true;
      if (now.n_drop > old_drop && enemy.n_block == old_opp_blocks) p.wall_drop = true;
      if (!p.events.me_dead && !now.alive) {
        p.events.me_dead = true;
        p.events.dead_step = p.step;
      }
      if (!p.events.opp_dead && !enemy.alive) {
        p.events.opp_dead = true;
        p.events.kill_step = p.step;
      }
      if (now.alive && enemy.alive) {
        p.danger -= RolloutEvaluator::proximity(cf, now, od);
        const int tick = static_cast<int>(g.t - q.o.t - 1);
        if (tick >= 0 && tick < RAY_H && !dart_flying(old_opp_dart)) {
          const ThreatFrame& frame = q.phantom[tick];
          for (int i = 0; i < frame.count; ++i) {
            p.danger += RolloutEvaluator::phantom_cost(cf, old_me, now, frame.rays[i]);
          }
        }
      }
      if (!now.alive || (g.over && !unstable(q, g))) p.finished = true;
    }
  }

  // Batch-safe disarm_advantage for open-map search (Sol P1-3):
  // returns false instead of silently substituting 0.0 (+85) when budget cutoff prevents BFS.
  bool disarm_advantage_open_det(Turn& q, const Path& path, double& out_adv) {
    const Game& g = path.game;
    const Game& root = q.pred.world_now[q.main];
    const Dart& od = g.d[q.opp];
    const Dart& incoming = root.d[q.opp];
    const i64 x = od.st == D_GROUND ? od.x : incoming.x;
    const i64 y = od.st == D_GROUND ? od.y : incoming.y;
    const Player& me = g.p[q.me], &op = g.p[q.opp];
    const int wave = q.mi.fallen_waves_at(q.gi.cfg, g.t);
    const Map& map = *q.mi.wave_maps[wave];
    if (!wall_between(map, x, y, me.x, me.y) && !wall_between(map, x, y, op.x, op.y)) {
      out_adv = static_cast<double>(ilen(x - op.x, y - op.y) - ilen(x - me.x, y - me.y));
      return true;
    }
    if (emergency_stop(q.bg) || q.bg.soft_stop()) return false;
    int gx = cell_index(x), gy = cell_index(y);
    if (!q.mi.snap_to_walkable_cell(wave, gx, gy, gx, gy)) {
      out_adv = 0.0;
      return true;
    }
    int field[MapIntel::MAXC];
    q.mi.bfs_walk_dist(wave, gx, gy, field);
    const int my_cost = field[RolloutEvaluator::cell_id(q.mi, me.x, me.y)];
    const int op_cost = field[RolloutEvaluator::cell_id(q.mi, op.x, op.y)];
    if (my_cost < 0) out_adv = -2500.0;
    else if (op_cost < 0) out_adv = 2500.0;
    else out_adv = static_cast<double>((op_cost - my_cost) * CELL) / 10;
    return true;
  }

  Action movement_search_open_det(Turn& q, Action fallback, double& best_score) {
    const int a1_start = q.bg.sim_steps;
    const int n = build_movement(q, fallback);
    const int worlds[2] = {q.main, W_AGGRO};
    int top[MAX_BEAM]{}, count = 0;
    double a1_best_score = -1e18;
    Action a1_best = fallback;
    bool a1_complete = true;
    for (int i = 0; i < n; ++i) {
      if (emergency_stop(q.bg)) { a1_complete = false; break; }
      Candidate& c = candidates[i];
      Path finals[2];
      for (int j = 0; j < 2; ++j) {
        c.snap4[j] = root_path(q, worlds[j]);
        advance_open_det(q, c.snap4[j], worlds[j], c.plan, c.plan.follow, L1, false);
        finals[j] = c.snap4[j];
        advance_open_det(q, finals[j], worlds[j], c.plan, c.plan.follow, H, true);
      }
      if (finals[0].incomplete || finals[1].incomplete) { a1_complete = false; break; }
      c.score = combined(q, finals[0], finals[1]) - strafe_penalty(q, c.plan.start);
      if (q.pressing && i == 0 && !finals[0].events.me_dead && !finals[1].events.me_dead &&
          (c.plan.start.mx || c.plan.start.my)) c.score += 125.0;
      if (q.forced_bridge && c.plan.start.mx == 0 && c.plan.start.my == 0) c.score -= 240.0;
      if (c.plan.start.act == A_RECALL && !finals[0].events.me_dead && !finals[1].events.me_dead) {
        c.score += 370.0 * q.mi.prof.recall_wall_bonus;
      }
      if (c.plan.start.act == A_MELEE || c.plan.timed_melee >= 0) {
        if (finals[0].events.n_block > 0) {
          double adv = 0.0;
          if (!disarm_advantage_open_det(q, finals[0], adv)) { a1_complete = false; break; }
          if (adv >= 1500) c.score += 500.0 * q.mi.prof.parry_disarm_mul;
          else if (adv < -500 && a1_best_score > -10000.0 && !finals[0].events.opp_dead) c.score -= 900.0;
          else c.score += 85.0;
        } else if (!finals[0].events.opp_dead) {
          c.score -= 100.0;
        }
      }
      if (c.score > a1_best_score) {
        a1_best_score = c.score;
        a1_best = c.plan.start;
      }
      int pos = count;
      while (pos > 0 && c.score > candidates[top[pos - 1]].score) --pos;
      if (pos < MAX_BEAM) {
        if (count < MAX_BEAM) ++count;
        for (int k = count - 1; k > pos; --k) top[k] = top[k - 1];
        top[pos] = i;
      }
    }
    last_a1_sim = q.bg.sim_steps - a1_start;
    if (!a1_complete) return fallback;
    // Publish completed A1 batch atomically.
    best_score = a1_best_score;
    Action published = a1_best;
    if (q.forced_bridge || count == 0 || emergency_stop(q.bg)) return published;

    const int a2_start = q.bg.sim_steps;
    const double w1 = q.pred.world_w[q.pred.cur_ctx][q.main];
    const double w2 = q.pred.world_w[q.pred.cur_ctx][q.second];
    const double blend = w2 / std::max(1e-9, w1 + w2);
    const Dart& my_dart = q.o.my_dart();
    const bool combat = q.enemy_dist <= q.gi.cfg.range + 2 * q.gi.cfg.run_v &&
        (my_dart.st == D_HAND || q.enemy_dist <= q.gi.cfg.kick_reach + 3 * q.gi.cfg.run_v);
    const int a2_cap = combat ? DET_A2_COMBAT_CAP : DET_A2_NAV_CAP;
    int beam_n = imin(count, combat ? 3 : 4);
    while (beam_n > 1 && q.bg.sim_steps + beam_n * 154 > a2_cap) --beam_n;
    if (q.bg.sim_steps + beam_n * 154 > DET_CAP_HARD) {
      last_a2_sim = q.bg.sim_steps - a2_start;
      return published;
    }

    Path sec_prefix[MAX_BEAM];
    bool melee_cancel[MAX_BEAM]{};
    bool pref_ok = true;
    for (int rank = 0; rank < beam_n; ++rank) {
      if (emergency_stop(q.bg)) { pref_ok = false; break; }
      const Candidate& c = candidates[top[rank]];
      sec_prefix[rank] = root_path(q, q.second);
      advance_open_det(q, sec_prefix[rank], q.second, c.plan, c.plan.follow, L1, false);
      if (sec_prefix[rank].incomplete) { pref_ok = false; break; }
      melee_cancel[rank] = q.gi.cfg.dash_slash && c.snap4[0].game.dash_moving(c.snap4[0].game.p[q.me]);
    }
    if (!pref_ok) {
      last_a2_sim = q.bg.sim_steps - a2_start;
      return published;
    }

    auto eval_a2_dir = [&](int rank, int d, bool& ok, double& out_score) {
      const Candidate& c = candidates[top[rank]];
      Action follow = c.plan.start.act == A_RECALL ? Action{} :
          (d < 0 ? c.plan.follow : move(q.dirs.d8[d % 8]));
      if (d == 8 && melee_cancel[rank]) {
        const Game& g = c.snap4[0].game;
        follow = attack(c.plan.follow, A_MELEE,
            {g.p[q.opp].x - g.p[q.me].x, g.p[q.opp].y - g.p[q.me].y});
      }
      Path p0 = c.snap4[0], p7 = c.snap4[1], p1 = sec_prefix[rank];
      Plan extension = c.plan;
      if (d >= 0) extension.route_follow = false;
      advance_open_det(q, p0, q.main, extension, follow, H, true);
      advance_open_det(q, p7, W_AGGRO, extension, follow, H, true);
      advance_open_det(q, p1, q.second, extension, follow, H, true);
      if (p0.incomplete || p7.incomplete || p1.incomplete) { ok = false; return; }
      const double base = value(q, p0, q.main);
      double sc = combined(q, p0, p7) + blend * (value(q, p1, q.second) - base) -
          strafe_penalty(q, c.plan.start);
      if (q.pressing && c.plan.route_follow && !p0.events.me_dead && !p7.events.me_dead &&
          (c.plan.start.mx || c.plan.start.my)) sc += 125.0;
      if (c.plan.start.act == A_RECALL && !p0.events.me_dead && !p7.events.me_dead && !p1.events.me_dead) {
        sc += 370.0 * q.mi.prof.recall_wall_bonus;
      }
      if (c.plan.start.act == A_MELEE || c.plan.timed_melee >= 0) {
        if (p0.events.n_block > 0) {
          double adv = 0.0;
          if (!disarm_advantage_open_det(q, p0, adv)) { ok = false; return; }
          sc += adv >= 1500 ? 500.0 * q.mi.prof.parry_disarm_mul : (adv < -500 ? -900.0 : 85.0);
        } else if (!p0.events.opp_dead) sc -= 100.0;
      }
      out_score = sc;
      ok = true;
    };

    // A2 Batch 1 (complete symmetric across all beam_n): keep-heading + 4 cardinal turns + dash-cancel
    static constexpr int B1_DIRS[5] = {-1, 0, 2, 4, 6};
    double b1_score = -1e18;
    Action b1_best = published;
    bool b1_ok = true;
    for (int rank = 0; rank < beam_n && b1_ok; ++rank) {
      const Candidate& c = candidates[top[rank]];
      for (int idx = 0; idx < 5; ++idx) {
        if (c.plan.start.act == A_RECALL && B1_DIRS[idx] >= 0) break;
        if (emergency_stop(q.bg)) { b1_ok = false; break; }
        bool ok = false;
        double sc = -1e18;
        eval_a2_dir(rank, B1_DIRS[idx], ok, sc);
        if (!ok) { b1_ok = false; break; }
        if (sc > b1_score) { b1_score = sc; b1_best = c.plan.start; }
      }
      if (b1_ok && melee_cancel[rank]) {
        if (emergency_stop(q.bg)) { b1_ok = false; break; }
        bool ok = false;
        double sc = -1e18;
        eval_a2_dir(rank, 8, ok, sc);
        if (!ok) { b1_ok = false; break; }
        if (sc > b1_score) { b1_score = sc; b1_best = c.plan.start; }
      }
    }
    if (!b1_ok) {
      last_a2_sim = q.bg.sim_steps - a2_start;
      return published;
    }
    // Publish completed A2 Batch 1 atomically.
    if (b1_score > -1e17) {
      best_score = b1_score;
      published = b1_best;
    }

    // A2 Batch 2 (complete symmetric): 4 diagonal turns across all beam_n when quota permits
    if (q.bg.sim_steps + beam_n * 4 * 30 <= a2_cap && !emergency_stop(q.bg)) {
      static constexpr int B2_DIRS[4] = {1, 3, 5, 7};
      double b2_score = best_score;
      Action b2_best = published;
      bool b2_ok = true;
      for (int rank = 0; rank < beam_n && b2_ok; ++rank) {
        const Candidate& c = candidates[top[rank]];
        if (c.plan.start.act == A_RECALL) continue;
        for (int idx = 0; idx < 4; ++idx) {
          if (emergency_stop(q.bg)) { b2_ok = false; break; }
          bool ok = false;
          double sc = -1e18;
          eval_a2_dir(rank, B2_DIRS[idx], ok, sc);
          if (!ok) { b2_ok = false; break; }
          if (sc > b2_score) { b2_score = sc; b2_best = c.plan.start; }
        }
      }
      if (b2_ok) {
        best_score = b2_score;
        published = b2_best;
      }
    }
    last_a2_sim = q.bg.sim_steps - a2_start;
    return published;
  }

  void search_melee_open_det(Turn& q, Action walk, double& best_score, Action& best) {
    const Config& cf = q.gi.cfg;
    const Game& root = q.pred.world_now[q.main];
    const Player& me = q.o.me(), &op = root.p[q.opp];
    const bool slash = q.o.my_dart().st == D_HAND;
    const i64 reach = slash ? cf.slash_reach : cf.kick_reach;
    const i64 pre = slash ? cf.slash_pre : cf.kick_pre;
    const bool in_dash = cf.dash_slash && root.dash_moving(me);
    const bool dash_start = dash_allowed(q, me, q.root_cell) && cf.dash_slash &&
        q.enemy_dist > reach + cf.run_v;
    if ((!in_dash && me.st != S_FREE) || op.unknown ||
        q.enemy_dist > reach + (dash_start ? cf.dash_t * cf.dash_v : 3 * cf.run_v) ||
        pre >= H || q.bg.sim_steps >= DET_CAP_ATTACK || emergency_stop(q.bg)) return;

    const Vec2 direct{op.x - me.x, op.y - me.y};
    // Dynamic dash-cancel inertia slide & dash_pre windup position from cf.* (zero hardcoded physics).
    i64 dash_slide = 0;
    i64 pre_x = me.x, pre_y = me.y;
    if (dash_start) {
      i64 v = cf.dash_v;
      for (i64 s = 0; s < pre; ++s) {
        v = imax(0LL, v - cf.acc);
        dash_slide += v;
      }
      i64 vx = me.vx, vy = me.vy;
      for (i64 s = 0; s < cf.dash_pre; ++s) {
        i64 ax = -vx, ay = -vy;
        cap_len(ax, ay, cf.acc);
        vx += ax; vy += ay;
        pre_x += vx; pre_y += vy;
      }
    }
    const int dash_windup = static_cast<int>(cf.dash_pre);
    const int max_travel = static_cast<int>(imax(1LL, cf.dash_t - 1));
    const i64 safe_reach = imax(0LL, reach - cf.run_v);

    // Query active bridge axis & forbid_oblique_dash when forced_bridge is active (Sol REVIEW_N3 P1-2).
    bool forbid_oblique = false;
    bool bridge_horiz = false;
    bool have_bridge_axis = false;
    if (dash_start && q.forced_bridge) {
      Vec2 dummy_mv{};
      q.mi.query_bridge_control(q.wave, me.x, me.y, me.vx, me.vy,
          q.goal_x, q.goal_y, dummy_mv, forbid_oblique);
      const i64 margin = CELL + CELL / 3;
      for (const auto& br : q.mi.bridges) {
        if (q.wave > br.valid_until_wave) continue;
        if (br.horizontal) {
          const bool near_span = (me.x >= br.span_lo - margin && me.x <= br.span_hi + margin &&
              iabs(me.y - br.mid_coord) <= (2 * CELL - 100));
          if (!near_span) continue;
          const bool on_br = (me.x >= br.span_lo && me.x <= br.span_hi);
          const bool want = on_br || (me.x < br.span_lo && q.goal_x > br.span_lo + CELL) ||
              (me.x > br.span_hi && q.goal_x < br.span_hi - CELL);
          if (want) { bridge_horiz = true; have_bridge_axis = true; break; }
        } else {
          const bool near_span = (me.y >= br.span_lo - margin && me.y <= br.span_hi + margin &&
              iabs(me.x - br.mid_coord) <= (2 * CELL - 100));
          if (!near_span) continue;
          const bool on_br = (me.y >= br.span_lo && me.y <= br.span_hi);
          const bool want = on_br || (me.y < br.span_lo && q.goal_y > br.span_lo + CELL) ||
              (me.y > br.span_hi && q.goal_y < br.span_hi - CELL);
          if (want) { bridge_horiz = false; have_bridge_axis = true; break; }
        }
      }
    }

    // Choose lead intercept tick along future_traj[main] considering enemy motion (Sol REVIEW_N3 P1-1).
    int lead_h = static_cast<int>(pre);
    if (dash_start) {
      lead_h = static_cast<int>(iclamp(cf.dash_pre + max_travel + pre, 1LL,
          static_cast<i64>(OppPredictor::FUTURE_H)));
      for (int tr = 1; tr <= max_travel; ++tr) {
        if (dash_windup + tr >= H) break;
        const int h = static_cast<int>(iclamp(cf.dash_pre + tr + pre, 1LL,
            static_cast<i64>(OppPredictor::FUTURE_H)));
        const OppFuturePoint& pt = q.pred.future_traj[q.main][h];
        const i64 ox = (pt.valid && pt.alive) ? pt.x : op.x;
        const i64 oy = (pt.valid && pt.alive) ? pt.y : op.y;
        if (ilen(ox - pre_x, oy - pre_y) <= tr * cf.dash_v + dash_slide + safe_reach) {
          lead_h = h;
          break;
        }
      }
    }
    const OppFuturePoint& lead_pt = q.pred.future_traj[q.main][lead_h];
    const Vec2 intercept = (lead_pt.valid && lead_pt.alive)
        ? Vec2{lead_pt.x - pre_x, lead_pt.y - pre_y} : direct;
    const i64 angle = iatan2(intercept.y, intercept.x);
    Vec2 aims[4]{};
    if (dash_start) {
      aims[0] = intercept;
      aims[1] = direct;
      aims[2] = {Game::icos_face(angle + 1400), Game::isin_face(angle + 1400)};
      aims[3] = {Game::icos_face(angle - 1400), Game::isin_face(angle - 1400)};
    } else {
      aims[0] = direct;
      aims[1] = intercept;
      aims[2] = {Game::icos_face(angle + 2600), Game::isin_face(angle + 2600)};
      aims[3] = {Game::icos_face(angle - 2600), Game::isin_face(angle - 2600)};
    }
    const int max_k = (dash_start && q.forced_bridge) ? 2 : 4;
    const double* w = q.pred.world_w[q.pred.cur_ctx];
    const Dart& md = q.o.my_dart();
    const bool real_dart = dart_flying(root.d[q.opp].st);
    const Action walking = move({walk.mx, walk.my});
    double batch_score = best_score;
    Action batch_best = best;
    bool batch_ok = true;
    Vec2 seen_dir[4]{};
    int seen_travel[4]{};
    int seen_n = 0;
    for (int k = 0; k < max_k; ++k) {
      if (emergency_stop(q.bg)) { batch_ok = false; break; }
      Vec2 dir = norm_move(aims[k].x, aims[k].y, UNIT);
      const bool dash = dash_start;
      Plan plan{attack(walking, A_MELEE, dir), walking, -1};
      int chosen_travel = -1;
      if (dash) {
        // Strict bridge-axis projection: zero lateral component on forced_bridge (Sol REVIEW_N3 P1-2).
        if (q.forced_bridge) {
          if (!have_bridge_axis) {
            if (forbid_oblique) continue;
          } else if (bridge_horiz) {
            if (aims[k].x == 0) continue;
            dir = Vec2{aims[k].x > 0 ? UNIT : -UNIT, 0};
          } else {
            if (aims[k].y == 0) continue;
            dir = Vec2{0, aims[k].y > 0 ? UNIT : -UNIT};
          }
        }
        // Per-direction trajectory-aware dash cancel timing (Sol REVIEW_N3 P1-1).
        int best_tr = 1;
        i64 best_dist = (1LL << 60);
        bool hit_safe = false;
        for (int tr = 1; tr <= max_travel; ++tr) {
          if (dash_windup + tr >= H) break;
          const i64 move_dist = tr * cf.dash_v + dash_slide;
          const i64 mx_imp = pre_x + rdiv(dir.x * move_dist, UNIT);
          const i64 my_imp = pre_y + rdiv(dir.y * move_dist, UNIT);
          const int h = static_cast<int>(iclamp(cf.dash_pre + tr + pre, 1LL,
              static_cast<i64>(OppPredictor::FUTURE_H)));
          const OppFuturePoint& pt = q.pred.future_traj[q.main][h];
          const i64 ox = (pt.valid && pt.alive) ? pt.x : op.x;
          const i64 oy = (pt.valid && pt.alive) ? pt.y : op.y;
          const i64 d_imp = ilen(ox - mx_imp, oy - my_imp);
          if (d_imp <= safe_reach) {
            best_tr = tr;
            hit_safe = true;
            break;
          }
          if (!hit_safe && d_imp < best_dist) {
            best_dist = d_imp;
            best_tr = tr;
          }
        }
        chosen_travel = best_tr;
        bool dup = false;
        for (int s = 0; s < seen_n; ++s) {
          if (seen_dir[s].x == dir.x && seen_dir[s].y == dir.y && seen_travel[s] == chosen_travel) {
            dup = true;
            break;
          }
        }
        if (dup) continue;
        seen_dir[seen_n] = dir;
        seen_travel[seen_n] = chosen_travel;
        ++seen_n;

        plan.start = attack(move(dir), A_DASH, dir);
        if (!can_land_dash(q, plan.start)) continue;
        plan.timed_melee = dash_windup + chosen_travel;
        plan.dash_cancel = true;
        if (plan.timed_melee >= H || chosen_travel >= cf.dash_t) continue;
      }
      const int settle = static_cast<int>(imin(32LL, (dash ? plan.timed_melee : 0) +
          pre + (slash ? cf.slash_post : cf.kick_post)));
      const int horizon = imax(H, settle);
      double kill = 0.0, pit = 0.0, combo = 0.0, interrupt = 0.0, score = 0.0;
      bool unsafe = false, complete = true;
      for (int model = 0; model < W_PROB_N; ++model) {
        Path p = root_path(q, model);
        advance_open_det(q, p, model, plan, walking, horizon, true, false, !slash);
        if (p.incomplete) { complete = false; break; }
        unsafe = unsafe || p.events.me_dead;
        const bool won = p.events.opp_dead && !p.events.me_dead;
        if (won) kill += w[model];
        if (won && p.kick_started && p.game.p[q.opp].cause == K_FALL &&
            p.game.p[q.opp].killer == q.me) pit += w[model];
        if (won && p.kick_started && p.hit && (md.st == D_BACK || md.st == D_CALL)) combo += w[model];
        if (p.kick_interrupt && !p.events.me_dead) interrupt += w[model];
        score += w[model] * value(q, p, model);
      }
      if (!complete) { batch_ok = false; break; }
      const bool legal = slash ? (kill >= (dash || in_dash ? 0.58 : 0.48)) :
          (pit >= 0.32 || combo >= 0.32 || (!real_dart && interrupt >= 0.48));
      if (!legal || ((dash || in_dash) && unsafe)) continue;
      Path threat = root_path(q, W_AGGRO);
      advance_open_det(q, threat, W_AGGRO, plan, walking, horizon, true, false, !slash);
      if (threat.incomplete) { batch_ok = false; break; }
      if (threat.events.me_dead && (dash || in_dash)) continue;
      score += q.pred.w_aggro * (threat.events.me_dead ? value(q, threat, W_AGGRO) : 0.0);
      score += pit * 650.0 * q.mi.prof.kick_pit_bonus_mul + 180.0 * interrupt;
      if (score > batch_score) {
        batch_score = score;
        batch_best = plan.start;
      }
    }
    if (batch_ok && batch_score > best_score) {
      best_score = batch_score;
      best = batch_best;
    }
  }

  static int compute_return_horizon(const Config& cf) {
    Dart d{};
    d.st = D_OUT;
    d.left = cf.range;
    d.age = 0;
    int steps = static_cast<int>(cf.throw_pre);
    while (d.left > 0 && steps < THROW_RET_MAX_H) {
      d.left -= imin(dart_step_len(cf, d), d.left);
      ++d.age;
      ++steps;
    }
    d.st = D_BACK;
    d.age = 0;
    i64 dist = cf.range;
    while (dist > cf.catch_r && steps < THROW_RET_MAX_H) {
      dist -= dart_step_len(cf, d);
      ++d.age;
      ++steps;
    }
    return iclamp(steps + 1, THROW_H + 2, THROW_RET_MAX_H);
  }

  void search_throw_open_det(Turn& q, Action walk, double& best_score, Action& best) {
    const Config& cf = q.gi.cfg;
    const Game& root = q.pred.world_now[q.main];
    const Player& me = q.o.me(), &op = root.p[q.opp];
    const bool locked = op.st != S_FREE && !root.dash_moving(op);
    const bool unarmed = root.d[q.opp].st != D_HAND;
    const double gate = locked ? 0.30 :
        (unarmed ? 0.34 : fclamp(0.46 + 0.16 * (0.50 - q.pred.predictability), 0.38, 0.58));
    const double* weights = q.pred.world_w[q.pred.cur_ctx];
    if (me.st != S_FREE || q.o.my_dart().st != D_HAND || cf.throw_pre >= THROW_H ||
        op.unknown || q.enemy_dist > cf.range + 2 * cf.run_v ||
        q.bg.sim_steps >= DET_CAP_ATTACK || emergency_stop(q.bg)) return;
    ++diag_open_throw_turns;

    const Vec2 toward = norm_move(op.x - me.x, op.y - me.y, UNIT);
    Action base_walk = move({walk.mx, walk.my});
    if (q.forced_bridge) base_walk = move(q.guide);
    const Action variants[3] = {base_walk, move(toward), move({-toward.x, -toward.y})};
    const int variant_count = q.enemy_dist >= 3000 && q.enemy_dist <= 4800 && !q.forced_bridge ? 3 : 1;
    Aim list[24]{};
    int n = 0;
    auto add = [&](i64 angle, const Action& movement, Vec2 origin) {
      for (int i = 0; i < n; ++i) {
        if (list[i].angle == angle && list[i].move.mx == movement.mx && list[i].move.my == movement.my) return;
      }
      if (n == 24) return;
      Aim a{angle, movement, 0.0};
      a.rank = analytical_cover(q, a, origin);
      list[n++] = a;
    };
    i64 fan[16]{};
    const Vec2 base = predicted_throw_origin(q, base_walk);
    const int fan_n = build_aim_fan(q, base, fan);
    for (int i = 0; i < fan_n; ++i) add(fan[i], base_walk, base);
    for (int v = 1; v < variant_count; ++v) {
      const Vec2 origin = predicted_throw_origin(q, variants[v]);
      i64 variant_fan[16]{};
      const int dims = build_aim_fan(q, origin, variant_fan);
      for (int i = 0; i < dims && i < 4; ++i) add(variant_fan[i], variants[v], origin);
    }
    const int eval_limit = imin(n, 10);
    for (int i = 0; i < eval_limit; ++i) {
      int jbest = i;
      for (int j = i + 1; j < n; ++j) if (list[j].rank > list[jbest].rank) jbest = j;
      std::swap(list[i], list[jbest]);
    }

    // Independent Return/Finisher Nomination Pool (Audit §5):
    // Nominates pure return-arc / pillar-wrap throws independently of outbound ranking.
    // Precomputes the 3 body paths + opponent trajectories + outbound flight step count once (<0.08 ms).
    const int max_ret_h = compute_return_horizon(cf);
    Aim ret_pool[24]{};
    int ret_hit_h[24]{};
    int ret_n = 0;
    if (!q.forced_bridge) {
      const Map& map0 = *q.mi.wave_maps[q.wave];
      int out_steps = 0;
      {
        Dart d{};
        d.st = D_OUT;
        d.left = cf.range;
        d.age = 0;
        while (d.left > 0 && out_steps < THROW_RET_MAX_H) {
          d.left -= imin(dart_step_len(cf, d), d.left);
          ++d.age;
          ++out_steps;
        }
      }
      const int turn_h = static_cast<int>(cf.throw_pre) + out_steps;
      if (turn_h < max_ret_h) {
        i64 opx[W_PROB_N][THROW_RET_MAX_H + 1]{};
        i64 opy[W_PROB_N][THROW_RET_MAX_H + 1]{};
        bool op_ok[W_PROB_N]{};
        for (int w = 0; w < W_PROB_N; ++w) {
          int lh = -1;
          for (int h = 0; h <= OppPredictor::FUTURE_H; ++h) {
            if (q.pred.future_traj[w][h].valid && q.pred.future_traj[w][h].alive) lh = h;
          }
          if (lh < 0) continue;
          op_ok[w] = true;
          const OppFuturePoint& last = q.pred.future_traj[w][lh];
          for (int h = turn_h; h <= max_ret_h; ++h) {
            if (h <= lh && q.pred.future_traj[w][h].valid && q.pred.future_traj[w][h].alive) {
              opx[w][h] = q.pred.future_traj[w][h].x;
              opy[w][h] = q.pred.future_traj[w][h].y;
            } else {
              const i64 ex = h - lh;
              opx[w][h] = iclamp(last.x + last.vx * ex, CELL, q.mi.nx * CELL - CELL);
              opy[w][h] = iclamp(last.y + last.vy * ex, CELL, q.mi.ny * CELL - CELL);
            }
          }
        }
        const Action perp_l = move({-toward.y, toward.x});
        const Action perp_r = move({toward.y, -toward.x});
        const Action ret_mvs[3] = {base_walk, perp_l, perp_r};
        const Vec2 ret_origs[3] = {base, predicted_throw_origin(q, perp_l), predicted_throw_origin(q, perp_r)};
        i64 bmx[3][THROW_RET_MAX_H + 1]{};
        i64 bmy[3][THROW_RET_MAX_H + 1]{};
        bool bm_ok[3] = {true, true, true};
        const i64 slow_spd = cf.run_v * cf.throw_move / 100;
        const i64 lock_steps = cf.throw_pre + cf.throw_post;
        for (int m = 0; m < 3; ++m) {
          i64 mx = me.x, my = me.y, mvx = me.vx, mvy = me.vy;
          for (int h = 0; h < max_ret_h; ++h) {
            const i64 spd_me = h < lock_steps ? slow_spd : cf.run_v;
            const Vec2 tgt = norm_move(ret_mvs[m].mx, ret_mvs[m].my, spd_me);
            i64 dvx = tgt.x - mvx, dvy = tgt.y - mvy;
            cap_len(dvx, dvy, cf.acc);
            mvx += dvx; mvy += dvy;
            move_body(map0, cf.body_r, mx, my, mvx, mvy);
            if (cell_of_point(cf, map0, mx, my, q.o.t + h) == C_PIT) { bm_ok[m] = false; break; }
            bmx[m][h] = mx;
            bmy[m][h] = my;
          }
        }
        const i64 hit_r = cf.body_r + cf.dart_r;
        const i64 direct_ang = iatan2(op.y - base.y, op.x - base.x);
        auto add_ret = [&](i64 angle, int midx) {
          if (!bm_ok[midx] || ret_n == 24) return;
          angle = norm_angle(angle);
          const Action& mv = ret_mvs[midx];
          for (int i = 0; i < ret_n; ++i) {
            const i64 da = iabs(angle - ret_pool[i].angle);
            if (imin(da, FULL - da) < 350 && ret_pool[i].move.mx == mv.mx && ret_pool[i].move.my == mv.my) return;
          }
          const Vec2 orig = ret_origs[midx];
          const Vec2 unit{Game::icos_face(angle), Game::isin_face(angle)};
          const i64 apex_x = orig.x + rdiv(unit.x * cf.range, UNIT);
          const i64 apex_y = orig.y + rdiv(unit.y * cf.range, UNIT);
          i64 hx = 0, hy = 0;
          if (seg_wall(map0, orig.x, orig.y, apex_x, apex_y, hx, hy)) return;
          Dart d{};
          d.st = D_BACK;
          d.age = 0;
          i64 dx = apex_x, dy = apex_y;
          bool hit_w[W_PROB_N]{};
          double rr = 0.0;
          int hit_h = THROW_H;
          for (int h = turn_h; h < max_ret_h; ++h) {
            const i64 dspd = dart_step_len(cf, d);
            i64 ex = dx, ey = dy;
            bool caught = false, wall = false;
            const i64 mx = bmx[midx][h], my = bmy[midx][h];
            if (dspd > 0) {
              const i64 gx = mx - dx, gy = my - dy;
              const i64 gl = ilen(gx, gy);
              if (gl <= dspd) { ex = mx; ey = my; caught = true; }
              else { ex = dx + rdiv(gx * dspd, gl); ey = dy + rdiv(gy * dspd, gl); }
              wall = seg_wall(map0, dx, dy, ex, ey, hx, hy);
              if (wall) { ex = hx; ey = hy; caught = false; }
            }
            for (int w = 0; w < W_PROB_N; ++w) {
              if (!op_ok[w] || hit_w[w]) continue;
              if (seg_near_origin(dx - opx[w][h], dy - opy[w][h], ex - opx[w][h + 1], ey - opy[w][h + 1], hit_r)) {
                hit_w[w] = true;
                rr += weights[w];
                hit_h = imax(hit_h, h + 1);
              }
            }
            if (wall) break;
            dx = ex; dy = ey;
            ++d.age;
            if (dspd > 0 && (caught || ilen(mx - dx, my - dy) <= cf.catch_r)) break;
          }
          if (rr < 0.25) return;
          ret_hit_h[ret_n] = hit_h;
          ret_pool[ret_n++] = Aim{angle, mv, rr};
        };
        // Opposite-side curved sweeps (+off CCW with perp_r CW, -off CW with perp_l CCW) + base_walk.
        static constexpr i64 kRetOffsets[7] = {450, 900, 1500, 2200, 3000, 3900, 4800};
        add_ret(direct_ang, 0);
        add_ret(direct_ang, 1);
        add_ret(direct_ang, 2);
        for (i64 off : kRetOffsets) {
          add_ret(direct_ang + off, 2);
          add_ret(direct_ang - off, 1);
          add_ret(direct_ang + off, 0);
          add_ret(direct_ang - off, 0);
        }
        const int ret_sort = imin(ret_n, RET_NOM_MAX);
        for (int i = 0; i < ret_sort; ++i) {
          int jbest = i;
          for (int j = i + 1; j < ret_n; ++j) if (ret_pool[j].rank > ret_pool[jbest].rank) jbest = j;
          std::swap(ret_pool[i], ret_pool[jbest]);
          std::swap(ret_hit_h[i], ret_hit_h[jbest]);
        }
        if (ret_n > RET_NOM_MAX) ret_n = RET_NOM_MAX;
      }
    }
    diag_ret_gen += ret_n;

    bool ret_won = false;
    auto eval_one_world = [&](int w, const Plan& plan, const Action& mv, int horizon,
        double& w_hit, double& w_drop, double& w_died, double& w_util) -> bool {
      Path path = root_path(q, w);
      advance_open_det(q, path, w, plan, mv, horizon, true);
      if (path.incomplete) return false;
      const double block_p = path.p_parry;
      double hit = path.hit && !path.events.me_dead;
      double dropped = path.wall_drop;
      double died = path.events.me_dead ? 1.0 : 0.0;
      double utility = score_throw_world(q, path, w);
      if (block_p > 0.0) {
        Path evade = root_path(q, w);
        advance_open_det(q, evade, w, plan, mv, horizon, true, true);
        if (evade.incomplete) return false;
        const double no_block = 1.0 - block_p;
        hit = block_p * hit + no_block * (evade.hit && !evade.events.me_dead);
        dropped = block_p * dropped + no_block * evade.wall_drop;
        died = block_p * died + no_block * (evade.events.me_dead ? 1.0 : 0.0);
        utility = block_p * utility + no_block * score_throw_world(q, evade, w);
      }
      w_hit = hit; w_drop = dropped; w_died = died; w_util = utility;
      return true;
    };

    auto eval_throw_aim = [&](const Aim& a, int horizon, bool is_ret_nom,
        double& out_score, Action& out_act, bool& out_legal) -> bool {
      out_legal = false;
      const Vec2 direction{Game::icos_face(a.angle), Game::isin_face(a.angle)};
      const Plan plan{attack(a.move, A_THROW, direction), a.move, -1};
      double cover = 0.0, score = 0.0, wall = 0.0, unsafe_prob = 0.0;
      const int saved_cap_hard = q.bg.cap_hard;
      if (is_ret_nom) {
        // Bounded completion margin for return-arc evaluation (still strictly guarded by CPU/wall fuse).
        q.bg.cap_hard = DET_CAP_RET_FINISH;
        const int screen_w[2] = {q.main, q.second};
        const int screen_n = (q.second != q.main) ? 2 : 1;
        bool any_hit = false;
        for (int s = 0; s < screen_n; ++s) {
          const int w = screen_w[s];
          double wh = 0.0, wd = 0.0, wm = 0.0, wu = 0.0;
          if (!eval_one_world(w, plan, a.move, horizon, wh, wd, wm, wu)) {
            q.bg.cap_hard = saved_cap_hard;
            return false;
          }
          if (wd > 0.01) { q.bg.cap_hard = saved_cap_hard; return true; }
          if (wh > 0.05) any_hit = true;
          cover += weights[w] * wh;
          wall += weights[w] * wd;
          unsafe_prob += weights[w] * wm;
          score += weights[w] * wu;
        }
        if (!any_hit) { q.bg.cap_hard = saved_cap_hard; return true; }
        for (int w = 0; w < W_PROB_N; ++w) {
          if (w == q.main || w == q.second) continue;
          double wh = 0.0, wd = 0.0, wm = 0.0, wu = 0.0;
          if (!eval_one_world(w, plan, a.move, horizon, wh, wd, wm, wu)) {
            q.bg.cap_hard = saved_cap_hard;
            return false;
          }
          cover += weights[w] * wh;
          wall += weights[w] * wd;
          unsafe_prob += weights[w] * wm;
          score += weights[w] * wu;
        }
        const double ret_gate = locked ? 0.30 : (unarmed ? 0.34 : 0.38);
        if (wall > 0.01 || cover < ret_gate || unsafe_prob >= 0.15) {
          q.bg.cap_hard = saved_cap_hard;
          return true;
        }
      } else {
        for (int w = 0; w < W_PROB_N; ++w) {
          double wh = 0.0, wd = 0.0, wm = 0.0, wu = 0.0;
          if (!eval_one_world(w, plan, a.move, horizon, wh, wd, wm, wu)) return false;
          cover += weights[w] * wh;
          wall += weights[w] * wd;
          unsafe_prob += weights[w] * wm;
          score += weights[w] * wu;
        }
        if (cover < (wall >= 0.10 ? 0.72 : gate)) return true;
      }
      Path threat = root_path(q, W_AGGRO);
      advance_open_det(q, threat, W_AGGRO, plan, a.move, horizon, true);
      q.bg.cap_hard = saved_cap_hard;
      if (threat.incomplete) return false;
      if (is_ret_nom && threat.events.me_dead) return true;
      if (threat.events.me_dead) score += q.pred.w_aggro * value(q, threat, W_AGGRO);
      out_score = score;
      out_act = plan.start;
      out_legal = true;
      return true;
    };

    auto run_return_nom_batches = [&]() {
      if (best_score > 50000.0) return; // near-certain fast outbound kill already locked
      const int limit_r = (q.bg.sim_steps >= DET_CAP_ATTACK) ? 1 : ret_n;
      for (int r = 0; r < limit_r; ++r) {
        if (q.bg.hard_stop() || q.bg.elapsed_cpu_100ns() >= q.bg.cpu_soft_100ns) break;
        const int need_h = iclamp(ret_hit_h[r] + 2, THROW_H + 2, max_ret_h);
        if (q.bg.sim_steps + 2 * need_h + 12 > DET_CAP_RET_FINISH) break;
        double r_score = -1e18;
        Action r_act{};
        bool r_legal = false;
        if (!eval_throw_aim(ret_pool[r], need_h, true, r_score, r_act, r_legal)) break;
        ++diag_ret_done;
        if (r_legal && r_score > best_score) {
          best_score = r_score;
          best = r_act;
          ret_won = true;
        }
      }
    };

    // If outbound has no direct LOS/cover (e.g. pillar occlusion), run independent return nomination first.
    const bool outbound_blocked = (eval_limit == 0 || list[0].rank <= 0.05);
    bool ret_ran = false;
    if (outbound_blocked && ret_n > 0) {
      run_return_nom_batches();
      ret_ran = true;
    }

    // Atomic complete batches of DET_THROW_BATCH outbound aims (preserving Batch 0 intact vs n1d);
    // run independent return nomination right after Outbound Batch 0 if no near-certain outbound kill was locked.
    for (int b_start = 0; b_start < eval_limit; b_start += DET_THROW_BATCH) {
      if (emergency_stop(q.bg)) break;
      if (b_start == 0 ? q.bg.sim_steps >= DET_CAP_ATTACK
                       : q.bg.sim_steps + 320 > DET_CAP_HARD) break;
      const int b_end = imin(eval_limit, b_start + DET_THROW_BATCH);
      double batch_score = best_score;
      Action batch_best = best;
      bool batch_ok = true;
      bool batch_improved = false;
      for (int i = b_start; i < b_end; ++i) {
        if (emergency_stop(q.bg)) { batch_ok = false; break; }
        double c_score = -1e18;
        Action c_act{};
        bool c_legal = false;
        if (!eval_throw_aim(list[i], THROW_H, false, c_score, c_act, c_legal)) {
          batch_ok = false;
          break;
        }
        if (c_legal && c_score > batch_score) {
          batch_score = c_score;
          batch_best = c_act;
          batch_improved = true;
        }
      }
      if (!batch_ok) break;
      if (batch_improved && batch_score > best_score) {
        best_score = batch_score;
        best = batch_best;
        ret_won = false;
      }
      if (!ret_ran && ret_n > 0) {
        run_return_nom_batches();
        ret_ran = true;
      }
    }
    if (!ret_ran && ret_n > 0) run_return_nom_batches();
    if (ret_won) ++diag_ret_picked;
  }

  Action search(const GameInfo& gi, const MapIntel& mi, const DirTables& dirs,
      const SelfHistory& hist, const SideChannel& sc, const OppPredictor& pred,
      const Obs& o, BudgetGuard& bg) {
    return run_search(gi, mi, dirs, o, pred, sc, hist.last_my_throw_issue_t, bg);
  }

  Action search_best_action(const GameInfo& gi, const MapIntel& mi, const Obs& o,
      const OppPredictor& pred, const SideChannel& sc, BudgetGuard& bg) {
    DirTables dirs;
    dirs.init();
    return run_search(gi, mi, dirs, o, pred, sc, pred.cached_my_throw_issue_t, bg);
  }

  Action run_search(const GameInfo& gi, const MapIntel& mi, const DirTables& dirs,
      const Obs& o, const OppPredictor& pred, const SideChannel& sc, i64 throw_issue, BudgetGuard& bg) {
    const int opp = 1 - gi.seat;
    Turn q{gi, mi, dirs, pred, o, bg, gi.seat, opp, mi.fallen_waves_at(gi.cfg, o.t),
        pred.top_w1, pred.top_w2, throw_issue, mi.perm_cx, mi.perm_cy,
        RolloutEvaluator::cell_id(mi, o.me().x, o.me().y),
        distance(o.me(), pred.world_now[pred.top_w1].p[opp])};
    if (o.t == 0) {
      strafe_dir_x = strafe_dir_y = strafe_hold_left = 0;
      recall_active = false;
      recall_start_t = -1;
      diag_open_throw_turns = diag_ret_gen = diag_ret_done = diag_ret_picked = 0;
    }
    last_a1_sim = last_a2_sim = last_melee_sim = last_throw_sim = 0;
    // Entry-point protection dispatch (Audit Step 2 + Sol P1-1/P2-5):
    // ruins, icefloes, MAP_UNKNOWN (whole match) and any map in_endgame execute verbatim v0.6 path.
    const i64 root_dep = deadline(q, q.root_cell, o.me());
    const bool root_urgent = root_dep < 0 || root_dep - o.t < 45;
    q.in_endgame = (q.wave >= 1) || (o.t >= gi.cfg.col_start - gi.cfg.col_warn) || root_urgent;
    q.protected_v06 = is_protected_frame(gi, mi, o);
    if (!q.protected_v06) configure_open_det_budget(gi.step_ms, q.bg);

    const Action fallback = navigation(q);
    prepare_phantoms(q);
    double score = -1e18;
    Action best = q.protected_v06
        ? movement_search(q, fallback, score)
        : movement_search_open_det(q, fallback, score);
    if (recall_policy(q, true) && !sc.pushed &&
        (q.protected_v06 ? !q.bg.soft_stop() : !emergency_stop(q.bg))) {
      Path held = root_path(q, W_AGGRO);
      const Plan stationary{};
      if (q.protected_v06) advance(q, held, W_AGGRO, stationary, Action{}, H, true);
      else advance_open_det(q, held, W_AGGRO, stationary, Action{}, H, true);
      if (!held.incomplete && !held.events.me_dead && held.game.p[q.me].st != S_STUN &&
          held.danger < 125.0) {
        best = Action{};
        remember(q, best);
        return best;
      }
    }
    const Action walk = best;
    const int melee_start = bg.sim_steps;
    if (q.protected_v06) search_melee(q, walk, score, best);
    else search_melee_open_det(q, walk, score, best);
    last_melee_sim = bg.sim_steps - melee_start;
    const int throw_start = bg.sim_steps;
    if (q.protected_v06) search_throw(q, walk, score, best);
    else search_throw_open_det(q, walk, score, best);
    last_throw_sim = bg.sim_steps - throw_start;
    remember(q, best);
    return best;
  }
};

using TacticalSearch = SearchController;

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
#ifdef LOCAL_DIAG
  int diag_seat = 0;
  i64 diag_turns = 0;
  i64 diag_sum_sim = 0;
  i64 diag_t0_100ns = 0;
  i64 diag_post0_sum_100ns = 0;
  i64 diag_post0_max_100ns = 0;
  i64 diag_max_world_spread_mm = 0;
#endif

  void init(const GameInfo& gi) {
    dirs.init();
    mi.build(gi, dirs);
    searcher.init(mi);
    hist.clear();
    pred.init(gi);
    max_step_100ns = 0;
    max_sim_steps = 0;
#ifdef LOCAL_DIAG
    diag_seat = gi.seat;
    diag_turns = 0;
    diag_sum_sim = 0;
    diag_t0_100ns = 0;
    diag_post0_sum_100ns = 0;
    diag_post0_max_100ns = 0;
    diag_max_world_spread_mm = 0;
#endif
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

    // Pre-M4 budget dispatch (Sol P1-1): open-map frames apply deterministic quota & 6.2/6.5 ms
    // emergency fuse BEFORE M4 bridging/rollout/phantoms so the old 4.5 ms v0.6 soft limit never
    // truncates open-map perception worlds.
    if (!TacticalSearch::is_protected_frame(gi, mi, o)) {
      TacticalSearch::configure_open_det_budget(gi.step_ms, bg);
    }

    // Sync throw onset & extract zero-delay side channels (M3)
    hist.sync_observed_throw_onset(o, cf);
    const SideChannel sc = detect_side_channels(gi, mi, hist, o, bg);

    // Bridge opponent worlds to current tick t (M4)
    pred.step_update(gi, mi, dirs, hist, sc, o, bg);
#ifdef STEP6_DIAG
    const int perception_steps = bg.sim_steps;
#endif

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
#ifdef STEP6_DIAG
    std::cerr << "S6 " << o.t << ' ' << perception_steps << ' ' << bg.sim_steps << ' '
              << elapsed / 10 << ' ' << chosen.act << ' '
              << searcher.last_a1_sim << ' ' << searcher.last_a2_sim << ' '
              << searcher.last_melee_sim << ' ' << searcher.last_throw_sim << ' '
              << searcher.diag_open_throw_turns << ' ' << searcher.diag_ret_gen << ' '
              << searcher.diag_ret_done << ' ' << searcher.diag_ret_picked << '\n';
#endif

#ifdef LOCAL_DIAG
    ++diag_turns;
    diag_sum_sim += bg.sim_steps;
    if (o.t == 0) {
      diag_t0_100ns = elapsed;
    } else {
      diag_post0_sum_100ns += elapsed;
      if (elapsed > diag_post0_max_100ns) diag_post0_max_100ns = elapsed;
    }
    if (opp >= 0 && opp < gi.n && o.p[opp].alive) {
      for (int a = 0; a < W_COUNT; ++a) {
        for (int b = a + 1; b < W_COUNT; ++b) {
          const i64 sp = ilen(pred.world_now[a].p[opp].x - pred.world_now[b].p[opp].x,
                              pred.world_now[a].p[opp].y - pred.world_now[b].p[opp].y);
          if (sp > diag_max_world_spread_mm) diag_max_world_spread_mm = sp;
        }
      }
    }
    if (o.t % 25 == 24) {
      const i64 post_turns = imax(1LL, diag_turns - 1);
      std::cerr << "[DIAG] map=" << static_cast<int>(mi.kind)
                << " seat=" << gi.seat << " t=" << o.t
                << " sim_now=" << bg.sim_steps
                << " avg_sim=" << (diag_sum_sim / diag_turns)
                << " max_sim=" << max_sim_steps
                << " bridge_sim=" << pred.last_bridge_sim_steps
                << " fwd_sim=" << pred.last_forward_sim_steps
                << " avg_us=" << ((diag_post0_sum_100ns / post_turns) / 10)
                << " max_us=" << (diag_post0_max_100ns / 10)
                << " spread_mm=" << diag_max_world_spread_mm
                << " top_w=" << pred.top_w1 << ":" << pred.world_w[pred.cur_ctx][pred.top_w1]
                << std::endl;
    }
#endif
    return chosen;
  }
};

} // namespace bm

DART_MAIN(bm::BoomerangBot)
