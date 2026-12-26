# GPU alignment PR 工作清单

本文件是剩余 alignment 工作的执行账本。当前阶段目标保持为完整的 H6–H8 功能、
资源、编译器/驱动/API 接口验收；最终产品目标仍为 **2 CUs、640×480、60 FPS**，
但**六场景 640×480 全帧产品资格延后到仿真吞吐优化完成后作为最终验收门槛**，
不作为当前或后续功能 PR 的阻塞条件。保留支持的 16-lane/eight-warp、SRAM 和资源
容量；720p、4 CU 是可选扩展。历史组件测试、CPU 协议测试和旧模型结果分别保留其范围。

**当前 PR 验收目标刷新**：各 P/PR 只以其限定的功能、资源、API、故障/生命周期和
聚焦本地验证为验收条件；不再运行或等待六场景 640×480 全帧产品资格来阻塞 PR 或功能
开发。P37 的 2 CU 640×480/60 FPS 六场景产品资格及 P38 最终联合验收保留为后续最终
目标，待仿真吞吐优化后执行，当前不计入任何功能 PR 的完成条件。

**系统级 GLES 兼容性以 ARTI + FlashSim 为最终验收环境。** ARTI 统一使用
FlashSim。该流程中 Verilator 仅用于独立的速度对照，相关结果不计入验收。P38 按
[ARTI 验收规则](FUNCTIONAL_QUALIFICATION.md#system-level-gles-compatibility)
逐项核对 Debian 客户机中的真实 GLES 调用、OpenGPU 驱动和目标 RTL 执行结果。
开发阶段继续使用聚焦测试。[双 CU 客户机用例](FUNCTIONAL_QUALIFICATION.md#arti-guest-cases-on-the-joint-host)
包括 GLES 3.0 裁剪线性缩放、GLES 3.1 的 CPU 和 GPU 写入跨页参数后间接调度，
以及 GLES 3.2 的插值三角形和裁剪纹理采样。GPU 依次将三个轴分别置零，再用新网格
恢复调度。两种绘制均检查可见性查询和有界像素读回。五项离屏用例已在
`03cf4ee4b` 的双 CU RTL 上通过 ARTI + FlashSim 验证，共用一次 Debian 12.15
启动和 OpenGPU Mesa 22.3.6。桌面显示与其余 GLES 接口仍需另验。

## 当前总览

- P04完整factory、模型与原执行器的绑定验收已通过，
  [#847](https://github.com/OpenGPGPU/OpenGPU/pull/847)受保护合入后计为完成。
  源码阶段[#845](https://github.com/OpenGPGPU/OpenGPU/pull/845)和
  [#846](https://github.com/OpenGPGPU/OpenGPU/pull/846)已合入；788生产源/1131测试源
  新鲜编译、完整sample RTL与开启assertions的Verilator模型、四个原执行器构建和
  三个实际reset/MMIO probe均通过。每个probe读回112字，辅助寄存器分别为5/5/10项，
  原独立validator及idle/IRQ/无外部内存工作检查通过；
  [最终结果、边界与复现](OWNER_FULL_FACTORY_REPRODUCTION.md)。
  后续stage、资源或ABI变化仍须重新绑定；shader/API、43个blit包、资源共存和
  2-CU VGA60保留各自门槛。同时只开放一份alignment PR。
- P05原Mesa22.3.6 ABI1 graphics/sample双owner在P04完整host上的实际执行通过：
  两个原shader/GEM/Sv32 owner共用RAM、context且只reset一次；逐次和成对的独立
  图像/GNY2/精确byte guard、实际retirement及PTE/shootdown/context cleanup ACK全部通过。
  原LIVE producer唯一成功标记、执行器退出0和消费者清理均确认。
  [最终结果、4×4/1-sample范围与复现](NATIVE_SAMPLE_GRAPHICS_OWNER.md#actual-complete-host-execution-p05)。
- P06的43个原调用者framebuffer blit包在完整112字sample host实际通过：
  原shader/kernarg/view/map及source SHA保持不变；逐包退休、独立字节、VM/read-only guard、
  source fault、延迟R/B reset/drain、partial-cancel字节和健康ID复用全部通过。
  执行器和完整qualifier退出0、消费者清理及执行后的源码/工具/模型/输入复查均确认。
  [最终结果、bounded VM与原小尺寸语料范围及复现](NATIVE_FRAMEBUFFER_BLIT_SAMPLE_OWNER.md#actual-complete-host-execution-p06)。
- ordinary PrimitiveID ABI8/9源码交付为
  [#837](https://github.com/OpenGPGPU/OpenGPU/pull/837)，merge `1a03cfd93`、准确head `b7a0c5d1c`。
  正常 CI [43820053475](https://github.com/OpenGPGPU/OpenGPU/actions/runs/43820053475)
  的49个job（含受保护`ci-ok`）全部成功并受保护rebase合入。准确交付树和本地分支已按head、
  清洁状态、进程、打开文件及跨树引用检查清理；远端head已自动删除。
  [ABI8/9最终结果与边界](FRAGMENT_PRIMITIVE_INPUT_ABI.md)保持原范围：stage打包的CU端是协议peer，
  四项full-CU FS shader检查仍待执行。#836独立语言binding的实际单CU结果保留
  [原范围](TESSELLATION_LANGUAGE_BINDING.md)，不代表原Mesa/完整父级/两颗CU执行。
  本阶段交付原始input-patch ID的三域生产接线：788生产源/1130测试源全新编译、十项组件RTL、
  三域完整容量父级CIRCT、两项精确源负控、28类的31个旧完整/辅助构造签名和167项selector检查通过；
  [最终结果、限制与复现](TESSELLATION_INPUT_PATCH_ROUTE_DELIVERY.md)。组件资格生成物已清理。
  三项逻辑提交重放到#837时完整树字节一致，随后只更新本清单；生产源、测试、脚本及构建输入未改。
  内部五阶段host的接口/组件结果保留原范围；joint-frame/range、原shader/三域protected/API、
  完整资源和2-CU VGA60仍待其各自目标验收。阶段源码合入不自动增加闭环计数。
  P01 / #819、P02 / #820、P03 / #821 已完成各自的源码交付验收。
- 当前基线共有 **40 个 PR 工作包**，包括源码交付 3 项、功能/资源/API 闭合 31 项、
  性能与最终验收 6 项。P14 随 #938 完成，P13 随 #940 完成。
  P15 随 #941 受保护合入。P17 完成原 Mesa 五阶段 uniform 验收时为 **16/40**。
  P39（原 VS→patch）和 P40（完整动态 TES patch read）随 #1035 受保护合入后为 **18/40**。
  P16 随 #1036 完成后为 **19/40**。P19 随 #1038 受保护合入后为 **20/40**。
  P18 随 #1037 受保护合入时结项，验收完成 **21/40**。
  P20 的公开 API 与同上下文组合回放已通过。随 [#1076](https://github.com/OpenGPGPU/OpenGPU/pull/1076)
  受保护合入计为 **22/40**。P21 的公开高级混合和 indexed MRT 验收通过，随本交付受保护合入后
  计为 **23/40**，剩余 **17 项**。P22 的公开纹理内置与 ES 3.2 验收随本交付受保护合入后
  计为 **24/40**，剩余 **16 项**。P23 的公开块模式与产品时序随本交付受保护合入后
  计为 **25/40**。P24 的顶点输入、裁剪与光栅状态随
  [#1357](https://github.com/OpenGPGPU/OpenGPU/pull/1357) 和
  [#1358](https://github.com/OpenGPGPU/OpenGPU/pull/1358) 完成，合计 **26/40**。
  P25 的图形资源极限与阶段接口随 [#1359](https://github.com/OpenGPGPU/OpenGPU/pull/1359)
  受保护合入，合计 **27/40**。P26 的五阶段精确算术与故障恢复随
  [#1363](https://github.com/OpenGPGPU/OpenGPU/pull/1363) 受保护合入。
  P26 合入后共完成 **28/40（70%）**。P27 的纹理格式、mip 更新与渲染后可见性
  随 [#1366](https://github.com/OpenGPGPU/OpenGPU/pull/1366) 受保护合入。
  P28 的帧缓冲与传输验收随 [#1374](https://github.com/OpenGPGPU/OpenGPU/pull/1374)
  受保护合入，合计 **30/40（75%）**。P29 的资源隔离、复位与生命周期验收随
  [#1375](https://github.com/OpenGPGPU/OpenGPU/pull/1375) 受保护合入，合计 **31/40（77.5%）**。
  P30 的查询与跨上下文同步验收随 [#1376](https://github.com/OpenGPGPU/OpenGPU/pull/1376) 受保护合入。
  P33–P35 的[双 CU 联合验收](FIXED_RESOURCE_CU_SCALING.md#shared-two-cu-replay)随 [#1388](https://github.com/OpenGPGPU/OpenGPU/pull/1388) 受保护合入。
  P31 的[公开 API 验收](CONTEXT_ROBUSTNESS.md#p31-api-acceptance)随
  [#1492](https://github.com/OpenGPGPU/OpenGPU/pull/1492) 受保护合入。
  P32 的[联合入口核对](#p32-联合入口核对)随
  [#1494](https://github.com/OpenGPGPU/OpenGPU/pull/1494) 受保护合入生效。
  P01–P35、P39、P40 共完成 **37/40（92.5%）**，剩余 P36–P38 共 **3 项**。
- P15 的 checked-uniform 源码和正常回放分别随 #822 与 #939 合入。完整双 CU FlashSim
  的三域收尾覆盖 24 个描述符拒绝、六次物理 AXI 读故障、六次取消排空和同一 DUT 与 RAM 的健康复用。
  九个三域读器用例覆盖旧版与 checked GNT。验收随 #941 受保护合入生效。
  [结果与复现](TESSELLATION_CHECKED_UNIFORMS.md#full-owner-fault-and-cancellation-recovery)。
- P16 完整四引擎工厂的 54 条原 Mesa uniform 回放已通过：三域各18条，
  覆盖 TCS/TES × UBO/default × 读故障/取消共24次负例及30次健康执行，
  每次负例后均在相同 DUT/RAM 上健康复用；实际 reset/drain、retirement、
  PTE/context cleanup 和完整源/模型输入复查均通过。该阶段给出 uniform 故障、
  取消和复用的执行结果。资格实现见
   [PR #952](https://github.com/OpenGPGPU/OpenGPU/pull/952) 已受保护 rebase 合入，merge `8f8ab6562`。
  [结果与复现](PROTECTED_TESSELLATION_JOINT_BUILD.md#complete-factory-uniform-fault-and-cancellation-recovery)。
- P16 源码交付为 [PR #823](https://github.com/OpenGPGPU/OpenGPU/pull/823)
  已合入正式 `main`；准确交付工作树及本地分支经清洁、进程、打开文件和
  跨工作树消费者检查后已清理，远端 head 已自动删除：
  私有快照、程序验证、typed BUILD、关闭的内部 admission 与 GVS1/GNT7–9 合同。
  保留原12个逻辑提交；GVS 仍是 root-only，BUILD 仍用 GNT4/5/6 和静态 TES v1。
  新 GNT7–9 联合 BUILD、reader/range/parent、实际 CU 和 protected 执行尚未闭合；
  不注册可用 ioctl，不启用 capability 或生产 getter。本批源码合入不关闭 P16。
- P39 源码已通过 #824 合入；交付从 #823 重放15个逻辑源码提交，
  范围为原 draw slice、ACK/seal publisher、zero-init、range retirement 和 GVS1 reader；
  准确交付源的新鲜9个production/2个helper/5个Spec编译、10项组件RTL和152项selector检查通过；
  [交付范围、限制与复现](P39_SOURCE_DELIVERY.md)。准确 head 的临时交付树、
  本地分支经清洁、进程、打开文件和跨工作树消费者检查后已清理，远端已自动删除。
  原 VS 实际执行、联合 native/三域路径仍是 P39 的目标验收条件。
- P39 的三域内部执行父级已接通 GNQ4/5/6、原始顶点输入、发布游标和 typed image。
  原 Mesa VS→双 CU→owned patch→TCS/TES→原图像已在小型配置和完整四引擎 VGA
  factory 上分别通过十笔 4×4 FlashSim protected 回放，含三域图像、物理写故障、
  原索引读取消排空及两次健康复用。
  完整配置的原版 quad 与 VS 变体在 640×480 通过独立图像、保护区、实际退役和清理检查。
  两帧分别耗时 7,790,226 和 7,805,005 服务周期，按 1 GHz 计算均满足该场景的 60 FPS 周期预算。
  全容量联合覆盖与 2 CU 640×480 60 FPS 的产品验收仍待完成；产品级最终验收按
  P37/P38 延后到仿真吞吐优化后，不作为当前 PR 门槛。
   [结果与复现](PROTECTED_TESSELLATION_JOINT_BUILD.md#full-viewport-protected-quad-replay)。
- P39/P40 的三个默认关闭 thin GNQ7/8/9 joint-geometry parent 已由 #973 合入；
   本增量新增 `TessellationJointThreeDomainGeometryJobImage`，用 externalImages
   组合三域，共享 geometry physical image bank/owner/mux、三域 memory/payload、
   三客户端 shader router 与 sample mux。容量按各域 nativeGeometryAvailable=true
   公式计算并要求一致；invalidate/done 只走 retained owner 并计入完整 drain，
   bank owner 在 outer completion.fire 且完整 physical drain 后退休。新 spec 3/3、
   现有 bank/memory/payload/sample/parent/elaboration、empty-state 3/3 与同一 DUT
   无 reset 的 GNQ7→8→9 4×4 clear-only 三笔均通过；含独立 oracle、延迟写故障/取消、
   held completion/invalidate/done 与健康复用。普通 parent 的 #973 位置参数误绑
   已用命名参数修正。尚未接 protected host/driver/public discovery/submission/TF/
   ABI10，也未执行三域原 shader 的实际 CU/frame 或产品验收；不增加 15/40 闭环计数。
   [结果、限制与复现](TESSELLATION_JOINT_NATIVE_PARENT.md#shared-gnq789-geometry-owner)。
- P39/P40 的 private geometry host transport 已接通 default-closed Scala 路径：
  command tag `0x474a0200`/GNZ3 46 词与旧 `0x474a0100`/GNZ2 显式双路分派，
  MMIO `0x180/0x540/0x560–0x5e7` held/read-only 窗口、`0x5e8` SLVERR、
  POP/reset 清零与 mismatch status3/stage7；GCR1 bit23 表示 private host presence，
  GJP2 仅为 exact-profile internal read-only probe。`jointTessellationGeometryNative`
  与旧 joint-native 互斥，使用 geometry 专用 transactions/payloadPins 和一个 shared
  image owner，不创建 tessellation feedback bridge；native renderer TF 可保留，
  geometry command 拒绝 TF flags。每个 typed range 在 begin 前执行 retained-domain
  全 L1 invalidation gate，与外部 invalidate peer 仲裁，accepted invalidate/done
  必须 drain，未接受可随 cancel 撤回，且不广播到其他 domain。JDK21 编译、52 项聚焦
  Scala 检查、Python selector 183 项及两套 catalog 通过；未改 driver C 执行、
  scheduler/IRQ、DRM/userspace/public ioctl/discovery、Mesa/Gallium、TF 或 ABI10，
  不执行原 shader CU/frame 或产品验收，不增加 15/40 闭环计数。
  [合同、限制与复现](GEOMETRY.md#private-geometry-host-abi-codec)。
- P39/P40 的 kernel-private GNQ7/8/9 enqueue/GNZ3 report 生命周期已在本地
  topic branch 完成：GJP2/GCR1 bit23 仅内部 probe 并从旧 native-source validator
  输入掩码；GNQ7/8/9 独立密封 root/request，command tag `0x474a0200`/opcode15，
  owner limit33 允许 4 GiB；scheduler 显式选择 GNZ3，IRQ/poll/POP 读取46词，
  abort/timeout/cancel 清理 pending report，GNZ2/GNZ3 混合状态 fail closed。
  三域实际 owner/MMU BUILD/prepare/command/enqueue、decoder 正负控、256轮 completion
  race、native submit/MMIO fixture 与 ARM64 Linux 7.2/GCC15.2 Kbuild/MODPOST/ko 链接通过；
  未加载模块，未运行 Scala regression。未注册 ioctl，未改 DRM UAPI、userspace/Gallium/
  Mesa producer、TF/ABI10 或公共 discovery。实际原 shader CU/frame、产品 FPS/物理时序和
  完整 P39/P40 验收仍 pending；本增量不增加15/40闭环计数。
   [结果、限制与复现](GEOMETRY.md#private-geometry-host-abi-codec)。
- P39/P40 的 private-host live qualification 前置桥已补齐 exact geometry target
  与独立 GNZ3 receipt：100+5 discovery、GCR1 `0x8b67ff`、exact GJP2、
  `--joint-geometry` full-target elaboration、`OGCAP007`/`OGNP0004`、geometry
  probe/active-series、46 词 held/retired/POP 和 test-only geometry submit wrapper。
  geometry capture 现支持正常 completion、source cancellation 与 physical
  write-fault replay：`native_kernel_capture_joint_cancel`→OGCAP009（无 held checks，
  `native_kernel_cancel_joint`+`native_kernel_drain_joint_reset`+
  `native_kernel_observe_joint_reset_retired`，`-ECANCELED`，GNZ2/GNZ3 混合 fail closed），
  `native_kernel_capture_joint_write_fault`→OGCAP008（对齐 owned writable 物理线，
  GNZ3 status3/stage6、`-EIO`、不在线上传播 fault address）；`native_kernel_capture_joint_uniform_read_fault`→OGCAP010
  （GNZ3 status1/stage5、`-EIO`）；旧 GNZ2 路径不变，未注册 DRM ioctl/UAPI，GJP2 不走
  `GET_PARAM`。geometry host sanitizer、protected-joint sanitizer/negative-controls、
  unified race、native submit、native MMIO capture + `native_owner_capture` 解析（OGCAP007 回归；OGCAP008/9 解析接入）、
  ASan/UBSan native-MMIO geometry cancel/write-fault、GNZ3 oracle 均通过；本增量未改
  Scala RTL。尚未运行 live DUT，也
  未声明原 shader CU/frame、产品 FPS、物理时序或 P39/P40 验收完成；不增加 15/40 闭环计数。
  [结果、限制与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#private-host-live-front-bridge)。
- 同一 bridge 的 **Stage A synthetic live bring-up** 已实现：
  `userspace/tests/native_joint_geometry_live_flow.c` 在一个 session 提交恰好
  isoline/triangle/quad 三条 normal record，每条使用独立 code/default GEM、
  literal 19-word GS 与 base four-stage fixture，并导出一个 `union.memory`；
  `build_native_joint_geometry_live_producer.py` 直接编译 fixture/frame 与提取的
  生产 MMIO body，支持 `--sanitize` 且不需要 Mesa；`qualify_native_joint_geometry_live.py`
  探测 exact profile，逐条验证 OGCAP007、46 词 held/retired GNZ3、foreign writable
  排除、实际 retirement trace、物理 RAM/read-only/image guard、单独 cleanup/final
  authorization 与 executor/producer 退出0。synthetic image payload 不预测像素值，
  只要求实际 `writeBusBytes>0` 和 guard 完整；CPU preflight 明确 `DUT=false` 且保留
  pending fence。exact-target 三域 live DUT 已在同一 RAM/单 reset 上通过，record
  0/1/2 分别于 11,552 / 10,768 / 10,632 service cycles 退休，46 词 held/retired
  GNZ3、物理 guard、实际 retirement trace 与 owner/context cleanup 全部通过；
  执行源 GPU `a6c5501e`、FlashSim `bfe7f2c`。这不是原 Mesa shader 证据，负例
  fault/cancel、P16/P17/P39/P40 联合验收和产品 FPS/物理时序仍 pending，不改变 15/40。
  本地 GNZ3/Stage A oracle 与 host 检查 12/12，pinned Linux ASan/UBSan producer build
  和 pending-fence preflight 通过。复现：
  `python3 -B scripts/test_native_joint_geometry_live_oracle.py`、
  `python3 -B scripts/build_native_joint_geometry_live_producer.py --sanitize --build .artifacts/joint-geometry-producer`、
  `python3 -B scripts/qualify_native_joint_geometry_live.py --executor-build /path/to/native-build --dut-dir /path/to/prepared-dut --build-only`，
  实际资格命令去掉 `--build-only`。
  [结果、限制与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#stage-a-synthetic-live-bring-up)。
- P39/P40 **Stage B** 在同一几何 DUT 与 RAM 上通过三域共 15 条合成记录。
  每域均通过正常执行、帧图像物理写故障、GS 指令物理读故障、延迟读响应取消排空和健康复用。
  独立校验确认精确故障次数、GNZ3 退役、物理字节保护和 PTE/context 清理。
  该结果覆盖私有合成恢复路径。原 Mesa shader、uniform-data 故障、完整资源/配置组合、
  产品帧率和物理时序仍待验收，完成数保持 15/40。
  [结果、限制与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#stage-b-opt-in-recovery)。
- P16/P17/P39/P40 原 Mesa 五阶段已通过同一双 CU DUT 的三域 protected 回放。
  三笔 4×4 indexed PATCHES 各核对五个原始 RX 程序、60 个 UBO 与五组默认 uniform，
  覆盖 API binding 71、固定索引 255、base-vertex −1、四个 RGBA32UI MRT、PointCoord 和全部物理 guard。
  实际 GNZ3 退役、PTE/shootdown/context 清理和退出均通过。几何 BUILD 已修正 GUR3 根与
  可写 scratch 排除区间的绑定。其余 uniform 故障矩阵、完整资源与配置矩阵、公开接口和
  2-CU VGA60 仍待验收，完成数保持 15/40。
  [结果、限制与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#original-mesa-three-domain-replay)。
- 原 Mesa VS、TCS、TES、GS、FS uniform 数据恢复在双 CU 几何 DUT 上各通过三域 27 笔，共 135 笔。
  每阶段的 `defaults[255].w` 和 `block11.data[1023].w` 末字均验证精确的物理 RRESP 故障、
  延迟 R 响应取消排空及后续健康复用。60 笔负例保全四 MRT，75 笔健康帧通过独立图像校验，
  全部通过 guard 和 PTE/context 清理。
  [TCS/TES](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#original-tcs-and-tes-uniform-data-recovery)
  和 [VS/FS](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#original-vs-and-fs-uniform-data-recovery)。
- P39 原 VS 变体在同一双 CU 几何 DUT 和 RAM 上通过六笔 4×4 indexed PATCHES。
  三域各提交原版和变体。每对只改变已放置的 VS 可执行代码，四个 MRT 的有效像素均出现预期 XOR，
  并通过完整图像与 guard 校验、GNZ3 退役及 PTE/context 清理。完整资源、独立并发 owner 与
  2-CU VGA60 仍待验收，完成数为 15/40。
  [结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#original-vertex-shader-mutation)。
- P40 原 Mesa 五阶段已在同一断言版双 CU 几何 DUT 上通过两种布局的三域回放，共六笔 4×4
  indexed PATCHES。32×64 与 32×60 加 120 个 per-patch 分量的 TES 程序分别为 455 和
  498 个指令字。每笔通过四 MRT 的独立像素校验、保护区检查、GNZ3 退役和 PTE/context 清理。
  独立并发 owner、其余资源/配置矩阵与 2-CU VGA60 仍待验收，完成数为 15/40。
  [结果与复现](TESSELLATION_DYNAMIC_PATCH_READ.md#full-patch-geometry-dut-replay)。
- P39/P40 双 CU 小电路并发检查通过。暂存区清零后，CU1 执行 VS、写入并封口 patch，
  随后逐字读回均正确。独立的 isoline 用例验证实际 TES 结果在取消时排空，并用原标签读取新
  TCS patch。两项检查中 CU0 均在图形侧结束后等到自己的读响应才退役。
  原 Mesa 三域 protected 并发、其余资源和配置及 2-CU VGA60 仍待验收，完成数为 15/40。
  [结果与复现](TESSELLATION_DYNAMIC_PATCH_READ.md#concurrent-owners-on-compact-rtl)。
- P39/P40 的主机完成 IRQ 已覆盖同一 Sv32 根下 GNQ 和 compute 两种完成顺序。
  首笔 POP 后的 W1C 确认期间，第二笔仍可触发 IRQ。小电路核对独立命令标签、完成字节数、
  全部 46 个 GNZ3 字和 SATP。[结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#concurrent-completion-interrupts)。
- 私有驱动接口可在同一 VM 下提交 GNQ 与一个计算 work-item。CPU MMIO 测试验证两条 fence
  独立退役、第二次提交队列满和复位期间的映射保留。通用 DRM 并发调度、原 Mesa 三域并发、
  以及 2-CU VGA60 仍待验收，完成数为 15/40。
  [结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#same-vm-driver-fences)。
- 原 Mesa 五阶段三域与只读计算命令已在同一 Sv32、同一双 CU 4×4 DUT 上通过并发回放。
  计算 fence 在几何写响应仍保留时独立退役，随后四 MRT、GNZ3、物理 guard 与映射清理均通过。
  完整资源与配置、通用 DRM 并发和 2-CU VGA60 仍待验收，完成数为 15/40。
  [结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#paired-original-mesa-replay)。
- P39 的 [#997](https://github.com/OpenGPGPU/OpenGPU/pull/997) 在双 CU 私有几何路径通过原 Mesa
  三域五实例回放。base instance 7、divisor 2 和原索引源在实际保护记录中逐项核对，
  每域完成五个 patch 和五个 GS 输出，四个 MRT 各命中三个独立像素位置。物理保护区、
  GNZ3 与映射清理均通过。公开提交、完整联合矩阵和 2-CU VGA60 仍待验收。
  [结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#original-base-instance-and-divisor-replay)。
- P16 原 draw catalog/invocation range 捕获、内部语言程序 v3、程序快照
  权限边界与 FS8/9 私有程序验证的六个逻辑提交已通过 #825 合入。
  [交付范围、结果与限制](P16_INVOCATION_SOURCE_DELIVERY.md)：准确交付源完整 host
  检查通过（724.24s，768MiB aggregate 守卫，152 pytest、21 strict producer，
  六项环境 skip 保留）。准确 head 的临时交付树、本地分支经清洁、进程、打开
  文件和跨工作树消费者检查后已清理，远端已自动删除。
- P17 原 TCS/TES、动态 TES、语言 input-patch ID、ordinary FS8/9 与私有
  program/source/draw 六个逻辑源码提交已通过 #826 合入。
  [交付范围与复现](P17_COMPILER_SOURCE_DELIVERY.md)：准确交付源完整 host
  检查通过（748.35s，768MiB aggregate 守卫，152 pytest/21 strict producer，
  六项环境 skip）；三组真实 Mesa CPU 检查和独立 P16 程序字节消费通过。
- P17 同一原链接 VS/TCS/TES/FS 编译和原52引用 source lease 已通过
  [PR #827](https://github.com/OpenGPGPU/OpenGPU/pull/827) 合入，保留原逻辑提交
  `9ed94be7b`、`9fde939af`、`53103920c`。
  [范围、实际 CPU 结果与限制](NATIVE_JOINT_COMPILER_SOURCE.md)：三组原 Mesa
  程序、45 TU 全新编译、旧字节兼容与两项源码负控通过；正式 main 独立
  validator/RX/MMU 消费12个原程序通过；mapped 地址宽度乘法已修正，
  16-lane/eight-warp 实际 Decoder/IntegerAlu 正例和恢复旧错误的精确负控通过。
  原52资源完整GUR图与 joint BUILD 新增限定范围 CPU 证明见
  [source-to-BUILD](NATIVE_JOINT_BUILD_SOURCE.md)，已通过 #829 交付；真实 CU 执行未验收，
  完整五阶段65引用也待实现。
- [PR #828](https://github.com/OpenGPGPU/OpenGPU/pull/828) 已合入 `346d96cfd`，准确 head `1dba3adbd`；正常 CI
  `43688426845` 的八个 job 和 ci-ok 全通过，临时交付树/分支已清理。
  该交付将 P16 联合 BUILD 和 GNQ/GVM 元数据捕获合为一次源码交付，原分支
  `codex/p16-joint-delivery`，保留原逻辑提交 `3de037bd8`、`6916cefda`。
  [BUILD 范围与复现](PROTECTED_TESSELLATION_JOINT_BUILD.md)、
  [元数据捕获范围与复现](TESSELLATION_JOINT_METADATA_CAPTURE.md)：准确 BUILD 交付源完整
  host 检查通过（767.27s，768MiB aggregate 守卫，152 pytest、21 strict producer、
  六项环境 skip）；reader 重放后的新鲜10源编译、1项 ABI 和5项实际组件 RTL
  全通过；四个新 suite 已登记 system-core，integration/large-PR 目录检查通过。
  实际 GNT/GVS/GND 串行捕获与执行父级、无 shader clear 路由、完整原程序资源图、
  实际 CU/三域 protected submit/retirement 仍待完成，本批不关闭 P16。
  同时最多开放一个 alignment PR，前一份合入后才开放下一份。
- [PR #829](https://github.com/OpenGPGPU/OpenGPU/pull/829) 已合入，合并交付
  P17 linked TCS 间接输出存储、原四阶段 source-to-BUILD adapter 和独立原资源图检查。
  [最终结果与复现](NATIVE_JOINT_BUILD_SOURCE.md)：53 TU 全新编译、八组原 linked ESSL
  的正常/零工作 invocation/无 invocation 三类实际 BUILD 图、七项源码负控通过；
  完整 host 检查及 ARM64 模块 Kbuild 通过。源码交付仍保留真实 CU、完整五阶段/65引用、
  protected 执行与产品验收边界，不关闭 P16/P17。严格 `ci-ok` 成功后已 rebase auto-merge。
- P07 的十一条recipe/八组原ESSL已在最终source重新绑定的完整112字DUT全部通过：
  inc/read/dec、两组动态索引、scalar末地址及四R32UI image/四SSBO/独立counter共存；
  独立返回值、最终counter、全字节guard、held/retired、PTE/shootdown/context cleanup、
  进程退出与执行后输入复查均通过，十一条消费者清理均确认。
  [最终结果、逐case reset范围与复现](ATOMIC_COUNTER_LIVE_OWNER.md#actual-complete-host-execution-p07)。
  各case分别reset；跨命令、同RAM无reset的coherence保留P11独立验收。
- P08的100条原image语料、buffer R32F故障/权限负例与健康复用，以及
  最后的延迟R/B取消/reset/drain与健康复用均实际通过。两组取消验证保持原
  Linux trace、ECANCELED fence、同DUT/RAM/命令ID和严格晚到流量/全字节保护，
  两次实际PTE/context清理及末次源复查通过。
  [最终结果、各自准确执行源、范围与复现](TYPED_IMAGE_LIVE_OWNER.md)。
  [#880](https://github.com/OpenGPGPU/OpenGPU/pull/880)受保护合入后关闭P08，
  P09后续由[#887](https://github.com/OpenGPGPU/OpenGPU/pull/887)补齐原Mesa连续十阶段
  完整DUT执行：GPU三维计数、真实读故障/无写入、同DUT/RAM健康复用、零X/Y/Z与
  `UINT32_MAX`其余轴、原驱动边界拒绝、逐阶段publication/IRQ/PTE/ASID清理及最终MMU退出。
  独立全物理字节检查、原进程正常退出和末次输入复查均通过；
  [最终结果、范围与复现](COMPUTE_INDIRECT_SUBMISSION.md#complete-continuous-version2-execution-p09)。
  本交付受保护合入后关闭P09；P10随后由十五类完整float host门槛关闭，计为10/40。
  下一串行目标为P11的多owner/多命令跨域coherence。
- P11 SSBO publication 完整float DUT与uncached fabric观测已通过：原Mesa
  warm/producer/reload三阶段、同物理基址retained数据字节、Verilator下warm AR→
  producer AW→reload AR；qualify `--case storage-publication`；
  [结果与复现](P11_STORAGE_PUBLICATION.md)。
- P11 buffer-image publication 完整float DUT与uncached fabric观测已通过：原Mesa
  coherent r32ui `imageStore`/`memoryBarrierImage`/`imageStore` 三阶段、同物理
  基址retained image extents、Verilator下warm AR→producer AW→reload AR；qualify
  `--case image-publication`；[结果与复现](P11_IMAGE_PUBLICATION.md)。
- P11 buffer-texture publication 完整float DUT与uncached fabric观测已通过：原Mesa
  `usamplerBuffer`/`texelFetch` consumer 与 image producer `memoryBarrierImage`
  三阶段、同物理基址retained texture extents、Verilator下warm AR→producer AW→
  reload AR；qualify `--case texture-publication`；[结果与复现](P11_TEXTURE_PUBLICATION.md)。
- P11 atomic-counter publication 完整float DUT与uncached fabric观测已通过：原Mesa
  `atomicCounter`/`atomicCounterIncrement`/`memoryBarrierAtomicCounter` 三阶段、
  独立 COUNTER_SOURCE GEM retained extents、Verilator下warm AR→producer AW→
  reload AR；qualify `--case counter-publication`；[结果与复现](P11_COUNTER_PUBLICATION.md)。
- P11 shared publication 完整float DUT与uncached fabric观测已通过：原Mesa
  shared scratch/`barrier`/`memoryBarrierShared`→SSBO `memoryBarrierBuffer` 三阶段、
  同物理基址retained SSBO extents、Verilator下warm AR→producer AW→reload AR；
  qualify `--case shared-publication`；[结果与复现](P11_SHARED_PUBLICATION.md)。
- P11 color-attachment publication 完整float DUT与fabric观测已通过：float
  `framebuffer-blit-sample` 上 warm→producer→reload、retained color render-target
  GEM、Verilator下AR→AW→AR；qualify `scripts/qualify_attachment_publication.py`；
  [结果与复现](P11_ATTACHMENT_PUBLICATION.md)。
- P11 DMA/host-visibility publication 完整float DUT与uncached fabric观测已通过：原Mesa
  SSBO `data.v[1]=7`/`memoryBarrierBuffer`/`data.v[17]=1` warm→producer→
  host-visible retained GEM→reload（host-mapped 模型）三阶段、同物理基址
  retained extents、Verilator下warm AR→producer AW→reload AR及
  `hostVisibleAfterProducer`；qualify `--case dma-publication`；
  [结果与复现](P11_DMA_PUBLICATION.md)（执行源 `e388865620ec7d25f38b456d62a945c4e64d1824`）。
- P11 ordinary L1 cached-alias publication 完整float DUT与双CU L1/L2缓存观测已通过：原RV32
  cached kernarg `vle32.v` 预热→同GEM受检UC storage `GSB1` producer（L2 drop、双CU L1
  失效与ACK后提交写入）→ordinary cached reload缺失重取与双CU L1/L2回填三阶段、同物理基址
  retained GEM extents、同DUT/RAM/单reset；qualify `--case l1-publication`；
  [结果与复现](P11_L1_PUBLICATION.md)（执行源 `6a0e9039c33b9ab70cd11975b3e509f7677af8c0`）。
  P11 受保护合入时计为 **11/40**。P12 收尾合入后计为 **12/40**；P13、P14、P15
   分别随 #940、#938、#941 完成。P17 的五阶段 uniform 验收完成后计为 **16/40**。
   P39/P40 随 #1035 受保护合入后为 **18/40**。P16 的受保护提交、原 GEM 私有映射、
   三域执行、退役和清理通过验收，随 #1036 合入后为 **19/40**。
   [P16 结果与复现](PROTECTED_TESSELLATION_JOINT_BUILD.md#p16-protected-admission-acceptance)。
  当前112仍非完整资源资格；旧96模型不能替代P04的完整factory和原probe验收。

完成数以本清单的 40 个工作包为分母。
现有源码和组件证据不因列入闭合任务而被当作从零开始，也不会据此推算
一个未经验收的总完成百分比。

## 当前串行顺序

工作包编号、依赖和验收条件不变，只调整执行顺序：

1. **P17 原 Mesa 五阶段 uniform 验收完成**。全容量双 CU GJP4 在三域通过
   六笔原始与重绑绘制，跨域覆盖 API binding 0–71，每笔核对 60 个 UBO 引用、
   五个 default block、TCS/TES 共享窗口、四 MRT 图像、GNZ3 和映射清理。
   普通 Gallium draw 和应用 fence 已由 [#1008](https://github.com/OpenGPGPU/OpenGPU/pull/1008) 验收。
   [P17 结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#original-mesa-uniform-sharing-and-rebinding)。
2. **P39/P40 随 #1035 结项**。三域的原 Mesa 五阶段回放覆盖
   完整 patch 布局、双 owner、故障、取消、排空、退役和健康复用。
   全容量 GJP4 在三域通过原 Mesa 32×64 和 32×60 + 120 patch 回放，compute
   在首个图像写响应挂起期间独立退役，并通过四 MRT、物理保护区和清理验证。
   这些回放使用 4×4 附件。紧凑双 CU GJP4 也通过了两种 patch 布局的三域回放，
   compute 在 VS 或 TES 的默认 uniform 读响应保持期间独立退役。全容量 GJP4
   已通过五阶段共 135 项 uniform 读故障、延迟响应取消和健康复用回放。更新后的
   全容量双 CU GJP4 在三域共通过 15 笔五阶段读保持回放。三域还通过了五实例
   divisor 读入、16 属性槽 protected 回放和普通 Gallium 4× MSAA 回放。
   同一全容量执行器通过三域六笔原 VS 变异，以及 18 笔含 32 个原始索引输入的
   满容量 TES 端点和源码变异回放。混合布局另通过九笔 TES 读保持期间的 compute
   并发退役，所有回放均通过四 MRT、保护区和清理检查。
   [原始 VS、TES 端点与并发结果](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#full-capacity-original-vertex-shader-mutation)。
   两种布局的双 Sv32 上下文各通过 18 笔全容量 GJP4 回放，覆盖三域的同 TES 读 VA、
   不同物理行、取消、物理读故障、健康复用和两个 ASID 的清理确认。
   [双上下文结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#tes-patch-replay-across-two-sv32-contexts)。
   同 Sv32 上下文的双 owner 回放通过 36 笔，原 Mesa geometry fence 在 compute 的
   参数读应答挂起时先退役。放行后，compute 分别按正常结果和单次物理读故障退役。
   两种满容量 TES 布局也通过六场普通 Gallium 4× MSAA 三域回放。
   [并发退役与故障](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#geometry-retirement-during-a-held-compute-argument-read)
   · [普通 Gallium 满容量绘制](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#complete-tes-patch-layouts-with-four-samples)。
   两种满容量布局在三域通过 42 笔并发恢复回放，覆盖 compute 参数读响应挂起时的
   VS 输入读故障、TES uniform 读故障、两路响应排空后复位确认、健康复用和映射清理。
   [并发恢复结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#geometry-recovery-during-a-held-compute-argument-read)。
   两种满容量 TES 布局再启用全部 16 个顶点属性和 32 个索引输入，通过六场普通
   Gallium 4× MSAA 回放。[顶点属性组合验证](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#complete-tes-layouts-with-all-vertex-attributes)。
   Gallium 修正了 TES 间距编码。两种完整布局在三域通过 24 场等距、fractional-even、
   fractional-odd 和点模式回放，核对绕序字段、实际图元计数和四个 MSAA 附件。
   两种布局另外通过八场单 isoline 回放，逐个核对线段两端及点的 X 坐标与图元顺序。
   [配置结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#tes-spacing-winding-and-point-mode)。
   全容量双 CU GJP4 通过 24 场普通 Gallium 回放，逐项核对两种布局、顺逆绕序下
   单位级别三角形和四边形的 X/Y/Z 角点输出与图元顺序。
   [角点结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#ordered-level-one-triangle-and-quad-corners)。
   同一全容量双 CU 模型通过 24 场非单位级别普通 Gallium 回放。三角形和四边形的两种
   布局均核对了顺逆绕序下各图元的 X/Y/Z 输出，含分割边中点和中心。
   [非单位级别结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#ordered-coordinates-on-subdivided-triangles-and-quads)。
   点模式在同一全容量双 CU 模型上通过 24 场普通 Gallium 回放，核对两种布局下
   三角形和四边形在顺逆绕序配置中的逐点 X/Y/Z 输出。
   [点模式结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#ordered-point-output-on-subdivided-triangles-and-quads)。
   `fractional-even` 和 `fractional-odd` 各通过 24 场全容量普通 Gallium 回放，
   核对三角形和四边形在两种布局、顺逆绕序下逐图元的 X/Y/Z 输出。
   [分数间距结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#ordered-fractional-even-coordinates)。
   全容量双 CU GJP4 通过 14 个场景、126 条原 Mesa 回放，覆盖两种 TES 布局和三域
   的 VS 写回复与 TES 读回复排空、取消、拒绝及取消后的健康复用。
   [结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#held-vs-patch-writes-and-tes-reads)。
   全容量双 CU GJP4 的反向退役顺序由 [#1027](https://github.com/OpenGPGPU/OpenGPU/pull/1027)
   验证。14 个场景共 126 条记录，其中 66 条在 patch 回复仍持有时先退役 compute，
   其余 60 条验证同一 DUT 和 RAM 的健康复用。两种 TES 布局均覆盖三域。
   普通 Gallium PATCHES 在全容量双 CU GJP4 上通过 18 项回放，覆盖 UINT8、
   UINT16、UINT32 索引、两种 TES 布局及三域，宽索引用例验证高位参与顶点寻址。
   [索引宽度结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#ordinary-patch-index-widths)。
   UINT16 和 UINT32 再与全部 16 个顶点属性组合，在全容量双 CU GJP4 上通过 12 项三域回放。
   两种 TES 布局均核对了高位索引、原始位置和辅助属性、截断地址保护区、图像、退役和清理。
   [宽索引与顶点属性组合结果](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#wide-patch-indices-with-all-sixteen-vertex-attributes)。
   全容量双 CU GJP4 通过六项普通 Gallium 数组绘制回放，覆盖两种 TES 布局和三域。
   每次从顶点 256 提交 33 个顶点和全部 16 个属性，实际退役一个完整的 32 控制点 patch。
   四个 MSAA 附件、保护区、应用 fence 和映射清理均通过检查。
   [数组绘制结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#array-patches-from-a-nonzero-first-vertex)。
   全容量双 CU GJP4 的 18 项回放覆盖两种 TES 布局与三域运行时细分级别索引。
   回放核对了原始未钳制级别、四个 MSAA 附件、实际图元计数、退役及清理。
   [动态级别结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#runtime-selection-of-tessellation-levels)。
   全容量双 CU GJP4 的单次双 patch 绘制通过六项回放，覆盖两种 TES 布局和三域。
   每次绘制核对 64 个索引、两个 patch 的独立像素、全部 GS 图元退役和清理确认。
   [双 patch 结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#two-patches-in-one-ordinary-gallium-draw)。
   全容量双 CU GJP4 通过六项普通 Gallium 多实例回放，覆盖两种 TES 布局和三域。
   每次绘制验证非零 base instance、divisor 为 2 的实例属性、六个 patch 的图像与退役，
   以及所有 GS 图元和映射清理确认。
   两种布局和三域的另外六笔回放通过原 VS 的 `gl_VertexID` 和 `gl_InstanceID` 验证，
   图像分别核对应用索引偏移后的顶点编号，以及原始实例编号。
   [多实例结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#instanced-patches-with-a-divisor-binding)。
   32×64 输入 patch 的六笔原 Mesa 回放通过，覆盖两种 TES 布局和三个域。
   回放核对 64 项 GVS 分量映射、末控制点的链接输入、四个 MSAA 附件、应用 fence 和映射清理。
   [最大输入结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#maximum-vs-to-tcs-input-patch)
   · [P39/P40 联合验收依据](TESSELLATION_EXECUTION_GAPS.md#joint-qualification-results)。
3. **P16 验收完成，本 PR 合入时结项**。原 Mesa TCS/TES 的受保护提交、私有资源准入、
   三域执行和退役通过检查。[P16 验收依据](PROTECTED_TESSELLATION_JOINT_BUILD.md#p16-protected-admission-acceptance)。
4. P18 的三域放大和 TCS bounding box 验收已通过。随后从 P20 起按依赖关系推进至 P35。P36–P38 保留
   完整 host、最终覆盖矩阵与六场景 2-CU 640×480/60 FPS 产品资格门槛；其中 P37/P38 的
   640×480 全场景最终验收延后到仿真吞吐优化后，不阻塞当前功能 PR。

## 执行和状态规则

1. 每个编号可以通过多个有明确范围、局部验收和剩余边界的阶段 PR 交付。
   一个阶段实现及相关本地检查通过后即提 PR，不等待整个编号或联合 GPU 验收。
   P20–P25 的后续实现按下文的联合验证批次准备和提交。
   阶段合入不等于工作包完成；**同时只开放 1 个 alignment PR，合入后再开下一个**。
2. 优先交付 P01 → P02 → P03，再按依赖推进功能与资源闭合。日常功能开发用能覆盖
   改动的最小 RTL。局部逻辑用组件测试，跨模块路径用最小系统，渲染优先用 4×4
   等足以观察结果的小帧。容量边界保留被测容量，CU 和 owner 并发保留必要的拓扑，
   其余缓存、引擎和队列按用例缩小。按改动选择相关测试；**六场景 640×480 全帧
   产品资格已延后为仿真速度优化后的最终验收（P37/P38），当前 PR 不运行、不等待
   该全场景验收**。模型等待期间可以完成独立
   源码工作。[动态 patch 的聚焦 RTL 示例](TESSELLATION_DYNAMIC_PATCH_READ.md#staged-source-validation-and-limits)
3. 每行记录实际 PR 链接、源码/实现状态、目标验收状态。只有该行所有
   验收条件成立且 PR 已合入，才标为“完成”。代码先合入而实际 DUT 尚未
   验证时，明确记“源码已合入／目标验收待执行”，不计入完成数。
4. 源码交付 P01–P03 的验收是代码并集、相关本地测试及受保护 CI；其范围
   明确不含后续完整 DUT、API 或 FPS 门槛。其他行需要的实际执行不可用
   syntax check、CPU peer、synthetic RAM、单组件结果或 capability bit 替代。
5. 每个 PR 保留逻辑提交，不 squash；实现及本地验证通过后设为 ready，
   启用 rebase auto-merge，仍要求严格的 `ci-ok` 和最新分支。重放每批少于
   100 个提交；原始开发分支/冻结源码在所需交付和验证结束前保留。
6. 修改 RTL、资源或 ABI 后，重新绑定准确 factory/source/tool/model/binary。
   当前112 sample-stage 仍声明 `fullResourceQualification=false`；后续
   TCS/TES 等合同必须显式版本化。最终验收使用共同的完整目标配置，
   不把当前112自动视为完整 GLES 3.2 资源资格；P37/P38 最终验收延后到
   仿真吞吐优化后，不阻塞当前功能 PR。
7. 文档只保留本清单的当前状态、最终结果、限制和复现命令，不追加运行
   日记或原始证据。结束的 build/model/log/cache 按仓库规则及时清理；
   活动消费者、未发布源码和仍需要的冻结输入保留。
8. `Scala regression`（`.github/workflows/scala_regression.yml`）因测试量过大而
   保持停用，禁止启用或触发。使用现有受保护 PR `Scala CI`、聚焦本地测试
   和明确范围的资格检查；没有执行的 Scala/RTL/DUT 验证仍记待完成。
9. 发现新的必需缺口时，在清单中公开新增或拆分编号、说明依赖，并显式
   更新总数；不通过缩小既定验收条件使任务变绿。

### P20–P25 联合验证

按依赖顺序每次推进一个 P，相关改动在同一交付分支上保留逻辑提交，按联合验收批次提交 PR。
开工时把缺少实现、缺少回放和已有可复用结果的验收项列齐。先用默认 Mesa 集中预检该 P 的
公开扩展、资源查询、shader 编译和 Gallium/DRM 提交。共用 API 前置条件记录在对应工作包，
受阻的公开用例留在当前 P 的验收清单。再用最小整机用例检查真实像素、退役和清理，
通过后用相同构建补齐同一 P 的剩余组合。

从固定提交的独立工作树运行带源码指纹校验的回放，开发改动继续留在 topic 工作树。同一个
P 中通过预检的独立用例可复用同一份 producer，并按机器资源并行回放。输入变更后复验
受影响的用例。同一轮验证的实现和最终结果一起推送，以减少草稿 CI 重启。

联合验证固定 Mesa 工具链和一份同时支持 GSS6 与 GJP6 的双 CU Verilator 模型。
同一验收批次的 RTL 和执行器改动集中在候选构建前，构建期间准备原 Mesa producer 和回放输入。
每次复用前核对模型、执行器与源码的绑定，只重建输入发生变化的部分。完整验收通过后
交给受保护的 `ci-ok` 和 rebase 自动合入，再切到下一个 P。

| 提交路径 | 同批次用例 |
|---|---|
| GSS6 | P20 普通 OpenGL/Gallium 逐样本和插值、遮罩、深度、MRT 与 resolve，P22 普通片元采样数组和特殊纹理，以及 P24 和 P25 的普通绘制、资源查询与公开 API 用例 |
| GJP6 启用高级混合 | P21 高级混合和 indexed MRT，P22 五阶段纹理，P23 压缩格式与故障恢复，P24 联合光栅状态，P25 多阶段资源极限与组合 |

双 CU、640×480 的断言开启模型保留四个引擎和 128 KiB L2。一次复位后的
联合探测验证了包含 GCR1、GSS6 和 GJP5 的 116 个发现字及五个辅助寄存器，
普通入口从同一个可执行文件验证了它使用的 112 个发现字。Linux 探测和 Gallium
的 CPU 测试拒绝错误的逐样本版本及缺少高级混合的联合配置。

同一份 Verilator 可执行文件先后通过两条原 Mesa/Gallium 回放。GJP5 的
isoline PATCHES 绘制以 78,135 个服务周期完成 RGBA32F Multiply 混合，
通过多样本像素、内存保护区及退役校验。GSS6 的 OpenGL D16 写入和 Gallium
比较采样在同一 GSS6 上下文内分别以 25,675 和 99,856 个周期退役。原 mip、
两次 GNY2 完成、像素读回和上下文清理均通过校验。两条路径各自启动了一次 DUT。
模型构建使用 `bb256f58e`，回放使用 `9869fc368`。

双 CU 共享模型 `3dc1bacc4` 上的 11 项普通 GSS6 回放全部通过。原 Gallium
提交覆盖 1×、2×、4× 混合插值、四个 4× 绘制用例以及 RGBA8 平均、
RGBA32F 平均与 sample-zero、D24S8 sample-zero 的四瓦片 resolve。
回放源码为 `9b3c0da7e`。各用例检查独立图像或源样本、分配保护区、GNY2
退役与上下文清理，每项独立启动同一可执行文件。
[普通 Gallium 回放参数](SAMPLE_RATE_SHADING.md#ordinary-gallium-sample-submission)

同一 GSS6/GJP5 可执行文件也通过了同一保护上下文内的两笔原 Gallium 绘制。
GJP5 的 isoline PATCHES 以 78,135 个服务周期退役，随后普通 4× GSS6 绘制以
43,739 个周期退役。独立像素、原分配保护区及上下文清理均通过。
断言开启的双 CU GSS6/GJP6 可执行文件 `bd1dfe20b` 在同一保护上下文先后完成
ABI7 isoline PATCHES 的逐样本 Multiply 绘制和普通 GSS6 4× 绘制，分别以 103,805
和 43,739 个服务周期退役。独立像素、原 GEM、保护区和清理确认均通过。
[联合逐样本结果与复现](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw)

各工作包继续按原有功能、资源、API 验收条件关闭，不等待完整产品资格。P37 的六场景
2 CU、640×480、60 FPS 产品资格延后到仿真吞吐优化后作为最终验收门槛，不阻塞当前
批次。批次完成相关本地验证后走受保护的 PR 流程。

以下复现命令对应上述 GSS6/GJP5 结果。当前批次使用
[GSS6/GJP6 构建和同一上下文回放命令](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw)。
使用仓库锁定的 firtool 和
[Mesa 工具链及生产器](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-vertex-attributes)。
`BRIDGE` 的参数向量启动 `native-gl-vertex --depth-texture {ipc}/profile.bin {ipc}`。

```sh
DUT="$PWD/.artifacts/p20-p25-owner"
python3 -B scripts/prepare_joint_geometry_verilator.py --sample-transport \
  --output "$DUT" --firtool "$FIRTOOL" --jobs 8 --build-memory-mib 32768
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" \
  --ordinary-advanced-blend isoline --advanced-blend-equation multiply --joint-then-sample --timeout 10800
python3 -B scripts/native_sample_owner_controller.py --public-gl-depth-texture \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

```sh
sbt -batch -J-Xmx14G -Dopengpu.productQualification=0 \
  'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "elaborate native sample transport and checked joint geometry on one owner"'
python3 -B scripts/test_native_sample_graphics.py
python3 -B scripts/test_protected_tessellation_joint_geometry_host.py
```

## 正式入口与分支用途

GPU 的正式交付入口是受保护的 [`main`](https://github.com/OpenGPGPU/OpenGPU/tree/main)。
下列开发分支保留尚未交付的源码，各有固定用途；不能因为其中已有更多代码，
就把该分支当作正式版本或把对应目标计为完成。

| 仓库 / 分支 | 用途与交付方式 |
|---|---|
| GPU `main` | 受保护的正式源码入口。GNQ7/8/9 三域联合几何路径覆盖原 Mesa 五阶段提交，P39/P40 的最终结果见[联合验收](TESSELLATION_EXECUTION_GAPS.md#joint-qualification-results)。P16 受保护准入结果见[验收依据](PROTECTED_TESSELLATION_JOINT_BUILD.md#p16-protected-admission-acceptance)。 |
| GPU #828 已合入 | 交付 P16 的联合 BUILD 与 GNQ/GVM 元数据捕获；head `1dba3adbd`，merge `346d96cfd`，八项 CI 通过，临时交付树和分支已清理 |
| GPU #829 已合入 | [PR #829](https://github.com/OpenGPGPU/OpenGPU/pull/829) 整合 linked TCS 间接输出存储和同一原四阶段/52引用到 joint BUILD 的源码与独立检查；已通过受保护 CI 并 rebase 合入正式 main |
| GPU `codex/native-sample-dut-bridge` | 保留 P02/P03 的原开发源码，按本清单分批交付；不另外开放并行 PR |
| GPU `codex/owner-counter-live` | 保留P07原开发源码；完整十一条语料已由后续交付源在完整112字DUT验收通过，最终范围见P07结果 |
| GPU `codex/p15-tess-checked-uniform` | P15 原 checked-uniform/版本化 ABI 源码；交付分支保留三项实现逻辑提交，不带旧政策/CI 父链 |
| GPU `codex/p16-protected-tess` | P16 私有原 GEM/RX/validator、联合 BUILD 与默认关闭元数据捕获实现；完整提交/执行仍未闭合 |
| GPU `codex/p17-tess-mesa` | 原 Mesa frontend/emitter 历史开发分支。P17 正式交付及验收见工作包记录 |
| GPU `codex/p39-vertex-patch-source` | P39 原 draw slice、范围 sequencer、GVS1 reader 与 VS→patch ACK/seal 源码；限定组件 RTL 已通过，联合生产接线/CU/native 三域待验收，不启用正式入口 |
| GPU `codex/p40-dynamic-tes-patch` | P40 动态 TES typed read/CU/provider、独立语言输入与 memory adapter/fabric；单 CU 语言 ISA、9bc86886a 原 ordinal binding 及三域完整容量父级 CIRCT 已按各自范围通过；后者 externalImages 不含实际 CU/render，三域原程序联合执行待验收 |
| GPU `codex/alignment-host-integration` | 旧96模型的冻结输入；供现有验证消费者使用，不是新的完整目标版本 |
| LLVM `opengpu` | 正式工具链pin `2ba9912b981d8819ffecda059cc41872f986bcf3`，由LLVM PR #4合入；fn33/fn37、typed texture、texture-size与SIMT scope的生产Clang/LLVM构建、14项聚焦测试、GPU ISA smoke及完整shader/fatbin corpus通过；automatic lowering和运行时资源依赖仍未实现 |
| Yosys `gpu-physical-pinned-v1` | GPU physical 工具的正式固定分支，提交 `1cf33ea3e5e98bf5ddb94a7c77535a0f1894af7f`；见下文 |

Yosys 正式版本见 [`gpu-physical-pinned-v1`](https://github.com/OpenGPGPU/yosys/tree/gpu-physical-pinned-v1)。
`codex/scalar-mux-feedback-walk` 是已合入的开发分支，`master` 是上游基线，
`dep-update` 用于上游依赖更新。工具镜像 `opengpgpu/yosys-physical:ebf2d34fabe1`
使用的是该正式合入结果的相同源码树；运行任务仍须显式选择正确工具配置，
不能据此假定所有默认任务都已切换。独立仓库不继承 GPU 的 PR/分支保护要求。

当前功能、资源与 API 目标尚缺的关键验收是：新完整 factory/model 的真实执行、
H7/H8 资源与 stage/API 闭合等；六场景 VGA60（P37）与同配置匹配时序（P36/P38）
保留为后续最终验收门槛，P37/P38 的 640×480 全场景验收延后到仿真吞吐优化后执行，
不作为当前功能 PR 阻塞条件。已有 CPU/组件结果不替代这些验收。

## 已实现源码的串行交付

| 编号 | PR 范围 | 验收条件 | 依赖 | 当前状态 / PR |
|---|---|---|---|---|
| P01 | GS、layered/sample、104/112 protected factory 与 compute 语料的源码交付 | 保留 main 修复和原逻辑提交；完整 host regression、GNC5/GNJ2 生产初始化检查、Scala/相关 CI 通过 | #818 | [#819](https://github.com/OpenGPGPU/OpenGPU/pull/819)；源码交付验收完成并已合入 |
| P02 | 原 Mesa/native96 与 sample ABI6/7 编译、保护提交、资格及生命周期源码交付 | 单独重放前45个逻辑补丁和必要 merge-resolution；源码并集、链接/协议/拒绝检查与 CI 通过 | P01 | [#820](https://github.com/OpenGPGPU/OpenGPU/pull/820)；原45项与必要修复/政策文档的并集、完整 host 脚本、64项局部CPU/协议及相关ASan/UBSan检查通过；源码交付验收完成并已合入 |
| P03 | tess sample/image 路由、ordinary112 双 owner oracle/controller、LIVE 反例及独立112 blit 入口源码交付 | 交付后39个补丁；保留 cleanup 退出竞态修复、真实 C 拒绝检查、43包 blit 守卫；与完整开发树逐路径核对并通过 CI | P02 | [#821](https://github.com/OpenGPGPU/OpenGPU/pull/821)；39项原逻辑提交并集、完整host、局部CPU/ASan/UBSan及GCC修复通过；当前head全部67项受保护CI成功，源码交付验收完成并已合入 |

P02/P03 的分界按现有逻辑提交和依赖确定，保持代码可审查。它们已有的
CPU、受限 Linux 构建和局部 RTL 结果只证明各自记录的范围。

P02 从 #819 的准确 main 重放，保留原作者、日期、逻辑消息与 `-x`，并保留
主线 GSS/GNC、JDK11、GS/TF 和生命周期修复。完整 host 脚本通过；当前环境
没有 Mesa 依赖的项目按脚本明确跳过，不能把它们记作本次实际 Mesa 执行。
原分支记录的受限 Mesa CPU 结果仍只有各自的源码/运行范围。复现主机检查：

```sh
PYTHONDONTWRITEBYTECODE=1 bash scripts/test_scripts.sh
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_sample_submit_bridge.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_sample_owner.py
git diff --check
```

这些命令不生成 RTL，不证明新完整 factory、实际 DUT 或 VGA60。

P03 保留原后39项逻辑提交；对原完整开发树逐路径核对，差异只保留主线修复、
政策/计划文档和既有脚本顺序。完整 host 脚本及13个聚焦脚本的107项测试通过；
Mesa 缺失项目仍明确跳过，112 blit 的 C++ 声明型端口检查也不是实际 DUT。
额外聚焦复现命令：

```sh
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_sample_submit_bridge.py
python3 -B scripts/test_framebuffer_blit_host.py
```

## 完整 host、H7 执行与内存合同

| 编号 | PR 范围 | 验收条件 | 依赖 | 当前状态 / PR |
|---|---|---|---|---|
| P04 | 新完整目标 factory 的 RTL、模型和执行器资格 | 新鲜生成；全容量、assertions、源码/工具/分片/二进制绑定与原 probe 一致；具备可复现的实际执行入口。后续合同变化须重做此绑定 | P01–P03 | 完成（随本交付受保护合入生效）；[#845](https://github.com/OpenGPGPU/OpenGPU/pull/845)、[#846](https://github.com/OpenGPGPU/OpenGPU/pull/846)、[#847](https://github.com/OpenGPGPU/OpenGPU/pull/847)交付完整sample factory、assertion模型、四个原执行器及三个实际112字probe；[结果与复现](OWNER_FULL_FACTORY_REPRODUCTION.md)。shader/API、资源共存、clock/FPS仍按后续目标验收 |
| P05 | 原 Mesa graphics/sample 的完整 host 双 owner 执行 | 实际 shader、原 GEM/Sv32、同 RAM/无中间 reset；两次结果由独立图像/GNY2/guard oracle 验证；实际 retirement、PTE/shootdown/context cleanup ACK 全部成功 | P04 | 完成（随本交付受保护合入生效）；原Mesa22.3.6 ABI1双owner在完整112字sample host实际通过；[范围与复现](NATIVE_SAMPLE_GRAPHICS_OWNER.md#actual-complete-host-execution-p05)。clock/FPS与后续功能矩阵保持独立 |
| P06 | 43个原调用者 framebuffer blit 的目标 host 执行 | 原43包及 source SHA 不变；精确字节/VM guard、source fault、延迟 R/B reset/drain、健康 ID 复用在目标 DUT 上通过 | P03、P04 | 完成（随本交付受保护合入生效）；完整112字host的43包与source fault、R/B reset/drain、partial-cancel字节及健康ID复用全部实际通过；[最终结果、bounded VM范围与复现](NATIVE_FRAMEBUFFER_BLIT_SAMPLE_OWNER.md#actual-complete-host-execution-p06)。原Linux trace、完整资源与产品clock/FPS仍保留独立门槛 |
| P07 | 原 GEM atomic-counter live 提交与完整操作语料 | 实际 Mesa→生产 ioctl→目标 DUT；inc/read/dec、动态索引及资源共存；独立返回集合/最终 counter/全字节 guard，保留真实 owner 至 cleanup ACK | P04 | 完成（随本交付受保护合入生效）；最终source绑定的完整112字host十一条recipe/八组原ESSL全部实际通过，含scalar末地址和四image/四SSBO共存；独立结果/guard、held/retired、PTE/shootdown/context cleanup及输入复查全部通过；[最终结果、逐case reset范围与复现](ATOMIC_COUNTER_LIVE_OWNER.md#actual-complete-host-execution-p07)。完整资源、跨命令coherence和产品clock/FPS保留独立门槛 |
| P08 | Typed image load/store/atomic live 提交 | 原 image view、format/pitch/layer/权限与精确 writable view；实际 shader 结果、边界、fault/cancel/reset 及独立 oracle 通过 | P04、P07 | 完成（随[#880](https://github.com/OpenGPGPU/OpenGPU/pull/880)受保护合入生效）；原70条load/store在完整112字sample DUT、15条R32I/UI/R32F atomic及15条坐标边界recipe在完整float DUT通过独立结果、有效端点/越界零值/无写入、全物理guard、retirement和实际PTE/context清理。全容量assertion模型、四执行器与三组MMIO probe已绑定；buffer R32F source-fault、读/写权限负例及各自同DUT/同RAM/同ID健康复用通过。延迟R/B取消另在准确执行源4a60abb3065通过原Linux RESET/IRQ、ECANCELED fence、实际drain、32周期无晚到流量、精确partial-cancel字节、严格清理和保留旧RAM的健康复用；两组均退出0且消费者清理确认。[最终结果、各自执行源与复现](TYPED_IMAGE_LIVE_OWNER.md)。单case矩阵分别reset；完整资源共存、跨命令coherence、完整API及clock/FPS保持后续独立门槛 |
| P09 | Indirect compute 原始 source 与执行合同 | 专用 opcode14 capture；GPU产生的三维 grid、依赖 fence/snapshot、零工作、极限/越界、失败与复用均通过，不靠 opcode 白名单 | P04、P07 | 完成（随本交付受保护合入生效）；[#881](https://github.com/OpenGPGPU/OpenGPU/pull/881)–[#884](https://github.com/OpenGPGPU/OpenGPU/pull/884)交付v2驱动、原GEM路由、opcode14捕获与连续源生命周期；[#886](https://github.com/OpenGPGPU/OpenGPU/pull/886)修正完整shared发现下的storage SIMT接纳；[#887](https://github.com/OpenGPGPU/OpenGPU/pull/887)在完整float DUT通过原Mesa十阶段GPU三维计数、source WRITE fence/同一私有快照、真实RRESP失败及无写入、健康复用、零X/Y/Z及其余轴全u32、原驱动越界拒绝、同DUT/同RAM/单reset全物理字节与逐阶段/最终PTE/context/MMU清理。原进程退出0与末次输入复查通过；[结果、限制与复现](COMPUTE_INDIRECT_SUBMISSION.md#complete-continuous-version2-execution-p09)。live-kernel/API、完整资源/跨域coherence及clock/FPS保留后续独立验收 |
| P10 | Storage/global/image atomic 完整操作与竞争 | 全规定操作、CAS 精确旧值、竞争与重排、延迟 ACK、reservation、只读/越界、故障后健康复用；实际完整 host 验证 | P07、P08 | 完成（随本收尾 PR 受保护合入生效）；十五类完整 assertion-enabled 2-CU float host 门槛均通过，覆盖全十整数操作、有限 R32F exchange、同 texel/同 GEM 竞争、页与末字边界、延迟 ACK、读/两类写故障复用、cached/UC 别名及原 GEM 外部 CPU producer 强制 reservation 等待。最后的 warm-cached 48 阶段在同 DUT/RAM/单 reset 上通过 240 个旧值、24 次已提交 B 错误、实际双 CU L1/L2 预热/失效 ACK/下层重取回填、全物理字节、真实 fence/清理和末次源/模型复查。[完整结果、每项准确源与复现](P10_ATOMIC_QUALIFICATION.md)。各矩阵保留逐 case 或连续执行范围；P08 取消切点、P11 GPU producer/跨域 coherence、P12 完整资源及产品 clock/FPS 保留各自范围 |
| P11 | 多 owner、多命令和跨域 coherence/barrier | 同 RAM、无 reset，GPU producer 与 warmed consumer；SSBO/image/texture/attachment/DMA/counter/shared 的 publication、barrier、fence 和 cleanup 矩阵通过 | P05–P10 | 完成（随本收尾 PR 受保护合入生效）；SSBO/buffer-image/buffer-texture/atomic-counter/shared/attachment/DMA完整float DUT与fabric观测及ordinary L1 cached-alias跨命令双CU L1/L2预热→L2 drop/L1失效ACK→UC写入→缺失重取回填全部通过，warm→producer→reload 同DUT/RAM/单reset、独立返回字节/全物理guard、真实fence/PTE/context/MMU清理与末次源/模型复查均通过：[SSBO](P11_STORAGE_PUBLICATION.md)、[image](P11_IMAGE_PUBLICATION.md)、[texture](P11_TEXTURE_PUBLICATION.md)、[counter](P11_COUNTER_PUBLICATION.md)、[shared](P11_SHARED_PUBLICATION.md)、[attachment](P11_ATTACHMENT_PUBLICATION.md)、[DMA](P11_DMA_PUBLICATION.md)、[ordinary L1 cached-alias](P11_L1_PUBLICATION.md)；计数11/40。P12完整资源共存及产品clock/FPS保留各自范围 |
| P12 | Compute 资源共存、极限与 robustness | 保留128本地线程/16KiB共享及4SSBO、4image、8counter、16texture（单stage，GLSL ES 3.10 最低值；合计 combined 48 个为标准最低值，项目 combined 目标保留 96 以对齐实际硬件）、12UBO/default；同时使用、末地址、namespace/alias/permission、cancel/reset 均有完整 host 证据 | P07–P11 | 完成（随本收尾 PR 受保护合入生效）。三条 128 线程端点用例在完整 float DUT 通过，覆盖 16 纹理、4 SSBO、4 image、16 KiB 共享内存、12 UBO 和全部 8 个 counter；默认 uniforms 另项通过。同 GEM 端点 alias、R32F 写权限故障及延迟写响应 reset 与同 ID 恢复已通过定向验证。455 字联合 shader 在完整 float DUT 通过原始提交、返回字节、全物理 guard 和上下文清理。联合提交拒绝 texture、SSBO 和 image 之间的错误命名空间绑定，以及可写 counter 与 texture、SSBO 和 image 的 GEM 别名。联合纹理读响应和 counter 写响应取消及同 DUT、同 RAM、同命令 ID 恢复通过；联合 image 写拒绝及同 ID 恢复通过，四个 image 的物理字节、已提交的 SSBO 与 counter 字节、健康输出和上下文清理均通过独立校验。96 单元的跨阶段计数和映射在 P19 验收。计数 12/40。详见[结果与复现](P12_RESOURCE_COEXISTENCE.md) |
| P13 | Compute ESSL/ISA/驱动语义闭合 | 原编译器字节和反射绑定；flow、barrier/mask、资源索引及实际 ioctl 路径覆盖 E31-01–05；接口和能力查询与实测一致 | P07–P12 | 完成（[#940](https://github.com/OpenGPGPU/OpenGPU/pull/940)）。完整双 CU DUT 已通过七种结构化循环、分歧循环内 SSBO fence、动态 uniform 索引和十阶段 GPU 生成网格的间接调度。Gallium 与 Linux 的已支持资源限制通过 CPU 捕获核对。P12 的原始 ESSL 双 CU 结果覆盖固定反射绑定上的动态 SSBO 字索引、image 和 texture 坐标，以及 counter 数组索引。CPU TGSI 回归确认 SSBO 字偏移可由线程计算，间接选择 SSBO 绑定的写入在着色器创建时拒绝。[纹理与 image 的 TGSI 回归](GALLIUM_TEXTURE_NAMESPACE.md)确认固定绑定可使用动态坐标，间接选择绑定会在编译时拒绝。[Mesa DRI 版本查询](GALLIUM_COMPUTE.md#mesa-version-query)确认默认 GLES 2.0 和 desktop GL 1.3。最新 RTL 的 64×64 双 CU FlashSim Debian guest 已通过公开 EGL/GL 能力检查和同配置 GLES 3.1 拒绝校验。阶段 PR #937 已合入。完整双 CU FlashSim 已通过分歧收敛后的工作组屏障，以及工作组一致的分支和循环内屏障。两项工作组一致用例各核对 256 个输出字、物理 guard、命令退休和上下文清理。参见 [循环与索引](SIMT_INSTRUCTION_CONTROL.md)、[内存 fence](GALLIUM_COMPUTE_MEMORY_BARRIERS.md)、[间接调度](COMPUTE_INDIRECT_SUBMISSION.md)。 |

P07 已通过原提交链和资源共存的实际 DUT 验收；各case分别reset，
跨命令、同RAM无reset的H7 coherence仍按P11验收。

## H8 stage、uniform、texture 与 sample 合同

| 编号 | PR 范围 | 验收条件 | 依赖 | 当前状态 / PR |
|---|---|---|---|---|
| P14 | 原 GS→FS ABI7 与 GS/TF 同 host 语料 | 原 ESSL GS、非零16-slot varying、ABI7 FS、sample/mask、4 MRT；TF在clip/flat前的原始输出及render规则、discard/fault/cancel/ACK/无reset复用精确验证 | P03、P04 | 完整双 CU FlashSim 回放通过。原 Mesa VS/GS/ABI7 FS 的 16-slot varying、四 MRT、双层及四样本结果逐字节一致。完整 GNY2、原 GS feedback、写故障恢复、取消排空、同 DUT/RAM 复用和清理 ACK 均通过。[结果与复现](GEOMETRY.md)、[PR #938](https://github.com/OpenGPGPU/OpenGPU/pull/938)。产品帧率、物理时序另行验收。 |
| P15 | TCS/TES checked-uniform RTL 与版本化 ABI | 明确 stage4/5 root/provider，实际 CU scalar/vector load与writeback、仲裁/drain；block0/11/default31、16KiB/1024 defaults和错误stage/version/map、fault/cancel/reset通过；冻结旧GUR/GNT合同 | P03；新合同重做P04 | 完成（#941 受保护合入）。[源码 PR #822](https://github.com/OpenGPGPU/OpenGPU/pull/822)和[完整双 CU 正常回放 #939](https://github.com/OpenGPGPU/OpenGPU/pull/939)已合入。三域实际 TCS/TES 的标量和向量 uniform 回写驱动了独立核对的反馈。覆盖 block 0、block 11、default 31、16 KiB/1024 分量端点、程序失效后的复用、24 个无效描述符、六次物理读故障与六次取消排空。同一 DUT 与 RAM 复用、旧版与 checked GNT 兼容、GUR ABI 和快照检查均通过。[结果与复现](TESSELLATION_CHECKED_UNIFORMS.md#full-owner-fault-and-cancellation-recovery)。 |
| P16 | Protected TCS/TES program、uniform、GNQ/GNT admission | 原 GEM code/default/UBO进入正确 RX/R-NX私有视图；真实可达性、writer冲突、immutable snapshot、引用、owned patch RAM/level 初始化隔离、三domain执行、retirement/cleanup闭合；只消费实际验证的硬件版本/容量/路由 | P15、P17、P39、P40 | 完成（本 PR 受保护合入生效）。原 GEM 的 RX 代码、R-NX uniform、版本化私有准入和原始引用通过 Linux ASan/UBSan 的 DRM 提交、BUILD/prepare、MMU、writer 冲突和 33 项语义负控。全容量四引擎双 CU 的 54 笔原 Mesa 回放覆盖三域、两个阶段和 UBO/default 视图的故障、取消、复用及实际退役。最终 GJP4 路径同时验证原始 program/uniform 快照、owned patch 隔离和清理确认。[P16 结果与复现](PROTECTED_TESSELLATION_JOINT_BUILD.md#p16-protected-admission-acceptance) · [源码 #823](https://github.com/OpenGPGPU/OpenGPU/pull/823) · [四引擎回放 #952](https://github.com/OpenGPGPU/OpenGPU/pull/952) |
| P17 | 原 Mesa TCS/TES lowering 与 API72 无损映射 | binding0..71→每stage至多12 blocks→独立私有表；真实ESSL/反射/GEM/GUR/GUB闭合，binding71、rebind、同GEM不同view、跨stage复用及60个graphics引用正确 | P15；实现先行，闭合与P16/P39/P40联合执行 | 完成。原始 TCS/TES lowering 及资源生命周期由 [#826](https://github.com/OpenGPGPU/OpenGPU/pull/826)、[#827](https://github.com/OpenGPGPU/OpenGPU/pull/827) 和 [#954](https://github.com/OpenGPGPU/OpenGPU/pull/954) 交付。受保护的五阶段执行和普通 Gallium fence 已在全容量 GJP4 验证。三域六笔原始与重绑绘制覆盖全部 72 个 API binding、每笔 60 个 UBO 引用、独立 default block、同 GEM 不同窗口和 TCS/TES 精确共享。[实测结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#original-mesa-uniform-sharing-and-rebinding) |
| P18 | Tessellation domain/spacing/primitive generation 完整语义 | isoline/triangle/quad、所需spacing/winding/边界、不变性、amplification/overflow、primitive bounds与实际protected stages组合；独立几何/图像和fault/order oracle | P15–P17、P39、P40 | 验收通过，随 [#1037](https://github.com/OpenGPGPU/OpenGPU/pull/1037) 受保护合入时结项。三域 8 级、64 级放大与 TCS bounding box 通过原 Mesa 全容量双 CU 回放，核对 GS 图元计数、四附件、设备退役和上下文清理。[结果与复现](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#tessellation-amplification-and-clipping) |
| P19 | 96 combined texture namespace 与六stage checked sampler | 各stage16 units及全局accounting、stage-local无损映射、TCS/TES真实采样返回；原resource来源、immutable view、writer/fault/drain/cleanup完整 | P15–P17 | 完成（随 [#1038](https://github.com/OpenGPGPU/OpenGPU/pull/1038) 受保护合入生效）。原 Mesa 五阶段纹理程序在双 CU GJP5 的 isoline、triangle、quad 均通过四附件、源视图、物理 guard、退役和清理校验。第六阶段的 checked compute 采样通过物理回复故障与旧表复用检查。[结果与复现](NATIVE_TEXTURE_BINDING_CAPACITY.md#six-stage-checked-texture-namespace) |
| P20 | Sample-rate、显式插值与 shader sample I/O | 实际1x/2x/4x、center/sample/centroid/offset、sampleID/position/mask、alpha-to-coverage/discard/depth/MRT/resolve；原shader输入输出及完整host结果独立检查 | P05、P14、P18 | 验收通过，随 [#1076](https://github.com/OpenGPGPU/OpenGPU/pull/1076) 受保护合入时结项。断言开启的双 CU GSS6/GJP6 模型 `bd1dfe20b` 通过 10 项公开 API 回放。默认 GLES 在 1×、2×、4× 验证了原 shader 的逐样本着色、sample ID、位置、输入与输出遮罩，以及 center、sample、centroid 和显式 offset。4× 的最低采样率 0 和 0.5 验证了按像素与逐样本执行。公开 OpenGL 4× 的 sample coverage、alpha-to-coverage、discard 和双面 stencil 通过回放。独立核对了四个颜色附件、D24S8、resolve、API 读回、保护区、退役与清理。同一保护上下文连续执行了 GJP6 和 GSS6。此前双 CU GSS6 回放还覆盖 2×、4× 像素中心覆盖、普通片元纹理和同一上下文的 D16 mip 写入与线性比较采样。产品时序见 P37。[公开 GLES 逐样本](SAMPLE_RATE_SHADING.md#public-shading-language-version-checks) · [混合插值](SAMPLE_RATE_SHADING.md#public-gles-mixed-interpolation) · [最低采样率](SAMPLE_RATE_SHADING.md#public-gles-minimum-sample-shading) · [公开 OpenGL 覆盖和 resolve](SAMPLE_RATE_SHADING.md#public-opengl-sample-coverage-and-resolve) · [双面 stencil](SAMPLE_RATE_SHADING.md#public-opengl-two-sided-stencil) · [共享上下文](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw) · [像素中心光栅化](SAMPLE_RATE_SHADING.md#public-opengl-center-rasterization-into-multisample-buffers) · [片元纹理](SAMPLE_RATE_SHADING.md#public-opengl-2d-fragment-textures) · [D16 比较采样](SAMPLE_RATE_SHADING.md#rendered-d16-texture-comparison) |
| P21 | Advanced blend、indexed MRT 与对应原API状态 | 所需方程、独立enable/factor/equation/mask、sRGB、barrier、float附件与clear/visibility组合；原状态提交到native tile结果及guard一致 | P05、P20 | 验收通过，随本交付受保护合入时结项。原 Mesa Gallium 的 15 个高级方程均通过设备回放。P20 的双 CU GSS6/GJP6 模型通过 4× sRGB Multiply 屏障双绘制、默认 GLES 1× sRGB 和 RGBA32F 高级混合与读回，以及公开 OpenGL 的四附件 indexed MRT，在 1× D24S8 和 4× D32FS8 上核对了样本。覆盖清除、前次写回的可见性、独立混合状态与写掩码、保护区、设备退役和上下文清理。产品时序和 FPS 见 P37。[公开高级混合](NATIVE_ADVANCED_BLEND_ABI.md#public-opengl-es-advanced-blending) · [全部高级方程及屏障](NATIVE_ADVANCED_BLEND_ABI.md#protected-gallium-advanced-blending) · [公开 indexed MRT](INDEXED_DRAW_BUFFER_BLEND.md#protected-device-replay) |
| P22 | GLES3.2 texture builtins 与特殊 target 的整合 | 动态resource array、gather/offset、buffer texture、border、cube-array、stencil、multisample-array；原编译/driver/ISA/各stage实际取样和limits均验证 | P19 | 验收通过，随本交付受保护合入时结项。双 CU GJP5 上的原 Mesa/Gallium 三域回放已覆盖 graphics 动态 sampler array、gather/offset、过滤 shadow 比较及 2×/4× multisample 视图。Cube-array 覆盖 isoline 和 quad，stencil-array 覆盖 triangle。边界色在 GJP5 上覆盖 isoline，在双 CU GSS6/GJP6 上覆盖 triangle 和 quad。[五阶段边界色](NATIVE_TEXTURE_BINDING_CAPACITY.md#shared-five-stage-border-replay) 同一份 GSS6/GJP6 模型上的默认 GLES 3.0 已通过线性 RGBA8 与最近邻 RGBA8UI 的边界色采样、整帧像素和 API 读回。[采样数组结果与复现](SHADER_RESOURCE_ARRAY_SELECT.md#gallium-draw-bindings) · [特殊 target 结果与复现](TEXTURE_GATHER_ISA.md#checked-cube-array-and-stencil-views) · [公开 GLES 边界色结果与复现](NATIVE_TEXTURE_BINDING_CAPACITY.md#public-gles-border-textures)。五阶段 buffer texture 的三域图像与退役已通过。[结果与复现](BUFFER_TEXTURES.md)。断言开启的双 CU GSS6/GJP6 模型 `56286b415` 通过原 Mesa 普通片元动态 sampler array 索引 0 和 15 的设备回放。同一模型还在一笔普通片元绘制中验证了 buffer 读取、cube-array 采样、multisample-array 读取和 stencil-array 带偏移 gather。三项回放均核对了原 shader、受保护纹理范围、4×4 像素、分配保护区、退役和清理。同一份双 CU 模型还通过了五阶段 isoline 和 quad 的 cube-array 采样与 gather，以及 triangle 的 stencil-array 读取，三域四个多样本附件和退役均通过核对。[普通片元特殊纹理结果与复现](TEXTURE_GATHER_ISA.md#ordinary-fragment-special-textures)。共享模型 `b2413f8b5` 的原 Gallium 绘制通过同一笔 D24S8 和 D32FS8 深度与模板视图验证。同一模型的 2× 和 4× 双绘制回放验证了实际渲染层和第二笔绘制中的交错、分平面采样、保护区、退役和映射清理。[多样本混合布局复现](TEXTURE_GATHER_ISA.md#rendered-multisample-arrays) 原 ESSL 3.20 compute 的动态数组、运行时偏移 gather 和 buffer fetch 在同一模型上以 8,611 个服务周期退役，四个结果和清理通过。计算阶段的整数边界色也通过原始输入、四个输出和退役检查，同一模型上用时 7,013 个服务周期。同一模型上的原 ESSL 计算派发还同时验证了带边界色的 gather、buffer fetch、2× 分平面数组和 4× 分平面二维纹理的样本读取与尺寸查询。28 个结果、保护区和退役清理在 16,175 个服务周期内通过。同一模型的另一笔原 ESSL 计算派发同时读回了 2× 交错 RGBA8 可渲染数组和 4× 分平面 RGBA8UI 纹理，28 个结果、保护区和清理在 16,157 个服务周期内通过。同一模型还通过了原 ESSL 3.20 的立方体数组普通采样和显式 mip 采样，覆盖两个立方体层、不同面、非零 mip，并与带边界色的 gather 和 buffer 读取同笔派发。12 个结果、保护区、退役及清理在 15,496 个服务周期内通过。同一模型的计算派发还从同一个原始 D24S8 数组 GEM 分别读取深度与模板视图，核对两层、12 个结果、保护区、退役和清理，用时 15,431 个服务周期。[模板](TEXTURE_GATHER_ISA.md#packed-depth-and-stencil-texture-views) · [Compute gather](TEXTURE_GATHER_ISA.md#checked-compute-gather)。默认公开 GLES 3.0 的一笔 4×1 回放通过顶点和片元各 16 路取样。两个阶段共用 16 个原始只读纹理，四个像素、API 读回、设备退役和清理均通过。Mesa 报告合计 80 路，并分别拒绝两个阶段的第 17 路。公开 GLES 的 2048 字节跨页顶点步长也在同一共享模型上通过边界色像素、API 读回、退役和清理检查。[公开顶点和片元纹理容量](NATIVE_TEXTURE_BINDING_CAPACITY.md#public-gles-vertex-and-fragment-texture-capacity)。同一模型上的 2× 和 4× 原 Gallium 绘制及原 ESSL 派发分别在一次复位内复用原附件，核对了 32 个输出、两套受保护映射、保护区、退役与清理。[绘制后 compute 采样](TEXTURE_GATHER_ISA.md#checked-compute-gather)。同一双 CU GSS6/GJP6 模型上的五阶段 gather 覆盖 isoline 普通 gather、triangle 动态偏移和 quad 四组常量偏移，三个域均通过四个多样本附件、保护区、退役和上下文清理。五阶段多样本纹理还在三个域验证了 2× 二维、2× 数组及 4× 数组的读取与尺寸查询，同样通过四个多样本附件、保护区、退役和上下文清理。[五阶段结果与复现](TEXTURE_GATHER_ISA.md#shared-five-stage-gather-and-multisample-replay)。同一双 CU GSS6/GJP6 模型上的原 Mesa 五阶段动态 sampler array 已覆盖 isoline、triangle 和 quad，三个域均通过四个多样本附件、保护区、退役与清理。[结果与复现](SHADER_RESOURCE_ARRAY_SELECT.md#shared-gss6gjp6-device-replay)。默认桌面 OpenGL 2.1 的原 GLSL 1.20 绘制通过普通 gather 和常量偏移。双 CU GSS6/GJP6 回放核对了原始只读纹理、四个像素、API 读回、退役和清理。[结果与复现](TEXTURE_GATHER_ISA.md#default-opengl-texture-gather)。默认桌面 OpenGL 的 2× 二维和 4× 数组多样本纹理完成了 GLSL 样本读取、像素、API 读回、设备退役与清理。[结果与复现](TEXTURE_GATHER_ISA.md#rendered-multisample-arrays)。默认 GLES 的联合发现预检核对了来自同一双 CU 模型的图形与计算能力。启用原生计算能力时，Mesa 保持 GLES 3.0、顶点和片元各 12 个 uniform blocks 及 16 KiB 块上限。[联合发现结果与复现](GALLIUM_COMPUTE.md#default-gles-uniform-blocks-with-compute-discovery)。双 CU GSS6/GJP6 的同上下文回放验证了 cube-array 第二个立方体 mip 1 的单面绘制和原 GEM 回采。两级 mip、16 个像素、只读映射、保护区、退役和清理均通过。[结果与复现](TEXTURE_GATHER_ISA.md#cube-array-face-attachments)。双 CU GSS6/GJP6 回放还通过了普通片元二维 sampler 数组的 `[1][2]` 和 `[2][1]`。两笔绘制分别核对了 16 个像素、原纹理视图、稀疏绑定表、保护区、退役和清理。[二维数组结果与复现](SHADER_RESOURCE_ARRAY_SELECT.md#nested-fragment-sampler-arrays)。原 ESSL 计算派发在双 CU GSS6/GJP6 上验证了同一 GEM 的 RGB32F、RGB32I、RGB32UI 三个 65,536 纹素范围。跨页首纹素、末纹素、动态视图选择、64 个输出字、保护区、退役和清理均通过。[范围结果与复现](BUFFER_TEXTURES.md#protected-compute-buffer-texture-range)。断言开启的双 CU GSS6/GJP6 模型 `84b1bf937` 在一次 4×4 Gallium 绘制中验证了顶点和片元对同一份跨页 65,536 纹素缓冲视图的读取，以及片元对 252 面立方体数组、多样本末层四个样本和动态嵌套模板数组边界色 gather 的读取。默认桌面 OpenGL 的一笔绘制还核对了立方体数组、交错多样本数组和边界色 gather 的原纹理、四像素和 API 读回。两笔均通过退役和清理。[联合纹理结果与复现](TEXTURE_GATHER_ISA.md#combined-texture-replay)。默认公开 GLES 3.1 的一笔 4×1 回放通过了顶点和片元对同一个 65,536 纹素 RGB32F 缓冲范围的读取，以及片元的多样本数组与常量偏移边界色 gather。原始视图、四个像素、API 读回、退役和清理均通过。同一模型上的默认 GLES 3.1 通过一笔公开计算派发，联合核对了跨页 RGB32UI 缓冲纹理、常量偏移整数 gather、16 个原 SSBO 结果字、保护区、退役和清理。[计算结果与复现](GALLIUM_COMPUTE.md#public-gles-31-compute-texture-replay)。公开独立模板纹理已通过 2D 和双层数组取样，以及 scissor 清除和掩码写入。[模板结果与复现](NATIVE_TEXTURE_BINDING_CAPACITY.md#public-gles-standalone-stencil-texture)。公开动态 sampler 数组的源码阶段已在本交付接通：固定 Mesa `st_extensions` 补丁在组合 GLES 3.1 profile 上暴露 `GL_EXT_gpu_shader5`，新增 public `--gles31-sampler-array` preflight 以 uniform 索引选中十六路整型 sampler array 的末项并核对原始绑定表与 GTO1 selector lowering；live 像素回放、运行时/独立 gather offset 的 live 回放、立方体数组及 GLES 3.2 仍待验收；运行时/独立 gather offset 的 public `--gles31-runtime-gather` preflight 已接通源码阶段；动态 sampler array 的 `--gles31-sampler-array` 已在 head `2e92b1948` 的共享 GSS6/GJP6 模型上通过 preflight 与 live 回放（索引 15、四像素、API 读回、退役和清理）；运行时/独立 gather offset 的 `--gles31-runtime-gather` 也通过 preflight 与 live 回放（(40,46,40,26) 四像素、API 读回、退役和清理）。RGB32F 浮点缓冲纹理的公开计算派发 `--gles31-compute-textures-f` 也在同一共享模型上通过预检与 live 回放（首末纹素 11.0/37.0 的位模式、65,536 纹素范围、gather 结果、API 读回、退役与清理）。公开计算边框色 gather 派发 `--gles31-compute-textures-border` 通过预检与 live 回放（整型边框 {77,88,99,111}、偏移 (2,2) 四 tap 均取边框、12,399 周期退役、API 读回与清理）。公开计算多样本数组派发 `--gles31-compute-textures-msaa` 通过预检与 live 回放（OES 存储扩展、逐 lane layer/sample 选择、11,772 周期退役）。公开 GLES 3.1 `sampler2DMS` 片元取样回放也通过（glTexStorage2DMultisample 存储、逐像素样本选择、原始分配种子纹素、API 读回与清理）。公开 GLES 3.1 立方体纹理片元取样回放也通过（textureLod 主轴面选择、六面上传逐面核对、API 读回与清理）；立方体数组经固定 Mesa 补丁在 ES 3.1 配置上暴露扩展后也通过公开回放（textureLod 层选择、原始分配逐层核对）。公开几何着色器使能第一步完成：固定 Mesa 补丁在 ES 3.1 配置上暴露 `OES_geometry_shader`（screen 上报 GS 输出限制）且 VS+GS+FS 程序可通过公开 API 链接。普通绘制 GS 路由已接入：绑定 GS+TCS+TES 的普通绘制改走联合五阶段提交（sample 路径继续拒绝），固定 Mesa 补丁同时暴露 `GL_OES_tessellation_shader`，五阶段透传程序可通过公开 API 链接。普通（非 PATCHES）GS 绘制的设备执行已通过 Mesa 路径生产者验证：驱动 capture 放行 GS+TCS+TES 绑定的普通 TRIANGLES 绘制走联合五阶段提交，共享模型 `2e92b1948` 上核对像素、保护区、退役（86,424 周期）与清理；经公开 GL 入口捕获的 GS 绘制回放与 GLES 3.2 验收仍待后续。公开入口 GS 绘制预检已接通：固定 Mesa CSO 补丁使五阶段绑定在 ES 3.1 配置上可用（screen 不报告指令预算），默认 GLES 3.1 五阶段程序经 `glDrawArrays(GL_PATCHES)` 通过公开 API 提交联合几何提交，统一 modelled-kernel 会话在容器内校验（protected submission）；为此 tess 前端接受 Mesa st 产生的 MAD/UCMP 形式并规范化等级 span。设备 live 捕获已接通：公开夹具导出联合会话（layout/代码字/捕获文件），sample-owner controller 新增联合交换分支在共享模型上运行 Verilator 执行器并核对 GNQ/GNT/GVS 结构、清除目标字节与保护区，生产者经 glFinish 同步后确认读回。ES 3.2 版本验收完成：固定 Mesa 补丁仅在显式请求时为 OpenGPU 屏幕启用 ES 3.2 版本门禁标志（环境门禁，自动上下文仍报告 ES 3.1），默认 GLES 3.2 上下文报告 3.2 版本且五阶段核心语法（GLSL ES 3.20）绘制通过预检与 live 联合交换回放。[公开 GLES 3.1 联合结果与复现](TEXTURE_GATHER_ISA.md#public-gles-31-buffer-multisample-and-gather-textures) · [公开计算纹理回放](GALLIUM_COMPUTE.md#public-gles-31-compute-texture-replay)。[普通片元数组结果与复现](SHADER_RESOURCE_ARRAY_SELECT.md#ordinary-fragment-sampler-arrays) |
| P23 | ASTC及压缩/颜色格式完整原路径 | 全规定ASTC LDR footprints/modes、ETC2/EAC/sRGB等目录与decoder/采样绑定；独立格式oracle、非法块/边界/fault及目标host组合证据 | P19、P22 | 验收通过，随本交付受保护合入时结项。双 CU GJP5 的 20 次原 Gallium 绘制验证了 28 种 ASTC 格式、10 种 ETC2/EAC 格式、受保护 mip 视图、四个多样本附件和退役。三域读故障及 isoline 健康复用已验证。默认公开 GLES 已通过 14 种线性与 14 种 sRGB ASTC LDR 块尺寸的原始压缩上传、设备采样和 API 读回。同一模型上的公开 GLES 也验证了十种 ETC2/EAC 格式的原始压缩上传、设备采样、读回和清理。[公开 GLES ETC2/EAC](TEXTURE_COMPRESSED_FETCH.md#native-etc2-and-eac-through-public-gles)。公开 GLES 的 ASTC 4×4 绘制另已核对两种 LDR CEM 12 块，以及非法块头和 HDR void-extent 块的错误颜色。[公开 GLES 通用及非法块](TEXTURE_COMPRESSED_FETCH.md#public-gles-astc-general-and-rejected-blocks)。sRGB 通用块模式（含非法头与 HDR void-extent 拒绝块）经公开 GLES 也已核对；2×2 双平面高精度量化通用块（线性与 sRGB）同样通过公开回放；CEM 8 RGB 直接端点块（六个 8 位端点整数、两端点同色）也通过线性与 sRGB 公开回放；双分区 CEM 12 共享格式块（QUANT_16 端点整数、种子 0/3 使采样纹素落入不同分区）同样通过；CEM 4 亮度+Alpha 端点块（QUANT_256、两端点同色）也通过线性与 sRGB 公开回放；CEM 0 亮度端点块（QUANT_256）同样通过；CEM 1 派生亮度端点块（零增量、两端点同色）也通过线性与 sRGB 公开回放；HDR 通用块（CEM 9/13，经 LDR 端点单元 base/offset + blue contract 解码）同样通过；逐分区格式块（CEM 12+CEM 8、QUANT_16、种子 0/3 落入不同分区）也通过线性与 sRGB 公开回放；CEM 5 base/offset 亮度+Alpha 块（零增量）同样通过；CEM 6 缩放亮度块（第四整数缩放第一端点、零权重选中）也通过线性与 sRGB 公开回放；CEM 10 缩放 RGBA 块同样通过；CEM 2 HDR 亮度块经 LDR 解码器报告不支持并输出错误色（线性与 sRGB 均同）也通过公开回放；CEM 3 HDR 亮度+Alpha 块同样经不支持路径输出错误色并通过公开回放；CEM 7 HDR 缩放 RGB 块同样通过；CEM 11 HDR 缩放 RGBA 块同样通过；CEM 14 HDR RGB 块同样通过；CEM 15 HDR RGBA 块同样通过，公开块模式至此覆盖全部 16 种颜色端点模式（受支持模式解码值、其余模式错误色）；产品时序已记录：公开块模式绘制在共享模型 `2e92b1948` 上退役于 128,222 个服务周期（线性与 sRGB 相同）。[结果与复现](TEXTURE_COMPRESSED_FETCH.md#astc-reconstruction-and-compressed-format-matrix) · [公开 GLES ASTC](TEXTURE_COMPRESSED_FETCH.md#native-astc-through-public-gles) · [#1045](https://github.com/OpenGPGPU/OpenGPU/pull/1045) |
| P39 | 原 VS 输入/实例/index/restart→owned patch 的生产链 | 保留原 draw、实际原 ESSL/Mesa VS 执行与 GPU patch assembly；原 attribute/index/instance/divisor、linked component、同 patch identity/来源正确；输入逐字 ACK 后再 seal；原 code/resource authority、zero-init 隔离、fault/cancel/drain/retirement、三域实际组合验证，不用 CPU 预制 patch 关闭 | P15、P17；与P16联合验证，完整模型重做P04 | 完成（#1035 受保护合入）。原 Mesa VS→GPU owned patch→TCS/TES 三域已通过联合回放。输入组合覆盖非零数组起点、三种索引宽度、16 属性、实例和 divisor、原始 VS 系统值，以及 32×64 输入端点。写回复 ACK 后封口、故障和取消排空、并发与健康复用均通过。[P39 结果与复现](TESSELLATION_EXECUTION_GAPS.md#joint-qualification-results) |
| P40 | TES 完整动态 patch read service、ISA 与原编译器 lowering | 在支持的32×64/120/2048容量内动态读取任意合法 control vertex/component、per-patch 与 tess levels；TES coords/原实例语义、实际 CU返回/writeback、越界/stage/version、仲裁及fault/cancel/drain；原 Mesa 动态索引程序与三域 protected 组合验证，ISA变化同步独立LLVM仓库 | P15、P17；与P16联合验证，完整模型重做P04 | 完成（#1035 受保护合入）。原 Mesa 动态 TES 在三域通过 32×64 和 32×60 + 120 两种布局、顶点及分量端点、per-patch、动态级别与 TES 源码变异。紧凑实际 CU 拒绝越界/非法指令，全容量 protected 回放验证双 owner、读回复排空、故障和取消后的复用。[P40 结果与复现](TESSELLATION_EXECUTION_GAPS.md#joint-qualification-results) · [LLVM 绑定 #957](https://github.com/OpenGPGPU/OpenGPU/pull/957) |

P40 的三域 source-0 load-reply 路由和限定实际 CU 检查已随[#833](https://github.com/OpenGPGPU/OpenGPU/pull/833)合入。P39 的 owned VS 路由与三域 typed parent 已随[#834](https://github.com/OpenGPGPU/OpenGPU/pull/834)合入。

P39/P40 联合回放的范围和结果见[验收依据](TESSELLATION_EXECUTION_GAPS.md#joint-qualification-results)。
受保护的三域 GJP4 路径在接受访问前初始化 owned patch 的可达 SRAM 字和六项细分级别。
P16 的原始程序和资源提交、隔离、退役及清理见[受保护准入验收](PROTECTED_TESSELLATION_JOINT_BUILD.md#p16-protected-admission-acceptance)。

72 UBO binding、每 stage 12 blocks、graphics跨stage60个引用与96个combined
texture units 是不同的合同，不能靠扩大同一个数组或复用可信 producer 关闭。

## H6 基础覆盖与生产软件接口

| 编号 | PR 范围 | 验收条件 | 依赖 | 当前状态 / PR |
|---|---|---|---|---|
| P24 | Vertex/primitive/raster 完整输入语义 | attribute/index/restart/instance/divisor/baseVertex、topology、clip/viewport、point/line/facing/polygon offset；原提交、边界/fault与独立覆盖/图像oracle，包括line-width查询（公开 GLES 3.1 上下文的 `GL_ALIASED_LINE_WIDTH_RANGE` 与 `GL_ALIASED_POINT_SIZE_RANGE` 均返回 GRI1 界限 [1,64]，已通过预检） | P03、P04 | 完成。收尾验收随 [#1358](https://github.com/OpenGPGPU/OpenGPU/pull/1358) 受保护合入。[#1046](https://github.com/OpenGPGPU/OpenGPU/pull/1046) 的双 CU GJP5 原 Gallium 宽点、宽线、D24S8 多边形偏移和 GRI1 发现已通过。公开 GLES 3.1 的[输入与光栅绘制](NATIVE_RASTER_CAPABILITIES.md#public-gles-vertex-and-raster-draws)覆盖七种拓扑、首顶点、属性格式与偏移、各索引宽度、重启和实例、正背面、裁剪与透视、视口与 scissor、点线覆盖与宽度、深度比较、非法状态拒绝及原状态保留。偏移覆盖 factor、units、非零斜率、D32F、点线及无深度、仅模板、片元深度覆盖等旁路，2×/4× 另查逐样本结果和 resolve。[#1357](https://github.com/OpenGPGPU/OpenGPU/pull/1357) 的双 CU GSS6/GJP6 [组合输入](NATIVE_RASTER_CAPABILITIES.md#full-vertex-input-and-raster-boundaries)使用 16 个绑定、25 种格式、2047 字节相对偏移、2048 字节步长、8/16/32 位重启与负 baseVertex、四实例和除数 0–3，64 个分量进入四个颜色附件。双绕序六平面共享边验证透视、flat、深度、正背面和无重复覆盖。D24 平移与 NOTEQUAL 回放检验相邻编码和等码拒绝。独立校验原命令、像素、API 读回、保护区、退役及清理。定向 RTL 覆盖 4 GiB 末地址、短视图、末绑定与索引读故障及健康复用，[五种深度格式](POLYGON_DEPTH_RESOLUTION.md#translated-planes)验证平移和有符号偏移。[点线边界](NATIVE_RASTER_CAPABILITIES.md#point-and-line-guard-bands)验证超大坐标、近远面相交、视口极值与亚像素覆盖。原 Gallium 宽点、宽线和 D24S8 偏移在同一双 CU GSS6/GJP6 模型重放通过。实际 GRI1 经 AXI、DRM 和 Gallium 送达公开上下文，GLES 3.1 拒绝 3.2 专用查询并保持输出，GLES 3.2 返回多采样线宽范围 [1,64] 和步长 1。完整产品的资源、速率与 API 联合验收仍按各自工作包执行。 |
| P25 | Graphics资源极限与stage接口 | 16 attributes、4 draw buffers/attachments、uniform/default/varying/linked blocks、2D/cube2048、array256/3D256等逐项可发现限制、全容量组合、alias/末地址/权限验证 | P14、P17、P19、P39、P40 | 完成。收尾验收随 [#1359](https://github.com/OpenGPGPU/OpenGPU/pull/1359) 受保护合入。基于 [#1047](https://github.com/OpenGPGPU/OpenGPU/pull/1047)、[#1049](https://github.com/OpenGPGPU/OpenGPU/pull/1049)、[#1051](https://github.com/OpenGPGPU/OpenGPU/pull/1051) 和 [#1356](https://github.com/OpenGPGPU/OpenGPU/pull/1356)，双 CU GJP6 [三域五阶段绘制](MOBILE_GPU_RESOURCE_LIMITS.md#combined-graphics-resources)验证 16 属性、每阶段 16 个采样器、12 个 UBO 和 1024 个默认分量、四个 4× 附件。[链接与别名](MOBILE_GPU_RESOURCE_LIMITS.md#linked-varyings-and-gallium-resource-queries)覆盖 60 个 GS→FS 分量和 15 个只读别名。[公开查询与反射](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-resource-limits-and-stage-interfaces)区分 72 个绑定点、60 个阶段引用与 60 或 56 个链接块，读回 80 个采样器，逐阶段验证超限拒绝。GLES 3.1 和 3.2 的[细分与几何链接](MOBILE_GPU_RESOURCE_LIMITS.md#public-tessellation-and-geometry-output-limits)按每 patch 120、TCS 总计 2048 和 GS 总计 1024 个分量检查。[双阶段绘制](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-dual-stage-resource-draws)覆盖 64 个平滑分量、24 个 16 KiB 块、共享与独立纹理、逐附件混合、D24S8、半覆盖与同上下文 resolve。独立检查原始分配、只读映射、逐样本结果、API 读回、退役与清理。[纹理末端](MOBILE_GPU_RESOURCE_LIMITS.md#maximum-sampled-texture-extents)和 [21 项 RTL 检查](MOBILE_GPU_RESOURCE_LIMITS.md#focused-rtl-resource-boundaries)覆盖 2048 二维与立方纹理、256 层数组、256³ 体纹理、4 GiB 末地址和越界拒绝。128 MiB backing 与 2048 轴渲染缓冲以元数据及窄条分配预检，产品级验收仍属 P37/P38。 |
| P26 | Shader numeric、flow、helper/derivative 与精确算术 | 真实编译/ISA/validator 的数值、FMA/precise、控制流/终止、helper/discard、derivative、插值/接口语义；独立数值oracle和故障/ordering检查；ISA变化同步独立LLVM仓库 | P05、P14、P17、P39、P40 | 完成。收尾验收随 [#1363](https://github.com/OpenGPGPU/OpenGPU/pull/1363) 受保护合入。[#1360](https://github.com/OpenGPGPU/OpenGPU/pull/1360) 已受保护合入，覆盖显式 GLES 3.2 的[辅助片元、求导与丢弃](SAMPLE_RATE_SHADING.md#public-fragment-helpers-and-derivatives)、[正负 FMA 消去、precise 分步舍入及 VS→FS 接口块](FRAGMENT_FUSED_MULTIPLY_ADD.md#public-gles-32-signed-cancellation)和 [CU 故障与退役](SHADER_TRAP_TERMINATION.md#p26-fault-and-retirement-checks)。[#1361](https://github.com/OpenGPGPU/OpenGPU/pull/1361) 已受保护合入。双 CU GSS6/GJP6 通过公开 GLES 3.1 [纹理输入驱动的循环退出、条件写入和缓冲区可见性](SIMT_INSTRUCTION_CONTROL.md#checked-textures-before-a-compute-loop)，逐字验证原 SSBO 及 API 读回。[原生 AXI 顶点和片元程序](SIMT_INSTRUCTION_CONTROL.md#structured-graphics-faults-and-reset)通过 24 帧定向测试，覆盖分支结果错误、栈溢出、活动作用域复位和健康复用。保留[计算数值](GALLIUM_COMPUTE.md#protected-fp32-arithmetic)和[控制流](SIMT_INSTRUCTION_CONTROL.md#complete-dual-cu-execution)的原范围。[#1362](https://github.com/OpenGPGPU/OpenGPU/pull/1362) 的 [VS 和 FS 精度传播](FRAGMENT_FUSED_MULTIPLY_ADD.md#linked-vertex-and-fragment-precision)、[计算 FP32 边界](GALLIUM_COMPUTE.md#fp32-boundary-operands)及[配额、中断与访存故障顺序](SHADER_EXECUTION_LIMITS.md#outstanding-memory-replies-at-the-quota)通过定向验收。双 CU GJP6 的[五阶段精确算术](FRAGMENT_FUSED_MULTIPLY_ADD.md#linked-five-stage-precision)在等值线、三角形、四边形域分别核对原始指令、融合残差与分步舍入，逐样本验证四个颜色附件。片元默认 uniform 的物理读故障返回 EIO，保留原附件，同一设备和页表使用新附件重绘通过。沿用现有 ISA，无需修改独立 LLVM 仓库。 |
| P27 | GLES3.0 texture/sampler/mip 全路径 | 原描述符/绑定、维度/layer/mip、wrap/LOD/filter/shadow、格式、size/projective、上传/转移与实际各stage采样；来源、fault和visibility均闭合 | P04、P19、P23 | 完成。收尾验收随 [#1366](https://github.com/OpenGPGPU/OpenGPU/pull/1366) 受保护合入。沿用 P19 的六阶段绑定、P22 的特殊目标、P23 的压缩格式与 P25 的容量边界。[#1364](https://github.com/OpenGPGPU/OpenGPU/pull/1364) 覆盖[五阶段投影采样与公开三级上传](TEXTURE_PROJECTIVE_EXECUTION.md#linked-gallium-projective-sampling)。[#1365](https://github.com/OpenGPGPU/OpenGPU/pull/1365) 验证[有符号偏移、三线性采样器、片元读故障与同设备复用](TEXTURE_OFFSETS.md#linked-texture-offsets)。双 CU GSS6/GJP6 通过[54 种非压缩上传](TEXTURE_IMAGE_FORMATS.md#public-uncompressed-uploads)、[不可变纹理的 mip 重新生成](TEXTURE_IMAGE_FORMATS.md#immutable-mip-updates)及[渲染后采样 D16/D24](SAMPLE_RATE_SHADING.md#gles-depth-mip-visibility)。211 组布局单独通过 Gallium 预检。吞吐率由 P33 验收。 |
| P28 | Framebuffer状态、copy/transfer 与完整格式覆盖 | typed/float附件、MRT、depth/stencil、mask/dither、MSAA、scissor/clear、缩放/格式/region copies和pixel layout组合；实际结果/尾部/alias/可见性验证 | P06、P20、P21、P27 | 完成。收尾验收随 [#1374](https://github.com/OpenGPGPU/OpenGPU/pull/1374) 受保护合入。双 CU GSS4 的[公开 OpenGL 双面模板](SAMPLE_RATE_SHADING.md#public-opengl-two-sided-stencil)覆盖 4× D24S8、四个 RGBA8 附件、深度与模板清除、掩码、逐样本读回和带 scissor 的 resolve。[#1367](https://github.com/OpenGPGPU/OpenGPU/pull/1367) 的双 CU GSS6/GJP6 [Gallium resolve](SAMPLE_RATE_SHADING.md#gallium-typed-color-resolves)通过 36 种颜色格式的 4× 裁剪回放，核对 sRGB 线性光平均、整数原样选择、窄字边界及无填充 RGB 相邻列。36 种格式的 2×/4× 样本零请求均通过受保护准入。[公开 GLES 像素缓冲区](SAMPLE_RATE_SHADING.md#gles-pixel-buffer-layouts)通过三级上传、带跳行和偏移的子区域读回及越界与映射拒绝。[#1368](https://github.com/OpenGPGPU/OpenGPU/pull/1368) 的[有序抖动](COLOR_DITHERING.md#typed-color-writes)通过双 CU 4×4 混合附件的 1×/2×/4× 绘制，覆盖串行、并行和原生采样写回。[#1369](https://github.com/OpenGPGPU/OpenGPU/pull/1369) 的[受保护绘制状态](COLOR_DITHERING.md#protected-draw-state)通过 GSS7 版本与覆盖率组合、旧配置拒绝和双 CU 16×8 图像回放。[#1370](https://github.com/OpenGPGPU/OpenGPU/pull/1370) 的双 CU GSS7/GJP6 [公开 GLES 读回](COLOR_DITHERING.md#public-gles-readback)和[五阶段 Multiply 绘制](COLOR_DITHERING.md#joint-geometry-draws)已分别核对抖动开启与关闭时的样本和分配边界。[#1371](https://github.com/OpenGPGPU/OpenGPU/pull/1371) 的双 CU GSS6/GJP6 [混合 MRT](SAMPLE_RATE_SHADING.md#mixed-color-draws)以十组 GLES 绘制和一次原 Gallium 索引绘制覆盖 36 种颜色格式，包括无填充 RGB。GSS7/GJP6 [五阶段绘制](SAMPLE_RATE_SHADING.md#five-stage-signed-and-unsigned-outputs)核对同一 4× 帧的浮点、sRGB、有符号与无符号整数输出及独立掩码。[#1372](https://github.com/OpenGPGPU/OpenGPU/pull/1372) 的公开 GLES 3.2 [分层、压缩及多采样区域复制](TEXTURE_IMAGE_REGION_COPY.md#gallium-and-gles-region-transfers)与[带缩放和翻转的格式转换](TEXTURE_IMAGE_REGION_COPY.md#scaling-and-format-conversion)在原映射上执行，已核对双 CU GSS6/GJP6 绘制消费、API 读回与退役。P06 另覆盖 43 个设备 blit 包。[#1373](https://github.com/OpenGPGPU/OpenGPU/pull/1373) 的双 CU GSS6/GJP6 [深度和模板解析](SAMPLE_RATE_SHADING.md#depth-and-stencil-resolves)核对 D16、D24X8、D24S8、D32F、D32FS8 和单独 S8 的样本零、写入边界与退役。单分量更新走同步映射，保留另一分量和填充位。双 CU GSS6/GJP6 的[五阶段 alpha-to-coverage](COLOR_DITHERING.md#joint-geometry-draws)与着色器掩码取交集，4× RGBA32F 的 64 个样本中仅三个位置的样本零发生变化，保护区、退役和清理通过。五阶段同时开启抖动和覆盖率已验证受保护准入，GSS7 在准备好的回放和公开 GLES 路径验证两者同时开启的写回。 |
| P29 | 全资源 robustness、reset 与对象生命周期 | 各owner越界/权限/上下文隔离、原GEM删除/重绑、fault来源、quarantine、reset/cancel/drain及健康复用；不能提前释放活动输入或伪造ACK | P11、P12、P16、P28 | 完成。收尾验收随 [#1375](https://github.com/OpenGPGPU/OpenGPU/pull/1375) 受保护合入。[按资源分类的验收与复现](NATIVE_PROTECTED_SUBMISSION.md#resource-isolation-and-recovery-coverage)覆盖地址与权限、上下文和原始分配的隔离。双 CU GSS6/GJP6 的 4× Gallium resolve 在提交后关闭并复用源句柄，设备只读原 GEM，清理确认后才释放。五阶段原 Gallium 绘制在精确算术输入、3D mip 和压缩纹理读响应被挂起时取消，核对 Linux 故障归属、复位通知、排空与附件保护，随后在同一 DUT、RAM、页表根和 ASID 上健康重试。物理读故障对照也通过。Linux 主机用例验证回滚失败保留原引用，复位未结束、错误确认或执行器报错均不能授权释放。[查询对象](VISIBILITY_QUERIES.md#query-object-ownership)拒绝跨上下文操作。着色器逐资源越界返回值和公开 API 的健壮访问能力仍由 P31/P32 单独验收。 |
| P30 | Visibility/primitive queries 与通用 fence 合同 | 实际query结果、scope/ordering/overflow、completion/fence跨资源/上下文、timeout/error/reset与对象寿命；原API路径及完整host证据 | P11、P29 | 完成。收尾验收随 [#1376](https://github.com/OpenGPGPU/OpenGPU/pull/1376) 受保护合入。双 CU GSS6/GJP6 [公开 OpenGL 可见性查询与共享同步](VISIBILITY_QUERIES.md#public-query-and-fence-ordering)在两层无附件帧的 1×、2×、4× 下分别读回 16、32、64 个通过样本。原始提交上下文销毁后，共享上下文仍能等待、查询并释放同步对象。[公开 GLES 变换反馈](PRIMITIVE_QUERIES.md#public-gles-transform-feedback-query)核对交错与分离布局、暂停与继续、光栅丢弃、延迟写确认、原缓冲区和两次提交的图元计数。API 计数来自 GTF1 已确认写入。专用 GQP1 与可见性 RTL 另测饱和、作用域、权限故障及复位复用。Linux 主机验证等待超时、中断重试、失败隔离与查询归属，P11/P29 另覆盖跨资源发布、配对命令及取消排空。 |
| P31 | Debug/object API 与 reset/robust 状态交付 | message过滤、标签/group/callback、对象诊断、readn边界与reset cause交付；真实API调用到原driver状态及顺序/溢出/生命周期检查 | P29、P30 | 完成。收尾验收随 [#1492](https://github.com/OpenGPGPU/OpenGPU/pull/1492) 受保护合入。[验收表与复现](CONTEXT_ROBUSTNESS.md#p31-api-acceptance)覆盖[消息与对象诊断](https://github.com/OpenGPGPU/OpenGPU/pull/1377)、[绘制程序归属](https://github.com/OpenGPGPU/OpenGPU/pull/1485)、桌面 GL 与 GLES 有界读取及健壮上下文。[驱动错误](DEBUG_MESSAGE_LOG.md#compute-fault-details-in-mesa)按提交文件和上下文关联。双 CU [五阶段取指期间的复位](CONTEXT_ROBUSTNESS.md#reset-during-shader-entry-fetch)验证提交方和共享端各自的单次通知、排空与内存保护。[可恢复的取指错误](https://github.com/OpenGPGPU/OpenGPU/pull/1491)在原上下文无复位重绘。未公布更强的缓冲区行为扩展。 |
| P32 | 编译器/驱动/API 联合入口和真实能力报告 | 原应用/GL/ESSL入口覆盖前述功能，资源/版本/扩展查询只报告已满足的合同；缺callback/lowering/validator接线逐项补齐并用真实调用验收 | P13–P31、P39、P40 | 完成。收尾验收随 [#1494](https://github.com/OpenGPGPU/OpenGPU/pull/1494) 受保护合入生效。[默认 GLES 3.1](MOBILE_GPU_RESOURCE_LIMITS.md#default-gles-version-and-storage-reporting) 核对版本、扩展枚举、六阶段 24 项存储上限及链接诊断。双 CU GSS6/GJP6 已验证运行时 gather 偏移及多样本纹理。可选[片元存储与计数器任务](SHADER_IMAGE_EXECUTION.md#fragment-buffer-tasks)通过双 CU 同标签并发、代次与阶段隔离、辅助通道写抑制及故障复用检查。[GIR2 发布](SHADER_IMAGE_EXECUTION.md#gir2-fragment-publication)通过旧版兼容、缓存命中重验、内存边界与分块回放检查。[原生主机](SHADER_IMAGE_EXECUTION.md#native-fragment-buffer-submission)验证双 CU 逐绘制读写、原子累加、计数及整帧提交预检。[Linux 私有快照](SHADER_IMAGE_EXECUTION.md#private-linux-fragment-buffer-snapshots)核对各状态的指令权限、原始页映射和物理缓存行隔离。[DRM 提交](NATIVE_DESCRIPTOR_PREFLIGHT.md#native-fragment-buffer-submission)核对版本 5 和 6 的能力查询、原始 GEM 引用、读写依赖和退出。[片元编译](SHADER_IMAGE_EXECUTION.md#linked-fragment-buffer-programs)覆盖三个普通片元 ABI 的指令校验和双 CU 原 ESSL 3.10 程序执行。[Gallium 提交](SHADER_IMAGE_EXECUTION.md#gallium-fragment-buffer-submission)核对普通和分层绘制的私有指令、原始页、两种边界策略及逐样本切换后的重新绑定，`draw_vbo` 经链接 NIR 连续提交后切回普通绘制。[公开片元缓冲区绘制](SHADER_IMAGE_EXECUTION.md#public-gles-fragment-buffers)在双 CU 上核对默认 GLES 3.1 的四个存储块、八个原子计数器及原缓冲区和像素读回。[公开片元图像绘制](SHADER_IMAGE_EXECUTION.md#public-gles-fragment-images)在同一双 CU 配置上核对四个原始图像视图、跨行越界行为和像素读回。显式 [GLES 3.2 能力检查](MOBILE_GPU_RESOURCE_LIMITS.md#gles-32-capability-checks)逐项移除独立混合启用、混合函数、图像复制和复位查询，均拒绝创建且保留原上下文。双 CU GSS7/GJP6 还要求片元和计算阶段各有 4 个存储块、4 个图像 uniform、8 个原子计数器和 1 个计数器缓冲区。任一上限减一、缺少存储对齐或片元存储资源全部缺失均拒绝创建。保持阶段上限时，合计计数器降至 7、合计存储块降至 3、单块容量比 128 MiB 少一字节或对齐提高到 512 字节，也均拒绝创建并保留原上下文。GSS6 兼容路径仅供旧测试使用。显式 3.2 还要求受保护的 [imageSize](SHADER_IMAGE_EXECUTION.md#image-dimensions) 查询，片元和计算共用降级路径。双 CU 健壮片元绘制验证公开图像单元 0、64、128 和 191，越界绑定 192 被拒绝，原绑定和十二个 mip 层读回均正确。同一双 CU 模型上默认 GLES 3.1 与健壮 GLES 3.2 均通过片元图像和缓冲区绘制、逐字读回与清理，存储和计数器表分别采用版本 1 和 2。默认 GLES 3.1 和显式 3.2 均核对 TGSI、NIR 的网格维数、工作组数量、各轴尺寸、调用总数和共享内存，36 次低于下限和 20 次返回长度不足的请求均被拒绝，两个下限对照查询通过。[帧缓冲与视口容量](MOBILE_GPU_RESOURCE_LIMITS.md#gles-framebuffer-admission)、[跨阶段 varying 容量](MOBILE_GPU_RESOURCE_LIMITS.md#gles-varying-admission)、[默认 uniform 容量](MOBILE_GPU_RESOURCE_LIMITS.md#gles-default-uniform-admission)核对顶点 1,024 和片元 896 分量的协商、链接、末向量读写和单分量超限拒绝。[UBO 对齐与容量](MOBILE_GPU_RESOURCE_LIMITS.md#gles-uniform-block-alignment)验证五组不合格上限均拒绝 GLES 3.0–3.2 并自动回退到 2.0，256 字节对齐时绑定点 71 保留原 16 KiB 范围。[默认 GLES 3.2 协商](MOBILE_GPU_RESOURCE_LIMITS.md#gles-32-capability-checks)和[扩展依赖与设备绘制](MOBILE_GPU_RESOURCE_LIMITS.md#gles-extension-discovery-and-execution)已通过。[五阶段满载绘制](MOBILE_GPU_RESOURCE_LIMITS.md#public-five-stage-resource-draws)已通过双 CU 逐样本检查，21 项依赖的入口和执行范围见[联合入口核对](#p32-联合入口核对)。 |

各功能 PR 应包含其实际 compiler/driver/API 接线与限定范围测试。P32负责
联合入口和报告的一致性，不是用一个总开关绕过前面未实现或未验证的功能。
本GPU仓库的PR/保护规则不施加到独立LLVM、Yosys或FlashSim仓库。

### P32 联合入口核对

P32 核对以下 21 项依赖的应用入口、原始程序和设备结果。表中分列的验证可以来自不同用例，
各链接给出对应的配置、命令和限制。公开调用使用 Mesa 状态跟踪器，原 ESSL 和 Gallium
回放另查指令、资源、边界与故障。版本协商以[默认上下文](MOBILE_GPU_RESOURCE_LIMITS.md#default-gles-version-and-storage-reporting)、
[联合能力检查](MOBILE_GPU_RESOURCE_LIMITS.md#gles-32-capability-checks)和[扩展枚举](MOBILE_GPU_RESOURCE_LIMITS.md#gles-extension-discovery-and-execution)为准。
只计入已验证的调用和资源组合。完整规范条款与最终配置的逐项匹配保留给 P38。

| 工作包 | 入口和能力检查 | 实际执行与边界 |
|---|---|---|
| **P13** | [公开计算派发与纹理](GALLIUM_COMPUTE.md#public-gles-31-compute-texture-replay) | SSBO 映射读回，结合[间接派发](COMPUTE_INDIRECT_SUBMISSION.md)和[内存屏障](GALLIUM_COMPUTE_MEMORY_BARRIERS.md)检查 |
| **P14** | [五阶段绘制](MOBILE_GPU_RESOURCE_LIMITS.md#public-five-stage-resource-draws)包含 GS 发射与 FS 四附件输出 | [原 GS 的变换反馈](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#joint-gs-transform-feedback)和[公开反馈查询](PRIMITIVE_QUERIES.md#public-gles-transform-feedback-query)分别核对 |
| **P15** | [公开 patch 各阶段 UBO](CONTEXT_ROBUSTNESS.md#indexed-uniform-blocks-across-patch-stages) | [TCS/TES 私有表、读故障与取消恢复](TESSELLATION_CHECKED_UNIFORMS.md#full-owner-fault-and-cancellation-recovery) |
| **P16** | [公开 patch 资源与错误交付](CONTEXT_ROBUSTNESS.md#in-range-joint-uniform-read-error) | [受保护提交](PROTECTED_TESSELLATION_JOINT_BUILD.md#p16-protected-admission-acceptance)检查原程序、私有视图与退役 |
| **P17** | [公开五阶段 UBO](MOBILE_GPU_RESOURCE_LIMITS.md#public-five-stage-resource-draws)覆盖绑定 71 和 60 次阶段引用 | [同 GEM 不同范围、重绑及共享](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#original-mesa-uniform-sharing-and-rebinding) |
| **P18** | [公开图元包围盒](PRIMITIVE_BOUNDING_BOX.md#public-gles-bounding-box) | [原程序的三域放大和裁剪](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#tessellation-amplification-and-clipping) |
| **P19** | [联合阶段发现](MOBILE_GPU_RESOURCE_LIMITS.md#joint-stage-discovery)及公开绘制的 80 个采样器 | [六阶段私有映射](NATIVE_TEXTURE_BINDING_CAPACITY.md#six-stage-checked-texture-namespace)与 GL 纹理单元编号分别检查 |
| **P20** | [公开混合插值](SAMPLE_RATE_SHADING.md#public-gles-mixed-interpolation) | [最小样本着色率](SAMPLE_RATE_SHADING.md#public-gles-minimum-sample-shading)及逐样本核对 |
| **P21** | [公开高级混合与屏障](NATIVE_ADVANCED_BLEND_ABI.md#public-opengl-es-advanced-blending) | [四附件索引混合](MOBILE_GPU_RESOURCE_LIMITS.md#gles-extension-discovery-and-execution)核对独立状态和非法索引 |
| **P22** | [边界色](NATIVE_TEXTURE_BINDING_CAPACITY.md#public-gles-border-textures)和[模板纹理](NATIVE_TEXTURE_BINDING_CAPACITY.md#public-gles-standalone-stencil-texture) | [缓冲、多样本、聚集](TEXTURE_GATHER_ISA.md#public-gles-31-buffer-multisample-and-gather-textures)及[立方体数组](MOBILE_GPU_RESOURCE_LIMITS.md#gles-extension-discovery-and-execution) |
| **P23** | [公开 ETC2/EAC](TEXTURE_COMPRESSED_FETCH.md#native-etc2-and-eac-through-public-gles) | [ASTC 一般块和拒绝路径](TEXTURE_COMPRESSED_FETCH.md#public-gles-astc-general-and-rejected-blocks) |
| **P24** | [公开顶点输入和光栅化](NATIVE_RASTER_CAPABILITIES.md#public-gles-vertex-and-raster-draws)，点大小和线宽均报告 1–64 | [完整输入和光栅边界](NATIVE_RASTER_CAPABILITIES.md#full-vertex-input-and-raster-boundaries) |
| **P25** | [资源反射与链接](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-resource-limits-and-stage-interfaces)及[输出限制](MOBILE_GPU_RESOURCE_LIMITS.md#public-tessellation-and-geometry-output-limits) | [五阶段满载](MOBILE_GPU_RESOURCE_LIMITS.md#public-five-stage-resource-draws)和[最大纹理范围](MOBILE_GPU_RESOURCE_LIMITS.md#maximum-sampled-texture-extents) |
| **P26** | [公开 FMA 消去用例](FRAGMENT_FUSED_MULTIPLY_ADD.md#public-gles-32-signed-cancellation) | [辅助调用与导数](SAMPLE_RATE_SHADING.md#public-fragment-helpers-and-derivatives)，五阶段绘制另测 GS 浮点转无符号整数 |
| **P27** | [公开非压缩上传](TEXTURE_IMAGE_FORMATS.md#public-uncompressed-uploads) | [不可变纹理更新](TEXTURE_IMAGE_FORMATS.md#immutable-mip-updates)和[深度 mip 可见性](SAMPLE_RATE_SHADING.md#gles-depth-mip-visibility) |
| **P28** | [像素缓冲区布局](SAMPLE_RATE_SHADING.md#gles-pixel-buffer-layouts)和[抖动读回](COLOR_DITHERING.md#public-gles-readback) | [区域复制后采样](TEXTURE_IMAGE_REGION_COPY.md#gallium-and-gles-region-transfers)及四附件逐样本核对 |
| **P29** | [上下文能力、复位与隔离](CONTEXT_ROBUSTNESS.md#combined-resource-contexts) | [原资源的隔离与恢复](NATIVE_PROTECTED_SUBMISSION.md#resource-isolation-and-recovery-coverage) |
| **P30** | [公开查询和 fence 顺序](VISIBILITY_QUERIES.md#public-query-and-fence-ordering) | [变换反馈计数](PRIMITIVE_QUERIES.md#public-gles-transform-feedback-query)和[查询对象寿命](VISIBILITY_QUERIES.md#query-object-ownership) |
| **P31** | [公开诊断、对象、受限读回和复位交付](CONTEXT_ROBUSTNESS.md#p31-api-acceptance) | [实际计算故障的 Mesa 诊断](DEBUG_MESSAGE_LOG.md#compute-fault-details-in-mesa) |
| **P39** | [公开 `GL_PATCHES` 绘制](MOBILE_GPU_RESOURCE_LIMITS.md#public-five-stage-resource-draws)从顶点缓冲区读取位置 | [原 VS 到 GPU patch 的三域组合](TESSELLATION_EXECUTION_GAPS.md#joint-qualification-results)检查索引、实例与发布顺序 |
| **P40** | [公开 TES](MOBILE_GPU_RESOURCE_LIMITS.md#public-five-stage-resource-draws)按运行时索引读取控制点并使用 patch 输出 | 原 ESSL 另测[动态顶点、分量端点](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#full-capacity-original-tes-patch-endpoints)与[细分级别选择](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#runtime-selection-of-tessellation-levels) |

### GLES 版本、能力与执行范围

公开 GLES 3.1 与 3.2 的版本验收使用固定 Mesa 的默认上下文，不设置版本或扩展覆盖。
GLES 3.1 已检查无附件帧缓冲的 256 层与四样本上限、九种层数和采样数组合及越界状态保持。
[无附件绘制](VISIBILITY_QUERIES.md#attachmentless-mesa-draws)与
[双层查询](VISIBILITY_QUERIES.md#public-query-and-fence-ordering)另行验证层选择和样本计数。
默认 GLES 已通过运行时偏移、四个独立偏移、多样本纹理与
[独立 stencil 纹理](NATIVE_TEXTURE_BINDING_CAPACITY.md#public-gles-standalone-stencil-texture)的 API 读回。
启用片元缓冲区的 GSS7/GJP6 配置已通过默认 GLES 3.1 的片元 SSBO 和原子计数器绘制。
独立的片元 image 绘制核对三个源纹理、一个目标纹理与输出像素。
[联合阶段能力发现](MOBILE_GPU_RESOURCE_LIMITS.md#joint-stage-discovery)核对 TCS、TES、GS
各 512 字程序容量。对每个阶段分别撤去指令容量、常量缓冲区或支持的 IR，
再分别将可用 uniform blocks 减至 11 个、仅保留 TGSI、把输入或输出减至 60 个分量，
把默认 uniform 减至 1023 个分量，或将采样器、纹理视图分别减至 15 个。
另测 GS 输出顶点数、总输出分量、调用次数和每个 patch 的共享分量不足。
34 种配置均拒绝显式 3.2 请求并保持原上下文。12 种缺少 UBO 或 NIR 支持的配置也拒绝 3.1。
9 种几何能力不足的配置在 3.1 下保留 98 个扩展，同时隐藏曲面细分、立方体数组及关联名称。
13 种仅缺曲面细分能力的配置保留 104 个扩展。两组均核对创建着色器、绑定查询和 ESSL 编译。
其中六种采样器或视图不足的配置均报告 111 个合计纹理单元。
顶点、片元和计算阶段分别将采样器或视图降至 15 个时，默认 3.1 和显式 3.2
均拒绝创建。计算阶段保留 16 个时，两版本均可创建，合计纹理单元为 96。
两版本还分别拒绝六种计算资源和六种共享资源不足的配置。
逐项移除计算阶段共享内存原子、SSBO 原子、整数图像原子、浮点图像交换、
间接调度、纹理聚集或多重采样纹理能力时，两版本的 14 次请求均返回版本错误。
七种配置均保留基础计算能力，可创建 3.0 上下文且不报告图像原子扩展。
ESSL 3.10 未启用图像原子扩展时编译失败。启用扩展和 3.20 核心路径均通过
[双 CU 计算图像原子回放](COMPUTE_RESOURCES.md#public-compute-image-atomics)。
两个工作组对八个像素做 R32UI 原子加，将旧值按位送入 R32F 交换。
两版均核对了正负零、16 个返回字、图像和保护区，各用 3,463 个服务周期。
两版本的[满工作组派发](COMPUTE_RESOURCES.md#public-gles-full-workgroups)分别通过 X、Y、Z 单轴 128
及 4×4×8，核对链接尺寸、Linux 和 MMIO 参数、两幅图像与 256 个 SSBO 返回字。
原生配置和 Z 轴上限 64 的配置均拒绝单轴超限和总调用数 129 的程序。
两版本还通过[公开 16 KiB 共享内存派发](COMPUTE_RESOURCES.md#public-gles-shared-memory-and-image-atomics)，
128 个调用写满 4,096 个共享字，跨 warp 读取并求和后更新图像，各用 39,304 个服务周期。
[三维共享工作组](COMPUTE_RESOURCES.md#three-dimensional-shared-workgroups)使用 4×4×8 的局部线性编号访问全部共享字，
同时逐项核对 X、Y、Z 对图像结果的贡献，两版本各用 40,384 个服务周期。
4×3×8 用例以 12 为 Z 步长，在 96 个调用间跨 warp 交换 12 KiB 共享数据，
两版均通过图像、192 个 SSBO 返回字及保护区核对，各用 31,624 个服务周期。
八个调用竞争同一像素时，两版均通过整数加与浮点交换的顺序及终值校验，各用 3,574 个服务周期。
[健壮计算图像边界](CONTEXT_ROBUSTNESS.md#robust-compute-image-boundaries)覆盖 X 为 −1 和 8 的越界操作，
两版均返回四个零字，六个有效像素与保护区核对通过，各用 3,568 个服务周期。
双 CU 有界间接调度通过输出、保护区、退役和清理检查（17,135 个服务周期）。
移除全部片元存储能力后，
默认 3.1 仍可创建，四项片元上限均为零，计算阶段仍有四个存储块、四个图像、
八个原子计数器和一个计数器缓冲区。
完整能力下双 CU 五阶段绘制和顶点故障后的同上下文重绘通过。
双 CU [健壮 3D 图像绘制](CONTEXT_ROBUSTNESS.md#robust-fragment-image-boundaries)还直接写入独立
4×4×4 颜色纹理第一级 mip 的末切片，七个切片读回通过，仅目标四个像素改变。
显式健壮 GLES 3.2 的[联合阶段 UBO 范围切换](CONTEXT_ROBUSTNESS.md#indexed-uniform-blocks-across-patch-stages)
固定索引 1，在同一缓冲区上把绑定从 16 字节扩至 32 字节。另一用例保持完整绑定，将索引从 1 改为 0。两组双 CU 绘制均通过四个附件逐样本核对。
[着色器输出总量](MOBILE_GPU_RESOURCE_LIMITS.md#combined-shader-output-admission)在默认 GLES 3.1 和显式 3.2 下通过 4 个图像、4 个存储块和 4 个颜色输出的联合链接。显式 3.2 在上限 11 和 4 时均接受恰好达到上限的程序，增加一个颜色输出即拒绝链接。上限 3 时拒绝创建上下文。默认 GLES 3.1 双 CU 在一次 2×2 绘制中同时使用上述 12 项资源，核对四个只读 SSBO、四个图像视图和四个整数颜色附件的 64 个结果字，设备内存及 API 读回通过。
四个 SSBO 同时可写时，默认 GLES 3.1 的 16 次原子加和 16 次索引写入均通过。自动协商的健壮 GLES 3.2 在同一片元程序下将范围缩至 4、8、12、16 字节，原子加全部生效，6 次索引写入生效，10 个越界目标字保持原值。
完整 GSS7/GJP6 配置以 ES 2.0 为最低请求版本，普通、健壮、再普通三个上下文
均自动报告 GLES 3.2、ESSL 3.20。两种[扩展枚举](MOBILE_GPU_RESOURCE_LIMITS.md#gles-extension-discovery-and-execution)
均返回 109 个不同名称。逐项降低独立混合、图像复制、复位查询、高级混合、样本着色、
立方体数组、缓冲纹理或片元存储能力时，检查自动降级、所缺扩展的精确集合与 ESSL 编译结果。
Android 扩展包的 20 项依赖及四项片元下限均有检查。未公布更强的健壮缓冲区访问行为。
默认 3.2 五阶段绘制在 24,947 个服务周期内完成，四个附件保留清屏值。
双 CU 另通过 Android 扩展包的 gather 偏移、四附件独立混合、立方体数组分层采样、
同一纹理两种 sRGB 解码状态和[图元包围盒重绘](PRIMITIVE_BOUNDING_BOX.md#public-gles-bounding-box)。
枚举一致性只覆盖扩展名称。公开接口的执行范围以各项设备回放为准。

双 CU GSS6/GJP6 的联合发现预检中，默认 Mesa 结合图形和计算能力报告 GLES 3.1，并保留顶点和片元各 12 个 uniform blocks。默认图形专用配置报告 GLES 3.0。公开绘制已核对 API 像素读回，[计算派发](GALLIUM_COMPUTE.md#public-gles-31-compute-texture-replay)已通过 `glMapBufferRange` 核对原 SSBO 的全部 16 个输出字。
[结果与复现](GALLIUM_COMPUTE.md#default-gles-uniform-blocks-with-compute-discovery)

原 ESSL 3.10 的 `imulExtended` 和 `umulExtended` 已通过双 CU 的普通 Gallium
保护提交和 RGBA32UI 像素核对。默认版本与扩展协商见[联合能力检查](MOBILE_GPU_RESOURCE_LIMITS.md#gles-32-capability-checks)。
[结果与复现](SAMPLE_RATE_SHADING.md#protected-extended-integer-multiplication)

原 ESSL 3.20 计算着色器的 FP32 运算已通过双 CU 保护提交。独立核对了 128 个线程的
896 个 SSBO 结果字、保护区和退役清理。[结果与复现](GALLIUM_COMPUTE.md#protected-fp32-arithmetic)

原 ESSL 3.10 的 `packHalf2x16` 和 `unpackHalf2x16` 已通过双 CU 计算派发，独立核对了
48 个 SSBO 结果字、保护区和退役清理。同一双 CU 模型的普通片元设备回放核对了
16 个 RGBA32UI 像素，覆盖次正规数舍入、负数溢出、保护区、退役与上下文清理。
[结果与复现](GALLIUM_COMPUTE.md#protected-half-packing)

原 ESSL 3.10 的有符号和无符号 2×16、4×8 归一化打包与解包已通过双 CU 计算派发。
四组共核对了 320 个 SSBO 结果字、保护区和退役清理。四种格式各在顶点和片元阶段完成一次
双 CU 保护绘制，共核对 128 个 RGBA32UI 像素，以及保护区、GNY2 退役和上下文清理。
[结果与复现](GALLIUM_COMPUTE.md#protected-normalized-packing)

原 ESSL 3.10 的位域提取、插入、反转、计数和位扫描在双 CU 上核对了
320 个结果字、保护区及退役清理。原始顶点和片元各五个用例均通过设备回放，
每笔核对了 16 个 RGBA32UI 像素、保护区、退役和清理。
[结果与复现](GALLIUM_COMPUTE.md#protected-integer-bitfields)

原 ESSL 3.10 的进位借位及有符号和无符号 `min`、`max` 在双 CU 上分别核对了
128 个 SSBO 结果字、保护区和退役清理。两组顶点和片元绘制均通过双 CU 设备回放。
[进位借位](GALLIUM_COMPUTE.md#protected-integer-carry-and-borrow) ·
[整数最小值和最大值](GALLIUM_COMPUTE.md#protected-integer-minimum-and-maximum)

原 ESSL 3.10 的有符号 `abs` 和 `sign` 在双 CU 计算派发中核对了 128 个 SSBO 结果字、
保护区和退役清理。顶点和片元绘制也通过了双 CU 回放。
上述三组[整数运算绘制](GALLIUM_COMPUTE.md#integer-arithmetic-in-graphics-stages)共核对
96 个 RGBA32UI 像素、保护区、GNY2 完成状态及上下文清理。顶点结果取主导顶点，片元覆盖四列输入。
[结果与复现](GALLIUM_COMPUTE.md#protected-signed-integer-absolute-value-and-sign)

P31 的公开调试与复位检查区分三类行为。Mesa 的日志保存应用消息，原始驱动错误
进入同步回调，RTL [消息日志](DEBUG_MESSAGE_LOG.md#transport-envelope)联合检查 ID 与类别过滤、分组键和时间戳，
并在复位时清空日志及标签查询。统一命令 [AXI 故障日志](DEBUG_MESSAGE_LOG.md#unified-command-fault-history)
保留失败完成、处理字节数和时间戳，单 CU 图像原子操作验证退休与重试后的记录。
[Linux 读取路径](DEBUG_MESSAGE_LOG.md#linux-fault-history-reader)在完成锁内核对记录与提交归属，
模拟寄存器验证命令 ID 复用和并发消费。GLES 3.1/3.2 的[双 CU 联合回放](DEBUG_MESSAGE_LOG.md#live-linux-reads-of-the-rtl-fault-log)
将 Linux 驱动的 IRQ 确认、完成寄存器和 GDF1 读写接到实时 AXI。失败和原上下文重试
分别核对 20 和 12 次访问，验证故障快照周期及诊断记录和命令的独立出队。
内核环境由测试夹具提供。Linux 按文件和私有上下文核对归属后，
[向 Mesa 交付 GDF1 故障详情](DEBUG_MESSAGE_LOG.md#compute-fault-details-in-mesa)。
两版 GLES 的同步回调与排队日志均核对命令编号、状态和设备周期 1,720，
记录缺失时保留围栏错误。两版的[间接派发计数读取故障](DEBUG_MESSAGE_LOG.md#indirect-count-read-diagnostics)
均通过原程序标签、状态 13 和设备周期 6,508 的回调核对，未发出物理写入。
两版均在原 GL 上下文和设备内存上重试，旧围栏保留 EIO，新围栏成功，
16 个 SSBO 字及保护区核对通过，重试各用 17,124 个服务周期。GLES 3.1 和 3.2 的
[计算派发错误](DEBUG_MESSAGE_LOG.md#compute-driver-errors)覆盖 Linux 拒绝、
按 ID 过滤、退出调试组后恢复、关闭回调后入队和短读保留。同步派发错误附带计算程序名和当前标签，
清除标签后只报告程序名，重命名和原上下文重试不改变已入队的错误。
P31 双 CU 健壮 GLES 3.2 [光栅化前四阶段入口取指错误](CONTEXT_ROBUSTNESS.md#pre-raster-instruction-fetch-errors)
均返回原提交方 EIO，未发布补丁或帧输出，原上下文重绘和复位查询通过。故障地址区分具体阶段，
GNZ3 阶段 5 的状态 2 对应 VS，状态 1 由 TCS、TES、GS 共用。片元取指回归也通过。
[PATCHES 绘制诊断](CONTEXT_ROBUSTNESS.md#patch-program-diagnostics)在单程序回调和日志中保留原程序名与标签。
片元程序独立且无用户 varying 输入时，取消和顶点读取错误均未误报单一程序，原管线重绘通过。
P32 独立片元程序还通过显式位置 2 的跨程序 flat uvec4 传递。双 CU 顶点故障后原管线重绘，
四个附件的交换通道结果和保护区均正确。独立片元程序的 flat uvec2[2] 与 mat2 也通过位置 2、3 的分量映射和故障重绘。
两个隐式位置的 flat uvec2 在 GS 和 FS 中反序声明，按名称和槽位匹配，双 CU 无复位重绘通过。
显式位置 2–5 的 mat2[2] 通过双 CU 故障重绘。GLES 3.2 几何着色器输出二维数组按预期编译失败。
结构体的 uvec2 与 float 成员按位置 2、3 传递。成员改名时管线校验失败，恢复匹配程序后双 CU 故障重绘通过。
GLES 3.2 枚举并使用 GL_EXT_separate_shader_objects 创建、绑定和校验管线，核心 API 读回通过。
显式位置 1 两侧的隐式变量按名分配到 0、2，无需跨槽重映射。同名显式变量错位、仅一端显式指定位置
均未通过管线校验。恢复匹配程序后双 CU 无复位重绘通过。其他链接器的跨槽输入未验收。
两个版本的[设备计算图像读错误](DEBUG_MESSAGE_LOG.md#device-compute-image-read-failure)
均验证失败完成、Linux EIO 围栏、同步回调、原内存不变和作业清理。
两版的[计算看门狗回放](CONTEXT_ROBUSTNESS.md#live-compute-watchdog)分别暂扣图像读、写响应。
夹具模拟计时器到期，原 Linux 回调发起双 CU RTL 复位。四组均验证排空、两次已接受的原子加一、
其余字节不变、超时围栏、同步调试回调和提交方单次 guilty 通知，各用 1,695 个服务周期。
GLES 3.1/3.2 的[原上下文重试](DEBUG_MESSAGE_LOG.md#same-context-compute-recovery)覆盖首行图像数据读和着色器入口取指两种故障。回收失败作业的私有上下文后，
保留设备内存、程序和绑定，验证新围栏成功、旧围栏保留错误及两幅图像和 SSBO 的结果。
两个版本各八种计算恢复用例均在提交前、故障后和重试后查询复位状态。48 次公开查询
均到达原 Linux 夹具主上下文并返回 GL_NO_ERROR，可恢复的 EIO 未触发复位通知。
双 CU 在两个版本下均验证 [Sv32 根页表和叶页表读错误](DEBUG_MESSAGE_LOG.md#sv32-page-walk-read-failures)。
失败派发无物理写入，Linux 通过实时 AXI 处理错误，原上下文重试通过。共享页表行的请求来源未细分。
关闭回调时，[设备错误日志](DEBUG_MESSAGE_LOG.md#queued-device-error-across-retry)在最后一个空位接收 EIO，
经溢出、短读和重试后仍按序交付。像素读回覆盖行长、跳行与跳像素，
桌面 GL 和 GLES 3.2 的[裁剪读回](CONTEXT_ROBUSTNESS.md#clipped-pixel-pack-destinations)
在客户端内存与像素打包缓冲区中分别验证 52、76、44 字节布局，少一字节保留全部原值，
精确长度只写两个可见像素行。四分量 uniform 在 15 字节时被拒绝，
16 字节时按实际类型读回。两类短缓冲区均保持原样。

显式 GLES 3.2 的真实补丁绘制挂起首个受保护读响应。测试环境模拟定时器到期，
执行原 Linux 看门狗回调，核对两条复位写入和原始所有者。管理取消单独核对屏蔽
中断与读取状态。两条路径均检查设备排空、原分配逐字节保持、独立状态轮询、
丢失上下文的后续调用与清理。GSS6 配置拒绝健壮缓冲区访问标志。
[复现命令及限制](CONTEXT_ROBUSTNESS.md#reset-delivery-from-a-cancelled-patch)

## 性能、物理与最终验收

P33–P36 的组件/时序性能工作保持各自范围。P37/P38 的六场景 640×480 全帧产品
验收已延后到仿真吞吐优化完成后进行，不作为当前功能 PR 的阻塞目标。

| 编号 | PR 范围 | 验收条件 | 依赖 | 当前状态 / PR |
|---|---|---|---|---|
| P33 | Native texture吞吐与memory ownership资格 | 每cluster长resident conflict-free bilinear RGBA8流达到约定1结果/clock；分别测trilinear、miss、bank conflict、dependent sample与translation/fault，记录实际服务率 | P11、P19、P27 | 完成。[#1379](https://github.com/OpenGPGPU/OpenGPU/pull/1379) 的双 CU、14 个客户端、128 行共享窗口的[原生端点](NATIVE_TEXTURE_CHARACTERISTIC_RATES.md#two-cu-checked-endpoint)在 2048 个四抽头 RGBA8 结果中连续 1984 拍每拍接收并返回一组。三线性、未命中、同存储体冲突与依赖采样分别记录服务率。饱和时 13 个对端各能完成两笔请求。[Sv32 物理服务](NATIVE_TEXTURE_CHARACTERISTIC_RATES.md#two-cu-translated-service)核对冷启动、驻留、权限拒绝、页表与数据故障及新页表复用。[双 CU 主机原始 RTL](NATIVE_PRODUCTION_TEXTURE_RATE.md#two-cu-gss6-and-gjp6-endpoint)中，等值线 TCS 经第 5 号端口复现相同驻留速率。[整机回放](FIXED_RESOURCE_CU_SCALING.md#shared-two-cu-replay)覆盖原始 Mesa 等值线与四边形 PATCHES 绘制、边界采样、3D 纹理读故障及同一设备恢复。 |
| P34 | Pixel吞吐、hazard 与attachment locality资格 | 每engine约定4个RGBA8+D24S8 sample updates/clock；blend/depth/stencil模式、same-sample冲突、early/late等价；clear/discard无old读、中间不外写、最终store/resolve正确 | P20、P21、P28 | 完成。[#1381](https://github.com/OpenGPGPU/OpenGPU/pull/1381) 的[原生像素后端](NATIVE_PRODUCTION_PIXEL_RATE.md#resident-rates-and-overlapping-samples)在 1×、2×、4× 通过流中每拍更新 4 个 RGBA8+D24S8 样本，另验深度与模板拒绝、同样本连续读改写和[早晚深度等价](CONSERVATIVE_EARLY_DEPTH.md)。[双 CU 小帧](NATIVE_PRODUCTION_PIXEL_RATE.md#attachment-locality)覆盖清除和丢弃、两次绘制、最终存储和解析，旧附件读取与中间外写均为零。[双 CU 主机后端](NATIVE_PRODUCTION_PIXEL_RATE.md#two-cu-host-backend)复现全部 18 组周期数。[整机回放](FIXED_RESOURCE_CU_SCALING.md#shared-two-cu-replay)核对公开 GLES 3.1 绘制的 256 个颜色样本、64 个深度模板样本、局部解析与读回，以及两种 Gallium 解析的全部分块和完成记录。 |
| P35 | 1→2 CU固定/比例资源 scaling | 同工作、完整CU容量、固定非CU资源的长shader-bound测试；比例资源与真实固定带宽另测，counter解释瓶颈；4CU只作可选扩展 | P26、P33、P34 | 完成。[#1383](https://github.com/OpenGPGPU/OpenGPU/pull/1383) 的[固定资源长着色器](FIXED_RESOURCE_CU_SCALING.md#one-to-two-cus-with-a-fixed-shader-workload)在共享渲染器上通过 64×64 逐字比较。单、双 CU 分别耗费 384,518 和 194,308 拍，加速 1.979×。输出阻塞增加，分阶段计数器与空闲 CU 周期已核对。[每 CU 一个纹理簇](NATIVE_TEXTURE_CHARACTERISTIC_RATES.md#proportional-texture-service)在相同 2,048 个驻留结果下加速 1.910×。[原生小帧](FIXED_RESOURCE_CU_SCALING.md#native-scaling-with-a-fixed-axi-interface)每 CU 两个分块引擎，固定 256 位 AXI，1×、4× 采样分别加速 1.721×、1.908×。首拍延迟三拍时，[读通道](FIXED_RESOURCE_CU_SCALING.md#saturation-of-the-native-read-channel)在每两拍一条 64 字节缓存线处饱和。[#1385](https://github.com/OpenGPGPU/OpenGPU/pull/1385) 的比例资源测试和 [P33、P34 整机回放](FIXED_RESOURCE_CU_SCALING.md#shared-two-cu-replay)均通过。 |
| P36 | 完整host映射时序/面积与匹配频率 | 当前政策下先完成whole-host映射综合，包含I/O约束、SRAM假设、实现阶段、完整配置与源码匹配；按实际达标频率给预算，组件PPA或1GHz假设不可替代最终所需时序证据 | P15–P35、P39/P40的最终合同/实现 | 进行中。[双 CU 主机的 SRAM 与 L2 目录](PHYSICAL_TIMING_RESULTS.md#two-cu-gss7gjp6-sram-footprint-and-power-model)已核对，[AXI 写应答表](PHYSICAL_TIMING_RESULTS.md#axi-write-acknowledgements)已缩至 120 位，AXI 模块映射与[除法器综合及等价检查](YOSYS_OPT_STRATEGY.md#divider-bypass-significand)已通过。[L2 缺失表](L2_MSHR_ELABORATION.md)全容量独立映射通过 1 GHz 综合时序检查。[新版整机源码检查](PHYSICAL_TIMING_RESULTS.md#whole-host-checks)确认 1,478 个 SRAM 实例和 6,178 个非时钟 I/O 位。[曲面细分控制点存储](PHYSICAL_TIMING_RESULTS.md#tessellation-patch-storage)采用 48 个 1RW 宏，单域独立综合面积减少 91.95%，1 GHz 下核心与 I/O 建立时间均达标。[分模块综合与整机链接工具](PHYSICAL_TIMING_RESULTS.md#batch-mapping-and-linked-setup)已用两组算术电路和实际向量存储模块对照验证。[分层面积核算](PHYSICAL_TIMING_RESULTS.md#pre-link-area-by-module)已覆盖 1,138 个硬件定义，原始映射全部通过分区复查并完成组装，链接前单元面积 23.256 mm²，其中当时的 SRAM 为 0.795 mm²（3.42%）。仅四个 L2 分区使用[直接 ABC 映射](PHYSICAL_TIMING_RESULTS.md#direct-abc-mapping-for-selected-definitions)时为 23.297 mm²。[裁剪多边形覆盖单元](PHYSICAL_TIMING_RESULTS.md#clipped-triangle-fan-coverage)改为流水线逐边计算，含八个上下文的单元面积为 8,005.85 µm²，独立综合在 635 ps 通过，整机仍需重测。此前两种整机映射均在 OpenROAD 链接时耗尽 26 GiB 内存。[分层链接](PHYSICAL_TIMING_RESULTS.md#bounded-structural-links)核对了原版全部 1,138 个定义，[追踪有效单元](PHYSICAL_TIMING_RESULTS.md#estimating-retained-cells)估计原版保留 20.689 mm²。去除冗余等待位图后，[完整 L2](PHYSICAL_TIMING_RESULTS.md#whole-l2-before-and-after-the-response-change)的链接峰值从 10.29 降至 8.26 GiB，链接前面积从 0.5430 降至 0.4525 mm²，保留 144 个 SRAM。[分批建立时间检查](PHYSICAL_TIMING_RESULTS.md#setup-across-mapped-module-boundaries)已逐端点对照寄存器管理器和完整 L2，分别在 739 和 915 ps 通过。完整 L2 的 2,974,963 个保留实例及 0.452374 mm² 单元面积与独立 OpenDB 一致。仍缺同一版整机链接后的面积、宏保留、核心与 I/O 时序及相应帧预算。 |
| P37 | 六场景2CU VGA60产品资格 | 同一最终host、640×480；六场景完整bin/geometry/render/store/resolve，全部独立图像/sample/guard检查；匹配P36频率/内存假设，逐场满足60FPS预算 | P05–P36、P39、P40 | 延后至仿真吞吐优化后作为最终验收门槛，不作为当前功能 PR 阻塞条件 |
| P38 | H0–H8联合验收与正式覆盖矩阵 | requirement→生产入口→测试→精确factory/source→结果逐项可追溯；系统级 GLES 兼容性通过 [ARTI 客户机验收](FUNCTIONAL_QUALIFICATION.md#system-level-gles-compatibility)；功能/容量/故障/ordering/API/rates/六场景/匹配时序全部过关；任一缺项保持未完成 | P01–P37、P39、P40 | 待最终验收；P37/P38 全场景资格延后至仿真吞吐优化后 |

六场景固定为 `desktop-composition`、`textured-3d`、`opaque-overdraw`、
`transparent-layers`、`small-triangles`、`msaa-4x`。预算为
`floor(qualifiedClockHz / 60)`，包含整帧服务周期；模拟墙钟速度不等于GPU FPS。
当前综合筛选政策不自动扩大为新增place-and-route任务，也不把综合阶段
报告写成已经完成后续物理签核。

## 对正式需求的覆盖

依据：[主alignment目标](MOBILE_GPU_HARDWARE_ALIGNMENT.md)、
[capability matrix](MOBILE_GPU_CAPABILITY_MATRIX.md)、
[resource limits](MOBILE_GPU_RESOURCE_LIMITS.md)、
[GLES3.2 delta](GLES32_HARDWARE_GAPS.md)。这些原始表仍保留其限定范围；
P38须检查规范条款/操作/格式/limit覆盖，不能仅凭汇总表无红项结束目标。

| 正式范围 | 工作包 |
|---|---|
| V01–V04、G01–G04；V05/V06/V07 | P24；P25/P26；P14 |
| S01–S04 | P20、P26、P32 |
| T01–T09、T12；T10/T11 | P19、P22、P23、P27；P11、P29、P33 |
| F01–F08 | P06、P20、P21、P28、P34 |
| Q01/Q02；M01–M03 | P30；P11、P12、P16、P29、P30 |
| E31-01–E31-05 | P07–P13 |
| E32-01；E32-02；E32-03 | P14；P15–P17/P39/P40；P18 |
| E32-04a/c/u；04b；04d | P21/P28；P28；P31 |
| E32-04e/f/k | P19/P22/P26；P26；P17/P25/P26 |
| E32-04g/o/p/q/r/s；04h | P22；P23 |
| E32-04i/j；04l/m/n | P18/P08/P10；P20 |
| E32-04t/v/w | P24；P12/P29/P31；P24/P32 |
| H0–H5的保留能力/联合回归；H6/H7/H8退出门槛 | P04–P06、P24–P35、P38；P36–P38及各功能行 |

状态更新以实际PR和验收结果为准。每次交付同时给出“本次合入编号、
已验收完成数/当前基线总数、下一编号、尚缺的目标门槛”，不以打开多少
分支或完成多少CPU测试代替整体进度。
