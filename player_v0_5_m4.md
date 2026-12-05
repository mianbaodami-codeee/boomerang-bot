# Boomerang 1v1 Bot — Step 5 交付说明（`v0.5-m4`：M4 `OppPredictor` 完整实现）

- **版本号**：`v0.5-m4`
- **基线起点**：`mianbaodami-codeee/boomerang-bot` 仓库 `main` 分支干净底座（commit `f733de5`，`v0.4-base-cpp`）。上一轮因配额中断遗留的未完成草稿已按教练指令彻底弃用。
- **冻结与范围核验**：
  - **M1–M3 严格零改动冻结**：经逐字节比对（`41,046` 字符），M1（`BudgetGuard` / `DirTables` / `sanitize_action`）、M2（`MapProfile` / `MapIntel`）、M3（`SelfHistory` / `detect_side_channels`）与 `v0.4` 完全逐字节一致（零 bug 无需破冰修改）。
  - **M5–M6 基线桩严格零改动冻结**：经逐字节比对（`6,989` 字符），`[SOL_CONTINUATION_POINT #2]` 处的 M5/M6 基线桩保持原样不动，留待第 6 步升级。
  - **源码规模**：`3,339` 行 / `124,603` 字节（占线上 `262,144` 字符上限的 `47.5%`，为第 6 步 M5/M6 预留充足空间）。

---

## 1. 相对 `v0.4-base-cpp` 的核心改动清单

1. **真实 8 世界独立延迟桥接（彻底移除 `v0.4` 单世界拷贝桩）**
   - 废除 `v0.4` 中只算 1 条惯性轨迹再 `world_now[0..7] = base_now` 复制 8 份的桩逻辑。
   - 对 `W0..W7`（`W_INERTIA`, `W_APPROACH`, `W_KITE`, `W_STRAFE_L`, `W_STRAFE_R`, `W_BRAKE`, `W_SAFE`, `W_AGGRO`）共 8 个平行世界，各自从 `t_obs = max(0, o.t - cf.delay)` 独立调用 `dart::Game::step` 推进至 `o.t`（常规帧 `8 × 4 = 32` 次真实引擎步进），我方输入历史真实动作 `hist.at(s)->sent`，对手输入各世界独立策略 `opp_policy(m, ...)`，桥接完成后用实时 `o.me()` / `o.my_dart()` 覆写我方状态，并统一绑定预烘焙 `wave_maps`（零堆分配）。
   - **1v1 存活一致性剪枝（新增零延迟不变量）**：在 `M_DUEL` 模式下，裁判在 `o.t` 调用 `decide(o)` 意味着对手在 `[t_obs .. o.t - 1]` 期间数学上 100% 未阵亡；若某假设世界桥接后 `p[opp].alive == 0`（说明对手在真实盲窗中必然做了规避或格挡），自动将该被证伪世界当回合权重下调 `0.05×` 并从最高权重存活世界回填状态，防止下游误判“对手已死”而放弃走位防御。
   - **M3 零延迟侧信道全世界融合**：`sc.pushed` 实时覆写对手推挤反演坐标并坍缩草丛网格；`sc.dart_parried_now` 强制置对手为 `S_SLASHED (timer = cf.slash_post)` + `D_HAND`；`sc.dart_clashed_now` 强制置敌镖为 `D_GROUND (sc.drop_x, sc.drop_y)`。

2. **真实 8 世界 16 步前向轨迹预推演 + 空手 13 步召回安全性探针**
   - 桥接至 `o.t` 后，继续对 `W0..W7` 全部 8 个世界独立调用 `dart::Game::step` 向前推演 `FUTURE_H = 16` 步（`8 × 16 = 128` 次真实引擎步进），产出精确时空轨迹表 `future_traj[W_COUNT][FUTURE_H + 1]`，同时服务于：① `2 * delay`（8 步）双时域在线似然校准；② 第 6 步 Stage B 解析出镖扇面时空交点求解；③ 盲窗幻影镖在未来帧的精确发射起点查询。
   - 当我方空手且镖在地面（`md.st == D_GROUND && cf.recall != 0`）时，额外用 `W_APPROACH / W_AGGRO` 真实推演 `cf.recall_pre + 1`（13 步）原地引导 `S_RECALL`（含对手延迟 `cf.delay + 1` 步感知后开火/突袭反应），生成 `recall_safe_in_w1` 供第 6 步双阈值召回状态机直接读取。

3. **对手单步策略 `opp_policy` / `predict_opp_step`（精确反应延迟门控 + 精确格挡前摇防自杀）**
   - **精确延迟反应门控**：严格执行 `can_perceive_my_dart = allow_react && dart_flying(md.st) && (g.t >= my_throw_issue_t + cf.delay + 1)`，绝不泄漏未达延迟帧的我方出镖信息。
   - **精确 `cf.slash_pre - 1` 格挡前摇仿真**：模拟对手按下 `A_MELEE` 后 `cf.slash_pre - 1` 步内自身减速与我镖飞行；若前摇未完成前我镖已扫掠命中对手（`seg_near_origin`），拒绝自杀式晚挥刀并立即切向垂直弹道安全侧规避（`W_AGGRO` 且 `cd == 0` 时可侧冲规避）。
   - **8 世界差异化意图与防走入坑转向**：`W1` 预计算零分配敌方落镖 BFS 距离场（隔坑时支持 `dash_adj` 跃迁捡镖）并复用窄桥闭环制导；`W6` 沿 `dist_perm_walk` / `dash_adj` 撤往永久安全区；`W7` 在 `dash_v * dash_t + reach` 圈内主动评估落点安全的突进冲刺、冲刺斩打断（`dash_moving`）与免踢帧判定；所有移动意图经 2 步 `move_body` 落坑检测偏转保护。

4. **三语境双时域在线似然校准 + 对手提前量习惯画像（`aim_lead_weights`）**
   - 按 `CTX_ARMED / CTX_FLYING / CTX_GROUND` 独立维护权重，同时核验 4 步（`delay`，`η = 0.22`，尺度 `650mm`）与 8 步（`2*delay`，`η_8 = 0.11`，尺度 `950mm`）历史预测误差，保留 `kPriorFloor = 0.20` 初始先验下界，并在全锁死帧（7 世界最大最小误差差 `< 20mm`）跳过无效更新防稀释；同步维护 `predictability` EMA 与动态 `w_aggro`（基准 `0.35`，贴身突袭圈内上调至 `0.42–0.48`）。
   - 每当观测到对手进入 `S_THROW`，按 `t_opp_issue = t_obs - max(1, cf.throw_pre - timer)` 与 `t_seen = max(0, t_opp_issue - cf.delay)` 精确回查对手当时所见的我方历史帧 `hist.at(t_seen)`（剔除我方当时草丛隐身不可见帧与直瞄/全提前量夹角 `< 4°` 的低信息静止帧），在线校准 `{α = 0.0, 0.5, 1.0}` 权重。

5. **36×24 草丛隐身信念网格 + K≤3 峰值聚类 + 盲窗 `PhantomRay` 包络**
   - 仅在 `t_obs` 真实推进时按 `cf.run_v` 做 `C_GRASS` 形态学膨胀（利用 `Game::can_see` 精确不变量：仅当 `cf.expose <= 0` 时才开启跨坑冲刺入草扩散）；将非草格/已塌格、距 `hist[t_obs].me` `<= cf.see_r` 的草丛格、以及未捡起地面敌镖 `cf.pick_r` 核心区概率严格清零并重归一化。
   - 通过 8 连通分量 + `4` 格（`2.0m`）非极大值抑制（解决 `yinyang` 左半 138 格连通巨型草海单峰退化问题）提取至多 `K = 3` 个 `BeliefParticle` 并按 Voronoi 质量赋权注入 `world_now[0..7]`（置 `unknown = 0, vis = 1`）。
   - 对盲窗 `τ ∈ [t_obs .. o.t + 2]` 内可能出手的持镖可见对手或 `< cf.range + 1500` 草丛持镖粒子，生成 `{直瞄 0.0, 全线性提前量 1.0, 在线学习提前量}` 三束射线，经 `seg_wall` 墙体截断与同帧近共线合并，并提供 `O(1)` 静态查询接口 `OppPredictor::phantom_seg_at_step` 供第 6 步 U5 直接做相对扫掠碰撞评估。

---

## 2. `codex_handoff_v0_3.md`（U4）与 `v0.4` 桩实现差异逐项对齐表

| # | 差异项 | 仓库 `codex_handoff_v0_3.md` (§5 U4) | `v0.4-base-cpp` 桩实现 | `v0.5-m4` 最终对齐方案与理由 |
|---|---|---|---|---|
| 1 | `WorldId` 计数枚举名 | `W_COUNT = 8` | `W_PROB_N = 7, W_TOTAL = 8` | **双保留对齐**：同时定义 `W_PROB_N = 7, W_AGGRO = 7, W_COUNT = 8, W_TOTAL = 8`，完全兼容 U4 规格与既有代码。 |
| 2 | `OppCtx` 计数枚举名 | `CTX_COUNT = 3` | `CTX_N = 3` | **双保留对齐**：同时定义 `CTX_COUNT = 3, CTX_N = 3`。 |
| 3 | 草丛粒子结构体与成员 | `BeliefParticle { x, y, weight }`, `hidden_particles[3]`, `n_hidden` | 缺失（仅有 `bool hidden_armed_threat`） | **向 U4 规格靠拢**：完整实现 `BeliefParticle`（含 `x, y, gx, gy, weight`）、`hidden_particles[3]` 与 `n_hidden`，同时保留派生布尔量 `hidden_armed_threat` 供 U6 `StrafeLock` 快速判读。 |
| 4 | `W7` 独立防御权重字段 | `double w_aggro = 0.35;` | 缺失 | **向 U4 规格靠拢**：显式定义 `double w_aggro = 0.35;`（近身突袭/推挤态动态上调至 `0.42–0.48`）。 |
| 5 | 提前量权重字段名与系数 | `double aim_lead_weights[3]`，对应 `α ∈ {0.0, 0.5, 1.0}` | `aim_w[3] = {0.30, 0.35, 0.35}` | **向 U4 / v0.1 / v0.2 规格靠拢**：统一命名为 `aim_lead_weights[3]`，初始均匀先验 `{0.34, 0.33, 0.33}`，采样系数严格取 `{0.0, 0.5, 1.0}`。 |
| 6 | `PhantomRay` 字段名与容量 | `max_dist`, `release_t`，数组容量 `phantoms[8]` | `wall_limit_mm`, `release_step`，数组容量 `phantoms[24]` | **字段名对齐 U4，容量保留 `MAX_PHANTOMS = 24`**：字段名统一改为 `max_dist` 与 `release_t`；盲窗 `[t-D .. t+2]` 共 7 步 × 3 束射线 = 21 束，容量 `8` 会截断 2/3 威胁包络，`24` 仅占 `1.3 KB` 静态内存且零堆分配。 |
| 7 | `grass_prob` 数组维度 | `float grass_prob[24 * 36]`（写死官方图尺寸） | `float grass_prob[MapIntel::MAXC]`（`80 × 80`） | **保留 `MAXC` 静态上限、按动态 `mi.ncells` 遍历**：6 张官方图上 `mi.ncells = 36 × 24 = 864`，遍历开销与 `24*36` 完全相同，同时遵守“零硬编码地图常数”铁律并兼容最大 `80×80` 自定义测试图。 |
| 8 | 重置接口名 | `void reset(const GameInfo& gi)` | `void init(const GameInfo& gi)` | **双接口对齐**：主实现为 `reset(gi)`，保留内联转发 `init(gi) { reset(gi); }` 以兼容冻结的 M7 `BoomerangBot::init`。 |
| 9 | 每步更新接口签名与 `BudgetGuard` | `update_and_bridge(gi, mi, o, const FrameSelf*, const SideChannelInfo&)`（未传 `BudgetGuard&`） | `step_update(gi, mi, dirs, const SelfHistory&, const SideChannel&, o, BudgetGuard& bg)` | **主实现命名为 `update_and_bridge` 并保留 `step_update` 内联转发，参数复用冻结 M3 类型与 `BudgetGuard& bg`**：M3 已冻结（类型为 `SelfHistory` 与 `SideChannel`），且传入 `BudgetGuard& bg` 是精确计量 M4 `sim_steps` 的必要条件。 |
| 10 | 对手单步策略接口签名 | `predict_opp_step(world_id, g, opp_seat, my_seat, mi, allow_react_to_my_dart)` | `opp_policy(world_id, g, gi, mi, my_throw_issue_t, allow_react)` | **双重载全支持**：在 `OppPredictor` 内部缓存当回合 `cached_cfg` 与 `cached_my_throw_issue_t`，同时提供 U4 精确 6 参数签名 `predict_opp_step(...)` 与显式传参版 `opp_policy(...)`，确保第 6 步无论按哪种签名调用均零摩擦工作。 |

---

## 3. 每步实际 `sim_steps` 消耗、单步耗时实测与预算配比分析

### 3.1 M3 + M4 每步真实 `dart::Game::step` 消耗明细（`delay = 4`）

| 子阶段 | 触发条件 | 每次 `Game::step` 计算方式 | 实测 `sim_steps` / 步 | 说明 |
|---|---|---|---|---|
| M3 `detect_side_channels` | `o.t >= 1` | `1` 局单人参照推演 | `1` | 反演零延迟贴身推挤、格挡、空中拼镖 |
| M4 8 世界独立延迟桥接 | `o.t >= 4`（开局 `o.t = 0..3` 为 `0, 8, 16, 24`） | `8 世界 × 4 步` | `32` | `W0..W7` 各自独立 `Game::step`，实测世界间对手坐标最大分叉达 **`1999 mm`**（理论极值 `2 × 4 × 250 = 2000 mm`），100% 真实异构推演 |
| M4 8 世界前向轨迹推演 | 每步（`opp.alive`） | `8 世界 × 16 步` | `128` | 填满 `future_traj[8][17]`，支撑 8 步双时域在线校准与第 6 步解析出镖扇面 |
| M4 空手召回安全探针 | `my_dart.st == D_GROUND` | `1 世界 × (recall_pre + 1)` | `+13`（按需） | 实测 `W_APPROACH / W_AGGRO` 13 步反应打断风险 |
| **当前 `v0.5-m4` 单步合计** | 常规持镖帧 / 空手落镖帧 | — | **`161` 步 / `174` 步** | 较 `v0.4` 基线桩（`5` 步）提升 **32×** 真实引擎推演量 |

### 3.2 为什么 M4 控制在 `161–174` 步而非单模块吃满 `8500` 步？

核查已冻结的 M1 `BudgetGuard`（`player.cpp` 第 `125–129` 行）：
- `cap_stage_a2 = 3200`（`bg.soft_stop()` 阈值！）、`cap_throw = 6800`、`cap_hard = 8500`，`cpu_soft = 4.5 ms`、`cpu_hard = 6.2 ms`。
- 当前第 5 步按指令冻结了 M5/M6 基线桩（`0` 搜索步）；下一步（第 6 步）接入完整 Stage A1（`34 × 2 × 14 = 952` 步）+ Stage A2（`6 × 8 × 3 × 10 = 1440` 步）+ Stage B1 出镖扇面（`~2520` 步）+ Stage B2 近战/地形踢（`~800` 步）将新增 **`~5,700–6,100` `sim_steps`**（约 `2.5–3.4 ms`）。
- 若 M4 单独消耗超过 `3,200` 步，第 6 步一进入 M6 就会立即触发冻结 M1 的 `bg.soft_stop()` 导致二段精搜被跳过。当前 M4 稳定消耗 `161–174` `sim_steps`（实测均值 `0.62–0.80 ms`、p99 `0.8–1.1 ms`），为第 6 步精确留出 `~8,326` `sim_steps` 与 `~3.5 ms` 软预算窗口，届时整机满载将正好落在 `5,900–6,300` `sim_steps` / `3.2–4.2 ms` 的最优设计区间。

---

## 4. 授权自检结果（线上同款参数编译 + `play.py --preflight`）

1. **线上同款参数编译检查**
   - 编译命令（与 `kit/config.json` 逐项一致，额外加 `-Wall -Wextra` 核验警告）：
     ```bash
     g++ -std=c++17 -O2 -Wall -Wextra -static -s -ftemplate-depth=128 -fconstexpr-depth=128 -fconstexpr-ops-limit=10000000 -fmax-errors=20 -fno-diagnostics-show-caret -Werror=return-type -I. player.cpp -o /tmp/player_v05_final
     ```
   - 结果：`player.cpp` 本身 **0 错误、0 警告**（除已冻结 M2 中 `v0.4` 原有的 1 处 `-Wextra` 未使用参数外，M4 新增的 ~1,860 行代码在 `-Wall -Wextra` 下零警告；线上参数下完全零输出通过）。

2. **官方快速体检关卡 `python3 play.py --preflight --source player.cpp`**
   - **第 1 局（`twinlakes`, `seed=11011`）**：**通过** — 28 步 KO 获胜；第 0 步 `22.8 ms`（上限 `1000 ms`），之后 p50 `0.7 ms`、最慢 / p99 **`1.1 ms`**（上限 `10.0 ms`）；`early_rss_kb = 3168`、`max_rss_kb = 3168`、`late_rss_kb = 0`（每步严格零堆分配），`faults = []`。
   - **第 2 局（`icefloes`, `seed=17171`，含第 12 步退场静止对手跨冰缝收割检测）**：**通过** — 67 步 KO 获胜；第 0 步 `25.6 ms`，之后 p50 `0.8 ms`、最慢 / p99 **`1.1 ms`**；`early_rss_kb = 3176`、`max_rss_kb = 3176`、`late_rss_kb = 0`，`faults = []`。
   - **`-DLOCAL_DIAG` 遥测抽检核验**（同种子复跑，默认线上编译不开启、stderr 为空）：
     - `twinlakes` (`t=24`): `sim_now=161 avg_sim=157 max_sim=161 bridge_sim=32 fwd_sim=128 avg_us=615 max_us=780 spread_mm=1999`
     - `icefloes` (`t=24` / `t=49`): `sim_now=161 avg_sim=159 max_sim=161 bridge_sim=32 fwd_sim=128 avg_us=796 max_us=1034 spread_mm=1999 top_w=5:0.761656`（退场静止对手 12 步内 `W_BRAKE` 在线权重即升至 `0.735 -> 0.762`，完全符合规格预期）。

3. **未尽事项与占位说明**
   - 物理常数自查：`delay, body_r, dart_r, run_v, acc, dart_v, dart_dec, dart_vmin, range, dart_hang, ret_v0, ret_acc, ret_v, catch_r, pick_r, throw_pre, throw_post, throw_move, slash_pre, slash_post, slash_reach, kick_reach, dash_v, dash_pre, dash_t, dash_post, see_r, expose, recall, recall_pre, recall_wall, block, dash_slash, spawn_jit` 全部动态取自 `gi.cfg.*` 及 `dart::CELL / UNIT / FULL`，零硬编码。
   - 当前唯一保留的桩模块为 **`[SOL_CONTINUATION_POINT #2]`（M5 `RolloutEvaluator` 与 M6 `TacticalSearch`）**，按指令维持 `v0.4` 基线导航与基础出手桩不变，等待教练验收本步后进入第 6 步替换。

---

## 5. 完整源码全文（`player.cpp`，`v0.5-m4`）

```cpp
// Boomerang 1v1 Bot — M1–M4 Complete + M5/M6 Baseline Stubs (v0.5-m4)
// Team: Antigravity (Carbon: Strategy & Search) x Codex (Astra + Sol: Implementation & Perf)
// Implemented Units:
//   [COMPLETE / FROZEN] M1: Core Types, Fast Integer Geometry, Action Sanitizer & Dual BudgetGuard
//   [COMPLETE / FROZEN] M2: MapProfile, FNV-1a Map Fingerprinting, Pre-baked Wave Maps (0-alloc LM),
//                           Radius-Safe Cell Anchors, 24-Way Cross-Pit Dash Graph, Backward-Bottleneck
//                           Collapse Deadlines (t_dep_walk / t_dep_dash), 0-Alloc 8-Way Shortest Path,
//                           and Topological 1.0m Narrow-Bridge Closed-Loop Controller
//   [COMPLETE / FROZEN] M3: 256-Frame SelfHistory Ring Buffer & Single-Step Solo-Replay SideChannel Sensor
//                           (Zero-Delay Contact Impulse Inversion + Instant Parry vs Air-Clash Detection)
//   [COMPLETE]          M4: OppPredictor (Genuine 8-World Delay Bridging + 16-Step Forward Trajectory Rollouts,
//                           3-Context Multi-Horizon Online Likelihood Calibration, Aim-Lead Habit Profiler,
//                           36x24 Grass Stealth Belief Grid + 3-Peak Particle Injection, Blind-Window PhantomRays)
//   [INTERFACE + SAFE FALLBACK STUBS FOR STEP 6 / SOL CONTINUATION]
//                       M5: RolloutEngine & Unified Position/Trace Evaluator
//                       M6: TacticalSearch (Two-Stage 4+10 Movement, Throw/Parry/Melee/Recall Hysteresis)
//                       M7: BoomerangBot Main Loop & Optional LOCAL_DIAG Telemetry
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
  int top_world = W_INERTIA;
  i64 px[W_PROB_N]{};
  i64 py[W_PROB_N]{};
};

struct OppPredictor {
  static constexpr int MAX_PHANTOMS = 24;
  static constexpr int FUTURE_H = 16;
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

  // Precomputed per-turn BFS distance field toward grounded enemy dart (for W1_APPROACH)
  int opp_dart_dist[MapIntel::MAXC]{};
  bool has_opp_dart_dist = false;

  // Current turn outputs: 8 independent bridged Game worlds + 16-step forward rollouts + PhantomRays
  int cur_ctx = CTX_ARMED;
  int top_w1 = W_INERTIA;
  int top_w2 = W_APPROACH;
  Game world_now[W_COUNT];
  OppFuturePoint future_traj[W_COUNT][FUTURE_H + 1]{};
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

  // O(1) helper for U5/U6: computes exact [x0,y0]->[x1,y1] flight segment of a PhantomRay on step_t.
  // Returns false if the phantom dart is not actively flying on step_t or already hit wall / turned.
  static bool phantom_seg_at_step(const Config& cf, const PhantomRay& pr, i64 step_t,
      i64& out_x0, i64& out_y0, i64& out_x1, i64& out_y1) {
    if (step_t <= pr.release_t || pr.max_dist <= 0) return false;
    const i64 fly_steps = step_t - pr.release_t; // 1 on first flying step
    if (fly_steps > 24) return false;
    Dart d{};
    d.st = D_OUT;
    d.left = cf.range;
    d.age = 0;
    i64 dist_so_far = 0;
    for (i64 s = 1; s < fly_steps; ++s) {
      const i64 spd = imin(dart_step_len(cf, d), d.left);
      dist_so_far += spd;
      d.left -= spd;
      ++d.age;
      if (dist_so_far >= pr.max_dist || d.left <= 0) return false;
    }
    const i64 step_spd = imin(dart_step_len(cf, d), imin(d.left, pr.max_dist - dist_so_far));
    if (step_spd <= 0) return false;
    const i64 d1 = dist_so_far + step_spd;
    out_x0 = pr.x0 + rdiv(pr.ux * dist_so_far, UNIT);
    out_y0 = pr.y0 + rdiv(pr.uy * dist_so_far, UNIT);
    out_x1 = pr.x0 + rdiv(pr.ux * d1, UNIT);
    out_y1 = pr.y0 + rdiv(pr.uy * d1, UNIT);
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
    cached_my_throw_issue_t = hist.last_my_throw_issue_t;

    // Reset transient round state if referee started a new round on the same bot instance
    if (o.t == 0 || (last_turn_t >= 0 && o.t < last_turn_t)) {
      reset(gi);
    }
    last_turn_t = o.t;

    const int me = gi.seat;
    const int opp = 1 - me;
    const i64 t_obs = imax(0LL, o.t - cf.delay);
    const int fallen_obs = mi.fallen_waves_at(cf, t_obs);
    const int fallen_now = mi.fallen_waves_at(cf, o.t);

    n_phantoms = 0;
    hidden_armed_threat = false;
    recall_safe_in_w1 = false;
    last_bridge_sim_steps = 0;
    last_forward_sim_steps = 0;
    const int sim_start = bg.sim_steps;

    Game fallback_now(gi, o);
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
    if (sc.dart_clashed_now) {
      int dgx = static_cast<int>(iclamp(cell_index(sc.drop_x), 0, mi.nx - 1));
      int dgy = static_cast<int>(iclamp(cell_index(sc.drop_y), 0, mi.ny - 1));
      if (mi.snap_to_walkable_cell(fallen_now, dgx, dgy, dgx, dgy)) {
        mi.bfs_walk_dist(fallen_now, dgx, dgy, opp_dart_dist);
        has_opp_dart_dist = true;
      }
    } else if (o.d[opp].st == D_GROUND || o.d[opp].st == D_RISE) {
      int dgx = static_cast<int>(iclamp(cell_index(o.d[opp].x), 0, mi.nx - 1));
      int dgy = static_cast<int>(iclamp(cell_index(o.d[opp].y), 0, mi.ny - 1));
      if (mi.snap_to_walkable_cell(fallen_now, dgx, dgy, dgx, dgy)) {
        mi.bfs_walk_dist(fallen_now, dgx, dgy, opp_dart_dist);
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
      if (o.p[opp].st == S_THROW) {
        update_aim_profiler(cf, mi, hist, o.p[opp], t_obs);
      }
      seed_grass_from_visible(mi, fallen_obs, o.p[opp], t_obs);
      last_vis_t = o.t;
      last_vis_obs_t = t_obs;
      last_vis_opp = o.p[opp];
    } else {
      // Stealth observation (vis == 0): propagate 36x24 grass grid & extract <= 3 belief peaks
      update_grass_belief(gi, mi, hist, sc, o, t_obs, fallen_obs);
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

    // Map hidden belief particles across the 8 worlds when vis == 0
    for (int m = 0; m < W_COUNT; ++m) {
      Game gm = base_past;
      if (!o.p[opp].vis) {
        inject_hidden_particle_for_world(cf, m, opp, o, gm);
      } else {
        gm.p[opp].unknown = 0;
        gm.p[opp].vis = 1;
      }

      if (t_obs < o.t && !gm.p[opp].unknown) {
        for (i64 s = t_obs; s < o.t; ++s) {
          mi.bind_live_map(cf, gm);
          Action acts[MAXP]{};
          const SelfFrame* sfs = hist.at(s);
          if (sfs != nullptr) {
            acts[me] = sfs->sent;
          }
          // Determine last my_throw_issue_t known up to step s
          const i64 active_throw_t = (hist.last_my_throw_issue_t <= s)
              ? hist.last_my_throw_issue_t
              : -1000;
          acts[opp] = opp_policy(m, gm, gi, mi, active_throw_t, /*allow_react=*/true);
          gm.over = false;
          gm.step(acts);
          bg.add_steps(1);
        }
      }

      // Overwrite our own player & dart with exact real-time observation at step o.t
      gm.p[me] = o.me();
      gm.p[me].px = o.me().x;
      gm.p[me].py = o.me().y;
      gm.p[me].unknown = 0;
      gm.d[me] = o.my_dart();
      gm.t = o.t;
      gm.over = false;
      mi.bind_live_map(cf, gm);
      world_now[m] = gm;
    }
    last_bridge_sim_steps = bg.sim_steps - sim_start;

    // ------------------------------------------------------------------------
    // 4. Survival-Consistent Pruning (1v1 Zero-Delay Non-Termination Invariant)
    //    & M3 Side-Channel Real-Time State Fusion
    // ------------------------------------------------------------------------
    bool surv_mask[W_COUNT]{};
    int first_surv = -1;
    if (cf.mode == M_DUEL) {
      // Since decide(o) was invoked at o.t in 1v1, opponent definitely did NOT die in [t_obs..o.t-1]!
      for (int m = 0; m < W_COUNT; ++m) {
        surv_mask[m] = (world_now[m].p[opp].alive != 0 && !world_now[m].p[opp].unknown);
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
      } else if (sc.dart_clashed_now && (dart_flying(do_d.st) || do_d.st == D_HAND)) {
        do_d.st = D_GROUND;
        do_d.x = sc.drop_x;
        do_d.y = sc.drop_y;
        do_d.vx = 0;
        do_d.vy = 0;
        do_d.left = 0;
        do_d.age = 0;
      }
    }

    // Update current context, effective world weights & dynamic w_aggro
    cur_ctx = classify_opp_ctx(world_now[W_INERTIA].d[opp]);
    refresh_effective_weights(cf, mi, o, opp, surv_mask, sc);

    // Record 4-step bridged positions for online verification when o.t becomes t_obs in +delay ticks
    if (o.p[opp].vis && t_obs < o.t) {
      OppPredRecord& rec4 = pred4_ring[static_cast<size_t>(o.t & SelfHistory::MASK)];
      rec4.valid = true;
      rec4.target_t = o.t;
      rec4.ctx = classify_opp_ctx(o.d[opp]);
      rec4.top_world = top_w1;
      for (int m = 0; m < W_PROB_N; ++m) {
        rec4.px[m] = world_now[m].p[opp].x;
        rec4.py[m] = world_now[m].p[opp].y;
      }
    }

    // ------------------------------------------------------------------------
    // 5. Genuine 8-World Forward Rollout (o.t -> o.t + FUTURE_H)
    //    Produces exact opponent space-time trajectories for:
    //      (a) 8-step (2*delay) multi-horizon online calibration,
    //      (b) Stage B exact analytical aim-fan interception, and
    //      (c) W1 13-step S_RECALL safety verification when unarmed.
    // ------------------------------------------------------------------------
    const int fwd_start = bg.sim_steps;
    rollout_future_trajectories(gi, mi, o, opp, bg);
    if (o.my_dart().st == D_GROUND && cf.recall != 0 && !bg.soft_stop()) {
      recall_safe_in_w1 = simulate_w1_recall_safety(gi, mi, opp, bg);
    }
    last_forward_sim_steps = bg.sim_steps - fwd_start;

    // Record 8-step predictions (o.t + cf.delay) for multi-horizon verification
    const int h_delay = static_cast<int>(iclamp(cf.delay, 1, FUTURE_H));
    if (o.p[opp].vis && cf.delay > 0) {
      const i64 target8 = o.t + cf.delay;
      OppPredRecord& rec8 = pred8_ring[static_cast<size_t>(target8 & SelfHistory::MASK)];
      rec8.valid = true;
      rec8.target_t = target8;
      rec8.ctx = classify_opp_ctx(o.d[opp]);
      rec8.top_world = top_w1;
      for (int m = 0; m < W_PROB_N; ++m) {
        rec8.px[m] = future_traj[m][h_delay].x;
        rec8.py[m] = future_traj[m][h_delay].y;
      }
    }

    // ------------------------------------------------------------------------
    // 6. Blind-Window PhantomRay Envelope Builder (tau in [t - delay .. t + 2])
    // ------------------------------------------------------------------------
    build_blind_window_phantoms(gi, mi, hist, sc, o, opp, t_obs);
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
    return opp_policy_impl(world_id, g, cached_cfg, opp_seat, my_seat, mi,
        cached_my_throw_issue_t, allow_react_to_my_dart);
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
        if (has_opp_dart_dist) {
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
    for (int m = 0; m < W_PROB_N; ++m) {
      err[m] = ilen(rec.px[m] - true_opp.x, rec.py[m] - true_opp.y);
      e_min = imin(e_min, err[m]);
      e_max = imax(e_max, err[m]);
    }
    // Skip locked frames where all 7 worlds produced nearly identical positions
    if (e_max - e_min < min_spread_mm) return;

    double lik[W_PROB_N]{};
    double lsum = 0.0;
    for (int m = 0; m < W_PROB_N; ++m) {
      lik[m] = std::exp(-static_cast<double>(err[m]) / err_scale_mm);
      lsum += lik[m];
    }
    if (lsum <= 1e-12) return;

    double wsum = 0.0;
    for (int m = 0; m < W_PROB_N; ++m) {
      const double norm_l = lik[m] / lsum;
      learned_w[rec.ctx][m] = (1.0 - eta) * learned_w[rec.ctx][m] + eta * norm_l;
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
    double weighted_err = 0.0;
    double max_w = 0.0;
    for (int m = 0; m < W_PROB_N; ++m) {
      weighted_err += base_world_w[rec.ctx][m] * static_cast<double>(err[m]);
      if (base_world_w[rec.ctx][m] > max_w) max_w = base_world_w[rec.ctx][m];
    }
    const double instant_pred =
        fclamp(0.65 * std::exp(-weighted_err / err_scale_mm) + 0.35 * max_w, 0.05, 0.98);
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
      const Player& opp_obs, i64 t_obs) {
    if (opp_obs.ax == 0 && opp_obs.ay == 0) return;
    const i64 elapsed_windup = imax(1LL, cf.throw_pre - opp_obs.timer);
    const i64 t_opp_issue = t_obs - elapsed_windup;
    if (t_opp_issue <= last_profiled_throw_issue_t || t_opp_issue < 0) return;

    const i64 t_seen = imax(0LL, t_opp_issue - cf.delay);
    const SelfFrame* sf_seen = hist.at(t_seen);
    if (sf_seen == nullptr || !sf_seen->me.alive) return;

    // Ensure opponent could actually see us at t_seen (not stealthed in grass outside see_r)
    const int f_seen = mi.fallen_waves_at(cf, t_seen);
    const Map& m_seen = *mi.wave_maps[static_cast<size_t>(f_seen)];
    const Player& me_seen = sf_seen->me;
    const bool me_in_grass = (cell_of_point(cf, m_seen, me_seen.x, me_seen.y, t_seen) == C_GRASS);
    const bool me_stealthed = me_in_grass && (me_seen.expose <= 0) &&
        !dart_flying(sf_seen->md.st) && (sf_seen->md.st != D_RISE) &&
        (ilen(me_seen.x - opp_obs.x, me_seen.y - opp_obs.y) > cf.see_r);
    if (me_stealthed) return;

    last_profiled_throw_issue_t = t_opp_issue;

    const i64 dist = ilen(me_seen.x - opp_obs.x, me_seen.y - opp_obs.y);
    const i64 avg_dart_spd = imax(cf.dart_vmin, cf.dart_v - 3 * cf.dart_dec);
    const i64 fly_steps = iclamp(rdiv(dist, imax(1LL, avg_dart_spd)), 1LL, 12LL);
    const i64 total_lead_steps = iclamp(cf.delay + (cf.throw_pre - 1) + fly_steps, 1LL, 15LL);

    static constexpr int kAlphaPermil[3] = {0, 500, 1000};
    i64 cand_ang[3]{};
    for (int k = 0; k < 3; ++k) {
      const i64 tx = me_seen.x + rdiv(me_seen.vx * total_lead_steps * kAlphaPermil[k], 1000);
      const i64 ty = me_seen.y + rdiv(me_seen.vy * total_lead_steps * kAlphaPermil[k], 1000);
      cand_ang[k] = iatan2(ty - opp_obs.y, tx - opp_obs.x);
    }

    // Only update when direct-aim and full-lead differ by >= 4 deg (400 centidegrees)
    if (iabs(angle_diff_cdeg(cand_ang[0], cand_ang[2])) < 400) return;

    const i64 actual_ang = iatan2(opp_obs.ay, opp_obs.ax);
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
      const SideChannel& sc, const Obs& o, i64 t_obs, int fallen_obs) {
    const Config& cf = gi.cfg;
    const int opp = 1 - gi.seat;
    const Map& wf = *mi.wave_maps[static_cast<size_t>(fallen_obs)];

    // Contact-push zero-delay collapse if we physically bumped into stealthed opponent
    if (sc.pushed) {
      for (int i = 0; i < mi.ncells; ++i) grass_prob[i] = 0.0f;
      const int pgx = static_cast<int>(iclamp(cell_index(sc.est_opp_x), 0, mi.nx - 1));
      const int pgy = static_cast<int>(iclamp(cell_index(sc.est_opp_y), 0, mi.ny - 1));
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          const int ax = pgx + dx;
          const int ay = pgy + dy;
          if (ax >= 0 && ay >= 0 && ax < mi.nx && ay < mi.ny && wf.at(ax, ay) == C_GRASS) {
            grass_prob[ay * mi.nx + ax] = (dx == 0 && dy == 0) ? 0.60f : 0.05f;
          }
        }
      }
      last_grass_obs_t = t_obs;
    }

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
    const i64 strict_pick_r = imax(0LL, cf.pick_r - CELL / 2);
    const i64 strict_pick_r2 = strict_pick_r * strict_pick_r;

    double sum_p = 0.0;
    for (int gy = 0; gy < mi.ny; ++gy) {
      for (int gx = 0; gx < mi.nx; ++gx) {
        const int id = gy * mi.nx + gx;
        if (wf.at(gx, gy) != C_GRASS) {
          grass_prob[id] = 0.0f;
          continue;
        }
        const i64 cx = cell_center(gx);
        const i64 cy = cell_center(gy);
        const i64 dx = cx - me_obs_x;
        const i64 dy = cy - me_obs_y;
        if (dx * dx + dy * dy <= see_r2) {
          grass_prob[id] = 0.0f;
          continue;
        }
        if (opp_dart_ground && strict_pick_r > 0) {
          const i64 ddx = cx - o.d[opp].x;
          const i64 ddy = cy - o.d[opp].y;
          if (ddx * ddx + ddy * ddy <= strict_pick_r2) {
            grass_prob[id] = 0.0f;
            continue;
          }
        }
        sum_p += static_cast<double>(grass_prob[id]);
      }
    }

    // Fallback uniform over valid unseen C_GRASS cells if prior support was completely culled
    if (sum_p <= 1e-12) {
      for (int gy = 0; gy < mi.ny; ++gy) {
        for (int gx = 0; gx < mi.nx; ++gx) {
          if (wf.at(gx, gy) != C_GRASS) continue;
          const i64 dx = cell_center(gx) - me_obs_x;
          const i64 dy = cell_center(gy) - me_obs_y;
          if (dx * dx + dy * dy <= see_r2) continue;
          grass_prob[gy * mi.nx + gx] = 1.0f;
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
      const Obs& o, int opp, BudgetGuard& bg) {
    const Config& cf = gi.cfg;
    const int me = gi.seat;
    const Vec2 my_cont = norm_move(o.me().vx, o.me().vy, UNIT);

    for (int m = 0; m < W_COUNT; ++m) {
      Game gm = world_now[m];
      record_future_point(gm, opp, future_traj[m][0]);
      if (!gm.p[opp].alive || gm.p[opp].unknown) {
        for (int h = 1; h <= FUTURE_H; ++h) future_traj[m][h] = future_traj[m][0];
        continue;
      }
      for (int h = 1; h <= FUTURE_H; ++h) {
        if (bg.hard_stop()) {
          future_traj[m][h] = future_traj[m][h - 1];
          continue;
        }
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
    if (!g.p[me].alive || g.d[me].st != D_GROUND) return false;
    const int sim_h = static_cast<int>(iclamp(cf.recall_pre + 1, 1LL, 20LL));
    for (int s = 0; s < sim_h; ++s) {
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
    }
    return true;
  }

  void append_phantom_ray(const PhantomRay& cand) {
    if (cand.max_dist < 200 || cand.weight <= 1e-4) return;
    // Merge nearly colinear rays on the same release_t (cos >= 998 permil, ~3.6 deg)
    for (int i = 0; i < n_phantoms; ++i) {
      PhantomRay& ex = phantoms[i];
      if (ex.release_t == cand.release_t &&
          ilen(ex.x0 - cand.x0, ex.y0 - cand.y0) <= 180 &&
          (ex.ux * cand.ux + ex.uy * cand.uy) >= 998LL * UNIT) {
        ex.weight += cand.weight;
        ex.max_dist = imax(ex.max_dist, cand.max_dist);
        return;
      }
    }
    if (n_phantoms < MAX_PHANTOMS) {
      phantoms[n_phantoms++] = cand;
      return;
    }
    // Replace weakest ray if buffer is full
    int min_idx = 0;
    for (int i = 1; i < MAX_PHANTOMS; ++i) {
      if (phantoms[i].weight < phantoms[min_idx].weight) min_idx = i;
    }
    if (cand.weight > phantoms[min_idx].weight) {
      phantoms[min_idx] = cand;
    }
  }

  // Constructs blind-window PhantomRay envelope across tau_issue in [t_obs .. o.t + 2]
  void build_blind_window_phantoms(const GameInfo& gi, const MapIntel& mi,
      const SelfHistory& hist, const SideChannel& sc, const Obs& o, int opp, i64 t_obs) {
    const Config& cf = gi.cfg;
    n_phantoms = 0;

    // Zero-delay side-channel suppression: parried opponent is locked in S_SLASHED; clashed dart is grounded!
    if (sc.dart_parried_now || sc.dart_clashed_now) return;

    // Case A: Opponent observed winding up S_THROW at t_obs -> exact deterministic ray
    if (o.p[opp].vis && o.p[opp].st == S_THROW) {
      const i64 rel_t = t_obs + imax(0LL, o.p[opp].timer - 1);
      const int f_rel = mi.fallen_waves_at(cf, rel_t);
      const Map& m_rel = *mi.wave_maps[static_cast<size_t>(f_rel)];
      const Vec2 u = norm_move(o.p[opp].ax, o.p[opp].ay, UNIT);
      if (u.x != 0 || u.y != 0) {
        i64 hx = 0;
        i64 hy = 0;
        const i64 end_x = o.p[opp].x + rdiv(u.x * cf.range, UNIT);
        const i64 end_y = o.p[opp].y + rdiv(u.y * cf.range, UNIT);
        const bool hit_w = seg_wall(m_rel, o.p[opp].x, o.p[opp].y, end_x, end_y, hx, hy);
        PhantomRay pr;
        pr.x0 = o.p[opp].x;
        pr.y0 = o.p[opp].y;
        pr.ux = u.x;
        pr.uy = u.y;
        pr.max_dist = hit_w ? ilen(hx - pr.x0, hy - pr.y0) : cf.range;
        pr.release_t = rel_t;
        pr.weight = 1.0;
        append_phantom_ray(pr);
      }
      return;
    }

    // Only armed opponents (D_HAND) can launch blind-window phantom darts
    if (o.d[opp].st != D_HAND) return;

    const i64 max_threat_r = cf.range + 1500;
    const int learned_alpha_permil = static_cast<int>(
        aim_lead_weights[1] * 500.0 + aim_lead_weights[2] * 1000.0 + 0.5);
    const int ray_alphas[3] = {0, 1000, learned_alpha_permil};
    const double ray_probs[3] = {
        aim_lead_weights[0],
        aim_lead_weights[2],
        aim_lead_weights[1],
    };

    if (o.p[opp].vis) {
      // Visible armed opponent: iterate unobserved issue ticks tau in [t_obs .. o.t + 2]
      const i64 earliest_free = (o.p[opp].st == S_FREE) ? t_obs : (t_obs + o.p[opp].timer);
      for (i64 tau = imax(t_obs, earliest_free); tau <= o.t + 2; ++tau) {
        const i64 rel_t = tau + imax(0LL, cf.throw_pre - 1);
        // Query opponent position at rel_t from our bridged / forward world trajectory
        i64 ox = world_now[top_w1].p[opp].x;
        i64 oy = world_now[top_w1].p[opp].y;
        if (rel_t < o.t) {
          const i64 num = rel_t - t_obs;
          const i64 den = imax(1LL, o.t - t_obs);
          ox = o.p[opp].x + rdiv((world_now[top_w1].p[opp].x - o.p[opp].x) * num, den);
          oy = o.p[opp].y + rdiv((world_now[top_w1].p[opp].y - o.p[opp].y) * num, den);
        } else if (rel_t - o.t <= FUTURE_H) {
          ox = future_traj[top_w1][rel_t - o.t].x;
          oy = future_traj[top_w1][rel_t - o.t].y;
        }
        if (ilen(ox - o.me().x, oy - o.me().y) > max_threat_r) continue;

        emit_three_lead_rays_at_tau(cf, mi, hist, o, ox, oy, tau, rel_t, 0.22, ray_alphas, ray_probs);
      }
    } else if (n_hidden > 0) {
      // Hidden grass armed particles within range + 1500mm:
      // By Exact Stealth Invariant (expose == 0 at t_obs), tau >= t_obs!
      for (int k = 0; k < n_hidden; ++k) {
        const BeliefParticle& bp = hidden_particles[k];
        if (ilen(bp.x - o.me().x, bp.y - o.me().y) > max_threat_r) continue;
        // Sample representative blind-window ticks {t_obs + 1, o.t, o.t + 1} to cover early/now/imminent ambush
        const i64 sample_taus[3] = {imin(o.t, t_obs + 1), o.t, o.t + 1};
        for (int ti = 0; ti < 3; ++ti) {
          const i64 tau = sample_taus[ti];
          if (ti > 0 && tau == sample_taus[ti - 1]) continue;
          const i64 rel_t = tau + imax(0LL, cf.throw_pre - 1);
          emit_three_lead_rays_at_tau(
              cf, mi, hist, o, bp.x, bp.y, tau, rel_t, 0.26 * bp.weight, ray_alphas, ray_probs);
        }
      }
    }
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
      if (u.x == 0 && u.y == 0) continue;

      i64 hx = 0;
      i64 hy = 0;
      const i64 end_x = ox + rdiv(u.x * cf.range, UNIT);
      const i64 end_y = oy + rdiv(u.y * cf.range, UNIT);
      const bool hit_w = seg_wall(m_rel, ox, oy, end_x, end_y, hx, hy);
      const i64 max_d = hit_w ? ilen(hx - ox, hy - oy) : cf.range;

      // Skip rays blocked by an immediate wall right in front of the thrower
      if (max_d < imax(1200LL, dist - 900)) continue;

      PhantomRay pr;
      pr.x0 = ox;
      pr.y0 = oy;
      pr.ux = u.x;
      pr.uy = u.y;
      pr.max_dist = max_d;
      pr.release_t = rel_t;
      pr.weight = base_tau_w * vis_mul * ray_probs[r];
      append_phantom_ray(pr);
    }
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
```
