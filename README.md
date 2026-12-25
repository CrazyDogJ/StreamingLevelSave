# StreamingLevelSave 2.0 使用说明

适用于本次验证的 UE 5.8 工程。SLS 负责存档、流送和动态物体的首次物理恢复。模板参数、建筑图、背包业务和越界救回由各自模块负责。没有对官方 Level Streaming Persistence 的运行时依赖。

## 接入方式

| 需求 | 在蓝图或 C++ 中如何设置 |
| --- | --- |
| 门、开关、已搜刮状态等预放置对象 | 在 Actor 或组件上勾选需要保存的变量的 `SaveGame`。无需实现接口，也无需添加保存组件。 |
| 原本没有状态，只需保存是否已被玩家销毁 | 让对象实现 `StreamingLevelSaveInterface` 以参与跟踪，或增加实际需要的 `SaveGame` 属性。没有任何参与标记的装饰物不记录销毁。 |
| 自定义背包等复杂数据 | 实现 `GetSaveData`，返回有效的 `FInstancedStruct`，并用 `LoadSaveData` 读取同一种结构。自定义数据由业务维护版本。 |
| 只需要恢复后刷新表现 | 实现 `PostLoadSaveData`，让 `GetSaveData` 保持空返回。默认路径会在属性处理后通知，首次加载没有记录也可能收到通知。 |
| 运行时生成的掉落物 | 给 Actor 添加 `StreamingLevelSaveComponent`，保持 `bSave` 开启。优先让可移动的物理组件成为根组件。 |
| 存档槽和切图 | 继续用 `StreamingLevelSaveSubsystem` 的 `BeginSaveLoadSequence` 和原项目的 Sequence。业务文件通过 `GetSaveSlotName` 写入，成功调用 `SequenceFinish`，失败调用 `SequenceFailed`。 |

**选择保存方式的依据是实际返回的数据。** 蓝图只添加接口、接口留空、只写通知函数时，仍走默认属性差异保存。有效自定义结构接管该对象的保存和加载，不会再自动合并同一对象上的 `SaveGame` 变量。Actor 和各组件分别判断。原来手动转调 `GetSaveDataInternal` 的蓝图返回的是有效的全量结构，想改用差异保存时应移除这对转调。自定义加载需要刷新表现时由处理函数负责。

## 用 Embedded Level Instance 搭建世界

在 World Partition 主世界里多次放置启用外部 Actor 的同一份模板，将 Level Instance 的运行时行为设为 Embedded。SLS 跟踪展开后的成员。无需给每座车站手填 GUID，无需保留实例外壳，也不读取 `LevelInstanceExtend` 的车站名、阶梯数量等实验参数。

- 主世界的包路径确定世界记录。成员的默认身份取自 `FActorInstanceGuid::GetActorInstanceGuid`，注册组件前缓存，避免烘焙版本注册后丢失标识。默认 ID 无效时不以临时路径替代。自定义 `GetIdentityGuid` 返回有效值时优先使用它，预放置 Actor 的自定义 ID 必须在世界内唯一。不要把同一个固定 GUID 复制到每座车站。
- 组件记录归属对应的 Actor。默认键依赖组件相对路径。重命名组件、删除重建成员或重建整个实例都有可能产生新身份。大规模美术改动前可用一份测试存档验证。
- 固定设施不回写原世界变换。移动模板里的箱子后，只要主世界和成员身份保持稳定，箱子使用当前布局，玩家改动的属性继续覆盖相应设计值。销毁记录独立保存，流送卸载不会记成玩家销毁。
- 默认路径逐属性比较，预放置对象使用恢复前捕获的实例值，动态对象使用类默认值。恢复为基线后下次采集会去掉该差异。预放置变量从实例值 7 改回类默认值 0 也会保存。结构体和容器按整个属性保存，改变其中一项会覆盖该属性的其他内容。关键业务状态宜单独拆分。
- 仅自动扫描游戏和插件类上标有 `SaveGame` 的可持久化字段。排除 `/Script/Engine` 的通用字段、瞬态字段、编辑器专用字段和已废弃字段。直接对象引用和对象数组可按已登记的 Actor ID 延后解析。任意嵌套对象图、运行时组件创建和业务拓扑由自定义逻辑负责。

## 存读档时机

`UStreamingLevelSaveSubsystem` 随 GameInstance 管理会话、存档槽、临时文件、截图及 Sequence。`UStreamingLevelSaveWorldSubsystem` 在单机或服务器的游戏世界中管理当前对象、差异、销毁记录和物理等待队列。客户端不独立读写世界进度。

| 时机 | 预放置对象 | 动态对象 |
| --- | --- | --- |
| 主世界开始运行、流送关卡显示 | 缓存 ID 和初始值，应用销毁记录。可见阶段恢复组件和 Actor | 读取对应 Cell 记录，延迟构造并恢复状态 |
| 流送卸载前 | 采集本关卡参与对象的差异，留在世界内存表 | 按当前位置刷新归属，写入会话文件，写入成功后移除对应对象 |
| 主动存档、普通切图 | 汇总已加载对象，并保留当前不在场的成员进度 | 采集已加载区域，被卸载区域沿用会话中的记录 |
| 正式保存完成 | 将世界记录和 Cell 记录一起提交到存档槽 | 同左 |

正式文件在 `Saved/SaveGames/<槽名>/<LevelsSaveFolder>/`。非空的 `World_*.sav` 保存预放置对象，`Cell_*.sav` 保存动态对象。常驻关卡也可承接动态对象。自动刷新归属发生在采集时，无每物体 Tick。可用 `PreferredRuntimeGrid`、`PreferredDataLayer` 或接口 `GetAssociateLevel` 消除重叠区域的歧义。未匹配到可用空间 Cell 时，动态对象归常驻关卡。变更网格或重建 Cell 后，旧的动态记录没有自动重分区保证。

流送卸载只更新当前会话，玩家需要经过正式存档才能跨进程保留进度。读档推荐在 Sequence 中先发起打开目标地图，再结束成功流程。原地加载会先复原默认属性，再套用目标差异。如果当前已销毁的预放置 Actor 在目标档中应当存活，原地加载会失败，应重新打开地图让引擎创建该对象。不要依赖所有流送成员都在自己的 `BeginPlay` 前得到完整数据。如有需要可用 `PrepareForStreamingRestore` 设置构造所需的自定义参数。

## 首次恢复时的物理保护

只处理从存档恢复的动态 Actor 的根 `UPrimitiveComponent`。新生成的物体照常运行。已保存为不模拟的物体保持关闭。已保存为模拟的物体保留可移动性，恢复时关闭模拟，待任一玩家控制的 Pawn 接近后恢复线速度、角速度和唤醒或休眠状态。玩家离开后不再次冻结。等待中再次保存或卸载会保留待恢复的物理状态。

以下是 `DefaultStreamingLevelSave.ini` 可选配置的默认值。本次没有修改项目配置。

```ini
[/Script/StreamingLevelSave.StreamingLevelSaveSettings]
PhysicsActivationRadius=8000.0
PhysicsActivationInterval=0.25
```

半径单位为厘米，默认 80 米。应小于负责地面碰撞的有效 Streaming Source 加载半径，给快速移动和流送延迟留余量。计时器仅在有等待对象时运行。半径大于零时还会查询对象附近的 WP 流送是否达到 Activated。设为零会在下次检查时跳过距离与 WP 条件。此查询无法保证地面一定存在，尤其在空洞、多层地形、动态碰撞和传送场景。

如业务代码在构造、复制回调或更换网格时主动调用 `SetSimulatePhysics(true)`，建议先检查世界子系统的 `IsPhysicsRestorePending(Actor)`。例如 FriendsJourney 的 `AItemActor_StaticMesh::ApplyItemMeshSettings` 需要在后续项目接入时核对。SLS 不持续覆盖外部代码的物理开关。多刚体、约束链和骨骼布娃娃没有完整快照。

## Kill Z 救回建议 · 由其他插件实现

本版 SLS 不注册 Kill Z 处理、不执行地面射线，也不改变世界边界设置。可由掉落物基类或负责越界的插件实现下列流程。

1. 在有权威的 Actor 上拦截 `AActor::FellOutOfWorld`。只对允许救回且确实低于当前世界 Kill Z 的对象接管此路径。其余对象保持引擎原处理。接管后不要先调用会销毁对象的父类实现，`OnActorDestroyed` 已来不及取消销毁。
2. 关闭该对象的物理模拟，保留 XY。在可查询到目标区域碰撞后，从该位置上方高于可玩世界的高度向下射线，忽略自身，用项目的可承载表面碰撞通道取最上层阻挡面。多层建筑可能回到屋顶，这是该规则的预期取舍。
3. 按物体底部到原点的距离加少量余量抬高，使用 `TeleportPhysics` 移到命中点上方，清除坠落速度和角速度。确认物体无穿插且周围流送完成后，再按业务需求恢复模拟。若仍在 SLS 等待队列中，要协调速度恢复，防止再次套用救回前的速度。
4. 未命中时保持冻结，待对应区域加载后限频重试，或使用项目指定的安全点。避免把深渊中的位置作为成功救回结果写回存档。若基类没有触发引擎世界边界检查，越界插件需自行选择检测入口。

## 升级注意事项

- 文件格式为 v2，未提供旧档迁移。建议保留旧槽，使用新槽验证。不同项目若共用同一插件目录，也会使用新版源码。
- 旧蓝图若使用 `bTickCheckCell`、`VelocityThreshold`、`PlacedTransforms`、旧版 `SaveDatas`、`AssignDelegates` 或 `RemoveDelegates`，需检查失效节点。销毁列表改为集合。外部逻辑通过 `GetSavedActorId`、`FindSavedActor`、`GetLevelActorData` 和 `AddDestroyedLevelActor` 与当前世界交互。
- 原有类定义解析器仍可在重生前根据定义资产选择 Actor 类。请确保项目的 Sequence、类定义资产、动态类以及相应配置进入打包内容。SLS 不自动为任意软引用添加烘焙规则。

## 本次验证范围

在独立的 SLSLab 工程中使用 UE 5.8.4、Win64 Development 和 NullRHI。编辑器游戏进程、烘焙后的非编辑器程序各执行以下三组场景，六次运行均通过。烘焙使用文件存储，未启用 Zen Store。测试以保存和流送逻辑为目标，不覆盖渲染。

| 场景 | 实际检查 |
| --- | --- |
| 蓝图与物理 | 使用无接口蓝图和空接口蓝图。验证实例值 7 改回类默认 0、无差异属性原地重置、自定义 Actor 与默认组件同时恢复，以及动态引用、远处冻结、再次存读档、靠近后恢复线速度和角速度。 |
| World Partition | 同一份外部 Actor 模板摆放两次并以 Embedded 方式展开。修改一份、销毁另一份，生成物理掉落物，玩家远离至 Cell 卸载，在卸载状态存档，返回后检查成员状态、掉落物数量和物理激活。 |
| 冷启动 | 结束原进程后启动新进程，从另一张地图读取之前的槽并打开 WP 地图。验证只剩已修改的实例成员，已销毁成员没有重现，掉落物恰好恢复一份。 |

用例采用两份实例和单机游戏。没有启动或编译 FriendsJourney，没有批量重编其蓝图。尚未覆盖联网复制、大规模实例性能、跨版本改图、复杂多层碰撞和项目特有的物品或建筑逻辑。
