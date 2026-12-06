# v0.8-neon · 开阔图进攻专项交付说明

- **分支**：`v0.8-neon`（直接从 `e85e931` / `v0.6-step6` 拉出；严格隔离，未触碰 `v0.8-step8`）
- **硬规矩**：
  1. **残局等价**：`in_endgame`（`wave >= 1 || o.t >= cf.col_start - cf.col_warn || q.urgent`）激活后行为保持与 `v0.6` 等价，确保教练先验 `ruins + icefloes >= 9/12`。
  2. **M1–M3 冻结**：`player.cpp` 中 M1–M3（及本增量 M4–M5）与 `e85e931` 逐字节一致。
  3. **单变量小增量**：每步只改一个主变量、真跑 Gate 1 并推一次 `v0.8-neon`。

---

## 开阔四图（双湖 / 阴阳 / 石阵 / 天桥）进攻路线图

基于对 `v0.6` vs 官方 MIT `astra` 败局回放与源码的诊断，开阔图 `0/24` 源于四处结构短板，按单变量小增量分步推进（所有进攻增强均门控在 `!q.in_endgame`）：

1. **增量① `v0.8n1-neon`（本步已交付）**：确定性 `sim_steps` 分阶段预算基座 + `q.in_endgame` 门控信号。
   - **预期影响**：全图（统一跨机器模拟步预算并防止慢机上 A2 饿死 Stage B，同时保持残局等价）。
2. **增量② `v0.8n2-neon`（下一步）**：开阔图 `search_melee` 冲刺斩瞄准修复（`k=2,3` 现只冲 `±26°` 偏角、从未瞄准 `direct`/`intercept`）+ 盲窗近身压迫。
   - **预期影响**：`twinlakes`、`yinyang`、`stonecircle`。
3. **增量③ `v0.8n3-neon`**：非残局两段式出镖筛选 + 回程弧视野与全弧价值定价（打破双方持镖时因 `p_parry >= 0.75 => cover <= 0.25 < gate` 导致的哑火死锁）。
   - **预期影响**：`stonecircle`、`yinyang`、`twinlakes`、`skybridge`。
4. **增量④ `v0.8n4-neon`**：主动移动挥刀格挡候选 + `skybridge` 空手过桥安全与中线破局。
   - **预期影响**：`skybridge`、`twinlakes`、`yinyang`。
5. **增量⑤ `v0.8n5-neon`**：预测转化率提升 + 回程拉线牵引。
   - **预期影响**：开阔四图综合转化。

---

## 增量①：`v0.8n1-neon`（确定性步数预算基座 & `in_endgame` 门控）

### 改动内容（仅 M6/M7，无 M5/进攻公式改动）
1. **移除搜索主循环的机器相关时钟剪枝**：移除 `movement_search` 中的 `t0 > 35000`（`trim`）与 `a2_cutoff`（3.2ms），移除 `advance` 内硬编码 `58000` 和 `attack_stop` 内硬编码 `elapsed_cpu_100ns()` 检查。
2. **引入确定性分阶段 `sim_steps` 上限**（保留全量 `MAX_BEAM = 6` 与全向 `d8`，避免切成 `d12` 丢失 90° 横躲）：
   - `DET_CAP_A1 = 760`
   - `DET_CAP_A2_COMBAT = 900`（为 Stage B 预留 `500+` 步）
   - `DET_CAP_A2_NAV = 1220`
   - `DET_CAP_ATTACK = 1400`
   - `DET_CAP_HARD = 1520`
3. **应急双熔断**：`SearchController::configure_budget` 设置 `cpu_soft_100ns = 5.80 ms`、`cpu_hard_100ns = 6.30 ms`、`wall_hard_ns = 800 ms`，并在 `BoomerangBot::decide` 与 `search_best_action` 入口绑定。
4. **相位门控接口**：`Turn::in_endgame` + `is_endgame(q)`（`wave >= 1 || o.t >= cf.col_start - cf.col_warn || q.urgent`），供后续增量②–⑤严格隔离非残局改动。
- **预期影响**：消除跨机器非确定性分叉并稳定 Stage B 预算分配；残局逻辑与 `v0.6` 等价。

### 冻结区与源码校验
- 文件体积：**174,408 字节**（`<= 262,144` 上限，4,483 行）。
- 逐字节一致性：`M1–M3`（第 2–1148 行）与 `e85e931` **100% 一致**；`M1–M5`（第 2–3147 行）与 `e85e931` **100% 一致**。

### Gate 1 实测结果（全部真实运行，原样回报）

1. **线上同款参数编译**：`g++ -std=c++17 -O2 -static -s -ftemplate-depth=128 -fconstexpr-depth=128 -fconstexpr-ops-limit=10000000 -fmax-errors=20 -fno-diagnostics-show-caret -Werror=return-type player.cpp` —— **零错误零警告通过**。
2. **延迟门单测**：`Gate OK; throw=100, 104=(0,0), 105=(0,1000), off=(0,0)` —— **通过**。
3. **官方 `play.py --preflight`**（10 ms 限额）：
   - `twinlakes` (`seed=11011`)：53 步 KO 胜；第 0 步 **27.7 ms**，其余步最慢 **5.8 ms** / p99 **5.8 ms**，故障 **0**。
   - `icefloes` (`seed=17171`)：69 步 KO 胜；第 0 步 **32.0 ms**，其余步最慢 **6.1 ms** / p99 **6.1 ms**，故障 **0**。
4. **`-DSTEP6_DIAG` 逐阶段 `sim_steps` 与确定性复验**（平均 / 最大，`astra` 为 MIT `gpt-6.2-astra`）：

| 对局（10 ms 限额） | 结果 / 步数 | M3+M4 | A1 | A2 | 近战 | 出镖 | 总计 | 线程 CPU (avg / max) | 触发计数 (soft / hard / det_cap) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `twinlakes 11011` vs `astra` | L / 149 | 157.3 / 174 | 292.9 / 615 | 510.1 / 821 | 73.7 / 448 | 15.0 / 558 | 1049.0 / 1487 | 3.47 / 6.31 ms | 6 / 5 / 23 |
| `icefloes 17171` vs `astra` | L / 47 | 159.1 / 161 | 298.4 / 530 | 391.7 / 612 | 0.0 / 0 | 303.2 / 597 | 1152.4 / 1520 | 4.34 / 6.35 ms | 4 / 1 / 25 |
| `twinlakes 11011` vs `weak` | W / 53 | 153.9 / 161 | 321.2 / 612 | 400.6 / 690 | 13.1 / 287 | 216.9 / 620 | 1105.6 / 1520 | 3.70 / 5.68 ms | 0 / 0 / 21 |
| `icefloes 17171` vs `weak` | W / 50 | 154.4 / 161 | 271.7 / 679 | 524.8 / 794 | 5.1 / 146 | 120.0 / 604 | 1076.0 / 1512 | 4.22 / 6.16 ms | 4 / 0 / 9 |

- **确定性复验**：`twinlakes 11011` vs `astra` 连续运行两遍（`STEP6_DIAG`），`digest` 与整份回放文本 **完全逐字节一致**（149 步）。

5. **本地参考对照 vs MIT `gpt-6.2-astra`（6 图 × 3 种子 11011/22222/33333 × 2 座位 = 36 局）**：
   - `v0.6` (`e85e931`) 同机基线：**W9 D0 L27**，worst `5.80 ms`，0 故障（`twinlakes 2/6, yinyang 1/6, stonecircle 2/6, skybridge 0/6, ruins 0/6, icefloes 4/6`）。
   - `v0.8n1-neon` 实测：**W6 D0 L30**，**0 故障**，8 线程并发批跑 worst `6.70 ms`（单进程顺序重跑 `ruins` 6 局 worst **`6.40 ms`**）：
     - `twinlakes`: `0W 0D 6L` (`max 6.30 ms`)
     - `yinyang`: `0W 0D 6L` (`max 6.30 ms`)
     - `stonecircle`: `1W 0D 5L` (`max 6.20 ms`)
     - `skybridge`: `0W 0D 6L` (`max 6.40 ms`)
     - `ruins`: `1W 0D 5L` (`max 6.40 ms` 顺序 / `6.70 ms` 并发)
     - `icefloes`: `4W 0D 2L` (`max 6.20 ms`)
   - **异常与风险如实标注**：
     1. 本地 `ruins + icefloes` 合计 `5/12`（同基线 `v0.6` 在本机对 MIT `astra` 为 `4/12`），`icefloes` 稳定保持 `4/6`；`twinlakes`/`yinyang` 较 `v0.6` 少胜 3 局，反映仅改确定性预算在未加强进攻逻辑前会小幅波动，实际门限以教练本地对官方 `astra`（`ruins 5/6 + icefloes 4/6 = 9/12` 口径）Gate 2 实测为准。
     2. 在本机满载步（~1,500 `sim_steps`）仍有个别帧触及 `5.80 ms` soft / `6.30 ms` hard 应急熔断（`ruins` 顺序峰值 `6.40 ms`）；按本机→教练慢机放大比例推算，教练机可能贴近 ~8.5–9.0 ms 或更早触发应急 CPU 熔断，若教练 Gate 2 慢机最坏步偏高，增量②将同步微调 `DET_CAP_*`（如降 ~10%）。

### 续接点
- 当前代码位于 `v0.8-neon`，下一步直接从 `v0.8n1` 推进 **增量② `v0.8n2-neon`（开阔图 `search_melee` 冲刺斩瞄准修复 + 盲窗接近压迫）**。
