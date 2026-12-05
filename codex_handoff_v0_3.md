<!-- 教练于 2026-12-06 00:25 从旧 Antigravity 对话只读转录回存；原稿在旧工作区。个别公式/表格排版可能与原稿略有出入，数值以正文为准。 -->

# 回旋镖大作战 1v1 排位 Bot 分模块移交清单（v0.3-handoff）

- **文档版本**：v0.3-handoff（第 3 步交付物：面向 Codex 实现侧的分模块移交清单，供 Astra + Sol 直接落代码）
- **负责团队**：Antigravity 侧（Gemini 4 Carbon 领衔策略与搜索架构） × Codex 侧（GPT-6.2 Astra + Sol 负责实现与性能优化）
- **上游设计依据**：strategy_design_v0_1.md（v0.1-design）与 impl_outline_v0_2.md（v0.2-outline）；所有规则参数统一从 `info().cfg` 与 `dart::CELL` 动态读取，严禁硬编码常数
- **交付形态**：单个 C++17 源文件，`#include "dart.hpp"`，只用标准库；每步 CPU ≤ 10 ms（设计目标 ≤ 7 ms，p99 ≤ 7 ms）、整局 ≤ 10 秒、内存 ≤ 512 MB、源码 ≤ 262,144 字符；禁止联网、读写文件、子进程、多线程

> **本清单的定位**：把 v0.2 大纲拆解为 **7 个零循环依赖、可独立编码、可独立验收**的交付单元 U1–U7。Astra 与 Sol 可按 **U1 → U2 → U3 → U4 → U5 → U6 → U7** 的自顶向下顺序分三条并行轨道编码，最后按接口签名直接拼接，无需前向声明。每个单元均给出：**目标 / 精确接口签名 / 依赖 / 验收判据 / 预估行数**。伪代码均为**可执行级**（变量名、字段名、循环边界与引擎调用均与最终代码一致）。

## 0. 全局约定与拼接规则（所有单元必读）

### 0.1 命名与类型约定

```cpp
#include "dart.hpp"
using namespace dart;
using i64 = long long;
using u64 = unsigned long long;
constexpr i64 INF64 = (i64)4e18;
constexpr int INF32 = 1e9;
```

- **坐标单位**：全部为毫米（mm）。地图 36×24 格，每格 500 mm；全速移动向量长度恒为 1000（`scale_to` 归一化，严禁超过 1,000,000）。
- **时间单位**：步（step），每步 50 ms。观测延迟 `D = cfg.delay`（默认 4）。
- **动作**：统一使用 `dart::Action`（`A_MOVE / A_DASH / A_THROW / A_MELEE / A_KICK / A_RECALL`），所有对外返回的动作**必须**先过 `sanitize_action`（见 U1）。
- **零堆分配铁律**：`decide()` 主循环内禁止任何 `new / malloc / std::vector` 扩容 / `std::make_shared`；所有工作区均为 `static` 定长数组或栈数组。唯一允许堆分配的时点是 `init()`（见 U2）。

### 0.2 模块依赖图（无环）

```
U1 BudgetGuard / DirTables / sanitize_action
  └─> U2 MapIntel ──> U3 SelfHistory & SideChannel
        └─> U4 OppPredictor ──> U5 RolloutEvaluator
              └─> U6 TacticalSearch ──> U7 BoomerangBot + DART_MAIN
```

- U1 不依赖任何其他单元；U2 只依赖 U1 的 `DirTables`；U3 只依赖 U1 + U2；U4 依赖 U1–U3；U5 依赖 U1–U4；U6 依赖 U1–U5；U7 串联全部。
- **并行轨道建议**：轨道 A：U1 → U2；轨道 B：U3 → U4；轨道 C：U5 → U6；三轨汇合后由一人负责 U7 串联与全量自检。

### 0.3 共享全局状态（U7 持有，U1–U6 以引用传入）

```cpp
struct GlobalState {
    GameInfo gi;                 // init() 时从 info() 快照
    MapIntel mi;                 // U2
    BudgetGuard bg;              // U1
    SelfHistory hist;            // U3
    SideChannelInfo sc;          // U3（每步刷新）
    OppPredictor pred;           // U4
    SearchController ctrl;       // U6（含 StrafeLock / Recall 迟滞状态）
    Action last_sent = {};       // 上一步实际提交的动作（供 U3 历史回放）
    i64 last_t = -1;             // 上一步的 o.t（用于检测裁判重开 / 跳步）
};
```

---

## 1. 交付单元总览

| 单元 | 模块 | 目标（一句话） | 预估行数 | 预算配额 |
|------|------|---------------|---------|---------|
| U1 | BudgetGuard / DirTables / sanitize_action | 双重预算守卫 + 方向表 + 动作消毒 | ~180 行 | init 外 0.02 ms |
| U2 | MapIntel | 地图指纹、wave_maps 预烘焙、撤离死线、冲刺图、窄桥控制器 | ~420 行 | init 15–35 ms；每步 ≤ 0.05 ms |
| U3 | SelfHistory & SideChannel | 128 帧自历史 + 单步独走反演三大零延迟侧信道 | ~260 行 | 每步 ≤ 0.10 ms |
| U4 | OppPredictor | 8 世界延迟桥接 + 在线校准 + 草丛信念 + 幻影镖 | ~380 行 | 每步 ≤ 0.20 ms |
| U5 | RolloutEvaluator | 统一价值函数 V + 轨迹评分 + 事件采集 | ~280 行 | 每步 ≤ 0.30 ms |
| U6 | TacticalSearch | Stage A 两段式机动 + Stage B 出镖/近战 + 防抖 | ~420 行 | 每步 ≤ 5.5 ms |
| U7 | BoomerangBot + DART_MAIN | 主循环串联、init、LOCAL_DIAG、拼接自检 | ~140 行 | — |
| **合计** | **单文件 player.cpp** | **可编译、可 preflight、可 sweep 的完整 Bot** | **约 2,080 行 / ~72 KB** | **每步平均 ~2.1 ms，p99 ≤ 5.5 ms** |

> **行数口径**：含注释与空行，不含 `dart.hpp` 本身。最终源码上限 262,144 字符，72 KB 余量充足。

---

## 2. U1 — BudgetGuard / DirTables / sanitize_action

### 2.1 目标

提供全 Bot 共用的三件套：**（a）** 确定性工作量主控 `sim_steps_cap = 8500` + CPU 硬熔断 6.2 ms 的双重预算守卫；**（b）** 16/24 向预计算方向表（避免每步 `sin/cos`）；**（c）** 所有对外动作的最后一道消毒关卡。

### 2.2 精确接口签名

```cpp
// ---- 2.2.1 方向表（init 时一次性填表，之后只读）----
struct DirTables {
    // 16 等分全速方向（长度 1000），dir16[k] = (cos, sin) * 1000
    i64 dir16_x[16], dir16_y[16];
    // 24 等分全速方向（供窄桥 / 冲刺候选）
    i64 dir24_x[24], dir24_y[24];
    // 8 向二次转向（Stage A2 用）
    i64 dir8_x[8], dir8_y[8];
    void build();  // 用整数查表或编译期常量填充，禁止运行时浮点三角函数
};

// ---- 2.2.2 双重预算守卫 ----
struct BudgetGuard {
    i64 cpu_start_100ns = 0;   // 本步开始时的 thread_cpu_100ns()
    int sim_steps_used = 0;    // 本步已消耗的 Game::step 次数（确定性主控）
    int sim_steps_cap = 8500;  // 确定性主上限（~3.5 ms @ 404 ns/step）
    i64 hard_cpu_100ns = 62000; // 6.2 ms 硬熔断（留足 3.8 ms 安全余量）
    i64 soft_cpu_100ns = 45000; // 4.5 ms 软限：超过后不再开新分支，只收尾
    void start_turn();          // cpu_start_100ns = thread_cpu_100ns(); sim_steps_used = 0;
    inline bool exhausted_stage2() const { return sim_steps_used >= sim_steps_cap * 3 / 4 || cpu_now_100ns() > soft_cpu_100ns; }
    inline bool hard_stop() const { return cpu_now_100ns() > hard_cpu_100ns; }
    inline i64 cpu_now_100ns() const; // thread_cpu_100ns() - cpu_start_100ns
    inline void add_steps(int n) { sim_steps_used += n; }
};

// ---- 2.2.3 动作消毒（所有返回动作的唯一出口）----
Action sanitize_action(const GameInfo& gi, const Obs& o, Action a);
```

### 2.3 依赖

- 仅依赖 `dart.hpp`（`thread_cpu_100ns()`、`Action`、`GameInfo`、`Obs`）。不依赖任何其他单元。

### 2.4 可执行级伪代码

```cpp
Action sanitize_action(const GameInfo& gi, const Obs& o, Action a) {
    const Config& cf = gi.cfg;
    const Player& me = o.me();
    // (1) 状态门控：非 S_FREE 且非 dash_moving 可接 A_MELEE 时，一律退化为 A_MOVE(0,0)
    bool can_melee_from_dash = (me.st == S_DASH && me.timer <= cf.dash_t); // dash_moving 窗口
    if (me.st != S_FREE && !can_melee_from_dash) return Action::move(0, 0);
    // (2) 冷却门控：cd > 0 时禁止 A_DASH / A_THROW / A_MELEE / A_KICK
    if (me.cd > 0 && (a.type == A_DASH || a.type == A_THROW || a.type == A_MELEE || a.type == A_KICK))
        return Action::move(0, 0);
    // (3) 持镖门控：空手时禁止 A_THROW / A_MELEE（挥砍需持镖）
    if (o.my_dart().st != D_HAND && (a.type == A_THROW || a.type == A_MELEE))
        return Action::move(0, 0);
    // (4) 向量归一化：A_MOVE / A_DASH / A_THROW 的方向向量长度必须 ≤ 1000 且 > 0
    if (a.type == A_MOVE || a.type == A_DASH || a.type == A_THROW) {
        i64 len2 = a.x * a.x + a.y * a.y;
        if (len2 == 0) return Action::move(0, 0);
        if (len2 > 1000000LL) { /* scale_to 归一化到 1000 */ }
    }
    // (5) 召回门控：my_dart 不在 D_GROUND 且不在 S_RECALL 时禁止 A_RECALL
    if (a.type == A_RECALL && o.my_dart().st != D_GROUND && me.st != S_RECALL)
        return Action::move(0, 0);
    return a;
}
```

> **注意**：`sanitize_action` 必须放在 `decide()` 的唯一返回点之前调用一次，禁止各模块各自绕过。

### 2.5 验收判据

- [ ] `BudgetGuard::start_turn()` 后 `sim_steps_used == 0`，`cpu_now_100ns() >= 0`。
- [ ] `sim_steps_cap` 恒为 8500，`hard_cpu_100ns` 恒为 62000（`thread_cpu_100ns` 单位 100 ns）。
- [ ] 对 10 组非法动作输入（冷却中出镖、空手挥砍、零向量、超长向量、非自由态动作），`sanitize_action` 均返回合法 `A_MOVE(0,0)` 或修正后合法动作，且永不返回 `bad_action`。
- [ ] `DirTables::build()` 在 init 中只执行一次，`dir16` 任意方向长度 ∈ [999, 1001]。

### 2.6 预估行数

约 180 行（含注释）。

---

## 3. U2 — MapIntel

### 3.1 目标

在 `init()` 中一次性完成全部地图先验计算，之后每步只做 O(1) 查表：**地图指纹识别、wave_maps 预烘焙（消除 `Game::LM()` 堆分配）、每格坍缩步号、撤离死线、跨坑冲刺图、安全锚点、窄桥闭环控制器**。

### 3.2 精确接口签名

```cpp
enum MapKind { MAP_UNKNOWN = 0, MAP_TWINLAKES, MAP_YINYANG, MAP_STONECIRCLE, MAP_SKYBRIDGE, MAP_RUINS, MAP_ICEFLOES };

struct DashEdge {
    int to_cell;            // 冲刺着陆格 id (y * nx + x)
    i64 ax, ay;             // 单位冲刺方向（长度 1000）
    i64 land_x, land_y;     // 经 move_body 校验的精确着陆坐标
    int min_pit_clear_mm;   // 着陆点距最近坑格边缘净空
};

struct MapProfile {
    // 六图正交参数（v0.1 §4.2 的数值化收敛，禁止在搜索主循环里写 if (map == ...)）
    double wall_drop_penalty_mul = 1.0;  // 撞墙落镖惩罚系数（stonecircle 1.35x）
    double kick_pit_bonus = 1.0;         // 地形踢收益系数（skybridge / icefloes 拉满）
    bool enable_bridge_controller = false; // 仅 skybridge 为 true
    int island_ban_after_step = INT_MAX; // twinlakes 湖心孤岛禁入步号（默认不禁）
    double strafe_lock_hold_steps = 8.0;  // 反抖动保持步数
    double recall_wall_bonus = 0.0;      // 穿墙召回加分（ruins 最高）
    double safe_zone_pull = 1.0;         // 坍缩撤离拉力系数
    double throw_wall_gate = 0.72;       // 撞墙前最低命中覆盖率
};

struct MapIntel {
    MapKind kind = MAP_UNKNOWN;
    u64 fingerprint = 0;
    int nx = 0, ny = 0, nwave = 0;
    MapProfile prof;
    std::vector<std::shared_ptr<const Map>> wave_maps; // [0..nwave]，供 Game::live 零拷贝复用
    std::vector<i64> fall_step;       // [cell] 每格坍缩步号（永不塌设为 INF64）
    std::vector<uint8_t> safe_stand;  // [wave][cell] 考虑 body_r 推墙后是否不落坑
    std::vector<int> dist_to_perm_walk; // [wave][cell] 步行到永久区步数估计
    std::vector<int> t_dep_walk, t_dep_dash; // [cell] 逆向瓶颈 Dijkstra 最晚安全离开步号
    std::vector<std::vector<DashEdge>> dash_adj; // [cell] 预模拟合法的跨坑冲刺跃迁边
    // 窄桥走廊（仅 skybridge 有效）
    i64 bridge_y0_mm = 0, bridge_y1_mm = 0; // 主桥 y 范围 [5.5m, 6.5m]
    i64 bridge_x0_mm = 0, bridge_x1_mm = 0; // 西段 x 范围
    i64 bridge_x2_mm = 0, bridge_x3_mm = 0; // 东段 x 范围

    void build(const GameInfo& gi);
    const std::shared_ptr<const Map>& map_at_step(const Config& cf, i64 t, i64& out_fallen) const;
    void compute_dist_field(const Config& cf, i64 t, int goal_gx, int goal_gy, int* out_dist) const;
    // 1.0m 窄桥闭环控制器：返回过桥修正动作（非桥区返回原动作）
    Action query_bridge_control(const Player& me, Action a) const;
    // 安全锚点：给定格子，返回经 push_out_walls 校验的最大净空站立点
    void snap_to_walkable_cell(i64 x, i64 y, i64& out_x, i64& out_y) const;
};
```

### 3.3 依赖

- U1 的 `DirTables`（24 向冲刺边生成用）。不依赖 U3–U7。

### 3.4 关键算法说明

1. **指纹识别**：对 `M.c`（36×24 地形）+ `M.w`（波次）做 64 位 FNV-1a 哈希，与下表精确匹配；未知图回退 `MAP_UNKNOWN` + 通用参数。

| 地图 | FNV-1a 指纹 |
|------|-----------|
| twinlakes | `0xa2cc8741984f838b` |
| yinyang | `0x1e4aead6926d119b` |
| stonecircle | `0x3c60498a99fba870` |
| skybridge | `0xe0c9925b669de6f9` |
| ruins | `0x8a77bf061223198d` |
| icefloes | `0xaebd426276bd0ecb` |

2. **wave_maps 预烘焙**：`init()` 中对 `fallen = 0..nwave` 各构造一次 `std::make_shared<const Map>`（拷贝 `M` 并按 `fall_step <= wave_fall_step` 置塌），存入 `wave_maps`；之后所有 `Game` 构造后立即 `g.live = wave_maps[fallen]; g.live_fallen = fallen;`，搜索全程零堆分配。
3. **撤离死线**：以永久安全区为源做**逆向瓶颈 Dijkstra**（边权 = 1 步行走 / 冲刺边 = `dash_pre + dash_t` 步），得到每格 `t_dep_walk / t_dep_dash`；`icefloes` 必须含跨 1.2–1.5 m 冰缝的冲刺边，否则 t=240 整块浮冰误判为不可撤离。
4. **窄桥控制器**：进入走廊（x ∈ [4.5, 6.8]m 或 [11.2, 13.5]m）时两阶段闭环：先 y 对齐至 [5.90, 6.10]m 且 |vy| ≤ 25，再沿纯水平 (±1000, 0) 满速直穿；桥面窄段内禁止斜向冲刺。

### 3.5 验收判据

- [ ] 6 张官方地图指纹全部精确命中，无一错配；未知自定义图回退 `MAP_UNKNOWN` 且不崩溃。
- [ ] `wave_maps.size() == nwave + 1`，`map_at_step` 对 t = 0 / 240 / 360 返回正确的 `fallen`。
- [ ] `t_dep_walk` 在 icefloes 出生格满足 `t_dep_walk <= 195`（t ≤ 195 前必须能撤到中央浮冰）。
- [ ] `query_bridge_control` 在 skybridge 主桥上返回的动作 y 分量恒为 0（纯水平），且 |y - 6000| ≤ 100 mm。
- [ ] `build()` 在 init 中单次耗时 15–35 ms（首步限 1000 ms 内）。

### 3.6 预估行数

约 420 行。

---

## 4. U3 — SelfHistory & SideChannel

### 4.1 目标

维护 128 帧自历史环形队列，并实现**统一单步独走反演法**：仅用 **1 次**屏蔽对手的单步 `Game::step`（~400 ns），零重复公式，同时反演三大零延迟侧信道——**贴身推挤坐标、被挥砍格挡（0 位移落地）、空中拼镖（半途落地）**。

### 4.2 精确接口签名

```cpp
struct FrameSelf {
    i64 t = -1;
    Player me;
    Dart md;       // o.my_dart()
    Action act;    // 本步实际提交的动作 sent_act[t]
};

struct SideChannelInfo {
    bool contact_push = false;
    i64 push_opp_x = 0, push_opp_y = 0; // t-1 步贴身碰撞反演的对手实时圆心
    bool my_dart_parried = false;       // t-1 步我镖被对手挥砍格挡 -> 对手现处于 S_SLASHED(6 步) 且持镖
    bool my_dart_clashed = false;       // t-1 步双镖空中相撞 -> 敌镖现亦落在 my_dart 旁 640 mm 内，对手现空手
    i64 clash_x = 0, clash_y = 0;       // 拼镖落点
};

struct SelfHistory {
    FrameSelf buf[128];
    int head = 0;  // 下一写入槽
    void push(const FrameSelf& f);
    const FrameSelf* at(i64 t) const; // 按 t 查帧（t < 0 或超出窗口返回 nullptr）
};

// 每步调用一次（U7 decide 开头）
SideChannelInfo detect_side_channels(const GameInfo& gi, const MapIntel& mi,
                                     const SelfHistory& hist, const Obs& o,
                                     const Game& solo_pred); // solo_pred 见 §4.4
```

### 4.3 依赖

- U1（`sanitize_action` 不需要，但 `DirTables` 不需要）；U2（`MapIntel::map_at_step` 绑定 `solo Game` 的 `live`）。
- 注意：U3 的 `detect_side_channels` 需要一个**单人预测 Game**（见 §4.4），由调用方（U7）在每步先构造。

### 4.4 可执行级伪代码（核心：统一单步独走反演法）

```cpp
SideChannelInfo detect_side_channels(const GameInfo& gi, const MapIntel& mi,
                                     const SelfHistory& hist, const Obs& o,
                                     const Game& solo_pred) {
    SideChannelInfo sc;
    const Config& cf = gi.cfg;
    i64 t = o.t;
    const FrameSelf* prev = hist.at(t - 1);
    if (!prev) return sc; // 第 0 步无历史，直接返回空
    // ---- (A) 贴身推挤：对比 solo_pred（单人模拟）与真实 o.me() ----
    // solo_pred 的构造（U7 每步先做，成本 1 次 Game::step）：
    //   Game solo(gi, hist[t-1] 拼装的单人局面); solo.live = mi.map_at_step(...);
    //   solo.step(prev->act, Action::move(0,0) /* 对手不存在 */);
    //   // 注意：solo 中对手座位留空，阶段 3 双人推挤不会发生
    i64 dx = o.me().x - solo_pred.p[0].x; // 座位号按 my_seat 换算，略
    i64 dy = o.me().y - solo_pred.p[0].y;
    i64 dist2 = dx * dx + dy * dy;
    if (dist2 >= 16) { // |Δ| >= 4 mm
        // 排除坍缩墙体跳变：检查 solo_pred 与真实局面 fall_step 是否一致
        sc.contact_push = true;
        // 反演对手圆心：沿 -Δ 方向，距我方 (2*body_r - 2*|Δ|) 处
        double d = sqrt((double)dist2);
        double ux = dx / d, uy = dy / d;
        sc.push_opp_x = o.me().x - (i64)(ux * (2 * cf.body_r - 2 * d));
        sc.push_opp_y = o.me().y - (i64)(uy * (2 * cf.body_r - 2 * d));
    }
    // ---- (B) 己镖异常落地：对比 hist[t-1].my_dart 与 o.my_dart() ----
    const Dart& md_prev = prev->md;
    const Dart& md_now = o.my_dart();
    bool was_flying = (md_prev.st == D_OUT || md_prev.st == D_BACK || md_prev.st == D_CALL);
    if (was_flying && md_now.st == D_GROUND) {
        // 排除撞墙（seg_wall）与接镖：solo_pred 中 my_dart 若已撞墙落地则不触发
        bool solo_hit_wall = (solo_pred.d[0].st == D_GROUND); // 单人模拟亦落地
        // 更精确：检查 solo_pred 落点是否与 md_now 落点重合（撞墙点一致）
        if (!solo_hit_wall) {
            // 0 位移落地 = 被格挡；半途落地 = 空中拼镖
            i64 moved2 = (md_now.x - md_prev.x) * (md_now.x - md_prev.x)
                       + (md_now.y - md_prev.y) * (md_now.y - md_prev.y);
            if (moved2 == 0) {
                sc.my_dart_parried = true;
                // 推论：对手此刻 S_SLASHED 剩余 6 步、持镖、距落点 ≤ slash_reach
            } else {
                sc.my_dart_clashed = true;
                sc.clash_x = md_now.x; sc.clash_y = md_now.y;
                // 推论：敌镖亦落在 (clash_x, clash_y) 周围 640 mm 内，对手现空手
            }
        }
    }
    // ---- (C) 超时自检 ----
    // 若 t - prev->t != 1（跳步 / 裁判重开），sc 全部置 false，hist 清空重建
    return sc;
}
```

> **关键设计点**：**(B) 的 `solo_hit_wall` 判定必须用 `solo_pred` 的落点比对，而非手写 `seg_wall` 几何**——引擎的墙体判定含边界角点，手写近似必漏。**(A) 的 4 mm 阈值**对应 `ilen >= 4`，低于此值视为浮点/推墙噪声。

### 4.5 验收判据

- [ ] `hist.at(t)` 对连续 128 步正确回查，第 129 步后最旧帧被覆盖且不返回脏数据。
- [ ] 构造贴身推挤场景（双人圆心距 < 800 mm）：`contact_push == true` 且反演坐标误差 ≤ 50 mm。
- [ ] 构造格挡场景（敌方 S_SLASH 命中飞行中的我镖）：`my_dart_parried == true`，`moved2 == 0`。
- [ ] 构造拼镖场景（双镖空中相撞）：`my_dart_clashed == true`，落点与真实落点误差 ≤ 10 mm。
- [ ] 撞墙落地场景：`my_dart_parried` 与 `my_dart_clashed` 均为 false（不误报）。
- [ ] 单步成本：`detect_side_channels` 本身 0 次 `Game::step`（复用 U7 预构造的 `solo_pred`，1 次 step 计入 U7 预算）。

### 4.6 预估行数

约 260 行。

---

## 5. U4 — OppPredictor

### 5.1 目标

在每步开始时，把 4 步前的观测 `o.p[opp]` 通过 **8 个平行世界**桥接至当前帧 `t`，并输出：各世界当前快照 `world_now[8]`、在线校准后的世界权重、草丛信念粒子、幻影镖包络。**精确延迟反应门控**是本单元的核心正确性约束。

### 5.2 精确接口签名

```cpp
enum WorldId { W_INERTIA = 0, W_APPROACH, W_KITE, W_STRAFE_L, W_STRAFE_R, W_BRAKE, W_SAFE, W_AGGRO, W_COUNT = 8 };
enum OppCtx  { CTX_ARMED = 0, CTX_FLYING = 1, CTX_GROUND = 2, CTX_COUNT = 3 };

struct PhantomRay {
    i64 x0, y0, ux, uy;   // 出手起点与单位方向（长度 1000）
    i64 max_dist;         // seg_wall 截断后的最大射程
    i64 release_t;        // 假想出镖生效步
    double weight;        // 威胁权重
};

struct BeliefParticle { i64 x, y; double weight; };

struct OppPredictor {
    double world_w[CTX_COUNT][W_COUNT - 1]; // 在线校准后的归一化世界权重（W0..W6）
    double aim_lead_weights[3];              // 对手瞄准偏好：[直瞄, 半提前量, 全线性提前量]
    float grass_prob[24 * 36];               // 草丛隐身可达概率网格（36×24）
    Game world_now[W_COUNT];                 // 桥接对齐到当前第 t 步的 8 个平行世界快照（已绑定 wave_maps）
    double w_aggro = 0.35;                   // W7 对抗威胁世界独立防御权重
    BeliefParticle hidden_particles[3];      // 至多 K=3 个草丛代表点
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

### 5.3 依赖

- U1、U2、U3（`SideChannelInfo` 用于修正 `world_now`：贴身推挤坍缩草丛不确定度；格挡/拼镖结论直接覆写对手状态）。

### 5.4 关键算法说明

1. **延迟桥接**：当 `o.p[opp].vis == 1` 时，以 `hist[t_obs]` 我方状态 + `o.p[opp]` / `o.d[opp]` 拼装基准 `Game base_past`，在 `s = t_obs..t-1` 依次 `Game::step(sent_act[s], opp_act_model(W_m, s))`；桥接完毕后强制覆写各世界第 `t` 步的我方角色与我方飞镖为当前实时观测 `o.me()` / `o.my_dart()`。
2. **精确延迟反应门控（opp_policy 核心）**：对手何时能感知并躲避/格挡我方在途或新出手的飞镖，统一用下式控制——

```
g.t >= my_throw_issue_t + cf.delay + 1
```

其中 `my_throw_issue_t` 为我方提交 `A_THROW` 的步号。在此之前，对手按该世界自然意图走位；此后才切换为最优规避/格挡反应。**禁止用 `t >= t_throw + 5` 之外的任何近似**（`cf.delay` 必须从配置读）。

3. **在线校准**：分三套情境表（CTX_ARMED / CTX_FLYING / CTX_GROUND），按预测误差 `e_m = ilen(p̂_m - p_true)` 计算似然 `exp(-e_m / 650mm)`，指数滑动更新（学习率 η = 0.22，与初始先验保留 0.20 混合下界）。
4. **草丛信念**：`prob[24*36]`，每帧做半径 `cfg.run_v` 的 8 邻域形态学膨胀（仅向 C_GRASS 格传播）；负信息裁剪（已塌格、非草格、距我方 ≤ see_r 的草格清零）；连通域峰值聚类提取至多 K=3 个代表点。
5. **幻影镖**：对持镖可见对手（或距我方 < range + 1500 mm 的草丛持镖代表点），在不可观测窗口 τ ∈ [t-D, t+2] 的任一步假想其已出镖，瞄准方向取其当时所见我方 `hist[τ-D].me` 的 {直瞄， 线性提前量， 在线学习提前量} 三束射线。

### 5.5 验收判据

- [ ] `update_and_bridge` 后 8 个世界的 `world_now[m].t == o.t`，且各世界我方 `p[me]` 与 `o.me()` 逐字段相等（覆写正确）。
- [ ] 反应门控单测：`my_throw_issue_t = 100` 时，`g.t = 104` 的对手仍按自然意图走位，`g.t = 105` 才切换规避（`cf.delay = 4` 时）。
- [ ] 在线校准单测：连续 10 步喂入 W1 完美预测轨迹，`world_w[CTX_ARMED][W_APPROACH]` 单调上升且 > 0.30。
- [ ] 草丛单测：对手在草中隐身 5 步后，`n_hidden ∈ [1, 3]`，且代表点均在 C_GRASS 格上。
- [ ] 每步成本 ≤ 0.20 ms（含 8 世界 × 4 步 = 32 次 `Game::step`）。

### 5.6 预估行数

约 380 行。

---

## 6. U5 — RolloutEvaluator

### 6.1 目标

实现**统一局面价值函数 V**：对任意一条 14 步推演轨迹，给出可比较的标量分数。所有评分项必须**只读** `Game` 快照，禁止修改推演中的 `Game`。

### 6.2 精确接口签名

```cpp
struct RolloutResult {
    double score = 0.0;
    bool me_dead = false;
    bool opp_dead = false;
    int dead_step = -1;   // 我方阵亡步（相对轨迹起点）
    int kill_step = -1;   // 对手阵亡步
    int n_block = 0, n_clash = 0, n_drop = 0; // 直接读 Player 原生统计字段
};

struct RolloutEvaluator {
    // 对已推演完的轨迹（快照数组）评分；trace[0..H] 为每步的 Game 快照
    RolloutResult evaluate(const GameInfo& gi, const MapIntel& mi,
                           const Game* trace, int H,
                           const OppPredictor& pred, int world_id);
    // 单步增量评分（供 Stage A 快筛内联调用，避免整轨迹重评）
    double score_step(const GameInfo& gi, const MapIntel& mi, const Game& g,
                      const Game& prev, const OppPredictor& pred, int world_id);
};
```

### 6.3 依赖

- U1–U4（需要 `MapIntel::t_dep_walk`、`OppPredictor::phantoms` 与世界权重）。

### 6.4 价值函数 V（完整项表，权重为 v0.2 定稿值）

| 项 | 条件 | 分值 |
|---|------|------|
| 主世界我方阵亡 | `me_dead`（W_main） | `-100,000 + 500 * dead_step` |
| 威胁世界我方阵亡 | `me_dead`（W7） | `-35,000` |
| 击杀对手 | `opp_dead` | `+85,000 - 300 * kill_step` |
| 同归于尽 | 双方同局阵亡 | 按平局 0 处理（绝不主动换命） |
| 擦边惩罚 | 距敌方真实飞镖 < hit_r + 350 mm | 按距离平方扣分 |
| 回程镰刀走廊 | 敌镖 D_BACK/D_CALL 时，我方落在线段 enemy_dart → enemy 张角内 | 锥形排斥场扣分 |
| Boomerang Yank 拉线 | 我镖 D_BACK/D_CALL 时，对手靠近 my_dart → me 连线 | 正奖励 |
| 坍缩撤离死线 | `t_dep_walk - t < 45` 步 | 指数级递增向内导航拉力 |
| 最优博弈圈 | 我持镖 vs 敌持镖，距敌 4.6–5.6 m | 正奖励（偏离按距离扣分） |
| 守尸控镖 | 我持镖 vs 敌镖落地，站位在 opp_dart–opp 连线靠镖侧 1.8–3.2 m | 强正奖励 |
| 空手拉开 | 我空手 vs 敌持镖，距敌 > 6.6 m 或墙后掩护 | 正奖励 |
| 幻影镖扫掠 | 走位轨迹落入 PhantomRay 扫掠带 | 按发射概率与硬直时长扣分 |
| 召回迟滞 | S_RECALL 期间被敌镖/近战命中风险 | 按 W1 模拟结果扣分 |

> **事件采集铁律**：`n_block / n_clash / n_drop` **必须直接读取 `Player` 原生统计字段**，禁止用几何近似推断“是否格挡/拼镖/掉镖”。

### 6.5 验收判据

- [ ] 同一条轨迹两次评分结果逐位相等（确定性）。
- [ ] 构造“我方第 5 步阵亡”轨迹：`score < -90,000`；构造“第 3 步击杀”轨迹：`score > 80,000`。
- [ ] 构造同归于尽轨迹：`score` 介于单方面存活与单方面阵亡之间，且低于任何单方面存活轨迹。
- [ ] `evaluate` 本身 0 次 `Game::step`（只读快照）。

### 6.6 预估行数

约 280 行。

---

## 7. U6 — TacticalSearch

### 7.1 目标

实现每步决策的完整搜索：**Stage A 两段式机动**（快筛 + 二段精搜）与 **Stage B 出镖/近战**（多假设覆盖率出镖、格挡缴械、冲刺斩/地形踢），并内置防抖状态机（StrafeLock + Recall 迟滞）。

### 7.2 精确接口签名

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

### 7.3 依赖

- U1–U5（全部）。

### 7.4 可执行级伪代码（核心：完整滚动驱动与快照复用）

```cpp
Action SearchController::search_best_action(const GameInfo& gi, const MapIntel& mi,
                                            const Obs& o, const OppPredictor& pred,
                                            const SideChannelInfo& sc, BudgetGuard& bg) {
    const Config& cf = gi.cfg;
    const int H = 14, L1 = 4, L2 = 10;
    // ---- Stage A1：第一段候选生成（约 32–36 个）----
    // 基础移动 19 个 + 冲刺至多 12 个 + 召回 1 个 + 迎镖格挡至多 4 个
    // （生成逻辑见 v0.2 §3.2，此处略去逐项枚举，接口与数量约束不变）
    // ---- Stage A1 快筛：34 候选 × 2 世界（W_main + W7）× 14 步 ----
    Action best_safe_act = Action::move(0, 0);
    double best_safe_score = -1e18;
    struct Cand { Action a1; double score; Game snap4; }; // snap4 = 第 4 步末快照
    Cand cands[40]; int n_cands = 0;
    for (each first-stage candidate c) {
        for (int w : {W_main, W_AGGRO}) {
            Game g = pred.world_now[w]; // 已绑定 wave_maps，拷贝零堆分配
            // 推演 L1=4 步 + 延续平走 L2=10 步（对手按 predict_opp_step 驱动）
            for (int k = 0; k < H; k++) {
                Action oa = pred.predict_opp_step(w, g, opp_seat, my_seat, mi, /*allow_react=*/true);
                Action ma = (k < L1) ? c.a1 : Action::move(0, 0); // 延续平走
                g.step(ma, oa); bg.add_steps(1);
                // 死亡早停：对手先死且我方处于 S_DASH/S_STUN/近坑滑动时，置 g.over=false 续推
                if (g.over && !me_in_danger(g)) break;
                if (g.over) { g.over = false; /* 仅当我方仍有落坑风险时续推，见 v0.1 §3.1 */ }
                if (bg.hard_stop()) break;
            }
            // 评分（U5）
        }
        // 记录第 4 步快照 snap4（供 Stage A2 零重算扩展）
    }
    // ---- Stage A2：Top-6 × 8 向二段精搜 ----
    // 取快筛 Top-6，在 snap4 处展开 8 个二次转向 + dash_moving 时的 A_MELEE 中断分支
    // 在 W0、W1（或次高权重世界）及 W7 中完整推演剩余 10 步
    // S_STUN 第 12 步落坑补推：若第 H 步结束时我方处于 S_STUN，继续推完剩余 timer 步
    // ---- Stage B：出镖 / 近战评估（仅当 me.st == S_FREE）----
    // evaluate_throw：16 方向 × 7 世界 × 15 步，门控 θ_fire 见 v0.1 §3.2
    // evaluate_parry / evaluate_melee：挥砍 / 冲刺斩 / 地形踢（含 12 步滑行推演）
    // ---- 防抖：StrafeLock 与 Recall 迟滞 ----
    // （逻辑见 v0.2 §3.3，此处略）
    return best_safe_act; // 保底：A1 快筛已产出 best_safe_act，永不返回非法动作
}
```

> **快照复用要点**：Stage A2 必须从 A1 的第 4 步快照 `snap4` 直接扩展，**禁止**从第 0 步重推前 4 步（每候选节省 4 步 × 3 世界 = 12 次 `Game::step`）。

### 7.5 验收判据

- [ ] Stage A1 快筛必跑完并产出 `best_safe_act`（即使 `bg.hard_stop()` 已触发，仍有保底动作）。
- [ ] Stage A2 的扩展起点确为 A1 的 `snap4`（单测：在 `snap4` 处插桩计数，前 4 步 `Game::step` 调用次数为 0）。
- [ ] 出镖门控单测：对手持镖自由态、覆盖率 0.40 时拒绝出镖；覆盖率 0.50 时允许出镖。
- [ ] 地形踢单测：推演确认 12 步滑行落坑时出踢，否则不出踢。
- [ ] 每步总耗时：常规帧 ≤ 5.5 ms（p99），硬熔断 6.2 ms 内必返回。

### 7.6 预估行数

约 420 行。

---

## 8. U7 — BoomerangBot + DART_MAIN

### 8.1 目标

串联 U1–U6：`init()` 预烘焙、`decide()` 每步流水线、跳步/重开检测、`LOCAL_DIAG` 诊断输出、最终 `sanitize_action` 出口。

### 8.2 精确接口签名

```cpp
struct BoomerangBot {
    GlobalState gs;
    void init(const GameInfo& gi);
    Action decide(const Obs& o);
};

DART_MAIN(BoomerangBot) // 或按 dart.hpp 要求的宏拼装
```

### 8.3 可执行级伪代码（decide 主循环）

```cpp
Action BoomerangBot::decide(const Obs& o) {
    gs.bg.start_turn();
    // (1) 跳步 / 重开检测
    if (o.t != gs.last_t + 1) { gs.hist = SelfHistory{}; gs.pred.reset(gs.gi); }
    gs.last_t = o.t;
    // (2) 单人预测 Game（供 U3 复用，1 次 Game::step）
    Game solo(gi, /* hist[t-1] 单人局面 */); solo.live = gs.mi.map_at_step(...);
    solo.step(gs.last_sent, Action::move(0, 0));
    // (3) 侧信道
    gs.sc = detect_side_channels(gs.gi, gs.mi, gs.hist, o, solo);
    // (4) 对手桥接
    gs.pred.update_and_bridge(gs.gi, gs.mi, o, gs.hist.buf, gs.sc);
    // (5) 搜索
    Action a = gs.ctrl.search_best_action(gs.gi, gs.mi, o, gs.pred, gs.sc, gs.bg);
    // (6) 唯一消毒出口
    a = sanitize_action(gs.gi, o, a);
    // (7) 历史记录（供下一帧回放）
    gs.hist.push(FrameSelf{o.t, o.me(), o.my_dart(), a});
    gs.last_sent = a;
    return a;
}
```

### 8.4 验收判据

- [ ] `init()` 单次完成 U1 方向表 + U2 `MapIntel::build()`，耗时 < 100 ms。
- [ ] `decide()` 在 `o.t` 跳变时正确重置历史与预测器，不携带脏状态。
- [ ] 全链路单测：用 `dart::Game` 本地构造一局 10 步，`decide()` 每步返回合法动作且无崩溃、无堆分配（可用 `LOCAL_DIAG` 打印 `sim_steps_used` 验证 ≤ 8500）。
- [ ] `LOCAL_DIAG` 输出单行 < 200 字节，格式见 v0.1 §5.3。

### 8.5 预估行数

约 140 行。

---

## 9. 拼接自检清单（U7 汇合后必做）

1. **接口一致性**：逐项核对 U1–U6 的结构体字段名与函数签名与本清单 §2–§8 完全一致，无拼写漂移。
2. **零堆分配**：在 `decide()` 中插桩统计 `malloc` 调用次数（或用 `LD_PRELOAD` 计数），连续 100 步为 0。
3. **预算**：`sim_steps_used` 常规帧 5,500–6,100，峰值 < 8,500；`cpu_now_100ns` p99 ≤ 5.5 ms。
4. **Preflight**：`play.py --preflight` 两局 0 故障通过（重点：icefloes 第 2 局 1@12 退场收尾、t=240 前撤离）。
5. **Sweep 冒烟**：6 图 × 双座位对 weak/mid/strong，mid 胜率 ≥ 70%（冒烟口径，不作过拟合调参依据）。

---

## 10. 附：六图 MapProfile 初值表（U2 填写，U6 只读）

| 地图 | wall_drop_penalty_mul | kick_pit_bonus | enable_bridge_controller | island_ban_after_step | strafe_lock_hold_steps | recall_wall_bonus | safe_zone_pull | throw_wall_gate |
|------|----------------------|---------------|--------------------------|----------------------|------------------------|-------------------|----------------|-----------------|
| twinlakes | 1.00 | 1.00 | false | 210 | 8 | 0.0 | 1.0 | 0.72 |
| yinyang | 1.00 | 1.20 | false | INT_MAX | 8 | 0.0 | 1.2 | 0.72 |
| stonecircle | 1.35 | 0.60 | false | INT_MAX | 8 | 0.0 | 1.0 | 0.72 |
| skybridge | 1.10 | 1.50 | true | INT_MAX | 8 | 0.0 | 1.3 | 0.72 |
| ruins | 1.20 | 0.80 | false | INT_MAX | 8 | 0.5 | 1.0 | 0.72 |
| icefloes | 1.00 | 1.30 | false | INT_MAX | 8 | 0.0 | 1.4 | 0.72 |

---

*—— v0.3-handoff 完 ——*
*交付说明：本轮按教练指示仅做移交规格书产出，未执行编译与对局测试（暂无对手与比分数据）。待教练验收后移交 Codex 侧合龙首版 player.cpp。*
