# Neon n1c 代码审查

审查对象为 `v0.8-neon` 的 `98d1f2e`，基线为 `e85e931`。以下 `player.cpp` 行号都指 n1c。按 Astra 审计复核了保护分派、计时和批次，再用官方引擎夹具检查几何及状态。本轮只提交审查。 [n1c 源码](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp) · [对 v0.6 的差异](https://github.com/mianbaodami-codeee/boomerang-bot/compare/e85e931...98d1f2e) · [Astra 审计](https://github.com/mianbaodami-codeee/boomerang-bot/blob/ff505a2/AUDIT_20261206.md)

## P1

### 1. 开阔图的确定性配额在 M4 之后才生效，旧软限可先改变输入世界

- **证据。** `decide` 先建立 v0.6 的 `BudgetGuard`，执行侧信道及 M4。开阔图进 `run_search` 后才把软限从 4.5 ms 改为 6.2 ms。M4 的落镖路径、非惯性世界桥接、前推和幻影生成已经读取过 4.5 ms 软限。部分前推还会写入 `pred8_ring.usable`，后续校准随可用样本变化。 [入口 L4783–4797](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L4783) · [M4 桥接 L1524–1547](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L1524) · [前推样本 L1691–1717](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L1691) · [新配额 L4656–4663](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L4656)
- **影响。** M6 还能正常评完并发布批次，但批次使用的世界与威胁包络已受更低的旧计时门影响。开阔图在 n1c 应急线以下仍会改变首动作，差异也可进入跨帧学习。
- **实证。** 双湖 11011、座位 0 的同一条回放，两份 n1c 状态前 9 帧使用相同计时。仅第 9 步分别注入 0 和 4.55 ms 的固定读数。两边都进开阔路径，桥接由 32 步变为 4 步，前推由 128 步变为 0，A1 两边均完成 412 步。输出分别是 `(924,383,A_NONE)` 与 `(762,-648,A_NONE)`。这是有意注入的时钟对照，可复验决策依赖，无法用来估计教练机触发频率。

### 2. 两图真分派已经生效，旧路径仍共享有变化的热函数

- **证据。** 遗迹、裂冰和当前判为 `in_endgame` 的帧确实调用旧版 `movement_search`、`search_melee`、`search_throw`，也保留 v0.6 配额。但这些函数仍调用被改过的同一个 `advance`，其计时表达式新增 `q.protected_v06` 条件。M1–M5 比对一致，旧三段搜索函数体一致，共享的 `advance` 有差异。用 GCC 14.2 以官方参数构建，仅去掉用于剥离符号的 `-s`，`advance` 的符号尺寸从 6,011 变为 5,890 字节，旧 `movement_search` 从 11,319 变为 10,811。 [共享热函数 L3588–3600](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L3588) · [保护分派 L4654–4687](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L4654) · [v0.6 A2 截断](https://github.com/mianbaodami-codeee/boomerang-bot/blob/e85e931/player.cpp#L3882)
- **影响。** 源码策略和同配额动作等价可以验证，实机逐帧复现仍受旧时间截止与编译布局影响。开阔图在预警时切回旧路径，也会继续使用门前真实走位和已发动作形成的状态。
- **验证。** 两版重放本地 12 局保护图的裁判协议，固定同一套 sim→计时读数，1,551 帧的六项动作及感知、A1、A2、近战、出镖步数全一致。发布二进制仍应在同一环境做旧旧、旧新背靠背，定位首差的完成方向数。机器码差异本身无法归因某一局胜负。

### 3. A1／A2 可把因截止缺失的格挡估值当成完成分数发布

- **证据。** `disarm_advantage` 在被墙遮挡、需要寻路时，若 `soft_stop()` 为真便返回数值 `0.0`。A1 和 A2 接着按普通的中间档加 85 分，A1 的 `a1_complete` 与 A2 的 `ok` 仍保持成功。若它是批次最后一个候选，发布处没有再检查这次评分缺失，A1 甚至在公布动作后才检查应急截止。 [路径估值 L3831–3852](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L3831) · [A1 评分和发布 L4288–4315](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L4288) · [A2 评分 L4372–4380](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L4372) · [A2 发布 L4407–4438](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L4407)
- **影响。** 仿真被标为 `incomplete` 时整批丢弃的逻辑确实存在。这个缺口在仿真之后的评分。候选跨截止边界时可以得到不同的格挡收益，最后一项恰好落在边界上时仍可参与已发布批次。
- **实证与复验。** 构造落点与敌人之间隔一格墙的格挡快照。原估值为 2,900 mm；仅将计数置为硬上限，完全相同的快照返回 0。用于回归时把该墙后挡镖候选放在批末，分别令其最后一次 `Game::step` 停在上限前一格和恰好到上限，检查评分完成状态与最终发布动作。2,900 mm／0 的评分分叉已实测，整个批末替换动作需按该方法验证。

## P2

### 4. 阶段额度只做部分入场估算，A2 会越过声明的战斗额度

- **证据。** A2 用 `beam_n * 154` 缩束，只在 `beam_n > 1` 时比较 `a2_cap`。收成单束后改与全局 1,420 步比较。154 仅等于 4 步前缀加 5 个方向 × 3 世界 × 10 步，后面还可以追加冲刺取消和失稳续推。投掷首批只检查入口小于 1,280，之后的批次以 320 步估计，但每个方向最多有七个普通分支、七个无格挡分支和 W7。 [A2 入场 L4324–4331](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L4324) · [追加取消 L4387–4405](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L4387) · [出镖入场和世界 L4572–4613](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L4572)
- **影响。** 全局硬步数封顶有效。阶段所谓预留却能被 A2 消耗，也会出现明知整批难以容纳仍开批、算完部分世界后整批丢弃。会降低计算密度和实际可验投掷数。
- **实证。** 用 v0.6 对 astra 的 24 局开阔图本地回放作固定输入，禁用时钟，只保留 sim 限额。2,235 个开放帧中有 49 帧的 A2 结束计数超过声明阶段配额，最大超 169 步。946 次投掷批次尝试中有 13 次因硬 sim 限额丢弃。建议复验同时记录入场计数、预计最坏用步、实际用步和退出原因。

### 5. 门控漏掉 `MAP_UNKNOWN`，四图限定在自定义图上失效

- **证据。** 未命中六图指纹时，`select_map_profile` 返回 `MAP_UNKNOWN`。`protected_v06` 只显式保护遗迹和裂冰。未知图早期、无撤离紧急时会进入新调度。 [默认地图 L239–241](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L239) · [分派 L4656–4667](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L4656)
- **影响。** 自定义图或官方图的地形格、塌陷格修改导致指纹变化时，会安静地使用只对开阔四图验过的路径。尤其是改过的遗迹、裂冰失去整局保护。
- **实证。** 用 36×24 平地加一格墙的未知图、默认配置、步 0，在撤离死线充足的位置调用 `run_search`。实测仍为 `MAP_UNKNOWN`，全局上限从旧版 8,500 切到开阔版 1,420。复验应覆盖六个已知指纹和未知指纹一项。

### 6. 出镖解析释放点把短移动当满速移动

- **证据。** `predicted_throw_origin` 把所有非零 `walk` 直接归一化到满蓄力移动速度。裁判按 `imin(ilen(mx,my),1000)` 比例移动，桥闭环恰会给小于 `UNIT` 的修正向量。开阔搜索用这个错位的释放点排扇面，只有前 10 名进入裁判真推。该问题继承自 v0.6。 [释放点 L3974–3988](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L3974) · [桥头短向量 L481–488](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L481) · [候选筛选 L4556–4570](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L4556) · [裁判速度 L1529–1536](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/dart.hpp#L1529)
- **影响。** 解析排序估错投掷起点；薄过墙角或窄桥角度可能在真推前就被降序淘汰。真推能拒绝错的入围角度，已经筛掉的角度不会被找回来。
- **实证。** 平地静止，默认参数，`A_THROW` 同时给 `(mx,my)=(0,220)` 并维持两步。解析释放点移了 250 mm，裁判 `D_OUT` 的实际起点移了 56 mm，误差 194 mm。正负和 x/y 镜像都适合作为回归夹具。

### 7. 对手已捡回镖时，格挡奖励仍可能用开局投影位置计算

- **证据。** 候选只看累计 `n_block>0`。如果结束时敌镖不再是 `D_GROUND`，`disarm_advantage` 改用根节点的来镖坐标，连对手已恢复 `D_HAND` 也参与此分支。以这个坐标得到 ≥1,500 mm 的优势就仍拿高档守镖奖励。该问题继承自 v0.6。 [状态与坐标选择 L3831–3852](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L3831) · [高档分 L4288–4293](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L4288)
- **影响。** 已经结束的武器控制可覆盖实际仍守得住的候选或安全位。越晚的末帧估值越容易遇到对手中途捡回镖。
- **实证。** 在第 3 条的同一个快照，把末帧敌镖从墙前 `D_GROUND` 改为跟随对手坐标的 `D_HAND`，保留之前的格挡计数。两次都得到 2,900 mm 的估值。完整测试应再跑一个引擎记录出 `BLOCK→PICK` 的候选，确认实际排序贡献。

## P3

### 8. 冲刺图在塌陷后会把实际落点连到旧格子

- **证据。** 冲刺边只在波次 0 从该波次的锚点模拟。后续波次以原终点检查过关，`valid_until_wave` 内一直复用原 `to_cell`。导航和撤离死线使用同一个边目标。实时 `can_land_dash` 检查安全落地，未核对能否到图里用于计算下一段的格子。该问题继承自 v0.6。 [建边 L607–649](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L607) · [死线反图 L897–905](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L897) · [实时导航 L3385–3409](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L3385)
- **影响。** 冲刺可以安全落地，同时让预计的后续路径和撤离余量失效，实际落点见下项。
- **实证。** 针对六张官方地图重放 4,517 个有效边／后续波次组合。使用该波次源格锚点，按原方向用引擎 `move_body` 走完整移动段。42 个组合落到不同的格子，双湖 28、阴阳 10、天桥 4，零落坑。天桥第 1 波、源格 120、方向 `(-966,259)` 的原落点为 `(3350,2401)`，实际为 `(3350,2526)`，跨过 2,500 mm 的格线。

### 9. 应急计时需要区分原因，否则无法验证固定配额命中率

- **证据。** `emergency_stop` 把固定 sim 上限、线程 CPU 软硬限和墙限合成布尔值，`STEP6_DIAG` 只输出最终阶段步数和耗时。若线程 CPU 读数不可用，`hard_stop` 对开阔路径只剩 1,420 步和 800 ms 墙限，后者远晚于 10 ms CPU 限额。`GetThreadTimes` 失败会返回 `-1`，也不提供与裁判相同的计时口径。 [停止条件 L150–171](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L150) · [开阔阈值 L3270–3282](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L3270) · [诊断 L4814–4822](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/player.cpp#L4814) · [计时 API](https://github.com/mianbaodami-codeee/boomerang-bot/blob/98d1f2e/dart.hpp#L67)
- **影响与复验。** 当前日志无法分辨按计划用完配额、某一批被 CPU 应急截断，以及感知先缩水造成的低用步。可以分别注入 CPU 失效、阈值跨越、恰好 1,420 步三种输入，验证停止原因能单独可见。本条是可观测性及异常机时风险，未在教练机复现因此超时。

## 交接

两张保护图的固定计时等价已通过。先处理 M4 额度生效太晚与批次评分缺失，才能把新候选的背靠背结果解释成战术变化。阶段配额修复、几何修复与候选扩展各有独立复现点，可逐项对照。未进行天梯测试，也未改动任何分支的 `player.cpp`。
