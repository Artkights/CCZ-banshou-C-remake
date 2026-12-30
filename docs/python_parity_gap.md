# Python → C++ 功能对齐核查（2026-11-16）

核查范围：`老版游戏制作工具\扳手`（16 个 Python 模块、27 个测试文件、399 个用例）
逐项对照 `工具整合包\Banshou.Native`（`src/`、`include/`、`ui/`、`tests/`）。

结论分四类：**真缺口（本轮已修）**、**待确认**、**已用别的方式实现**、**有意为之**。

## 一、真缺口（本轮已修）

| # | 问题 | 位置 | 修法 |
|---|---|---|---|
| 1 | 战场保存每次都无条件调用 `changeWeather`，x/y 变化还调用 6.6 未验证 ABI 的 `changePosition` | `win32_mainwindow.cpp` `saveBattle` | 删除两处调用；方向刷新改为独立条件；`RemoteServices::changePosition` 对 6.6 直接抛错 |
| 2 | 区域灭敌不过滤已消失单位、逐槽写入失败无法整体回滚 | `killBattleArea` | 加 `visibility >= 2` 过滤；新增 `BattleService::writeRows` 单事务提交 |
| 3 | 武器槽允许写 70..149，可把防具/辅助写进武器位 | `savePerson` | 武器 `0..69`、防具 `70..108`、辅助 `109..end`，与 `mywindow.py` 一致 |
| 4 | 能力重算后无后置校验，调用约定漂移会静默改坏人物 | `recalculatePerson` | 复刻 Python：比对 HP/MP 上限、基础五维、兵种、等级、功勋、经验，异常即报错 |
| 5 | 附加只探测一次，加壳/延迟初始化基底首次附加易失败 | `session.cpp` `attach` | 500ms × 60 次退避重试，可被 detach 取消 |
| 6 | `DIY.csv` 只查 exe 目录 | `initializeAttachedUi` | exe 目录 → 用户数据目录 → 当前目录，首次运行复制到用户目录 |
| 7 | 仓库行显示 `ID:名称 等级=x 经验=y`，与 Python 的纯名称不一致，且缺「无效编号」分支 | `refreshWarehouse` | 改为 `ID：名称`，补 `无效编号：N` 与 `空` 三个分支 |
| 8 | 控制页第 9 项标签是「省略攻击动作」，实际行为却是自动复活 | `src/win32_control_table.inc` | 改名为「我军自动复活」，与 Python 一致 |

顺带修正的文案/几何：仓库 `item_7` 标签写成「忠奸度」（应为功勋池）、战场
`区域全灭`（应为区域灭敌）、五处控件互相遮挡、122 个控件未设字号导致 12pt/9pt 混排。

## 二、待确认（不改）

| 项 | 说明 |
|---|---|
| 战场「全部」下拉取值 | Python 写 `2*idx-1`（1/3/5），与其单项三态下拉（1/3/6）自相矛盾，疑为 Python 笔误；C++ 统一 1/3/6 |

## 三、已用别的方式实现（不改）

| 项 | C++ 实现 |
|---|---|
| 运行时物品目录补全（`runtime_catalog.py`） | `populateSharedCatalogs` 先读 Data.e5/Star.e5，再回退运行时表，失败时显示「物品N」 |
| 跨页扫描（`runtime_regions.py`） | `RuntimeModuleImage` 统一提供模块镜像，不再逐页记录空洞 |
| `.cczbool` 归档 | `VariableService` 的导入导出字节级一致 |
| 证据采集六个子命令 | `evidence.cpp` + `--evidence-*`，6.5 样本产出 25 个 bundle |
| 变量页四个右键动作 | `setupBooleanActions`，`win32_ui_contracts` 断言文案与 tooltip |
| 仓库批量按钮（全宝物/全道具/清空） | `WarehouseService::addAllTreasures/setAllConsumables/clearWarehouse` |

## 四、有意为之（详见 `deviations.md`）

能力门控全放开（上一轮需求）、三锚点语义证明、6.6 坐标刷新、固定 700×530 绝对定位、
`.ui` 与 `untitled.ui` 不再字节相同。

## 五、性能

| 改动 | 收益 |
|---|---|
| 附加只预热人物页，其余页面切页时按需刷新 | 少约 1300 次远程读、少建 6000 多个表格项（启动卡顿主因） |
| 仓库页 200 槽一次读 600 字节 | 600 次读 → 1 次（失败自动回退逐条） |
| 仓库/变量/DIY 列表关闭重绘后再填充 | 消除滚动条抖动与重排 |

## 六、未做

- 变量页与 DIY 页的批量读：这两页现在只在切页时加载，单次开销已可接受，暂不改造。
- `--diagnostic` 的 `compatibility` 段与退出码 4：诊断路径的价值低于上述修复，未纳入本轮。

## 七、2026-11-17 第二轮重构与对齐

| # | 项 | 处理 |
|---|---|---|
| 1 | CBN_SELCHANGE 与 LBN_SELCHANGE 同为 1，分发依赖常量 | `Win32MainWindow::controlKindOf` 按控件表类型分发；组合框/列表框/按钮互不吞噬 |
| 2 | 兵种名来源分散，人物页与天赋页各读一遍 | 新增 `readJobNames`（game.cpp）：9 字节定长优先、16 字节/指针布局探测、失败回退「兵种N」；`Win32Business::jobNames` 缓存并在重附加时失效 |
| 3 | 天赋页旧版 `power_input_1_4` 兵种下拉为空；扩展版该控件是角色槽 | 旧版填兵种（含「空」），6.6 扩展版填角色；`power_input_1_9/1_11` 标签改为「i：名称」 |
| 4 | 人物页兵种下拉多出「空」，与 Python 不一致 | `data_input_31` 只保留 0..effect_job_count-1，越界编号清空选择 |
| 5 | 必杀页读取时 `0xFFFF` 无法匹配下拉，保存会把上一行残留人物写回 | 记录原始编号与展示值；未编辑保留原值（`resolveFatalPerson`），编辑后仅接受 0..person_count |
| 6 | 仓库保存可把消耗品写入装备槽；选「空」还会改写等级/经验 | 新增装备范围校验；「空」只清物品编号并保留原等级/经验；非常规编号原样保存 |
| 7 | 战场保存把季节字段原样写回，Python 是清零 | `BattleStateService::write` 写 0，更新 native_tests 断言 |
| 8 | 复活按钮在远程调用期间未禁用、结束后启用态不可恢复 | 按 Python finally 语义：调用前禁用，成功/异常都恢复原启用态 |
| 9 | 人物编号 >101 时功勋字段保留上一个人物的值 | 读取时清空 `data_input_21..25` 并禁用 |
| 10 | `--diagnostic-output` 只是把「当前页」当成功，未真正读八页 | 逐页调用 `refreshCurrentPage`，输出记录数、状态、画像与兵种/人物样本；八页任一失败即 success=false |
| 11 | 仓库行文案缺少契约测试；兵种表/必杀规则缺少单测 | `win32_ui_contracts` 增加 `warehouseRowText` 断言；`profile_contracts` 增加 `readJobNames`/`resolveFatalPerson` 用例 |

性能：兵种表只读一次并缓存（80 行 × 9 字节），重附加/解绑时失效；诊断页读取复用现有批量读取路径
（仓库 200 槽一次读、变量分页 100 行），无新增依赖与运行库。

## 八、2026-11-17 战场保存失败联查

| # | 项 | 处理 |
|---|---|---|
| 1 | 旧版健康字节从 0 重建，抹掉未展示位 | 新增 `mergeLegacyHealth`：`raw & 0xE1` 后只置 bit1-4；扩展版仍从 0 组合 |
| 2 | 行动字节 `& 0xF8` 误清 bit0 | 新增 `mergeActionFlag`：勾选 `|6`，取消 `& 0xF9` |
| 3 | 保存额外写 x/y、displaySlot、faction、visibility | `battleRowEntries` 不再写这些游戏维护字段；x/y 只用于复活 |
| 4 | 非 RS（`save_state+6` 偶数）仍写 SP | 非完整保存只写 HP/MP，与 Python `saveWar` 一致 |
| 5 | `writePage` 与 `BattleStateService::write` 状态逻辑分叉，季节未清零 | 抽出 `battleStateEntries` 共用，季节统一写 0 |
| 6 | 保存后不刷新页面/不请求游戏重绘，用户只能凭游戏画面判断 | 保存后刷新战场页并 `RedrawWindow` 请求重绘；0.8s/2.4s 两次复核，检测游戏回写 |
| 7 | 组合框未命中回退选中 0，保存会写成 0 号人物/道具 | `selectComboData` 未命中改为清空选择（-1）；战场角色、仓库道具、天赋角色/兵种/专属/套装在无选择时保留原值 |
| 8 | 人物阵营复选框未改动也会写 0/255 | 新增 `mergeOursFlag`：未改动保留非标准原值 |
| 9 | 回显字段域不清：战场页是当前单位，人物页才是永久属性 | 保存状态提示「永久属性请到人物页」 |

测试：`profile_contracts` 覆盖行动/健康位保留、`mergeOursFlag`、非 RS 只写 HP/MP、`writePage` 季节清零、
指针兵种表；`win32_ui_contracts` 覆盖组合框未命中清空选择与仓库行文案。

## 九、2026-11-17 第三轮全量校对（对齐实际 Python 基线）

本轮以 `老版游戏制作工具\扳手`（`mywindow.py` 408,923 字节、`engine_profile.py` 255,013 字节）
为唯一 oracle，重新逐页比对，不再沿用 `_modifier-for-caocaozhuan-target` 的旧副本。
以下差异已修复：

| # | 差异 | 修复 |
|---|---|---|
| 1 | 6.6 布尔变量可写域被放宽到 2048，Python 只允许 0..1535 | `VariableLayout.writableCount` 分离；6.6 为 1536 可写/2048 浏览，旧版按文档域 1536 写入；`writeBool/writeBools/saveBooleanPage` 全部拦截只读尾行 |
| 2 | 附加后不探测已存在的控制补丁，重复勾选可能重复打补丁 | 新增 `probeControlPatches`，运行期签名允许替换字节通配；区分原字节/已打/混合；本工具补丁记录所有权，外部补丁只显示不接管；每 2 秒刷新 |
| 3 | 6.4/6.5 自动回归只有 6.6 原生分支，旧版动态 stub 未迁移 | 迁移 Python `_legacy_auto_return_recipe`：验证两个 CALL 站点、构建 0x49 字节 stub、重定位调用/战场表/刷新函数、一次比较交换写入；解绑时校验分支字节后还原并释放分配 |
| 4 | 一键全宝依赖运行时 `item_table`，6.6 基址为 0 时直接失败；6.5 宝物标志位读错 | 新增磁盘物品行加载，按 Data.e5 104 行 + Star.e5 152/256 行读取；6.4/6.5/6.6 使用 `row+0x18==1`，6.1–6.3 使用 `row+0x14!=0xFF` |
| 5 | `--attach-pid` 要求目标有可见窗口，游戏加载阶段无法附加 | 新增 `locateProcessByPid` 与 `SessionController::attachPid`，PID 直接附加；窗口仅用于标题与重绘提示 |
| 6 | 战场列表按槽位范围筛选，Python 按单位阵营字节筛选 | 改为按 `faction` 0/1/≥2 筛选；区域灭敌额外要求 `faction>=2` |
| 7 | 转向远程调用失败会让整次保存报错（数据其实已写入） | 按 Python `onTurn` 回退为只写方向字节，并提示“转向入口不可用” |
| 8 | 托管开关与锁定 HP/MP 逐条直写，失败无法整批回滚 | 改为一次 `guardedCompareExchangeTransaction` 批量提交 |
| 9 | 天赋行与专属/套装行分两次事务提交 | 抽出 `EffectService::entry`/`ExclusiveEffectService::entry`，两行合并为单事务 |
| 10 | DIY 优先读 exe 目录，用户副本修改被忽略；保存未校验读取快照 | 顺序改为用户数据目录→旧用户目录→exe 目录→当前目录；行模型保存原始字节，保存时比较交换 |
| 11 | 消耗品 256..511 槽显示“物品N”，Python 显示“空闲” | 新增 `consumableName`：超出物品行或空名称统一显示“空闲”，运行时物品表可读时仍显示真实名称 |
| 12 | 变量页地址列格式与 Python 不一致 | 布尔位图显示 `实际地址.bit`，其余显示 6 位十六进制地址 |
| 13 | 进程退出、补丁探测、自动复活暂停语义不完整 | 1 秒定时器统一探测补丁与进程存活；退出时清理会话与页面；自动复活异常时暂停但保留可重新勾选 |
| 14 | 画像地址按固定 0x400000 换算，重定位基底可能错位 | 附加成功后用磁盘镜像 preferred image base 设置 `MemorySession::referenceBase` |

### 仍保留的有意差异

- 能力门控仍按上一轮要求全放开（见 `deviations.md` D1）；外部补丁不会再被误恢复，但复选框本身不禁用，而是在操作时拒绝并回退。
- 战场“全部”下拉仍写 1/3/6，Python 的 1/3/5 与其单项三态自相矛盾（D4）。
- Python 的 `_restore_owned_dynamic_features`、`_merge_scanned_profile` 属于其异步扫描会话内部机制，Win32 版使用单一附加会话，不需要等价实现。
- 6.1–6.4 实机远程 ABI、派生基底仍需按真实样本抽查；本轮完成了 6.6 单 EXE 的真实附加读取验证。

### 本轮验证

- `cmake --build ... --config Release`：通过。
- CTest：16/16（含 399 条 Python 契约覆盖与发布校验）。
- 真实 `基底\Ekd5.exe`（单 EXE 扩展 6.6）`--attach-pid` 只读诊断：画像识别成功，
  仓库 200 槽、消耗品 256 槽、天赋 255 行、必杀 80 行读取成功；人物页在游戏标题/未载入存档时
  因人物指针未初始化返回错误，进入存档后切换页面会重新读取。
