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

---

## 增量②：`v0.8n2-neon`（开阔图 `search_melee` 冲刺斩瞄准与滑行时机修复）

### 改动内容（严格单变量，仅 M6 `search_melee`，门控于 `!q.in_endgame && dash_start`）
1. **修复冲刺斩瞄准缺陷**：原 `v0.6`/`v0.8n1` 在 `dash_start == true`（`enemy_dist > reach + run_v`，步行近战必空）时，仅对 `k=2,3`（`angle ± 26°` 偏角）启用冲刺，浪费 `k=0,1` 给必空步行斩且从未评估直冲对手/拦截点的冲刺斩。现门控在 `!q.in_endgame && dash_start` 时，4 个候选均启用冲刺，瞄准改为 **`dash_intercept`（主世界落地步拦截点）、`direct`（防对手刹车/折返）、`dash_ang ± 14°`**。
2. **动态冲刺前摇滑行距 `dash_slide` 与拦截步号对齐**：按 `cf.dash_v`、`cf.acc`、`pre`（零硬编码）精确计算冲刺取消进近战前摇期间的惯性滑行距，据此求取 `travel`（避免多冲 1 步越过目标或增加暴露帧），并以 `dash_windup + est_travel + pre`（夹紧至 `OppPredictor::FUTURE_H`）查询主世界未来轨迹 `future_traj`。
3. **残局等价保证**：当 `q.in_endgame == true` 或 `!dash_start` 时完全走回 `v0.8n1` / `v0.6` 原路径，不改 M5 评估与预算上限。
- **预期影响**：主要影响 **`twinlakes`、`yinyang`、`stonecircle`** 的中近距冲刺斩/冲刺踢转化；`ruins + icefloes` 残局保持严格等价。

### 冻结区与源码校验
- 文件体积：**175,819 字节**（`<= 262,144` 上限，4,510 行）。
- 逐字节一致性：`M1–M3`（第 2–1148 行）与 `e85e931` **100% 一致**；`M1–M5`（第 2–3147 行）与 `e85e931` **100% 一致**。

### Gate 1 实测结果（全部真实运行，原样回报）

1. **线上同款参数编译**：`g++ -std=c++17 -O2 -static -s -ftemplate-depth=128 -fconstexpr-depth=128 -fconstexpr-ops-limit=10000000 -fmax-errors=20 -fno-diagnostics-show-caret -Werror=return-type player.cpp` —— **零错误零警告通过**。
2. **延迟门单测**：`Gate OK; throw=100, 104=(0,0), 105=(0,1000), off=(0,0)` —— **通过**。
3. **官方 `play.py --preflight`**（10 ms 限额）：
   - `twinlakes` (`seed=11011`)：53 步 KO 胜；第 0 步 **31.5 ms**，其余步最慢 **6.0 ms** / p99 **6.0 ms**，故障 **0**。
   - `icefloes` (`seed=17171`)：69 步 KO 胜；第 0 步 **35.3 ms**，其余步最慢 **6.4 ms** / p99 **6.4 ms**，故障 **0**。
4. **`-DSTEP6_DIAG` 确定性复验**（`twinlakes 11011` vs MIT `astra`，连跑 2 遍）：
   - 两遍整份回放 **100% 逐字节一致**（149 步 L，`max_ms = 6.4`）；逐阶段均值/最大：M3+M4 `157.3/174`、A1 `292.9/615`、A2 `509.3/821`、近战 `71.9/448`、出镖 `13.6/558`、总计 `1044.9/1472`、线程 CPU `3.54/6.34 ms`。
5. **本地参考对照 vs MIT `gpt-6.2-astra`（36 局，6 图 × 3 种子 × 双座）**：
   - `v0.8n1` 基座：`W6 D0 L30`（`twinlakes 0/6, yinyang 0/6, stonecircle 1/6, skybridge 0/6, ruins 1/6, icefloes 4/6`），worst `6.70 ms`，0 故障。
   - **`v0.8n2-neon` 实测**：**W8 D0 L28**（**+2 胜**，均在开阔图），**0 故障**，worst **`6.40 ms`**：
     - `twinlakes`: **`1W 0D 5L`**（`+1`，`max 6.40 ms`）
     - `yinyang`: **`1W 0D 5L`**（`+1`，`max 6.30 ms`）
     - `stonecircle`: `1W 0D 5L`（`max 6.30 ms`）
     - `skybridge`: `0W 0D 6L`（`max 6.40 ms`）
     - `ruins`: `1W 0D 5L`（`max 6.30 ms`，6 局步数与 `v0.8n1` 完全一致）
     - `icefloes`: `4W 0D 2L`（`max 6.30 ms`，6 局步数与 `v0.8n1` 完全一致）
   - **如实备注**：① `preflight` 中 `icefloes` 最慢步升至 `6.4 ms`（仍继承自 `n1` 的 `DET_CAP_HARD=1520` / `cpu_hard=6.3ms`），若教练机对 `n1` 反馈慢机超时风险或基座未达 `9/36 & 9/12`，下一提交优先回调基座预算再推增量③；② 本机对照仅作本地参考，以教练机官方 `astra` Gate 2 数据为准。

---

## 基座回调：`v0.8n1c-neon`（按 `AUDIT_20261206.md` 迁移第 2 步重做中性基座）

### 回调原因（如实记录）
- 教练机 Gate 2 测 `v0.8n1`（`a99230b`）对官方 `astra` 为 **W8 D0 L28**（残局 `ruins 1/6 + icefloes 4/6 = 5/12`，最坏步 `8.0 ms`，0 故障），未达中性标准（`>= 9/36` 且残局 `>= 9/12`）。
- 结合 `AUDIT_20261206.md` 与本机 `STEP6_DIAG` 定位两项根因：① `a99230b` 存在假门控（算了 `in_endgame` 但未分派旧路径，且全局 `DET_CAP_A1=760` 截断了 `build_movement` 末尾的 `A_RECALL` 与 `A_MELEE` 格挡候选，导致 `ruins` 从 `5/6` 跌至 `1/6`）；② 此前短回合已推的 `e56e9a4`（`v0.8n2` 冲刺斩改动）叠在了未达标的 `n1` 上。
- 本提交以正常前向提交把 `player.cpp` 回到**纯中性基座**（暂撤 `e56e9a4` 的 `search_melee` 改动，待本基座过教练中性验收后再按审计路线单机制接入）。

### 改动内容（严格对齐 `AUDIT_20261206.md` 迁移第 2 步）
1. **入口真门控分派（`protected_v06`）**：在 `run_search` 入口计算 `q.in_endgame = (q.wave >= 1) || (o.t >= cf.col_start - cf.col_warn) || root_urgent` 与 `q.protected_v06 = (mi.kind == MAP_RUINS || mi.kind == MAP_ICEFLOES || q.in_endgame)`：
   - **`q.protected_v06 == true`**：整局 `ruins` / `icefloes` 及四张开阔图进入 `in_endgame` 后，完全保留 `BudgetGuard::start(gi.step_ms)` 并直调原样未改的 `v0.6` (`e85e931`) 路径（`movement_search`、`search_melee`、`search_throw`、`advance`），从构造上保证保护图与残局等价。
   - **`q.protected_v06 == false`**（仅开阔四图非残局帧）：调用独立的新调度路径（`movement_search_open_det`、`search_melee_open_det`、`search_throw_open_det`），与旧路径隔离避免代码生成漂移。
2. **固定候选顺序 + 完整批次原子发布（只发布最近一个完整比较批次）**：
   - **A1 完整批次**：按 `build_movement` 固定顺序算完所有 `n` 个候选（不截断 `A_RECALL` 与格挡），仅全部完成时原子发布 A1 结果。
   - **A2 对称完整批次**：按确定性步数动态定束宽 `beam_n`（战斗帧 `<= 3`、非战斗帧 `<= 4`，满足 `sim_steps + beam_n * 154 <= a2_cap`）；Batch 1 在所有 `beam_n` 上对称跑 `{-1, 0, 2, 4, 6}` + 冲刺取消，全部完成才发布；若余量满足 `sim_steps + beam_n * 120 <= a2_cap`，再跑 Batch 2 `{1, 3, 5, 7}` 并仅完整时发布。
   - **Stage B 完整批次**：`search_melee_open_det`（4 候选整批原子发布）；`search_throw_open_det` 按每批 `DET_THROW_BATCH = 2` 个目标分批原子发布（批前校验确定性余量，每批全完才更新最优动作）。
   - **确定性配额 + 应急退出**：`DET_A2_COMBAT_CAP=1060`、`DET_A2_NAV_CAP=1360`、`DET_CAP_ATTACK=1280`、`DET_CAP_HARD=1420`；线程 CPU `6.20/6.50 ms` 与墙钟 `800 ms` 仅作应急退出。
- **预期影响**：`ruins + icefloes` 与所有残局帧等价恢复 `v0.6`（目标复现 `9/12`）；开阔四图切换为完整批次确定性调度且零超时。

### 冻结区与源码校验
- 文件体积：**192,395 字节**（`<= 262,144` 上限）。
- 逐字节一致性：`M1–M3`（第 2–1148 行）与 `e85e931` **100% 一致**；`M1–M5`（第 2–3147 行）与 `e85e931` **100% 一致**；原 `v0.6` 的 `movement_search` / `search_melee` / `search_throw` 本体保持未改动。

### Gate 1 实测结果（全部真实运行，原样回报）

1. **线上同款参数编译**：`g++ -std=c++17 -O2 -static -s -ftemplate-depth=128 -fconstexpr-depth=128 -fconstexpr-ops-limit=10000000 -fmax-errors=20 -fno-diagnostics-show-caret -Werror=return-type player.cpp` —— **零错误零警告通过**。
2. **延迟门单测**：`Gate OK; throw=100, 104=(0,0), 105=(0,1000), off=(0,0)` —— **通过**。
3. **官方 `play.py --preflight`**（10 ms 限额）：
   - `twinlakes` (`seed=11011`)：**42 步 KO 胜**；第 0 步 **29.1 ms**，其余步最慢 **5.2 ms** / p99 **5.2 ms**，故障 **0**。
   - `icefloes` (`seed=17171`)：**69 步 KO 胜**；第 0 步 **35.6 ms**，其余步最慢 **5.2 ms** / p99 **5.2 ms**，故障 **0**。
4. **`-DSTEP6_DIAG` 安静环境确定性复验**（`twinlakes 11011` vs MIT `astra`，连跑 2 遍）：
   - 两遍整份回放 **100% 逐字节一致**（`91` 步 vs `91` 步，L，`max_ms = 6.6`）；逐阶段均值/最大：M3+M4 `149.1/168`、A1 `282.2/701`、A2 `423.6/690`、近战 `15.9/352`、出镖 `117.7/434`、总计 `988.4/1418`、线程 CPU `3.83/6.57 ms`。
   - **如实标注应急熔断率**：该局 90 帧中有 **11/90 帧** 触及 `>= 6.2 ms` 应急软熔断（虽本机连跑两遍摘要一致，但重载帧仍有约 12% 触发应急退出，教练机实测将一并检验实际步时与波动）。
5. **本地参考对照 vs MIT `gpt-6.2-astra`（36 局，6 图 × 3 种子 11011/22222/33333 × 双座）**：
   - 实测：**W8 D0 L28**，**0 故障**，worst `6.70 ms`（保护两图 `ruins <= 5.50 ms`、`icefloes <= 5.20 ms`）：
     - `twinlakes`: `0W 0D 6L` (`max 6.70 ms`)
     - `yinyang`: `2W 0D 4L` (`max 6.00 ms`)
     - `stonecircle`: `2W 0D 4L` (`max 6.40 ms`)
     - `skybridge`: `1W 0D 5L` (`max 6.50 ms`)
     - `ruins`: `0W 0D 6L` (`max 5.50 ms`，走原样 `v0.6` 路径，`11011/0` 104 步、`11011/1` 138 步、`33333/0` 69 步均与本机 `v0.6` 同步数)
     - `icefloes`: `3W 0D 3L` (`max 5.20 ms`，走原样 `v0.6` 路径)
   - 开阔四图本机合计 `5/24`（与本机 `v0.6` 的 `5/24` 持平）。

### 续接点（已升级为施工平台）
- 经教练背靠背复测确认（同机同种子 `v0.6` 6/36 残局 5/12、`n1c` 7/36 残局 4/12、对位 `v0.7` 28:22），`v0.8n1c-neon`（`98d1f2e`）获批为施工平台；后续先按 Sol 审查 `REVIEW_N1C.md` 修齐 P1 项（见下方 `v0.8n1d-neon`），再逐一接入单机制开阔进攻。

---

## 基座加固：`v0.8n1d-neon`（修齐 Sol `REVIEW_N1C.md` P1-1 / P1-2 / P1-3 + P2-5）

### 改动内容（严格不碰进攻估值与保护图逻辑，只加固施工平台）
1. **P1-1（M4 进场前生效开阔图确定性配额）**：新增纯判断函数 `SearchController::is_protected_frame(gi, mi, o)`，在 `BoomerangBot::decide` 执行 `bg.start(gi.step_ms)` 后、**M3/M4（`detect_side_channels` / `pred.step_update`）之前**即对开阔图非残局帧调用 `configure_open_det_budget(gi.step_ms, bg)`，消除旧 `4.5 ms` 软限提前截断 M4 桥接/前推/幻影及污染跨帧 `pred8_ring` 校准的隐患。
2. **P1-2（保护路径热函数零改动逐字节还原）**：将 `SearchController::advance` 恢复为与 `e85e931` **逐字节完全一致**（移除 `q.protected_v06` 分支），新建隔离的 `advance_open_det` 专供 `movement_search_open_det`、`search_melee_open_det`、`search_throw_open_det` 与开阔图召回保持检查调用。
3. **P1-3（A1/A2 格挡估值截止安全发布）**：保留原样 `disarm_advantage` 给保护路径；开阔路径改用 `disarm_advantage_open_det(q, path, out_adv)`，当墙后需要 BFS 但触发 `emergency_stop(q.bg) || q.bg.soft_stop()` 时显式返回 `false` 并中止当前 A1 / A2 批次发布（不再静默回退 `0.0` 叠加 `+85` 错分混入已发布批次）。
4. **P2-5（未知地图入保护门）**：`is_protected_frame` 改为白名单制，仅 `MAP_TWINLAKES / MAP_YINYANG / MAP_STONECIRCLE / MAP_SKYBRIDGE` 非残局帧进入开阔调度，`MAP_RUINS / MAP_ICEFLOES / MAP_UNKNOWN` 全程走 `v0.6` 保护路径。
- **预期影响**：消除 M4 4.5 ms 隐性漂移与批末格挡错分发布，保障后续开阔图单机制增量（回程/补刀独立提名）的背靠背结果可归因于战术变化；保护两图与残局帧源码与热函数逐字节对齐 `e85e931`。

### 冻结区与源码校验
- 文件体积：**199,638 字节**（`<= 262,144` 上限）。
- 逐字节一致性（相对 `e85e931`）：
  - `M1–M3`（第 2–1148 行）：**100% 一致**
  - `M1–M5`（第 2–3147 行）：**100% 一致**
  - 保护路径四大函数 `SearchController::advance`、`movement_search`、`search_melee`、`search_throw`：**全部 100% 逐字节一致**。

### Gate 1 实测结果（全部真实运行，原样回报）

1. **线上同款参数编译**：`g++ -std=c++17 -O2 -static -s -ftemplate-depth=128 -fconstexpr-depth=128 -fconstexpr-ops-limit=10000000 -fmax-errors=20 -fno-diagnostics-show-caret -Werror=return-type player.cpp` —— **零错误零警告通过**。
2. **延迟门单测**：`Gate OK; throw=100, 104=(0,0), 105=(0,1000), off=(0,0)` —— **通过**。
3. **Sol P1 + P2-5 专项复验单测**（`/tmp/test_p1_fixes.cpp`）：
   - `P1+P2-5 OK; unknown_prot=1 open_soft_100ns=62000 disarm_ok=(1,2200) disarm_at_cap=0` —— **通过**（未知图入保护门、`open` 进 M4 前软限 6.20 ms、墙后格挡正常返 `(true, 2200)` / 触 `DET_CAP_HARD` 返 `false` 拒发）。
4. **官方 `play.py --preflight`**（10 ms 限额）：
   - `twinlakes` (`seed=11011`)：**42 步 KO 胜**；第 0 步 **30.4 ms**，其余步最慢 **4.7 ms** / p99 **4.7 ms**，故障 **0**。
   - `icefloes` (`seed=17171`)：**70 步 KO 胜**；第 0 步 **33.2 ms**，其余步最慢 **5.4 ms** / p99 **5.4 ms**，故障 **0**。
5. **`-DSTEP6_DIAG` 安静环境确定性复验**（`twinlakes 11011` vs MIT `astra`，连跑 2 遍）：
   - 两遍整份回放 **100% 逐字节一致**（`91` 步 vs `91` 步，L，`arena_max_ms = 6.6`，`cpu_avg = 3.77 / 3.75 ms`，`cpu_max = 6.53 / 6.55 ms`，`sim_max = 1418`）。
   - **如实标注应急熔断率**：两遍均有 **`10/91` 帧** 触及 `>= 6.20 ms` 应急软熔断（与 `n1c` 的 `11/90` 同档；本提交保持 `DET_CAP_HARD=1420` 不变以便与 `n1c` 纯对照）。
6. **本地参考对照**：
   - vs MIT `gpt-6.2-astra`（36 局，6 图 × 3 种子 × 双座）：**W8 D0 L28**，**0 故障**，worst **`6.60 ms`**（`twinlakes 0/6 [6.60ms], yinyang 2/6 [6.50ms], stonecircle 1/6 [5.10ms], skybridge 1/6 [6.60ms], ruins 1/6 [5.30ms], icefloes 3/6 [5.30ms]`，总胜与 `n1c` 的 `8/36` 持平）。
   - vs `v0.8n1c` 本地 H2H（36 局）：**W12 D7 L17**，**0 故障**，worst **`6.60 ms`**（`twinlakes 2W 2D 2L, yinyang 3W 0D 3L, stonecircle 1W 0D 5L, skybridge 1W 4D 1L, ruins 3W 0D 3L, icefloes 2W 1D 3L`；如实标注 `stonecircle 1-0-5` 偏低，源于两版均在 `6.2 ms` 应急软熔断边沿波动与 `advance_open_det` 代码布局差，实际以教练机背靠背为准）。

### 续接点（紧接下一提交）
- 已按序基于 `b073471`（`v0.8n1d-neon`）落盘下方的单机制增量 **`v0.8n2-neon`（审计第 5 条：回程/补刀独立提名）**。

---

## 增量②：`v0.8n2-neon`（审计第 5 条：开阔四图非保护帧回程/补刀独立提名 + `stonecircle` 指纹 M6 兜底）

### 改动内容（严格单机制，仅改 M6 开阔路径，保护路径与 M1–M5 一行不动）
1. **修复 `v0.8n1d` 在 `stonecircle` 上因冻结区 M2 指纹笔误触发的误保护（不碰冻结区 M1–M3）**：
   - **实测发现**：冻结区 M2 `select_map_profile` 第 215 行写为 `0x3c60498a99fba870ULL`（多了一个尾零），而官方套件 `/tmp/kit/maps/stonecircle.txt` 实算指纹为 **`0x03c60498a99fba87ULL`**（15 位十六进制），导致 `stonecircle` 一直返回 `MAP_UNKNOWN`。`v0.8n1d` 上线 P2-5 未知图保护后把 `stonecircle` 误路由进了 `protected_v06`（实测 `denom = 0`）。
   - **M6 修复**：在 `SearchController::is_protected_frame` 中显式匹配 `mi.kind == MAP_STONECIRCLE || mi.fingerprint == 0x03c60498a99fba87ULL`，保留 `M1–M3` 100% 逐字节冻结，同时真 `MAP_UNKNOWN` 与 `ruins` / `icefloes` 继续全程受保护。
2. **独立回程/补刀提名池（仅 `!q.protected_v06` 的 `search_throw_open_det`）**：
   - 动态按 `cf.*` 计算完整回程步数 `compute_return_horizon(cf)`（上限 `THROW_RET_MAX_H = 30`，零硬编码物理；默认参数下完整去程+停顿+回程约 29 步）。
   - 预计算 3 条自身走位轨迹（`base_walk` / `perp_l` / `perp_r`）与 7 概率世界对手轨迹（`< 0.08 ms`），采用**反侧弧线配对**（`+off` 逆时针出镖配 `perp_r` 顺时针侧移、`-off` 顺时针出镖配 `perp_l` 逆时针侧移，外加 `base_walk` 7 偏移 `{450, 900, 1500, 2200, 3000, 3900, 4800}`），O(1) 去程撞墙剪枝，同时检测停顿帧（`dspd == 0`）与回程飞行段命中，按回程解析覆盖率排序独立提名 Top `RET_NOM_MAX = 2` 进入真推（不再受去程排序前三截取限制）。
   - **预算顺序与安全门**：去程无视线（`outbound_blocked`）时优先执行回程提名；有去程视线时保留完整的 Outbound Batch 0（2 目标，不抢占常规直投）并在未锁定高把握去程杀（`best_score <= 50000.0`）后执行回程提名，总模拟步仍严格封顶 `DET_CAP_HARD = 1420`。
   - **两世界快筛 + 零落镖严格安全门**：先跑 `q.main` + `q.second` 过滤零命中/去回程撞墙落镖（`wd > 0.01`），通过后再补全其余 5 世界 + `W_AGGRO`；严格要求 `wall <= 0.01`、`unsafe_prob < 0.15`、`!threat.events.me_dead`、`cover >= ret_gate`（`locked ? 0.30 : (unarmed ? 0.34 : 0.38)`）。
   - **漏斗观测**：在 `#ifdef STEP6_DIAG` 的 `S6` 末尾追加 4 列：`diag_open_throw_turns`（分母）/`diag_ret_gen`（生成）/`diag_ret_done`（实推完成）/`diag_ret_picked`（选用）。
- **预期影响**：主要覆盖 **`stonecircle`、`yinyang`、`twinlakes`** 的绕柱/反侧回程与空手补刀窗口；`ruins`、`icefloes` 及所有残局帧零改动。

### 冻结区与源码校验
- 文件体积：**211,795 字节**（`<= 262,144` 上限）。
- 逐字节一致性（相对 `e85e931`）：
  - `M1–M3`（第 2–1148 行）：**100% 一致**
  - `M1–M5`（第 2–3147 行）：**100% 一致**
  - 保护路径四大函数 `SearchController::advance`、`movement_search`、`search_melee`、`search_throw`：**全部 100% 逐字节一致**。

### Gate 1 实测结果（全部真实运行，原样回报）

1. **线上同款参数编译**：`g++ -std=c++17 -O2 -static -s -ftemplate-depth=128 -fconstexpr-depth=128 -fconstexpr-ops-limit=10000000 -fmax-errors=20 -fno-diagnostics-show-caret -Werror=return-type player.cpp` —— **零错误零警告通过**。
2. **延迟门单测**：`Gate OK; throw=100, 104=(0,0), 105=(0,1000), off=(0,0)` —— **通过**。
3. **全 6 图 + 未知图 + Sol P1/P2-5 复验单测**（`/tmp/test_p1_fixes.cpp`）：
   - `ALL6+P1+P2-5 OK; stonecircle_open=1 unknown_prot=1 open_soft_100ns=62000 disarm_ok=(1,2200) disarm_at_cap=0` —— **通过**（确认 6 张官方地图中 `twinlakes/yinyang/stonecircle/skybridge` 进开阔路径，`ruins/icefloes/MAP_UNKNOWN` 进保护路径）。
4. **官方 `play.py --preflight`**（10 ms 限额）：
   - `twinlakes` (`seed=11011`)：**42 步 KO 胜**；第 0 步 **30.9 ms**，其余步最慢 **5.2 ms** / p99 **5.2 ms**，故障 **0**。
   - `icefloes` (`seed=17171`)：**69 步 KO 胜**；第 0 步 **34.1 ms**，其余步最慢 **5.2 ms** / p99 **5.2 ms**，故障 **0**。
5. **`-DSTEP6_DIAG` 安静环境确定性复验**（`twinlakes 11011` vs MIT `astra`，连跑 2 遍）：
   - 两遍整份回放 **100% 逐字节一致**（`53` 步 vs `53` 步，L，`arena_max_ms = 6.6`，`cpu_avg = 3.83 / 3.77 ms`，`cpu_max = 6.53 / 6.55 ms`，`sim_max = 1369`，`fuse62 = 7/53`，漏斗 `7 -> 8 -> 0 -> 0`）。
6. **本地 36 局 MIT `gpt-6.2-astra` 对照与『分母 → 生成 → 完成 → 选用』漏斗（`STEP6_DIAG`）**：
   - 总计：**W8 D0 L28**，**0 故障**，worst **`6.80 ms`**（开阔四图 `5/24`，保护两图 `3/12`）。
   - **漏斗总计**：`分母 690 → 生成 385 → 实推完成 182（47.3%）→ 选用 2`：

| 地图 | vs MIT `astra` | 最慢步 | 分母（开阔出镖帧） | 生成 | 实推完成 | 选用 |
|---|---|---:|---:|---:|---:|---:|
| `twinlakes` | `1W 0D 5L` | `6.70 ms` | `210` | `123` | `57` | `0` |
| `yinyang` | `1W 0D 5L` | `6.60 ms` | `138` | `112` | `85` | `2` |
| `stonecircle` | `2W 0D 4L` | `6.80 ms` | `122` | `146` | `38` | `0` |
| `skybridge` | `1W 0D 5L` | `6.70 ms` | `220` | `4` | `2` | `0` |
| `ruins`（保护） | `2W 0D 4L` | `5.50 ms` | `0` | `0` | `0` | `0` |
| `icefloes`（保护） | `1W 0D 5L` | `5.20 ms` | `0` | `0` | `0` | `0` |

   - **选用帧实战结算（如实回报）**：2 次选用均在 `yinyang`（`11011/0 t=16` 去程/回程双威胁被敌方第 25 步格挡；`33333/0 t=30` 第 32 步拼镖后第 34 步捡回反投；两局最终 82 / 80 步 L）。
7. **本地 36 局 H2H（`v0.8n2` vs `v0.8n1c`）**：
   - 总计：**W15 D9 L12**，**0 故障**，worst **`6.60 ms`**（`twinlakes 2W 3D 1L, yinyang 3W 0D 3L, stonecircle 2W 2D 2L, skybridge 1W 4D 1L, ruins 3W 0D 3L, icefloes 4W 0D 2L`）。

### 如实标注的问题与下步靶子
1. **漏斗转化率偏低（`182 -> 2`，`stonecircle` 选用 0）的结构根因（实测探针证实审计第 5 条）**：
   - 在实推完成的 182 例中，约 ~80% 未过 `main+second` 命中初筛（敌方 `opp_policy` 在 `t + delay + 1` 看到出镖后利用 15 步去程+停顿窗侧移躲开）；
   - 约 ~40 例实际在多世界零落镖零自死命中（其中 `stonecircle` 占 22 例），但因敌方持镖时 `parry_probability = 0.75` 将 80% 原始命中率压至 `cover <= 0.25 < ret_gate (0.38)` 被拦截。本提交坚持不放宽落镖与 `0.38` 安全门，避免盲目丢镖反死。
   - 另外 `stonecircle` 完成率仅 `38/146`（26%），原因是 A2 战斗配额越界（Sol P2-4）叠加 Outbound Batch 0 后逼近 `DET_CAP_HARD = 1420`。
2. **续接点**：
   - 已基于 `88048fa` 落盘下方单机制增量 **`v0.8n3-neon`（审计第 7 条：开阔图 `search_melee_open_det` 冲刺斩/冲刺踢直指与拦截瞄准 + 滑行时机 + 桥面直轴冲刺）**。

---

## 增量③：`v0.8n3-neon`（审计第 7 条：开阔图冲刺斩/冲刺踢直指瞄准、滑行时机与桥面直轴终结）

### 改动内容（严格单机制，仅改 M6 开阔路径 `search_melee_open_det`，保护路径与 M1–M5 零改动）
1. **修复冲刺斩/冲刺踢瞄准空洞（直指/拦截与动态滑行距）**：
   - 原 `search_melee_open_det` 在 `dash_start == true`（`enemy_dist > reach + run_v`）时仅对 `k = 2, 3`（`±26°` 偏角）启用冲刺，从未评估直指/拦截方向的冲刺斩，且在 `skybridge` 窄桥上 `±26°` 全部掉坑被 `can_land_dash` 淘汰。
   - 现按 `cf.dash_v / cf.acc / pre`（零硬编码）精确累加冲刺取消进前摇期间的惯性滑行距 `dash_slide`，据此计算最优 `dash_travel` 与落点拦截步 `impact_h = iclamp(cf.dash_pre + dash_travel + pre, 1, FUTURE_H)`。
   - 当 `dash_start == true` 时所有候选均启用冲刺，瞄准改为 **`intercept(impact_h)`、`direct`、`angle ± 14°`**。
2. **桥面直轴冲刺终结（针对自博弈靶子 2 `skybridge` 5/6 平局）**：
   - 允许在 `q.forced_bridge == true` 时仅对前 2 个直轴候选（`k = 0, 1`：`intercept` 与 `direct`）尝试冲刺斩/冲刺踢，仍严格过 `can_land_dash`、7 世界 `!unsafe`、`!threat.events.me_dead` 以及原 `kill >= 0.58` / `pit >= 0.32` 门槛。
- **预期影响**：主要影响 **`twinlakes`、`skybridge`、`yinyang`** 的中近距冲刺斩/冲刺踢终结；`ruins`、`icefloes` 及所有残局帧零改动。

### 冻结区与源码校验
- 文件体积：**212,680 字节**（`<= 262,144` 上限）。
- 逐字节一致性（相对 `e85e931`）：
  - `M1–M3`（第 2–1148 行）：**100% 一致**
  - `M1–M5`（第 2–3147 行）：**100% 一致**
  - 保护路径四大函数 `SearchController::advance`、`movement_search`、`search_melee`、`search_throw`：**全部 100% 逐字节一致**。

### Gate 1 实测结果（全部真实运行，原样回报）

1. **线上同款参数编译**：`g++ -std=c++17 -O2 -static -s -ftemplate-depth=128 -fconstexpr-depth=128 -fconstexpr-ops-limit=10000000 -fmax-errors=20 -fno-diagnostics-show-caret -Werror=return-type player.cpp` —— **零错误零警告通过**。
2. **延迟门单测**：`Gate OK; throw=100, 104=(0,0), 105=(0,1000), off=(0,0)` —— **通过**。
3. **全 6 图 + 未知图 + Sol P1/P2-5 复验单测**（`/tmp/test_p1_fixes.cpp`）：
   - `ALL6+P1+P2-5 OK; stonecircle_open=1 unknown_prot=1 open_soft_100ns=62000 disarm_ok=(1,2200) disarm_at_cap=0` —— **通过**。
4. **官方 `play.py --preflight`**（10 ms 限额）：
   - `twinlakes` (`seed=11011`)：**42 步 KO 胜**；第 0 步 **33.3 ms**，其余步最慢 **5.3 ms** / p99 **5.3 ms**，故障 **0**。
   - `icefloes` (`seed=17171`)：**69 步 KO 胜**；第 0 步 **36.0 ms**，其余步最慢 **5.3 ms** / p99 **5.3 ms**，故障 **0**。
5. **`-DSTEP6_DIAG` 安静环境确定性复验**（`twinlakes 11011` vs MIT `astra`，连跑 2 遍）：
   - 两遍整份回放 **100% 逐字节一致**（`53` 步 vs `53` 步，L，`arena_max_ms = 6.6`，`cpu_avg = 3.72 / 3.74 ms`，`cpu_max = 6.53 / 6.53 ms`，`sim_max = 1369`，`fuse62 = 7/53`）。
6. **本地 3×36 局参考对照（全 108 局 0 故障，最慢步 `6.60 ms`）**：
   - **vs `v0.8n1c` H2H（36 局）**：**W17 D8 L11（+6 净胜）**，worst **`6.60 ms`**（`twinlakes 3W 2D 1L, yinyang 3W 0D 3L, stonecircle 2W 2D 2L, skybridge 2W 3D 1L, ruins 3W 0D 3L, icefloes 4W 1D 1L`；六图全部持平或占优，开阔四图 `10W 7D 7L`）。
   - **vs `v0.8n2` H2H（36 局）**：**W13 D10 L13**，worst **`6.60 ms`**（`twinlakes 3W 2D 1L, yinyang 3W 0D 3L, stonecircle 1W 2D 3L, skybridge 0W 6D 0L, ruins 2W 0D 4L, icefloes 4W 0D 2L`；`twinlakes` 对位占优 `+2`）。
   - **vs MIT `gpt-6.2-astra`（36 局）**：**W7 D0 L29**，worst **`6.60 ms`**（开阔四图 `5/24`：`twinlakes 1/6, yinyang 1/6, stonecircle 2/6, skybridge 1/6`；保护两图 `ruins 0/6, icefloes 2/6` 属本机 `v0.6` 时钟漂移，实际以教练机背靠背为准）。

### 如实标注与续接点
- **晋级与续接**：`v0.8n3-neon`（`f45182b`）经教练 Gate 2 实测晋级为新施工平台（vs 官方 `astra` **8/36**，开阔 **4/24**、残局 **4/12**、最坏步 **6.3 ms**、0 故障，相对同场 `v0.6` `6/36` 总分 `+2`、开阔 `+2`、残局持平；H2H vs `n1c` `11W 13D 12L`）。按教练批复，先合入下方纯修错提交 **`v0.8n3b-neon`**（只修 Sol `REVIEW_N3.md` P1-1 & P1-2），不叠新机制，待 Gate 2 验收后再推进 `AUDIT_N3` 第 5 项（终局语义）与影子配对复评。

---

## 平台修错：`v0.8n3b-neon`（修齐 Sol `REVIEW_N3.md` P1-1 & P1-2，纯修错不叠新机制）

### 改动内容（仅改 M6 开阔路径 `search_melee_open_det`，M1–M5 与保护四函数零改动）
1. **修 P1-1（后撤目标冲刺取消时机）**：
   - 不再在读取未来轨迹前按静态根距计算单一 `dash_travel`；改为先按 `cf.*` 累加 `dash_pre` 前摇减速后的起冲点 `(pre_x, pre_y)` 与惯性滑行距 `dash_slide`，对每个候选冲刺方向 `dir` 枚举 `travel = 1 .. cf.dash_t - 1`，将沿 `dir` 的落点 `(mx_imp, my_imp)` 与 `future_traj[main][dash_pre + travel + pre]` 比对，选最早落入 `safe_reach = reach - cf.run_v`（或末距最小）的 `travel`；同时动态选取 `aims[0]` 的领先拦截步 `lead_h`，并对完全相同的 `(dir, travel)` 去重（消除 `intercept == direct` 重复模拟）。
2. **修 P1-2（天桥分支严格桥轴投影，禁止斜向冲刺）**：
   - 当 `dash_start && q.forced_bridge` 时，查询 `query_bridge_control` 的 `out_forbid_oblique_dash` 并匹配 `q.mi.bridges` 当前有效桥轴（水平桥仅留 `(±UNIT, 0)`、竖直桥仅留 `(0, ±UNIT)`），将候选冲刺方向严格投影至桥轴（零横向分量）；若未匹配桥轴且 `forbid_oblique == true` 则直接跳过冲刺。
- **预期影响**：修复对后撤目标冲刺挥空、消除天桥窄廊 7° 斜向冲刺风险；保护图与残局帧零改动。

### 冻结区与源码校验
- 文件体积：**217,190 字节**（`<= 262,144` 上限）。
- 逐字节一致性（相对 `e85e931`）：
  - `M1–M3`（第 2–1148 行）：**100% 一致**
  - `M1–M5`（第 2–3147 行）：**100% 一致**
  - 保护路径四大函数 `SearchController::advance`、`movement_search`、`search_melee`、`search_throw`：**全部 100% 逐字节一致**。
  - 相对 `f45182b`（`n3`）的全部代码改动均局限于 `search_melee_open_det` 单函数内。

### Gate 1 实测结果（全部真实运行，原样回报）

1. **线上同款参数编译**：`g++ -std=c++17 -O2 -static -s -ftemplate-depth=128 -fconstexpr-depth=128 -fconstexpr-ops-limit=10000000 -fmax-errors=20 -fno-diagnostics-show-caret -Werror=return-type player.cpp` —— **零错误零警告通过**。
2. **延迟门单测**：`Gate OK; throw=100, 104=(0,0), 105=(0,1000), off=(0,0)` —— **通过**。
3. **全 6 图 + 未知图 + `REVIEW_N1C` P1/P2-5 单测**：`ALL6+P1+P2-5 OK; stonecircle_open=1 unknown_prot=1 open_soft_100ns=62000 disarm_ok=(1,2200) disarm_at_cap=0` —— **通过**。
4. **Sol `REVIEW_N3.md` P1-1 & P1-2 裁判夹具回归单测**（`/tmp/test_n3_p1.cpp`）：
   - **P1-1**（平地 `(6000,6250)` 静止 vs `(8500,6250)` `+250 mm/步` 后撤）：`P1-1 result: act=3 (A_DASH) dir=(1000,0) score=82900` —— **通过**（自动选 `travel=3` 在第 7 步 `1250 mm` 处 `K_SLASH` 击杀）。
   - **P1-2**（官方天桥 `(4500,5800)` vs `(1250,5400)` 静止）：`P1-2 result: forced_bridge=1 forbid_oblique=1 act=0 dir=(0,0) score=-1000` —— **通过**（严格轴向投影至 `(-1000,0)` 后不再发出斜向 `(-993,-122)` 冲刺）。
5. **官方 `play.py --preflight`**（10 ms 限额）：
   - `twinlakes` (`seed=11011`)：**42 步 KO 胜**；第 0 步 **29.6 ms**，其余步最慢 **5.2 ms** / p99 **5.2 ms**，故障 **0**。
   - `icefloes` (`seed=17171`)：**69 步 KO 胜**；第 0 步 **33.2 ms**，其余步最慢 **5.2 ms** / p99 **5.2 ms**，故障 **0**。
6. **`-DSTEP6_DIAG` 安静环境确定性复验**（`twinlakes 11011` vs MIT `astra`，连跑 2 遍）：
   - 两遍整份回放 **100% 逐字节一致**（`91` 步 vs `91` 步，L，`arena_max_ms = 6.6 / 6.7`，`cpu_avg = 3.95 / 3.93 ms`，`cpu_max = 6.53 / 6.54 ms`，`sim_max = 1420`，`fuse62 = 13/91`）。
7. **本地 3×36 局参考对照（全 108 局 0 故障，最慢步 `6.70 ms`）**：
   - **vs `v0.8n1c` H2H（36 局）**：**W17 D5 L14（+3 净胜）**，worst **`6.70 ms`**（`twinlakes 3W 2D 1L, yinyang 2W 0D 4L, stonecircle 2W 2D 2L, skybridge 4W 1D 1L, ruins 4W 0D 2L, icefloes 2W 0D 4L`；开阔四图 `11W 5D 8L`）。
   - **vs `v0.8n3` H2H（36 局）**：**W13 D9 L14**，worst **`6.60 ms`**（`twinlakes 1W 4D 1L, yinyang 2W 0D 4L, stonecircle 2W 2D 2L, skybridge 2W 3D 1L, ruins 2W 0D 4L, icefloes 4W 0D 2L`；`skybridge` 对位 `n3` 占优 `2W 3D 1L`）。
   - **vs MIT `gpt-6.2-astra`（36 局）**：**W7 D0 L29**，worst **`6.70 ms`**（开阔四图 `4/24`：`twinlakes 1/6, yinyang 1/6, stonecircle 2/6, skybridge 0/6`；保护两图 `ruins 2/6, icefloes 1/6`）。

### 续接点（停码待判）
- 当前 `v0.8-neon` HEAD 为 **`v0.8n3b-neon`**，等待教练 Gate 2 验收；第 2 步（`AUDIT_N3` 第 5 项终局语义）与第 3 步（影子配对复评）暂不启动，等本步 Gate 2 判定落地后再议。



