<!-- 教练于 2026-12-06 00:25 从旧 Antigravity 对话只读转录回存；原稿在旧工作区。个别公式/表格排版可能与原稿略有出入，数值以正文为准。 -->

# 回旋镖大作战 1v1 排位 Bot 第一版实现大纲（v0.2-outline）

- **文档版本**：v0.2-outline（第 2 步交付物：第一版 Bot 的实现大纲 / 伪代码与关键数据结构，供 Codex 实现侧直接落代码）
- **负责团队**：Antigravity 侧（Gemini 4 Carbon 领衔策略与搜索架构） × Codex 侧（GPT-6.2 Astra + Sol 负责实现与性能优化）
- **上游设计依据**：strategy_design_v0_1.md（v0.1-design）；所有规则参数统一从 `info().cfg` 与 `dart::CELL` 动态读取，严禁硬编码常数
- **交付形态**：单个 C++17 源文件，`#include "dart.hpp"`，只用标准库；每步 CPU ≤ 10 ms（设计目标 ≤ 7 ms，p99 ≤ 7 ms）、整局 ≤ 10 秒、内存 ≤ 512 MB、源码 ≤ 262,144 字符；禁止联网、读写文件、子进程、多线程

> **本大纲的定位**：把 v0.1 的六层策略架构**细化为可直接落入单个 player.cpp 的七大模块（M1–M7）**，补齐全部结构体字段、函数签名与内存上界，并给出核心算法的可执行级伪代码。Codex 侧按此大纲编码，Antigravity 侧按此大纲审阅策略还原度。

## 1. 单文件模块划分（M1–M7）

| 模块 | 名称 | 职责 | 常驻内存 | 每步预算 |
|------|------|------|---------|---------|
| M1 | BudgetGuard | 双重预算守卫（sim_steps 主控 + CPU 熔断） | < 1 KB | 0.02 ms |
| M2 | MapIntel | 地图指纹、wave_maps、撤离死线、冲刺图、窄桥控制器 | < 1 MB | 0.05 ms |
| M3 | SelfHistory & SideChannel | 128 帧自历史 + 三大零延迟侧信道 | < 100 KB | 0.10 ms |
| M4 | OppPredictor | 8 世界桥接 + 在线校准 + 草丛信念 + 幻影镖 | < 200 KB | 0.20 ms |
| M5 | RolloutEvaluator | 统一价值函数 V + 轨迹评分 | < 1 KB | 0.30 ms |
| M6 | TacticalSearch | Stage A 两段式机动 + Stage B 出镖/近战 | < 100 KB | 5.5 ms |
| M7 | BoomerangBot + DART_MAIN | 主循环串联、init、诊断输出 | < 10 KB | — |
| **合计** | **单文件 player.cpp** | **常驻 < 2 MB、每步零堆分配** | **< 2 MB** | **平均 ~2.1 ms** |

### 模块依赖（无环）

```
M1 ──> M2 ──> M3 ──> M4 ──> M5 ──> M6 ──> M7
```

---

## 2. M1 — BudgetGuard（双重预算守卫）

### 2.1 结构体与接口

```cpp
struct BudgetGuard {
    i64 cpu_start_100ns = 0;
    int sim_steps_used = 0;
    int sim_steps_cap = 8500;        // 确定性主上限
    i64 hard_cpu_100ns = 62000;      // 6.2 ms 硬熔断
    void start_turn();
    inline bool exhausted_stage2() const;
    inline bool hard_stop() const;
};
```

### 2.2 关键规则

- **确定性主控**：`sim_steps_cap = 8500`。每步 `Game::step` 调用计数，超过即不再开新分支。同一机器同一种子下 100% 可复现。
- **硬熔断兜底**：`thread_cpu_100ns()` 读数超过 6.2 ms 立即收手，返回当前最优合法动作。
- **软限**：4.5 ms，超过后只收尾、不开新分支。

---

## 3. M2 — MapIntel（地图情报中心）

### 3.1 结构体

```cpp
enum MapKind { MAP_UNKNOWN = 0, MAP_TWINLAKES, MAP_YINYANG, MAP_STONECIRCLE, MAP_SKYBRIDGE, MAP_RUINS, MAP_ICEFLOES };

struct DashEdge {
    int to_cell;
    i64 ax, ay;
    i64 land_x, land_y;
    int min_pit_clear_mm;
};

struct MapProfile {
    double wall_drop_penalty_mul = 1.0;
    double kick_pit_bonus = 1.0;
    bool enable_bridge_controller = false;
    int island_ban_after_step = INT_MAX;
    double strafe_lock_hold_steps = 8.0;
    double recall_wall_bonus = 0.0;
    double safe_zone_pull = 1.0;
    double throw_wall_gate = 0.72;
};

struct MapIntel {
    MapKind kind = MAP_UNKNOWN;
    u64 fingerprint = 0;
    int nx = 0, ny = 0, nwave = 0;
    MapProfile prof;
    std::vector<std::shared_ptr<const Map>> wave_maps;
    std::vector<i64> fall_step;
    std::vector<uint8_t> safe_stand;
    std::vector<int> dist_to_perm_walk;
    std::vector<int> t_dep_walk, t_dep_dash;
    std::vector<std::vector<DashEdge>> dash_adj;
    void build(const GameInfo& gi);
    const std::shared_ptr<const Map>& map_at_step(const Config& cf, i64 t, i64& out_fallen) const;
    void compute_dist_field(const Config& cf, i64 t, int goal_gx, int goal_gy, int* out_dist) const;
    Action query_bridge_control(const Player& me, Action a) const;
};
```

### 3.2 六图 MapProfile 正交参数矩阵（初值）

| 地图 | wall_drop_penalty_mul | kick_pit_bonus | enable_bridge_controller | island_ban_after_step | strafe_lock_hold_steps | recall_wall_bonus | safe_zone_pull | throw_wall_gate |
|------|----------------------|---------------|--------------------------|----------------------|------------------------|-------------------|----------------|-----------------|
| twinlakes | 1.00 | 1.00 | false | 210 | 8 | 0.0 | 1.0 | 0.72 |
| yinyang | 1.00 | 1.20 | false | INT_MAX | 8 | 0.0 | 1.2 | 0.72 |
| stonecircle | 1.35 | 0.60 | false | INT_MAX | 8 | 0.0 | 1.0 | 0.72 |
| skybridge | 1.10 | 1.50 | true | INT_MAX | 8 | 0.0 | 1.3 | 0.72 |
| ruins | 1.20 | 0.80 | false | INT_MAX | 8 | 0.5 | 1.0 | 0.72 |
| icefloes | 1.00 | 1.30 | false | INT_MAX | 8 | 0.0 | 1.4 | 0.72 |

### 3.3 六图拓扑自动扫描：1.0m 窄桥闭环制导律

- **触发条件**：`enable_bridge_controller == true`（仅 skybridge）且我方进入主桥走廊（x ∈ [4.5, 6.8]m 或 [11.2, 13.5]m）。
- **两阶段闭环**：
  1. **对齐阶段**：将 y 对齐至 [5.90, 6.10]m 且 |vy| ≤ 25；
  2. **直穿阶段**：沿纯水平 (±1000, 0) 满速直穿，桥面窄段内禁止斜向冲刺。
- **容错**：扣除 2 × body_r = 0.8m 后左右容错仅 100 mm，必须用闭环而非开环方向。

---

## 4. M3 — SelfHistory & SideChannel

### 4.1 结构体

```cpp
struct FrameSelf {
    i64 t = -1;
    Player me;
    Dart md;
    Action act;
};

struct SideChannelInfo {
    bool contact_push = false;
    i64 push_opp_x = 0, push_opp_y = 0;
    bool my_dart_parried = false;
    bool my_dart_clashed = false;
    i64 clash_x = 0, clash_y = 0;
};

struct SelfHistory {
    FrameSelf buf[128];
    int head = 0;
    void push(const FrameSelf& f);
    const FrameSelf* at(i64 t) const;
};
```

### 4.2 三大零延迟侧信道（统一单步独走反演法）

仅用 **1 次**屏蔽对手的单步 `Game::step`（~400 ns）加超时自检与最大可达圆校验，零重复公式同时反演：

1. **贴身推挤坐标**：对比单人模拟预测与真实 `o.me()`，|Δ| ≥ 4 mm 即判定第 t-1 步发生双人身体重叠互推，沿 -Δ 方向反推对手实时圆心。
2. **被挥砍格挡（0 位移落地）**：我镖飞行态 → D_GROUND 且 0 位移落地，且单人模拟未撞墙 → 对手第 t-1 步必在距落点 ≤ slash_reach（1500 mm）处完成挥砍，此刻对手 100% 持镖且处于 S_SLASHED 硬直（剩余 6 步）。
3. **空中拼镖（半途落地）**：我镖落在第 t-1 步飞行线段中途（非起点且非撞墙点）→ 敌镖亦落在该点周围 640 mm 内，对手此刻 100% 空手。

### 4.3 伪代码

```cpp
SideChannelInfo detect_side_channels(const GameInfo& gi, const MapIntel& mi,
                                     const SelfHistory& hist, const Obs& o,
                                     const Game& solo_pred) {
    SideChannelInfo sc;
    const FrameSelf* prev = hist.at(o.t - 1);
    if (!prev) return sc;
    // (A) 贴身推挤：|o.me() - solo_pred.p[me]| >= 4mm
    // (B) 己镖异常落地：was_flying && now == D_GROUND && !solo_hit_wall
    //     moved2 == 0 -> parried; moved2 > 0 -> clashed
    // (C) 超时自检：t - prev->t != 1 时全部置 false
    return sc;
}
```

---

## 5. M4 — OppPredictor（对手预判器）

### 5.1 结构体

```cpp
enum WorldId { W_INERTIA = 0, W_APPROACH, W_KITE, W_STRAFE_L, W_STRAFE_R, W_BRAKE, W_SAFE, W_AGGRO, W_COUNT = 8 };
enum OppCtx  { CTX_ARMED = 0, CTX_FLYING = 1, CTX_GROUND = 2, CTX_COUNT = 3 };

struct PhantomRay { i64 x0, y0, ux, uy; i64 max_dist; i64 release_t; double weight; };
struct BeliefParticle { i64 x, y; double weight; };

struct OppPredictor {
    double world_w[CTX_COUNT][W_COUNT - 1];
    double aim_lead_weights[3];
    float grass_prob[24 * 36];
    Game world_now[W_COUNT];
    double w_aggro = 0.35;
    BeliefParticle hidden_particles[3];
    int n_hidden = 0;
    PhantomRay phantoms[8];
    int n_phantoms = 0;
    void reset(const GameInfo& gi);
    void update_and_bridge(const GameInfo& gi, const MapIntel& mi, const Obs& o,
                           const FrameSelf* self_hist, const SideChannelInfo& sc);
    Action predict_opp_step(int world_id, const Game& g, int opp_seat, int my_seat,
                            const MapIntel& mi, bool allow_react_to_my_dart) const;
};
```

### 5.2 8 世界延迟桥接（W0–W7）

| 世界 | 名称 | 运动生成策略 | 初始先验（持镖 / 空手飞镖中 / 镖落地） |
|------|------|-----------|----------------|
| W0 | INERTIA | 沿平滑速度归一化全速延续 | 0.26 / 0.24 / 0.16 |
| W1 | APPROACH | 持镖朝我方推进；镖在天上迎向回程镖；镖落地奔向自身落镖 | 0.18 / 0.28 / 0.42 |
| W2 | KITE | 背离我方拉开距离 | 0.16 / 0.20 / 0.14 |
| W3 | STRAFE_L | 绕我方逆时针切向横移（约 +75°） | 0.14 / 0.10 / 0.08 |
| W4 | STRAFE_R | 绕我方顺时针切向横移（约 -75°） | 0.14 / 0.10 / 0.08 |
| W5 | BRAKE | 急停驻留 (0, 0) | 0.08 / 0.04 / 0.06 |
| W6 | SAFE_ZONE | 沿撤离梯度奔向永久安全区 | 0.04 / 0.04 / 0.06 |
| W7 | AGGRO_BURST | 专项威胁世界（不计入出镖覆盖率分子）：冷却就绪且进入 4.5m 时冲刺斩/冲刺踢，或精准 BLOCK | 防御评估独立权重 w_aggro = 0.35 |

### 5.3 三情境在线走位学习

- 分三套情境表（CTX_ARMED、CTX_FLYING、CTX_GROUND），按预测误差 `e_m` 计算似然 `exp(-e_m / 650mm)`，指数滑动更新（学习率 η = 0.22，与初始先验保留 0.20 混合下界防单次噪声坍缩）。
- **对手提前量识别**：每当首次观测到对手进入 S_THROW，回查其出手时刻看到的我方状态，计算瞄准角相对于直瞄（α=0）、线性速度提前量（α=1）、平滑半提前量（α=0.5）的角残差，在线更新提前量偏好分布。

### 5.4 草丛信念与盲窗幻影镖

- **36×24 草丛信念网格**：`prob[24*36]`，每帧半径 `cfg.run_v` 的 8 邻域形态学膨胀（仅向 C_GRASS 格传播）；精确负信息裁剪（已塌格、非草格、距我方 ≤ see_r 的草格清零）；连通域峰值聚类提取至多 K=3 个代表点。
- **盲窗 PhantomRay 包络**：对持镖可见对手（或距我方 < range + 1500 mm 的草丛持镖代表点），在 τ ∈ [t-D, t+2] 任一步假想其已出镖，三束射线（直瞄 / 线性提前量 / 在线学习提前量），经 `seg_wall` 截断。

---

## 6. M5 — RolloutEvaluator（滚动评估器）

### 6.1 结构体

```cpp
struct RolloutResult {
    double score = 0.0;
    bool me_dead = false, opp_dead = false;
    int dead_step = -1, kill_step = -1;
    int n_block = 0, n_clash = 0, n_drop = 0;
};

struct RolloutEvaluator {
    RolloutResult evaluate(const GameInfo& gi, const MapIntel& mi,
                           const Game* trace, int H,
                           const OppPredictor& pred, int world_id);
    double score_step(const GameInfo& gi, const MapIntel& mi, const Game& g,
                      const Game& prev, const OppPredictor& pred, int world_id);
};
```

### 6.2 统一局面价值函数 V

- **生死项**：主世界阵亡 -100,000 + 500 * dead_step；威胁世界 W7 阵亡 -35,000；击杀 +85,000 - 300 * kill_step；同归于尽按平局 0 处理。
- **敌镖守尸控枪**：我持镖 vs 敌镖落地，站位在「敌方落镖–对手」连线靠镖侧 1.8–3.2 m 处强奖励。
- **回程镰刀走廊**：敌镖 D_BACK/D_CALL 时，对线段 enemy_dart → enemy 建立张角锥形排斥场；我镖 D_BACK/D_CALL 时，奖励使对手靠近 my_dart → me 连线的走位（Boomerang Yank 拉线）。
- **坍缩死线**：`t_dep_walk - t < 45` 步时指数级递增向内导航拉力。
- **事件采集**：直接读取 `Player` 原生统计字段 `n_block / n_clash / n_drop`，零误判。

---

## 7. M6 — TacticalSearch（战术搜索器）

### 7.1 结构体

```cpp
struct SearchController {
    i64 strafe_dir_x = 0, strafe_dir_y = 0;
    int strafe_hold_left = 0;
    bool recall_active = false;
    i64 recall_start_t = -1;
    Action search_best_action(const GameInfo& gi, const MapIntel& mi, const Obs& o,
                              const OppPredictor& pred, const SideChannelInfo& sc,
                              BudgetGuard& bg);
};
```

### 7.2 Stage A 两段式机动

- **第一段（L1=4 步）**：基础移动 19 个 + 冲刺至多 12 个 + 召回 1 个 + 迎镖格挡至多 4 个，约 32–36 个候选。
- **快筛**：34 候选 × 2 世界（W_main + W7）× 14 步，产出保底安全动作 `best_safe_act`。
- **第二段（L2=10 步）**：Top-6 第一段 × 8 个二次转向（+ dash_moving 时的 A_MELEE 中断分支），在 W0、W1（或次高权重世界）及 W7 中完整推演剩余 10 步。**复用第 4 步快照**，禁止从第 0 步重推。
- **补推规则**：若第 H 步结束时我方处于 S_STUN，继续推完剩余 timer 步（防第 12 步落坑盲区）；对手先死而我方处于 S_DASH/S_STUN 或近坑滑动时，置 `g.over = false` 续推（防同归于尽误判）。

### 7.3 Stage B 出镖 / 格挡缴械 / 冲刺斩 / 12 步落水踢 / 双阈值迟滞召回

- **出镖评估器**：瞄准扇面 15–17 向（交点角、加权质心角、±6°/±12°/±18° 偏角，去重保留至多 16 个方向）；中近距离（3.0–4.8 m）额外测试「蓄势步前踏」与「蓄势步后撤」；对手延迟感知反应建模（`g.t >= my_throw_issue_t + cf.delay + 1` 起切换规避/格挡，`p_parry = 0.75`，面向我低速待命时 0.90）；门控 θ_fire：硬直/召回/蓄势/冲刺前摇 0.30，空手 0.34，持镖自由态基准 0.46（随可预测度浮动 [0.38, 0.58]，撞墙前要求 ≥ 0.72）。
- **格挡缴械**：Δ_disarm = dist_path(P_drop, P_opp) - dist_path(P_drop, P_me) ≥ +1500 mm 时高额加分；Δ_disarm < -500 mm 且可平走躲开时拒绝挥刀。
- **冲刺斩**：覆盖率 ≥ 0.58 且推演完硬直后自身零风险；贴身重叠（≤ body_r）无视角度瞬斩。
- **12 步落水踢**：`Game::step` 完整推演对手 12 步 S_STUN 滑行（含墙面反弹导流），确认第 12 步末圆心停在 C_PIT（覆盖率 ≥ 0.32 即踢）；回程镖真连必杀（Kick-into-Return True Combo）与打断关键读条（S_RECALL / 贴脸蓄势）亦为准入。
- **双阈值迟滞召回**：开阔启动阈值 6600 mm、维持阈值 6000 mm；隔实体不塌墙启动阈值 4200 mm、维持阈值 3300 mm；更直接的做法是用 W1_APPROACH + 反应投掷模拟未来 13 步原地读完 S_RECALL 是否会被命中，安全且走去捡耗时 > 18 步（或隔坑走不到、或敌方守住我镖）即稳定读条。

---

## 8. M7 — BoomerangBot + DART_MAIN

```cpp
struct BoomerangBot {
    GlobalState gs; // gi / mi / bg / hist / sc / pred / ctrl / last_sent / last_t
    void init(const GameInfo& gi);
    Action decide(const Obs& o);
};
```

- `init()`：U1 方向表 + U2 `MapIntel::build()`（15–35 ms，首步限 1000 ms 内）。
- `decide()`：`bg.start_turn()` → 跳步/重开检测 → 单人预测 Game（1 次 step）→ `detect_side_channels` → `pred.update_and_bridge` → `ctrl.search_best_action` → `sanitize_action` 唯一出口 → `hist.push` 记录。
- `LOCAL_DIAG`：每局结束或阵亡帧向 stderr 输出单行结构化诊断（< 200 字节）。

---

## 9. 单步 7.0 ms 预算分解表

| 阶段 | 计算内容 | Game::step 步数上限 | 预估耗时 | 降级 / 熔断策略 |
|------|---------|-------------------|---------|----------------|
| Init (t=0) | 地图指纹、wave_maps、24 向冲刺边、逆向死线 | ~1,500 步 | 15–35 ms（首步限 1000 ms） | 静态上限 |
| L2–L4 感知与桥接 | 侧信道、8 世界 × 4 步桥接、草丛网格、幻影镖、最多 2 次 BFS | 8 × 4 = 32 步 | 0.08–0.18 ms | 固定极小开销 |
| Stage A1 机动快筛 | 34 候选 × 2 世界 × 14 步 | 952 步 | 0.45–0.70 ms | 必跑完 |
| Stage A2 二段精搜 | Top-6 × 8 向 × 3 世界 × 10 步 | 1,440 步 | 0.65–1.05 ms | cpu > 3.5 ms 缩减为 Top-4 × 6 向 |
| Stage B1 出镖评估 | 24 组 × 7 世界 × 15 步 | 2,520 步 | 1.05–1.50 ms | 先解析射线筛 Top-10；cpu > 5.0 ms 截断 |
| Stage B2 近战/踢评估 | 挥砍/格挡/冲刺斩/地形踢 × 5 世界 | ~600–1,100 步 | 0.30–0.55 ms | 远距跳过；cpu > 6.2 ms 硬熔断 |
| **合计** | **全链路满负荷** | **~5,500–6,100 步** | **平均 ~2.1 ms / 峰值 ~4.2 ms** | **sim_steps ≤ 8500 且 cpu ≤ 6.2 ms** |

---

## 10. Config 必读参数全映射

| 参数 | 来源 | 用途 |
|------|------|------|
| delay | cfg.delay | 观测延迟 D（默认 4） |
| body_r / dart_r | cfg.body_r / cfg.dart_r | 碰撞判定圆（720 mm 判定圆） |
| run_v | cfg.run_v | 全速 1000 mm/步基准、草丛膨胀半径 |
| acc | cfg.acc | 加速度（速度平滑） |
| throw_pre | cfg.throw_pre | 出镖蓄势步数（默认 2） |
| slash_reach / block_cos | cfg.slash_reach / cfg.block_cos | 格挡判定 |
| kick_stun | cfg.kick_stun | 被踢滑行步数（默认 12） |
| dash_pre / dash_t / dash_post / dash_cd | cfg.dash_* | 冲刺时序 |
| col_start / col_every | cfg.col_* | 坍缩波次时序（t=240/270/300/330/360） |
| see_r / expose | cfg.see_r / cfg.expose | 视野半径 2500 mm / 暴露 20 步 |
| range | cfg.range | 射程 7200 mm（v3） |
| pick_r | cfg.pick_r | 捡镖离散判定 600 mm |

---

## 11. 12 条引擎防坑核查清单（Codex 实现必读）

1. **免踢保护帧**：`st == S_FREE && timer > 0` 时不可被踢（保护帧），勿误判。
2. **over=false 防惯性落坑**：对手先死后若我方仍在滑动/冲刺，必须置 `g.over = false` 续推至静止。
3. **sanitize_action 防 bad_action**：所有返回动作必过消毒，禁止绕过。
4. **-Werror=return-type**：所有非 void 函数必须有返回值路径。
5. **Game::LM() 堆分配**：init 预烘焙 `wave_maps`，搜索全程 0 次 `make_shared`。
6. **read_map 不传地图名**：`info().M().name` 恒为空串，必须用 FNV-1a 指纹识别。
7. **D_GROUND 捡镖离散判定**：以 `Game::step` 后 `d[me].st == D_HAND` 为准，不用手写几何近似。
8. **S_STUN 第 12 步落坑补推**：H=14 步结束时若仍在 S_STUN，必须推完剩余 timer。
9. **path_next 速度折损**：直接作差会导致移速 50%–70%，必须 `scale_to` 归一化到 1000。
10. **撞墙落地 seg_wall 含边界角点**：手写几何近似必漏，以引擎推演为准。
11. **召回引导 12 步**：S_RECALL 期间不可移动，启动前必须用 W1 模拟 13 步安全性。
12. **窄桥 100 mm 容错**：skybridge 主桥禁止斜向冲刺，必须闭环对齐后水平直穿。

---

*—— v0.2-outline 完 ——*
*交付说明：本轮按教练指示仅做设计与文档产出，未执行本地编译与对局测试（暂无对手与比分数据）。待教练验收后进入第 3 步。*
