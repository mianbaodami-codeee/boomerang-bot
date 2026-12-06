# Neon n2 / n3 代码审查

审查链为 [n1c `98d1f2e`](https://github.com/mianbaodami-codeee/boomerang-bot/commit/98d1f2e) → [n1d `b073471`](https://github.com/mianbaodami-codeee/boomerang-bot/commit/b073471) → [n2 `88048fa`](https://github.com/mianbaodami-codeee/boomerang-bot/commit/88048fa) → [n3 `f45182b`](https://github.com/mianbaodami-codeee/boomerang-bot/commit/f45182b)。保护基线为 `e85e931`，对照 Astra 审计和 n1c 复审。下文 `player.cpp` 行号以 `f45182b` 为准。 [Astra 审计](https://github.com/mianbaodami-codeee/boomerang-bot/blob/ff505a2/AUDIT_20261206.md) · [REVIEW_N1C.md](https://github.com/mianbaodami-codeee/boomerang-bot/blob/198e689/REVIEW_N1C.md)

**结论。** n3 的策略 diff 只动 M6 开阔路径中一个近战函数。保护分派、M1–M5 和四个旧搜索函数核过。三处近战候选问题已由本地裁判复现，其中两处直接违反“直轴”和“拦截”的描述。n2 的两项行为变化为回程独立提名与恢复石阵的开阔路径资格。教练的背靠背 Gate 2 另行验收。

相对 n1d，n2 新增三个走位下的独立回程初排，按解析覆盖率取前两个候选。出手验证用主／次世界快筛，再补齐其余世界和压力世界。去程初排弱时先测回程，其余情况在首个完整去程批次后尝试回程。n3 未改动这些函数或配额。 [n2 精确 diff](https://github.com/mianbaodami-codeee/boomerang-bot/compare/b073471...88048fa)

## P1

### 1. n3 的冲刺取消只按当前距离选时机，后撤目标可在更晚一拍砍中

`player.cpp:4600–4625,4652–4659` 在读入未来轨迹之前就算好唯一的 `dash_travel`，四种角度共用。计算扣掉自身滑行，省略对手在前摇和冲刺期间的位移及候选角度的位移投影。拦截点只改变冲刺方向。到取消帧，`planned_move` 以当帧敌我坐标重新确定斩／踢的朝向。

**影响与复验。** 默认参数、平地，我方 `(6000,6250)` 静止、敌方 `(8500,6250)` 以每步 250 mm 沿 +x 后撤。n3 算出 `travel=1, impact_h=5`，到判定时相距 2250 mm，挥空。给同一个直指冲刺在第 2 / 3 次冲刺移动后取消，判定距离分别为 1750 / 1250 mm，裁判仅在 `travel=3` 判 `K_SLASH`。扩大角度无法补上这一类缺失的取消帧。用 `Game::step` 每次从同一快照重启，分别在相对帧 `dash_pre + travel` 发 `A_MELEE` 可复验。 [提名与时机 L4600–4659](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L4600) · [取消时的朝向 L3585–3588](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L3585) · [裁判判定 L1367–1377、L1680–1701](https://github.com/mianbaodami-codeee/boomerang-bot/blob/e85e931/dart.hpp#L1680)

### 2. n3 的桥分支允许发布斜向冲刺

`player.cpp:4629–4657` 只把候选数量截为 2，保留的仍是从我方指向敌人当前位置和未来位置的二维向量。桥控制能返回 `out_forbid_oblique_dash=true`，但 `bridge_move` 丢弃它，近战分支也没有桥轴投影。`can_land_dash` 只测落点。

**影响与复验。** 用官方天桥、默认参数、主桥入口我方 `(4500,5800)`，敌方 `(1250,5400)` 静止。将普通及压力世界设为同一快照，主世界权重设为 1，未来点置为无效以走直指回退。桥控制返回 `forced_bridge=true`、`forbid_oblique=true`，`search_melee_open_det` 仍发布 `A_DASH(ax=-993, ay=-122)`，横桥有约 7° 的横向偏角。夹具通过了模拟筛选，证实声明的轴向约束缺失。实际对局里掉坑或失分的频率待回放验证。 [桥控制 L465–501](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L465) · [桥控制包装 L3307–3310](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L3307) · [近战分支 L4629–4658](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L4629)

## P2

### 3. 完整冲刺的落点筛选误删合法的提前取消

`player.cpp:4653–4658` 在设置取消帧前调用 `can_land_dash`。后者只模拟未取消的完整冲刺。这个旧预筛随 n3 的候选扩张覆盖到直指、拦截和桥分支。

**影响与复验。** 默认参数，平地中设 `8000 ≤ x < 8500` 为坑带。我方 `(5250,6250)`，敌方 `(7500,6250)` 静止。向 +x 完整冲刺会停在坑内，预筛返回 false。用同一首动作在一次冲刺移动后取消，裁判判 `K_SLASH`，我方存活在 `x=6725`。两条路线用同一快照分叉即可复验。另一个覆盖缺口是 `dash_start=true` 时 n3 把原有两个地面近战候选全部替换为冲刺。全部冲刺被筛掉时，本函数不再评估这两个地面候选。 [落点筛选 L3728–3748](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L3728) · [n2 原候选 L4608–4636](https://github.com/mianbaodami-codeee/boomerang-bot/blob/88048fa/player.cpp#L4608) · [n3 替换 L4648–4659](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L4648)

### 4. n2 回程验证把去程命中也算进回程门槛

`player.cpp:4352,4915–4981` 的真推只给出 `Path.hit`，去程和回程的击杀计入同一 `cover`。`diag_ret_picked` 记录提名来源，无法直接量出回程击杀。回程提名池本身仍按解析回程排序。

**影响与复验。** 在 n2 的临时测试副本中，直接调用局部 `eval_throw_aim`，传入 `is_ret_nom=true`、窗口 22、静止向 +x 扔镖。平地我方 `(6000,6250)`，敌方 `(10500,6250)` 静止空手、主世界权重 1。验证器接受，裁判唯一命中是 t=6 的 `EV_HIT.c=D_OUT`，`ret_kills=0`。这是验证器可接受纯去程命中的证据。复盘实际选用时，记录所有世界的首次命中阶段与两类覆盖率，再配对裁判事件。 [命中标志 L4345–4356](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L4345) · [回程验证 L4915–4982](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L4915) · [裁判阶段字段 L1845–1855](https://github.com/mianbaodami-codeee/boomerang-bot/blob/e85e931/dart.hpp#L1845)

### 5. n3 会改变 n2 投掷阶段的可用步数与比分门槛

`player.cpp:5128–5136` 先近战，再投掷，共用 `sim_steps` 和当前最高 `score`。到 1280 步时投掷阶段可直接退出。回程逻辑中标注“已有高把握去程杀”的 `best_score > 50000` 同样包含此前走位与近战的得分。强近战方案可以跳过回程验证，即使尚无去程击杀结果。主预测与直指重合时，n3 两个候选也会分别模拟，增加同类竞争。`forced_bridge` 仍屏蔽回程提名，桥上的竞争集中在近战与普通投掷。

**影响与复验。** 取本地 24 份开阔图 astra 对局旧回放，以同一协议、实际历史动作与同步搜索记忆重放，冻结两版时钟并比较每帧阶段步数与完成批次。2,386 个开阔路径帧中，36 帧的近战步数不同，n3 有 2 帧各多完成一个去程批次，回程完成数在所有帧相同，且未观察到 n3 因进入投掷时已达 1280 而删掉 n2 已完成的批次。确认存在预算耦合。样本里观测到的批次差异为去程增加。复测教练回放时记录近战前后 sim、投掷前最高分来源，以及去程和回程各自的完成数。 [投掷入口及桥分支 L4729–4738](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L4729) · [回程提名／早退 L4771–4777、L5005–5013](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L5005) · [阶段顺序 L5128–5137](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L5128)

### 6. n2 新提名的自身回程轨迹重复了短移动幅度错误

`player.cpp:4823–4831` 和旧 `predicted_throw_origin` 都将任意非零移动向量归一化到满速。裁判按 `min(|mv|,1000)` 缩放速度，影响出镖点和回程时镖跟踪的主人位置。最后的裁判模拟能筛掉部分误报，解析提名阶段漏掉的角度无法恢复。

**影响与复验。** 平地静止开局、默认 `THROW_MOVE=50`，输入 `(mx,my)=(0,220)`。解析式出镖前两步位移为 250 mm，裁判为 56 mm，偏差 194 mm。硬直结束后单步的满速／短向量分别为 250／55 mm。用相同动作逐帧记录模拟位置与解析位置即可复验。与 n1c 第 6 条同源，n2 扩大了受影响的轨迹范围。 [归一化 L45–50](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L45) · [释放点 L3996–4010](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L3996) · [n2 自身回程轨迹 L4820–4835](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L4820) · [裁判移动幅度 L1528–1540](https://github.com/mianbaodami-codeee/boomerang-bot/blob/e85e931/dart.hpp#L1528)

## P3

### 7. n2 石阵路由修复仍使用未知图的参数，也改变了实验对照

n2 在 M6 识别实图指纹 `0x03c60498a99fba87`，恢复石阵的开阔路径资格。冻结 M2 的常量仍有尾零，实图的 `mi.kind` 为 `MAP_UNKNOWN`，采用默认参数，包括默认桥控制开关。石阵 n1d→n2 同时发生分派和提名变化。n1c→n3 对位还包含 n1d 平台改动。

**复验。** 加载官方 `stonecircle.txt` 后打印 `fingerprint/kind/profile/is_protected_frame`。本地打印实图指纹 `3c60498a99fba87`、`kind=0`，开局保护门为 false。单独测回程提名时，在两组固定相同的石阵路由。单独测 n3 时用直接父提交 n2。 [M2 参数 L190–221](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L190) · [M6 例外 L3274–3288](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L3274)

## 核对通过及边界

- **单处改动与冻结。** `git diff 88048fa f45182b -- player.cpp` 的所有块都位于 `search_melee_open_det`，另有交付文档改动。相对 `e85e931`，n3 从 include 到 M6 边界的 118,199 字节完全相同，`dart.hpp` 相同。旧 `advance`、`movement_search`、`search_melee`、`search_throw` 四个函数逐字节相同。另核对了共享的 `planned_move`、`can_land_dash`、导航、幻影准备、召回、记忆和估值函数。n1d 已恢复 n1c 分叉过的旧 `advance`，开阔版另用 `advance_open_det`。 [n3 精确 diff](https://github.com/mianbaodami-codeee/boomerang-bot/compare/88048fa...f45182b) · [n1d 精确 diff](https://github.com/mianbaodami-codeee/boomerang-bot/compare/98d1f2e...b073471)
- **保护与状态。** 12 份遗迹／裂冰 astra 回放，覆盖 3 种子 × 2 座，1,226 帧在冻结时钟下，n3 与 v0.6 的协议动作字段、M4 桥接／前推及 M6 各阶段模拟步数一致。四张开阔图的门控单测确认默认预警前一帧／当帧为开阔／保护，撤离余量 45／44 的分界也相同。n2→n3 的 24 份回放另含 299 帧保护路径，同输入、同记忆下动作全同。n3 新变量均为局部，保护分支无法调用它。开阔帧已发出的冲刺及其冷却和位置可随真实状态进入保护帧，且搜索里的 `timed_melee` 只用于模拟，当帧输出只有首动作。由前一帧重新开局打出的残局轨迹仍应以教练的背靠背结果验收。 [保护门 L3274–3288](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L3274) · [分派与首动作 L5100–5138](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L5100) · [审计关于跨门状态](https://github.com/mianbaodami-codeee/boomerang-bot/blob/ff505a2/AUDIT_20261206.md#L30)
- **物理单位与时钟。** `±1400` 为 ±14°，x/y 顺序、毫米单位及默认两步滑行 `500+250=750 mm` 核过。取消帧含在近战前摇内，静止目标、无遮挡的夹具确认 `impact_h=dash_pre+travel+pre` 与裁判结算对齐。n1d 在 M4 前配置开阔配额，并把格挡估值的熔断向 A1/A2 传播为整批取消。n3 近战仍整批发布。n2 去程按整批、回程按完成的单候选发布。CPU 应急门和开阔路径 800 ms 的墙钟兜底依旧存在。前者触发时可能改变最后一个已发布批次，后者的阈值高于裁判 10 ms。n1c 第 4 条的 A2 配额越线仍有代码入口，估算只用于入场且一次求值受总硬限控制。实机应分别记录各熔断、A2 实耗和裁判峰值。 [预算 L3292–3305](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L3292) · [A2 入场 L4470–4477](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L4470) · [近战发布 L4681–4697](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L4681) · [M4 入口 L5234–5256](https://github.com/mianbaodami-codeee/boomerang-bot/blob/f45182b/player.cpp#L5234)

本地复验使用仓库裁判 `Game::step` 与官方地图。裁判夹具与固定输入重放均在临时副本中编译运行。本提交只包含审查文档。
