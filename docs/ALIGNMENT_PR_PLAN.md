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
  计为 **25/40**，剩余 **15 项**。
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
| P24 | Vertex/primitive/raster 完整输入语义 | attribute/index/restart/instance/divisor/baseVertex、topology、clip/viewport、point/line/facing/polygon offset；原提交、边界/fault与独立覆盖/图像oracle，包括line-width查询（公开 GLES 3.1 上下文的 `GL_ALIASED_LINE_WIDTH_RANGE` 与 `GL_ALIASED_POINT_SIZE_RANGE` 均返回 GRI1 界限 [1,64]，已通过预检） | P03、P04 | 部分验收（[#1046](https://github.com/OpenGPGPU/OpenGPU/pull/1046) 已合入）。双 CU GJP5 返回 GRI1 线宽范围 1–64，原 Gallium 宽点、宽线与 D24S8 polygon offset 回放通过独立图像和退役检查。公开 GLES 3.1 scissor 绘制（清屏后启用 scissor(1,1,2,2) 的采样三角）已通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 viewport 偏移绘制（全幅清除后设子视口 (1,1,2,2) 再绘制采样三角）同样通过 live 回放与像素校验。公开 GLES 3.1 水平线绘制（GL_LINES 采样三角带、线宽 1）同样通过 live 回放与像素校验（远端点像素按半开区间排除）。公开 GLES 3.1 点绘制（GL_POINTS 单点、顶点着色器输出点大小 3.0）同样通过 live 回放与像素校验。公开 GLES 3.1 宽线绘制（GL_LINES 线宽 3.0）同样通过 live 回放与像素校验（远端点列同样按半开区间排除）。公开 GLES 3.1 多边形偏移绘制（GL_POLYGON_OFFSET_FILL、factor/units=-1、深度测试开启的全幅采样三角）同样通过 live 回放与像素校验。公开 GLES 3.1 面向剔除绘制（glFrontFace(GL_CW) 启用 GL_CULL_FACE：左半 CCW 双三角被剔除、右半 CW 双三角绘制）同样通过 live 回放与像素校验。公开 GLES 3.1 base-vertex 索引绘制（glDrawElementsBaseVertex 以 ushort 索引 [0,1,2]+baseVertex=1 取屏外哨兵之后的三角顶点）同样通过 live 回放、像素与 INPUT_BASEVERTEX 校验。公开 GLES 3.1 primitive restart 索引绘制（GL_PRIMITIVE_RESTART_FIXED_INDEX 开启后以 ushort 索引 [0,1,2,0xffff,3,4,5] 在单个提交内拆分两三角）同样通过 live 回放、像素与 INPUT_RESTART 校验。公开 GLES 3.1 instanced 绘制（glDrawArraysInstanced 两实例、顶点着色器以 gl_InstanceID 仅让实例 1 绘制全幅三角）同样通过 live 回放、像素与 INPUT_INSTANCES 校验。公开 GLES 3.1 divisor 属性绘制（第二属性逐实例偏移、divisor=1：实例 0 偏移屏外、实例 1 零偏移绘制全幅三角；screen 报告 PIPE_CAP_VERTEX_ELEMENT_INSTANCE_DIVISOR 使 Mesa 暴露 ARB_instanced_arrays）同样通过 live 回放、像素与 BINDINGS1_DIVISOR 校验。公开 GLES 3.1 depth-range 绘制（glDepthRangef(0,0.5) 将 NDC z=0.9 映射为窗口深度 0.475 通过 0.9 清除深度的 LESS 测试）同样通过 live 回放与像素校验。公开 GLES 3.1 vec3 属性绘制（3 分量 float 属性、步长 12、顶点着色器补 w=1）同样通过 live 回放、像素与 ATTRIBUTES0_COMPONENTS=3 校验。公开 GLES 3.1 三角扇拓扑绘制（GL_TRIANGLE_FAN 中心+四周 rim+重复首 rim 收尾共 6 顶点原生扇形提交）同样通过 live 回放与像素校验。公开 GLES 3.1 属性偏移绘制（交错缓冲 stride=32、属性偏移 16，归一化后绑定基址偏移 16 且属性 OFFSET=0）同样通过 live 回放与像素校验。公开 GLES 3.1 三角带拓扑绘制（GL_TRIANGLE_STRIP 四顶点原生条带提交、奇数三角绕序翻转）同样通过 live 回放与像素校验。公开 GLES 3.1 线环拓扑绘制（GL_LINE_LOOP 矩形四边含闭合段、Mesa 转 ushort 索引线段提交）同样通过 live 回放与像素校验。公开 GLES 3.1 线带拓扑绘制（GL_LINE_STRIP 三点折线、Mesa 转 ushort 索引线段提交）同样通过 live 回放与像素校验。公开 GLES 3.1 首顶点绘制（glDrawArrays 以 first=1 跳过屏外哨兵顶点绘制三角）同样通过 live 回放、像素与 INPUT_FIRSTVERTEX 校验。公开 GLES 3.1 vec2 属性绘制（2 分量 float 属性、步长 8、顶点着色器补 z=0/w=1）同样通过 live 回放、像素与 ATTRIBUTES0_COMPONENTS=2 校验。公开 GLES 3.1 uint 索引绘制（GL_UNSIGNED_INT 索引 + baseVertex=1 取屏外哨兵之后的三角顶点）同样通过 live 回放、像素与 INPUT_INDEXFORMAT=3 校验。公开 GLES 3.1 ubyte 索引绘制（GL_UNSIGNED_BYTE 索引 + baseVertex=1）同样通过 live 回放、像素与 INPUT_INDEXFORMAT=1 校验。公开 GLES 3.1 归一化属性绘制（第二属性 GL_UNSIGNED_BYTE 归一化 vec4 值 128 经 varying 输出全幅 (128,0,0,255)）同样通过 live 回放、像素与 ATTRIBUTES1_FORMAT=14 校验。公开 GLES 3.1 divisor=2 绘制（第二属性 divisor=2、4 实例：前两实例取黑色条目、后两实例取红色条目）同样通过 live 回放、像素与 BINDINGS1_DIVISOR=2 校验。公开 GLES 3.1 SNORM8 归一化位置绘制（GL_BYTE 归一化 vec4 属性、步长 4、覆盖对角线下半区）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=15 校验。公开 GLES 3.1 half-float 位置绘制（GL_HALF_FLOAT vec4 属性、步长 8、全幅三角）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=7 校验。公开 GLES 3.1 SINT8 原始整型位置绘制（GL_BYTE 非归一化 vec4 属性经缩放抓取、步长 4、顶点着色器乘 1/128 缩放）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=9 校验。公开 GLES 3.1 UINT8 原始整型位置绘制（GL_UNSIGNED_BYTE 非归一化 vec4 属性经缩放抓取、步长 4、顶点着色器映射 0..255 至 NDC）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=8 校验。公开 GLES 3.1 UNORM16 归一化位置绘制（GL_UNSIGNED_SHORT 归一化 vec4 属性、步长 8、顶点着色器加倍减 1 映射至 NDC）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=16 校验。公开 GLES 3.1 SNORM16 归一化位置绘制（GL_SHORT 归一化 vec4 属性、步长 8、覆盖对角线下半区）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=17 校验。公开 GLES 3.1 SINT16 原始整型位置绘制（GL_SHORT 非归一化 vec4 属性经缩放抓取、步长 8、顶点着色器乘 1/32768 缩放）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=11 校验。公开 GLES 3.1 UINT16 原始整型位置绘制（GL_UNSIGNED_SHORT 非归一化 vec4 属性经缩放抓取、步长 8、顶点着色器乘 1/32768 减 1 映射至 NDC）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=10 校验。公开 GLES 3.1 UINT32 原始整型位置绘制（GL_UNSIGNED_INT 非归一化 vec4 属性经缩放抓取、步长 16、顶点着色器乘 1/2^31 减 1 映射至 NDC）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=12 校验。公开 GLES 3.1 SINT32 原始整型位置绘制（GL_INT 非归一化 vec4 属性经缩放抓取、步长 16、顶点着色器乘 1/2^31 缩放）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=13 校验。公开 GLES 3.1 UNORM32 归一化位置绘制（GL_UNSIGNED_INT 归一化 vec4 属性、步长 16、顶点着色器加倍减 1 映射至 NDC）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=18 校验。公开 GLES 3.1 SNORM32 归一化位置绘制（GL_INT 归一化 vec4 属性、步长 16、覆盖对角线下半区）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=19 校验。公开 GLES 3.1 UNORM 2-10-10-10 打包位置绘制（单 uint32 打包属性、步长 4、顶点着色器加倍减 1 映射至 NDC）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=20 校验。公开 GLES 3.1 UINT 2-10-10-10 打包缩放绘制（同一打包缓冲非归一化、顶点着色器乘 2/1023 减 1 映射至 NDC）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=22 校验。公开 GLES 3.1 FIXED16_16 定点位置绘制（GL_FIXED vec4 属性、步长 16、全幅三角）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=24 校验。公开 GLES 3.1 mediump 精度绘制（片元着色器 mediump 乘 0.5 输出 (128,0,0,255)）同样通过 live 回放与像素校验。公开 GLES 3.1 边缘并列绘制（斜边过四像素中心的三角、top-left 规则包含并列像素）同样通过 live 回放与像素校验。公开 GLES 3.1 FragCoord 绘制（片元以 gl_FragCoord.x*0.25 输出列渐变 32/96/159/223）同样通过 live 回放与像素校验。公开 GLES 3.1 discard 绘制（片元着色器按 gl_FragCoord.x>2.5 丢弃最右列）同样通过 live 回放与像素校验。公开 GLES 3.1 PointCoord 绘制（点精灵片元以 gl_PointCoord.x*0.5 输出列渐变 21/64/106；驱动放行普通 sample 路径的 CENTROID_POINT_COORD/SAMPLE 版本 PCOORD 声明与加载，数组布局与 joint 路径一致的 6+4*varyings）同样通过 live 回放与像素校验。公开 GLES 3.1 索引偏移绘制（glDrawElements 字节偏移 4 取 [9,9,0,1,2] 中的后三个索引，归一化后 FIRSTINDEX=0 且索引视图偏移 4）同样通过 live 回放、像素与索引视图校验。公开 GLES 3.1 lowp 精度绘制（片元着色器 lowp 乘 0.5 输出 (128,0,0,255)）同样通过 live 回放与像素校验。公开 GLES 3.1 depth-func GREATER 绘制（清除深度 0.0、depth range (0,0.5) 下窗口深度 0.475 通过 GREATER 测试）同样通过 live 回放与像素校验。公开 GLES 3.1 FrontFacing 绘制（CCW 三角片元以 gl_FrontFacing 算术选色输出红色；驱动新增 FRONT_FACING 系统值声明/加载、SGE 比较与 fs_emit 的 UIF/AND 降低）同样通过 live 回放与像素校验。公开 GLES 3.1 SINT32 纯整型属性绘制（glVertexAttribIPointer 整型属性、ivec4 输入、步长 16、顶点着色器 float 转换后乘 1/2^31 缩放）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=2 校验。公开 GLES 3.1 UINT32 纯整型属性绘制（glVertexAttribIPointer 整型属性、uvec4 输入、步长 16、顶点着色器 float 转换后乘 1/2^31 减 1 映射至 NDC）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=1 校验。公开 GLES 3.1 UINT16 纯整型属性绘制（glVertexAttribIPointer 整型属性、uvec4 输入、步长 8、顶点着色器 float 转换后乘 1/32768 减 1 映射至 NDC）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=3 校验。公开 GLES 3.1 SINT16 纯整型属性绘制（glVertexAttribIPointer 整型属性、ivec4 输入、步长 8、顶点着色器 float 转换后乘 1/32768 映射至 NDC）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=4 校验。公开 GLES 3.1 UINT8 纯整型属性绘制（glVertexAttribIPointer 整型属性、uvec4 输入、步长 4、顶点着色器 float 转换后乘 1/255 减 1 映射至 NDC）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=5 校验。公开 GLES 3.1 SINT8 纯整型属性绘制（glVertexAttribIPointer 整型属性、ivec4 输入、步长 4、顶点着色器 float 转换后乘 1/128 映射至 NDC）同样通过 live 回放、像素与 ATTRIBUTES0_FORMAT=6 校验，纯整型六种格式（UINT32/SINT32/UINT16/SINT16/UINT8/SINT8）均已覆盖。公开 GLES 3.1 depth-func ALWAYS 绘制（清除深度 0.0、绘制深度 0.9，LESS 会拒绝而 ALWAYS 必须通过）同样通过 live 回放与像素校验。公开 GLES 3.1 depth-func NEVER 绘制（清除深度 0.9、绘制深度 0.1，LESS 会通过而 NEVER 必须拒绝，帧缓冲保持清除黑）同样通过 live 回放与像素校验。公开 GLES 3.1 depth-func NOTEQUAL 绘制（清除深度 0.5、左右条纹深度 0.75/0.25 均须通过，默认 LESS 会拒绝左条纹；同时校验片段状态 depthFunction=5）同样通过 live 回放、像素与状态校验。等深 NOTEQUAL 因深度插值与 24 位量化不保证同值而改用不等深条纹加状态字段断言。公开 GLES 3.1 depth-func GEQUAL 绘制（单次绘制内先以 z=0.75 全幅三角形写入深度基线，再以 z=0.25 左半三角与 z=0.9 右半三角比较：左半须被拒绝保持红、右半须通过绘成蓝；flat 属性区分三角形；同时校验 depthFunction=3）同样通过 live 回放、像素与状态校验。该夹具不依赖帧缓冲深度清除值。公开 GLES 3.1 depth-func LEQUAL 绘制（单次绘制内以 z=0.0 全幅三角形建立精确基线；左半 z=0.0 的等深片元须通过并绘成绿、右半 z=0.25 须被拒绝保持红；默认 LESS 会拒绝左半等深，因此纯像素即可区分 LESS 与 LEQUAL；同时校验 depthFunction=1）同样通过 live 回放、像素与状态校验。公开 GLES 3.1 depth-func EQUAL 绘制（清除深度 0.5，左半矩形 NDC z=0.0 映射为窗口深度 0.5 通过并输出绿色，右半矩形 z=0.25 不相等被拒绝保持清除黑色；Mesa 在 `st_update_depth_stencil_alpha` 中对 `PIPE_FUNC_EQUAL` 强制关闭 `depth_writemask`，因此夹具依赖已按 GL 清除值初始化的深度附件；同时断言 depthFunction=4、depthWrite=0）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 近/远平面裁剪绘制（全幅矩形 z 随 y 从 −2 线性变化至 +2，经近/远齐次裁剪平面保留 y=-0.5..0.5 即窗口第 1、2 行全绿；另附全幅 z=−2 与 z=+2 三角均须被完全裁剪）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 线段近/远平面裁剪绘制（四条 GL_LINES：两条分别跨近平面的 z=-2..0 与跨远平面的 z=0..+2，均在 x=0 处裁剪，另两条分别在近平面前 z=-2 与远平面外 z=+2 须整体拒绝；按 diamond-exit 规则验证窗口第 1 行第 1、2 列与第 3 行第 0 列绿色，其余保持黑色）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 侧平面裁剪绘制（跨越 x,y=-3..+3、w=1 的四边形经四个侧裁剪平面保留全视口，平滑 varying 编码 clip 空间 x/y 并在裁剪后按列/行插值为 51/102/153/204 通道）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 点近/远平面裁剪绘制（一个内部点与 z=-2 / z=+2 两个须整体拒绝的点同批绘制，仅保留内部点 3×3 足迹）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 齐次 w 透视裁剪绘制（NDC x,y=-2..+2、左侧 w=1 右侧 w=3 的四边形经四个侧裁剪平面保留全视口，片元 gl_FragCoord 红色列渐变 32/96/159/223 覆盖所有行）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 正面剔除绘制（默认 CCW 正面下启用 GL_CULL_FACE 与 glCullFace(GL_FRONT)，CCW 左半被剔除、CW 右半保留，并断言捕获的 cull mode 为 FRONT）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 偏移与归一化属性组合绘制（位置属性位于 32 字节交错记录偏移 16 处，第二属性为第二缓冲偏移 16 处的归一化 GL_UNSIGNED_BYTE vec4、divisor=0，帧缓冲输出归一化色 (128,0,0,255)）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 ubyte 索引 primitive restart 绘制（GL_UNSIGNED_BYTE 索引 {0,1,2,0xff,3,4,5} 配 GL_PRIMITIVE_RESTART_FIXED_INDEX 在单次提交内拆分两三角）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 等深多边形偏移绘制（清除深度 0.5、几何写相同窗口深度 0.5 且启用 LESS；未偏移等深须拒绝，glPolygonOffset(-1,-1) 下压后全幅通过；sample 绘制编码发布 raster v2 offset enable/factor/units 并断言捕获字段）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 裁剪平滑 varying 绘制（跨近/远平面矩形裁剪至窗口第 1、2 行，同时平滑 varying 编码 clip 空间 x/y 在保留带内插值出列 51/102/153/204 红与行 102/153 绿）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 uint 索引 primitive restart 绘制（GL_UNSIGNED_INT 索引 {0,1,2,0xffffffff,3,4,5} 配 GL_PRIMITIVE_RESTART_FIXED_INDEX 在单次提交内拆分两三角）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 flat varying 绘制（全幅三角三顶点分别携带 0.0/0.5/1.0 的 flat 输出，须由 provoking 末顶点向全帧提供 1.0 而保持纯红；同时核对捕获描述符 flatmask）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 正向多边形偏移绘制（清除深度 0.5、几何写相同窗口深度 0.5 且启用 LESS，glPolygonOffset(1,1) 须抬高深度使全帧保持黑色；同时断言捕获 raster v2 正向 factor/units）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 默认背面剔除绘制（启用 GL_CULL_FACE 但不调用 glCullFace，保持默认 GL_BACK 与 CCW 正面：CCW 左半保留、CW 右半剔除，并断言捕获的 cull mode=BACK、frontFaceCCW=1）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 scissor 清除绘制（全幅黑色清除后启用 scissor(1,1,2,2) 以红色清除，随后提交完全在远平面外 z=2 的三角；帧缓冲须保持 2×2 红色中心与黑色外围，验证 scissor 应用于颜色清除且裁剪后的绘制不覆盖）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 深度写掩码绘制（清除深度 0.9 并启用 glDepthMask(GL_FALSE) 后，单次提交先以 z=-0.5 全幅红色、再以 z=0.5 左半绿色绘制；因深度写被禁止，左半须通过 LESS 覆盖为绿色、右半保持红色，同时断言 depthWrite=0 与 LESS 函数）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 多图元 flat varying 绘制（四个三角组成左右两半，每个三角各顶点带不同 flat 值，须按 provoking 末顶点给出左半 0.25→红 64、右半 1.0→红 255，并核对捕获描述符 flatmask）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 颜色通道掩码绘制（glColorMask 关闭绿色和 Alpha 写入后以白色全幅绘制，帧缓冲只更新红/蓝为 255，绿与 Alpha 保持清除的 0；同时断言捕获描述符 CHANNELMASK=5）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 uint 索引偏移与 base-vertex 组合绘制（GL_UNSIGNED_INT 索引偏移 4 字节跳过哨兵值 9，baseVertex=1 取哨兵之后的三角顶点）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 裁剪 flat varying 绘制（跨近/远平面矩形裁剪至窗口第 1、2 行，各顶点带不同 flat 值且 provoking 末顶点为 1.0，裁剪后保留带须保持红 255 并核对捕获描述符 flatmask）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 CW 正面+剔除正面绘制（glFrontFace(GL_CW) 与 glCullFace(GL_FRONT) 启用 GL_CULL_FACE：CW 右半被剔除、CCW 左半保留，并断言捕获 cull mode=FRONT、frontFaceCCW=0）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 负原点视口绘制（全幅清除后 glViewport(-1,-1,2,2) 再绘制采样三角，视口须裁剪到帧缓冲仅保留左下像素 (0,0) 红色）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 视口/scissor/裁剪组合绘制（跨四个侧裁剪平面的四边形经裁剪后由 viewport(1,1,2,2) 映射并受 scissor(0,0,3,3) 约束，窗口仅第 1、2 行与第 1、2 列交叉的 2×2 绿色区域保留；同时断言捕获的 viewport 与 scissor 描述符）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 反向 depth-range 绘制（清除深度 0.9、glDepthRangef(1,0) 下 z=0.9 映射窗口深度约 0.05 并通过 GL_LESS，全幅须为红）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 索引实例化绘制（GL_UNSIGNED_SHORT 索引 {0,1,2} 配 glDrawElementsInstanced 两实例、顶点着色器以 gl_InstanceID 仅让实例 1 绘制全幅三角）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 uint 索引 restart/偏移/base-vertex 组合绘制（GL_UNSIGNED_INT 索引缓冲区偏移 4 字节跳过哨兵 9，baseVertex=1 且 GL_PRIMITIVE_RESTART_FIXED_INDEX 开启，在 [0,1,2,0xffffffff,3,4,5] 单次绘制内拆分两三角）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 最大宽度线绘制（水平线宽 64 覆盖全高前三列，第四列保持黑色）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 最大点大小绘制（gl_PointSize=64.0 上限点的足迹覆盖整个 4×4 视口为红）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 逐顶点点大小绘制（两个点经顶点着色器分别写 gl_PointSize 1.0 与 3.0，核对独立像素足迹及并集覆盖）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 实例化 primitive restart 绘制（GL_UNSIGNED_BYTE 索引 {0,1,2,0xff,3,4,5} 配合 GL_PRIMITIVE_RESTART_FIXED_INDEX 与 glDrawElementsInstanced 两实例，顶点着色器将实例 0 移出屏幕、实例 1 保留 restart 图案）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 归一化属性 divisor 绘制（归一化 GL_UNSIGNED_BYTE vec4 属性配合 divisor=1，两实例分别输出左半绿/右半红）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 偏移归一化属性 divisor 绘制（位置属性位于 32 字节交错记录偏移 16，归一化 GL_UNSIGNED_BYTE vec4 第二属性位于偏移 4、步长 8 且 divisor=1，两实例分别输出左半绿/右半红）通过共享模型 live 回放、像素、API readback、原始实例缓冲偏移与间隔填充校验。公开 GLES 3.1 ubyte restart-offset-basevertex 绘制（GL_UNSIGNED_BYTE 固定重启索引加 4 字节索引偏移与 baseVertex=1，跳过前导填充索引后校验 restart 图案）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 索引三角带偏移绘制（GL_TRIANGLE_STRIP 拓扑配 GL_UNSIGNED_BYTE 索引、4 字节索引偏移与 baseVertex=1，经哨兵顶点后四顶点绘制全幅三角带，并断言捕获拓扑与原始索引字节）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 首顶点实例化绘制（glDrawArraysInstanced 配 firstVertex=1 与两实例，经屏外哨兵顶点后由实例 1 绘制全幅三角，并断言 INPUT_FIRSTVERTEX=1 与 INPUT_INSTANCES=2）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 线段裁剪平滑 varying 绘制（跨越近/远平面的四条 GL_LINES 裁剪后，保留像素按 clip 坐标插值出列 102/153、行 102 与独立像素 51/204 的通道值）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 近/远裁剪边界绘制（左右半帧分别置于 z=-w 与 z=+w 精确平面输出绿色，随后 z=±1.0009765625w 全幅三角须被拒绝，帧缓冲全绿）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 仅 units 多边形偏移绘制（glPolygonOffset(0,-1) 配等深 LESS 三角，仅 units 项下压最小可分辨深度差使全帧通过，并断言捕获 raster v2 factor=0、units=-1）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 仅 factor 多边形偏移绘制（glPolygonOffset(-1,0) 在零深度斜率平面上 factor 项不产生偏移，等深 LESS 三角保持全黑，并断言捕获 raster v2 factor=-1、units=0）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非法线宽拒绝绘制（先设线宽 3.0，再以 glLineWidth(0)/glLineWidth(-2) 触发 GL_INVALID_VALUE 且 GL_LINE_WIDTH 保持 3.0，随后宽线绘制并断言捕获 raster lineWidth=3.0 与像素覆盖）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非法索引绘制拒绝（非法索引类型触发 GL_INVALID_ENUM、负元素/数组计数触发 GL_INVALID_VALUE 且均不提交，随后有效 ubyte 索引三角绘制并校验索引字节、像素与 API readback）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 裁剪状态组合绘制（四侧裁剪平面 + viewport(1,1,2,2) + scissor(0,0,3,3) + 清深 0.5 LESS 深度测试 + units-only 多边形偏移 + 默认 CCW 背面剔除，断言 viewport/scissor/cull/offset/depth 状态与 2×2 交集像素）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 D24 深度量化绘制（清深 0.375+2^-25 编码为 D24 码 0x600000、禁深度写与 LESS 下，蓝三角于 NDC z=-0.25-2^-24 编码 0x5fffff 通过，红三角于 z=-0.25 编码同清除码被拒，最终全蓝）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非法裁剪状态拒绝绘制（超出范围的 GL_CLIP_DISTANCE8 glEnable/glDisable/glIsEnabled 均触发 GL_INVALID_ENUM 且 glIsEnabled=false，随后裁剪线段平滑 varying 场景如常绘制）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非正点大小钳制绘制（顶点着色器写 gl_PointSize=-4.0，光栅器钳制到 1.0，点仅覆盖像素 (2,1)）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 多属性混合格式 divisor 绘制（float vec4 位置 + 归一化 ubyte vec4 divisor=1 颜色 + binding2 float vec4 逐顶点缩放三属性同批，两实例输出左绿右红；oracle 扩展校验 attr2/binding2 格式/步长/divisor 与原始受保护映射）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 小数 units 多边形偏移精度绘制（glPolygonOffset(0,-0.25) 配等深 LESS 三角，清深 0.5 编码中点 0x800000，-0.25 D24 分辨率的小数 units 项使扩展深度编码下移到 0x7fffff 通过 LESS，全帧红色；断言捕获 raster v2 factor=0、units=-0.25）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 点亚像素边界绘制（尺寸 1 点位于窗口坐标 (2.0,1.0)，半开足迹 [center-size/2,center+size/2) 包含下边界像素 (1,0) 中心并排除上边界像素 (2,1) 中心，仅覆盖像素 (1,0)）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 零点大小钳制绘制（顶点着色器写 gl_PointSize=0.0，光栅器钳制到 1.0，点仅覆盖像素 (2,1)）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 NaN 点大小钳制绘制（float vec4 属性首分量为 NaN，顶点着色器以此写 gl_PointSize，光栅器钳制为 1.0，点仅覆盖像素 (2,1)）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 极端齐次坐标透视裁剪绘制（将非单位 w 透视四边形在齐次裁剪空间整体放大 65536 倍，裁剪坐标达 ±393216、w 达 196608，侧裁剪平面仍将其映射至全视口并输出 FragCoord 红色列渐变 32/96/159/223）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 极端齐次坐标透视 varying 裁剪绘制（非单位 w 透视四边形在齐次裁剪空间放大 65536 倍，裁剪坐标达 ±393216、w 达 196608，第二 float vec4 顶点属性为平滑 varying，侧裁剪后透视校正插值输出红色列 24/38/55/78 与逐像素绿色值）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非法视口/scissor 拒绝绘制（负宽高 glViewport/glScissor 调用触发 GL_INVALID_VALUE 且保持原视口 (0,0,4,4) 与 scissor(1,1,2,2)，随后全幅三角仅在中心 2×2 区域绘红，并断言捕获 viewport/scissor 字段）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非法混合状态拒绝绘制（有效 GL_ONE/GL_ONE 加法混合下以非法 glBlendFunc/glBlendFuncSeparate/glBlendEquation/glBlendEquationSeparate 触发 GL_INVALID_ENUM 且保持原 blend 控制字，随后加法混合绘制全帧 (192,96,48,255)）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非法剔除状态拒绝绘制（CW 正面与 glCullFace(GL_FRONT) 下以非法 glFrontFace/glCullFace 枚举触发 GL_INVALID_ENUM 且保持 cull mode FRONT、frontFaceCCW=0，随后左侧 CCW 红、右侧 CW 被剔除）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非法属性状态拒绝绘制（大小 5 的 glVertexAttribPointer 触发 GL_INVALID_VALUE、非法类型 0x1234 触发 GL_INVALID_ENUM、glEnableVertexAttribArray(16) 触发 GL_INVALID_VALUE 且均不破坏原有效位置属性，随后全幅白色三角绘制并校验输入描述符）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非法深度状态拒绝绘制（有效 GL_GREATER 深度测试下非法 glDepthFunc(0x1234) 触发 GL_INVALID_ENUM 且保持 depthEnable=1/depthFunction=GREATER/depthWrite=1，随后 depth range 0..0.5 映射 z=0.9 为 0.475 通过清除深度 0.0 并全帧绘红）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非法实例化绘制拒绝（负的 glDrawArraysInstanced 计数、负的实例数量与负的 glDrawElementsInstanced 实例数量均触发 GL_INVALID_VALUE 且不提交，保留非法索引类型/计数拒绝，随后有效 ubyte 索引三角绘制全帧红）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非法顶点绑定拒绝绘制（在绑定顶点数组下以 stride 2052 超过 GL_MAX_VERTEX_ATTRIB_STRIDE 2048、负 stride -16 与负 offset -4 调用 glBindVertexBuffer，均触发 GL_INVALID_VALUE 且不破坏原属性绑定，随后全幅白色三角绘制）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 线段端点精度绘制（两条分数端点水平线段：第 1 行 NDC x=-0.75..0.5 仅覆盖像素 x0..x1，第 2 行 NDC x=-0.25..0.25 仅覆盖像素 x1，符合 diamond-exit 半开端点规则）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 scissor 边界钳制绘制（glScissor(-3,-2,10,9) 经裁剪到帧缓冲后捕获 scissor 描述符须为 (0,0,4,4)，全幅红色三角覆盖全部 16 像素）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非法属性绑定拒绝绘制（绑定顶点数组下 glBindVertexBuffer(16,...)/glVertexAttribBinding(0,16) 越界绑定索引、glVertexAttribFormat(0,5,...) 非法大小与索引 16 均触发 GL_INVALID_VALUE 且不破坏原属性 0 绑定，随后全幅白色三角绘制并校验输入描述符）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 超界视口钳制绘制（glViewport(-3,-2,10,9) 捕获视口描述符须保留有符号原点 -3/-2 与 10×9 extent，全幅红色三角经光栅裁剪后覆盖全部 16 像素）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非法模板状态拒绝绘制（有效 EQUAL ref=1/mask 0xff/KEEP 模板状态下，非法 glStencilFunc(0x1234,...) 与 glStencilOp(0x1234,...) 均触发 GL_INVALID_ENUM 且保持原模板状态，随后全幅红色三角仍仅左半通过变红、右半保持黑色）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 空 scissor 矩形绘制（Mesa 将空 scissor 归一为零缓存且不调用 set_scissor_states，native sample 光栅路径现将其编码为启用的零面积 scissor 描述符 (0,0,0,0) 而非拒绝绘制，光栅化视为无覆盖使全幅红色三角被丢弃、全部 16 像素保持透明黑，并断言捕获 scissor 描述符字）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 视口原点边界绘制（glViewport(32767,32767,1,1) 取有符号 16 位视口原点上限，断言捕获视口描述符 X/Y=32767 与 1×1 extent，全幅红色三角因视口完全在帧缓冲外被裁剪而无覆盖、全部 16 像素保持透明黑）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 视口原点下限边界绘制（glViewport(-32768,-32768,1,1) 取有符号 16 位视口原点下限，断言捕获视口描述符 X/Y 以 0xffff8000 符号扩展并保留 1×1 extent，全幅红色三角因视口完全在帧缓冲外被裁剪而无覆盖、全部 16 像素保持透明黑）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 空 scissor 清除绘制（先以 glScissor(1,1,2,2) 清出中心 2×2 红色区域，再以空矩形 glScissor(1,1,0,0) 执行蓝色颜色清除须不覆盖任何像素，随后绘制裁剪三角强制单次受保护提交，并校验原始存储行中心红/其余透明黑、API readback、guard 与 cleanup）通过共享模型 live 回放。公开 GLES 3.1 帧缓冲外 scissor 绘制（glScissor(4,4,1,1) 完全位于 4×4 帧缓冲外，Mesa 归一为空 scissor，native sample 光栅路径编码零面积 scissor 描述符 (0,0,0,0)，全幅红色三角被丢弃、全部 16 像素保持透明黑，并断言捕获 scissor 描述符字）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 深度范围钳制绘制（glDepthRangef(-0.25,1.5) 经 API 钳制至 [0,1]，断言捕获视口 near/far 深度字为 0 与 0x3f800000，D24 深度清 0.99、z=0.9 全幅三角映射 0.95 通过 LESS 使全部 16 像素变红）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 帧缓冲外 scissor 清除绘制（先清目标透明黑，再以完全位于 4×4 帧缓冲外的 glScissor(4,4,1,1) 发出蓝色颜色清除，随后关闭 scissor 并绘制裁剪三角强制单次受保护提交，校验存储行与 API readback 全部 16 像素保持透明黑）通过共享模型 live 回放。公开 GLES 3.1 负原点 scissor 部分相交绘制（清屏后启用 glScissor(-1,-1,2,2) 仅覆盖像素 (0,0)，断言捕获 scissor 描述符裁剪为 (0,0,1,1)，全幅红色三角仅使 (0,0) 变红而其余 15 像素透明黑）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 非零深度斜率多边形偏移绘制（全幅两三角窗深自底边 0.5 线性增至顶边 0.75，每像素深度斜率 1/16，启用 GL_POLYGON_OFFSET_FILL 与 glPolygonOffset(-4,0) 使因子项产生 -0.25 偏移、units=0 无贡献；无偏移时四行均大于清深 0.5 被 LESS 拒绝，偏移后全部低于清零深度并使 16 像素全红，并断言捕获 raster v2 offset enable/factor/units 与深度状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 索引偏移、图元重启、baseVertex、实例化与 divisor 组合绘制（GL_UNSIGNED_BYTE 索引缓冲前置 4 字节毒化前缀 {9,9,9,9} 后为 {0,1,2,0xff,3,4,5}，启用 GL_PRIMITIVE_RESTART_FIXED_INDEX 并以 glDrawElementsInstancedBaseVertex 的 offset 4、7 索引、2 实例、baseVertex=1 绘制；实例 0 由顶点着色器移出屏外，实例 1 配合 normalized UNSIGNED_BYTE vec4 divisor=1 属性输出图案，断言捕获索引视图偏移/格式、重启、baseVertex、实例数与 divisor 等描述符并校验 4×4 像素、API readback、保护区和退役清理）通过共享模型 live 回放。公开 GLES 3.1 双面剔除绘制（启用 GL_CULL_FACE 后调用 glCullFace(GL_FRONT_AND_BACK) 对左右两半 CCW/CW 三角全幅绘制，全部面均被剔除、16 像素保持透明黑，并断言捕获 cull mode FRONT_AND_BACK (3) 与 CCW front；驱动、Gallium 与光栅 RTL 端到端支持 mode 3 编码与全剔除语义）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 D32F 多边形偏移绘制（绑定 GL_DEPTH_COMPONENT32F 深度附件并清除到 0.5，全幅 z=0 三角在 LESS 与深度写下经 glPolygonOffset(0,-1) 以 0.5 处 1 ULP（2^-24）下压至 0x3efffffe 而通过，断言捕获 raster v2 factor=0、units=-1、LESS+深度写、D32F frame format 与 4×4/64 pitch 深度视图、16 像素全红及四行 16 个深度纹素精确为 0x3efffffe）通过共享模型 live 回放、像素、深度与 API readback 校验。公开 GLES 3.1 polygon-offset bypass 四绘制（point、line、无深度附件与 shader `gl_FragDepth` 覆盖均对 2^24 units 正偏移免疫；断言捕获 raster v2 enable=1/factor=0/units=0x4b800000、对应深度状态、D24/无深度 frame 格式、像素模式、API readback、保护区与清理）通过共享模型 live 回放。公开 GLES 3.1 仅模板附件多边形偏移绕过绘制（绑定 RGBA8 颜色缓冲与 S8 仅模板缓冲并清颜色/模板为 0、`GL_EQUAL` 模板测试与 `glPolygonOffset(0,16777216)` 全幅三角；断言捕获 raster v2 enable=1/factor=0/units=0x4b800000、深度关闭/模板启用及前后模板状态、frame depth format=0/stencil format=6、槽 5 S8 4×4/16 pitch 视图及其 52 字节零初始化保护区、颜色初始透明行与全红结果行、API readback 与清理；驱动补充 S8 渲染缓冲 surface 创建与 S8 清除）通过共享模型 live 回放。公开 GLES 2×/4× 多边形偏移绘制（四 RGBA8 附件与 D24S8 清深 0.5/模板 0x5a、禁深度写并启用 `glPolygonOffset(-1,-1)` 的等深全幅三角；独立 oracle 核对 raster v2 enable=1/factor=-1/units=-1、fragment sample mode 与深度状态、逐样本颜色、D24S8 保持不变、等矩形 resolve、API readback、双 GNY2 完成与清理）通过共享模型 live 回放。完整输入组合、其余裁剪与光栅精度仍待验收。[结果与复现](NATIVE_RASTER_CAPABILITIES.md) |
| P25 | Graphics资源极限与stage接口 | 16 attributes、4 draw buffers/attachments、uniform/default/varying/linked blocks、2D/cube2048、array256/3D256等逐项可发现限制、全容量组合、alias/末地址/权限验证 | P14、P17、P19、P39、P40 | 部分验收。双 CU GJP5 的三域原始 Gallium 回放使用 16 属性、每阶段 16 sampler 和 12 UBO、四个多采样附件，均通过 Sv32、图像、保护区和设备退役检查。2048×2048 ASTC 2D、立方纹理、256 层 stencil 数组及 256³ RGBA8 体积纹理通过末端采样、只读权限、图像和退役检查。128 MiB backing 边界通过预检，私有图像句柄保护已合入。三角域 60 个 GS→FS 链接分量、16 个顶点属性与绑定、每阶段 16 sampler 和 12 UBO、四个多采样附件在同一双 CU 绘制中通过回放，99,084 个服务周期完成退役。独立检查验证了 15 个只读别名和各绑定范围。Gallium 的顶点绑定与细分、几何阶段资源查询已通过测试。普通 GLES 在双 CU GSS4 上查询到 16 个顶点属性、4 个绘制缓冲区和 4 个颜色附件。同一笔原始绘制的 16 个绑定、四张 RGBA8 图像读回和设备退役均通过回放。随后通过公开 GLES 验证了 16 个 varying 向量的查询和超限拒绝。16 个顶点绑定、64 个透视插值分量及四张 RGBA8 图像在同一双 CU 回放中通过独立像素检查。公开 GLES 的默认 uniform 验收覆盖顶点和片元各 256 个 vec4，两个阶段分别拒绝 257 个。双 CU GSS4 回放验证了两份独立的 4 KiB 只读快照、通过数组首尾生成的四附件像素和设备退役。桌面 OpenGL 的 UBO 验收覆盖每阶段 12 块、共 24 个 16 KiB 块。双 CU GSS4 回放验证了同一个 GEM 的 24 个范围、只读快照、两阶段动态索引及四附件像素读回。公开 GLES 3.1 组合配置的资源限制查询也已核对（MAX_VERTEX_ATTRIBS 16、MAX_DRAW_BUFFERS/MAX_COLOR_ATTACHMENTS 4、MAX_TEXTURE_SIZE 2048、MAX_ARRAY_TEXTURE_LAYERS 256、MAX_VERTEX_ATTRIB_STRIDE 2048、MAX_UNIFORM_BLOCK_SIZE 16384）。公开 GLES 已验证 GL_EXT_draw_instanced。双 CU GSS4 的非索引和客户端索引绘制均验证了实例编号 0–3、像素读回和设备退役。桌面 OpenGL 的混合尺寸帧缓冲已通过双 CU GSS4 回放，覆盖四个原始行距、4×4 共同区域的像素与外部保护区。公开 GLES 3.1 std140 uniform block 绘制（片元块 `Tint { vec4 value; }` binding=0 上传绿色 tint，片元以 1×1 采样纹理乘块值输出全绿）同样通过 live 回放、像素与 API readback 校验，确认采样路径携带常量缓冲槽 0 的块数据。公开 GLES 3.1 顶点阶段 uniform block 绘制（`Shift { vec4 offset; }` binding=0 提供 offset.x=1.0，顶点着色器将左半矩形右移一个 NDC 单位，右半绿、左半黑）同样通过 live 回放、像素与 API readback 校验，证明顶点阶段的常量缓冲块同样被携带。两个公开 sample draw 的 producer 提交钩子同时断言捕获的 UBO 描述符：仅对应 stage 激活一个 offset 0、16 字节的块，另一 stage 无块，GEM 句柄有效且不与采样纹理别名，并核对原始上传字（两个 preflight 与 live 复验均通过）。公开 GLES 3.1 组合配置的资源限制预检已逐项断言完整可发现界限：顶点与片元各 12 个 uniform block、合计 72 个 block 与绑定、16384 字节块与 64 字节绑定对齐、各 1024 个默认 uniform 分量（256 个 vec4）与 50176 个合计分量、16 个 varying 向量与 64 个分量、顶点/片元/计算纹理单元 16/16/32 与合计 112、计算 12 个块/1024 分量/50176 合计分量/16384 字节共享内存/128 工作组调用与每轴 128 限制/每轴 2147483646 计数、1 个原子缓冲/8 个计数器/32 字节范围、4 个存储块/128 MiB 块上限/256 字节对齐、4 个图像 uniform、2048 渲染缓冲与视口、4 样本及 gather 偏移 −8..7；OES 几何/细分扩展另断言几何与细分控制/评估阶段各 12 块、1024 默认分量、50176 合计分量、16 纹理单元与 64 输入/输出分量，几何输出顶点 256、总输出分量 1024、调用次数 32，以及细分生成级别 64、patch 分量 128、控制总输出 4096。阶段接口预检通过 ES 3.1 program interface API 断言图形与计算程序的 active resource 计数与名称长度、顶点输入/片元输出类型与位置、std140 块成员偏移/步长/行主序/块索引、阶段引用位、默认 uniform 位置、绑定上限拒绝（72 越界）、块数据大小、transform feedback varying 元数据，计算 UBO/SSBO/buffer variable（`ComputeBlock.offset`、`ComputeData.values[0]` offset 0、步长 16），以及五阶段链（顶点/细分控制/细分评估/几何/片元）中细分控制/细分评估/几何块与四阶段默认 uniform 的引用位（`TessControlBlock.tc`、`TessEvalBlock.te`、`GeometryBlock.gb`）。两个预检均在固定 Linux Mesa 22.3.6 共享 producer 的 modeled 保护区会话中通过；未执行 live 绘制。资源限制预检另验证统一缓冲与 shader storage 绑定点的别名、最后一个绑定（71/3）与越界拒绝（72/4）、地址对齐（32/64 与 128/256）与零长度范围拒绝，且失败调用不改变已绑定状态；阶段接口预检另验证非法 interface/pname、越界资源索引、负缓冲长度、零属性数、非法属性、非法位置 interface 及未链接程序的错误返回，均不污染有效查询结果。资源限制预检同时断言 transform feedback 分离分量 4、交织分量 64、分离属性 4、图像单元 192、组合 shader 输出资源 12 与 MAX_ELEMENT_INDEX 4294967295。公开 GLES 3.1 四颜色附件绘制（四个 4×4 RGBA8 渲染缓冲绑定 COLOR_ATTACHMENT0..3 并由 glDrawBuffers 全选，片元写红/绿/蓝/(64,128,192,255) 四路输出）通过共享模型 live 回放、逐附件像素与 API readback 校验。公开 GLES 3.1 四颜色附件 scissor 绘制（四个 RGBA8 附件全选后启用 scissor(1,1,2,2) 全幅绘制，四路颜色仅在中心 2×2 写入、外围保持清除黑色，并断言捕获 scissor 字段）通过共享模型 live 回放、逐附件像素与 API readback 校验。公开 GLES 3.1 加法混合绘制（清除 RGBA8 目标为 (64,32,16,255)，启用 GL_BLEND 与 GL_ONE/GL_ONE 加法方程后全幅绘制 (128,64,32,255)，每像素结果为 (192,96,48,255)，并断言捕获 indexed blend 控制字）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 分离 RGB/Alpha 混合绘制（清除 RGBA8 目标为 (64,32,16,0)，glBlendFuncSeparate(GL_ONE,GL_ONE,GL_ZERO,GL_ONE) 加法方程下全幅绘制 (128,64,32,255)，RGB 结果为 (192,96,48) 而 Alpha 保持 0，并断言捕获 indexed blend 控制字）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 常量颜色混合绘制（清除全黑后设 glBlendColor(0.25,0.5,1.0,1.0)，glBlendFunc(GL_CONSTANT_COLOR,GL_ZERO) 加法方程下全幅绘制白色源，每像素结果为 (64,128,255,255)，并断言捕获 indexed blend 控制字与四个常量字）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 加法混合加颜色掩码绘制（清除 RGBA8 目标为 (64,32,16,255) 后启用 GL_ONE/GL_ONE 加法混合与 glColorMask(TRUE,FALSE,TRUE,FALSE) 并绘制 (128,64,32,255) 全幅源，逐像素结果为 (192,32,48,255)，并断言捕获 blend 控制字与通道掩码 5）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 分离减法 RGB 混合绘制（清除 RGBA8 目标为 (64,32,16,255) 后以 GL_ONE/GL_ONE 与 glBlendEquationSeparate(GL_FUNC_SUBTRACT,GL_FUNC_ADD) 绘制 (192,96,48,255) 全幅源，RGB 减为 (128,64,32) 而 Alpha 加为 255，并断言捕获 blend 方程控制字）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 加法混合加 LESS 深度测试绘制（清色 (64,32,16,255)、清深 0.5，左半 z=0 映射深度 0.5 被 LESS 拒绝保持清色，右半 z=-0.25 映射 0.375 通过并加法混合为 (192,96,48,255)，并断言捕获 blend 与 LESS 深度状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 混合、LESS 深度与 scissor 组合绘制（清色 (64,32,16,255)、清深 0.5，启用 scissor(1,1,2,2)、LESS 深度与 GL_ONE/GL_ONE 加法混合，全幅三角 z=-0.25 映射深度 0.375，仅中心 2×2 交集通过深度并混合为 (192,96,48,255) 外围保持清色，并断言捕获 scissor/blend/深度状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 源 Alpha 混合绘制（清除 RGBA8 目标为不透明蓝 (0,0,255,255)，启用 GL_SRC_ALPHA/GL_ONE_MINUS_SRC_ALPHA 加法方程并全幅绘制不透明红源 (255,0,0,255)，源 Alpha=1 使每像素替换为红色，并断言捕获 blend 控制字 0x0780a8a9）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 反向减法 RGB 混合绘制（清除 RGBA8 目标为 (192,96,48,255)，GL_ONE/GL_ONE 配 glBlendEquationSeparate(GL_FUNC_REVERSE_SUBTRACT,GL_FUNC_ADD) 全幅绘制 (64,32,16,255)，RGB 结果为 (128,64,32) 而 Alpha 加为 255，并断言捕获 blend 方程控制字 0x07842223）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 模板测试绘制（D24S8 附件经两次 scissor 模板清除分别写入左半 1、右半 2，启用 GL_STENCIL_TEST、GL_EQUAL ref=1 与 KEEP 操作后全幅红色三角仅左半通过、右半保持黑色，并断言捕获 stencilEnable 与前后 EQUAL/KEEP 状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 分离 MIN/MAX 混合绘制（清除 RGBA8 目标为 (192,96,48,0)，GL_ONE/GL_ONE 配 glBlendEquationSeparate(GL_MIN,GL_MAX) 全幅绘制 (128,64,32,255)，RGB 取最小为 (128,64,32) 而 Alpha 取最大为 255，并断言捕获 blend 方程控制字 0x07c62223）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 深度与模板组合测试绘制（D24S8 目标深度清除 0.5、左右模板分别为 1/2，启用 LESS 深度与 EQUAL ref=1 模板测试后四列单像素柱中仅同时通过深度与模板的第 0 列变红，其余三列分别因深度失败、模板失败或两者皆失败保持透明黑，并断言捕获 depthEnable/LESS/depthWrite/stencilEnable 与前后 EQUAL/KEEP 状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 加法混合与模板测试组合绘制（D24S8 目标清除 (64,32,16,255) 并经 scissor 模板清除左半 1、右半 2，启用 EQUAL ref=1 模板测试与 GL_ONE/GL_ONE 加法混合后全幅源 (128,64,32,255) 仅左半混合为 (192,96,48,255)、右半保持清色，并断言捕获混合控制字 0x07802223 与模板状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 分离 Alpha 减法混合绘制（清除 RGBA8 目标为 (64,32,16,64)，GL_ONE/GL_ONE 配 glBlendEquationSeparate(GL_FUNC_ADD,GL_FUNC_SUBTRACT) 全幅绘制 (128,64,32,192)，RGB 加法得到 (192,96,48) 而 Alpha 计算 192-64=128，并断言捕获混合方程控制字 0x07902223）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 双面模板状态分离绘制（D24S8 目标左半模板清 1、右半清 0，左侧两枚 CCW 正面三角与右侧两枚 CW 背面三角分别使用正面 EQUAL ref=1/readMask 0xff/writeMask 0x3f/KEEP-INCR-REPLACE 与背面 NEVER ref=0/readMask 0x0f/writeMask 0xc0/ZERO-DECR-INVERT，仅左半正面通过变红、右半背面保持黑色，并断言捕获前后两套完整模板状态元组）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 常量 Alpha 混合绘制（清除目标为黑后设 glBlendColor(0.25,0.5,0.75,0.5)，启用 GL_CONSTANT_ALPHA/GL_ZERO 加法混合全幅绘制 (128,64,32,254)，0.5 常量 Alpha 缩放全部源通道得到 (64,32,16,127)，并断言捕获混合控制字 0x07801a1b 与四个常量字）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 目标颜色因子混合绘制（清除 RGBA8 目标为 (255,255,0,0)，GL_DST_COLOR/GL_ZERO 加法混合下全幅红色源 (255,0,0,255) 按目标颜色缩放得到 (255,0,0,0)，并断言捕获混合控制字 0x07800c0d）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 模板 NOTEQUAL 测试绘制（D24S8 目标经两次 scissor 模板清除分别写入左半 1、右半 2，启用 GL_STENCIL_TEST、GL_NOTEQUAL ref=1 与 KEEP 操作后全幅红色三角仅右半通过、左半保持黑色，并断言捕获 stencilEnable 与前后 NOTEQUAL/KEEP 状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 模板 LESS 测试绘制（D24S8 目标经两次 scissor 模板清除分别写入左半 2、右半 1，启用 GL_STENCIL_TEST、GL_LESS ref=1 与 KEEP 操作后全幅红色三角仅左半满足 1<2 通过、右半保持黑色，并断言捕获 stencilEnable 与前后 LESS/KEEP 状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 模板 GREATER 测试绘制（D24S8 目标经两次 scissor 模板清除分别写入左半 1、右半 2，启用 GL_STENCIL_TEST、GL_GREATER ref=2 与 KEEP 操作后全幅红色三角仅左半满足 2>1 通过、右半保持黑色，并断言捕获 stencilEnable 与前后 GREATER/KEEP 状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 模板 GEQUAL 测试绘制（D24S8 目标经两次 scissor 模板清除分别写入左半 1、右半 2，启用 GL_STENCIL_TEST、GL_GEQUAL ref=1 与 KEEP 操作后全幅红色三角仅左半满足 1>=1 通过、右半保持黑色，并断言捕获 stencilEnable 与前后 GEQUAL/KEEP 状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 模板 LEQUAL 测试绘制（D24S8 目标经两次 scissor 模板清除分别写入左半 1、右半 2，启用 GL_STENCIL_TEST、GL_LEQUAL ref=2 与 KEEP 操作后全幅红色三角仅右半满足 2<=2 通过、左半保持黑色，并断言捕获 stencilEnable 与前后 LEQUAL/KEEP 状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 模板与 scissor 组合绘制（D24S8 目标经两次 scissor 模板清除分别写入左半 1、右半 2，启用 EQUAL ref=1 模板测试并设 glScissor(1,1,2,2) 后，全幅红色三角仅列 x=1 行 1..2 的两个像素同时通过模板与 scissor 变红，并断言捕获 scissor 描述符 (1,1,3,3) 与模板状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 反常量颜色因子混合绘制（清除目标为黑后设 glBlendColor(0.5,0.5,0.5,0.5)，启用 GL_ONE_MINUS_CONSTANT_COLOR/GL_ZERO 加法混合全幅绘制 (128,64,32,254)，补因子 0.5 缩放全部源通道得到 (64,32,16,127)，并断言捕获混合控制字 0x07801819 与四个常量字）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 反常量 Alpha 因子混合绘制（清除目标为黑后设 glBlendColor(0.5,0.5,0.5,0.5)，启用 GL_ONE_MINUS_CONSTANT_ALPHA/GL_ZERO 加法混合全幅绘制 (128,64,32,254)，补因子 0.5 缩放全部源通道得到 (64,32,16,127)，并断言捕获混合控制字 0x07801c1d 与四个常量字）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 源颜色因子混合绘制（清除 RGBA8 目标为不透明红 (255,0,0,255)，启用 GL_ZERO/GL_SRC_COLOR 加法混合后以全幅白 RGB/零 Alpha 源 (255,255,255,0) 作为目标因子缩放目标色，RGB 保持 (255,0,0) 而 Alpha 变为 0，并断言捕获混合控制字 0x07804041）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 反源颜色因子混合绘制（清除 RGBA8 目标为不透明白 (255,255,255,255)，启用 GL_ONE_MINUS_SRC_COLOR/GL_ZERO 加法混合并以全幅源 (255,255,255,0) 作为反源因子缩放，RGB 与 Alpha 均变为 0、输出透明黑 (0,0,0,0)，并断言捕获混合控制字 0x07800607）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 目标 Alpha 因子混合绘制（清除 RGBA8 目标为透明蓝 (0,0,255,0)，启用 GL_DST_ALPHA/GL_ZERO 加法混合并以不透明红源 (255,0,0,255) 乘以目标 Alpha 0，输出透明黑 (0,0,0,0)，并断言捕获混合控制字 0x07801011）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 反目标 Alpha 因子混合绘制（清除 RGBA8 目标为不透明蓝 (0,0,255,255)，启用 GL_ONE_MINUS_DST_ALPHA/GL_ZERO 加法混合并以不透明红源 (255,0,0,255) 乘以 1-目标 Alpha=0，输出透明黑 (0,0,0,0)，并断言捕获混合控制字 0x07801213）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 分数源 Alpha 混合绘制（清除 RGBA8 目标为不透明蓝 (0,0,255,255)，glBlendFuncSeparate(GL_SRC_ALPHA,GL_ZERO,GL_ONE,GL_ZERO) 加法混合全幅源 (255,0,0,128)，RGB 按源 Alpha 128/255 缩放得红 128，Alpha 按 ONE 保持 128，逐像素结果 (128,0,0,128)，并断言捕获混合控制字 0x07800209）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 分离 Alpha 反向减法混合绘制（清除 RGBA8 目标为 (64,32,16,192)，GL_ONE/GL_ONE 配 glBlendEquationSeparate(GL_FUNC_ADD,GL_FUNC_REVERSE_SUBTRACT) 全幅绘制 (128,64,32,64)，RGB 加法得 (192,96,48) 而 Alpha 反向减法 192-64=128，并断言捕获混合方程控制字 0x07a02223）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 反目标颜色因子混合绘制（清除 RGBA8 目标为不透明白 (255,255,255,255)，启用 GL_ONE_MINUS_DST_COLOR/GL_ZERO 加法混合并以不透明红源 (255,0,0,255) 乘以 1-目标颜色 (0,0,0,0)，输出透明黑 (0,0,0,0)，并断言捕获混合控制字 0x07800e0f）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 深度、模板与 scissor 组合绘制（D24S8 目标深度清 0.5、左右模板分别清 1/2，启用 LESS 深度、EQUAL ref=1 模板与 glScissor(0,1,2,2) 后四列中仅 x=0 列同时通过深度与模板，scissor 裁掉其余区域，最终仅 x=0、y=1..2 两像素红而其余透明黑，并断言捕获 scissor 描述符 (0,1,2,3) 与深度/模板状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 源 Alpha 饱和因子混合绘制（清除 RGBA8 目标为不透明蓝 (0,0,255,255)，启用 GL_SRC_ALPHA_SATURATE/GL_ZERO 加法混合：RGB 源因子 min(srcA,1-dstA)=0 而 Alpha 因子为 1，故不透明红源 (255,0,0,255) 输出不透明黑 (0,0,0,255)，并断言捕获混合控制字 0x07801415）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 加法混合与背面剔除组合绘制（清除目标为透明黑，启用 GL_ONE/GL_ONE 加法混合及默认 GL_CULL_FACE+BACK；左半两枚 CCW 正面三角混合不透明红源得 (255,0,0,255)，右半两枚 CW 背面三角被剔除保持透明黑，并断言捕获混合控制字 0x07802223、cull mode BACK 与 CCW front）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 模板回绕与双面独立操作码绘制（D24S8 目标左半模板清 1、右半清 2，仅启用模板测试，正面使用 EQUAL ref=1/readMask 0xff/writeMask 0x3f 与 INCR_WRAP-DECR_WRAP-REPLACE，背面使用 NEVER ref=0/readMask 0x0f/writeMask 0xc0 与 ZERO-INCR-KEEP，全幅红色三角仅左半通过、右半保持透明黑，并断言捕获前后完整模板操作元组）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 加法混合、LESS 深度与 EQUAL 模板组合绘制（D24S8 目标清色 (64,32,16,255)、清深 0.5、左右模板分别清 1/2，四列单像素柱以 z=-0.25 通过 LESS 深度而 z=+0.25 失败，仅同时通过深度与 EQUAL ref=1 模板的第 0 列在 GL_ONE/GL_ONE 加法混合下由 (128,64,32,255) 混合为 (192,96,48,255)，其余三列保持清色，并断言捕获混合控制字 0x07802223 与深度/模板完整状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 全关颜色掩码绘制（清除 RGBA8 目标为不透明蓝 (0,0,255,255) 后启用 GL_ONE/GL_ONE 加法混合、调用 glColorMask(GL_FALSE,GL_FALSE,GL_FALSE,GL_FALSE) 并全幅绘制不透明红源 (255,0,0,255)，掩码全关保持逐像素蓝色不变，断言捕获通道掩码 0 与 Mesa 掩码全关时旁路混合的基线混合状态）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 模板 ALWAYS 比较绘制（D24S8 目标左半模板清 1、右半清 2，仅启用模板测试并调用 glStencilFunc(GL_ALWAYS,0,0xff)、glStencilMask(0xff) 与 KEEP/KEEP/KEEP，全幅红色三角两半均通过、全部 16 像素红，并断言捕获前后 ALWAYS/KEEP 元组 (6,0,0xff,0xff,0,0,0)）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 混合常量钳制绘制（清除 RGBA8 目标透明黑后调用 glBlendColor(-0.25,1.5,-2.0,2.0)，启用 GL_CONSTANT_COLOR/GL_ZERO 加法混合并全幅绘制源 (128,64,32,255)，断言捕获未钳制原始 FP32 常量字 (-0.25,1.5,-2.0,2.0) 与混合控制字 0x07801617，硬件按归一化目标钳制 (0,1,0,1) 得逐像素 (0,64,0,255)）通过共享模型 live 回放、像素与 API readback 校验。公开 GLES 3.1 统一缓冲别名与末绑定绘制（同一 32768 字节原始 GEM 经 glBindBufferRange 映射到 Fragment 的 API binding 0（offset 0）与末绑定 71（offset 16384）两段 16 KiB std140 块，块末字 .w 分别为 1.0/0.5，片元读取两末字输出全幅 (255,128,0,255)；API 校验绑定 72、32/96 未对齐及零长度均触发 GL_INVALID_VALUE 且保留原绑定 0/71，128 对齐未用绑定可用；断言捕获两级活动块槽描述符共享同一原始 GEM、原始上传末字、GUR1 双块映射及两份不同 GUB1 私有视图，并校验像素、API readback、保护区、退役清理）通过共享模型 live 回放。公开 GLES 3.1 全普通资源组合绘制（单次受保护 4×4 绘制同时绑定 16 个 float vec4 顶点属性与 16 个 smooth vec4 varying/64 分量、12 个 Fragment std140 uniform block（同一 768 字节原始 GEM 的 64 字节对齐 16 字节段及 12 份独立私有 GUB1 快照）、256 个默认 vec4/1024 分量（完整 4096 字节快照）、16 个独立 RGBA8 采样纹理视图（sampler2D textures[16] 动态索引，全部捕获，动态选择 unit 15 执行一次 TEX）及四个 RGBA8 MRT 附件，逐附件输出 (208,8,9,10)/(23,24,25,26)/(39,40,41,42)/(40,41,42,42)，断言输入/varying/UBO/默认 uniform/纹理/采样指令/MRT 描述符与全部像素、API readback、保护区和退役清理）通过共享模型 live 回放。公开 GLES 3.1 四附件混合+深度组合绘制（四个 RGBA8 附件+共享 D24S8 深度附件，启用 indexed ONE/ONE 加法混合与绿色通道写掩码、LESS 深度测试与写深度；左半窗口深度 0.375 通过并混合四个附件，右半 0.625 失败保持清除色；断言捕获状态版本、四个 indexed blend 缓冲字 0x06802223、channel mask 13、D24S8 深度视图 4×4/16-pitch/64 字节范围、全部像素与 API readback、保护区与清理）通过共享模型 live 回放。公开 GLES 3.1 四附件混合+深度+scissor 组合绘制（在四个 RGBA8 附件与共享 D24S8 深度附件上叠加 indexed ONE/ONE 加法混合、绿色通道写掩码、LESS 深度测试与写深度以及 glScissor(0,0,1,4)；左半通过深度但仅 column 0 通过 scissor 并混合，column 1–3 保持清除色，右半深度失败；断言捕获 scissor 字、blend 缓冲字 0x06802223、channel mask 13、D24S8 深度视图、全部像素、API readback、保护区与清理）通过共享模型 live 回放。公开 GLES 3.1 四附件独立 indexed blend 组合绘制（四个 RGBA8 附件+共享 D24S8 深度附件；通过 GL_EXT_draw_buffers_indexed 为每个附件独立设置 enable/方程/因子/通道掩码，覆盖 ADD、SUBTRACT、REVERSE_SUBTRACT、关闭混合及掩码 15/13/15/7；左半深度 0.375 通过并得到 (192,96,48,255)/(128,32,48,255)/(48,32,8,255)/(192,128,0,255)，右半 0.625 深度失败保持清除色；断言捕获状态、四个 blend 控制字 0x07800223/0x06822023/0x07842223/0x03800000、frame 通道掩码、D24S8 深度视图、全部像素、API readback、保护区与清理）通过共享模型 live 回放。公开 GLES 3.1 四附件混合+深度+模板组合绘制（四个 RGBA8 附件+共享 D24S8；经 scissor 模板清除左半 1、右半 2，启用 LESS 深度与写深度、EQUAL ref=1 模板、indexed ONE/ONE 加法混合及绿色通道掩码；左半深度 0.375 与模板 1 均通过并混合为 (192,32,48,255)/(64,32,80,255)/(96,32,144,255)/(255,32,16,255)，右半深度 0.625 与模板 2 均失败保持清色；断言捕获状态、四个 blend 缓冲字 0x06802223、channel mask 13、前后模板状态、D24S8 视图、全部像素、API readback、保护区与清理）通过共享模型 live 回放。公开 GLES 3.1 四附件独立 indexed blend+深度+模板组合绘制（四个 RGBA8 附件+共享 D24S8；经 scissor 模板清除左半 1/右半 2，四列 1 像素宽三角对分别写深度 0.375/0.625，仅第 0 列同时通过 LESS 深度与 EQUAL ref=1 模板；逐附件独立混合状态同独立混合绘制（ADD/SUBTRACT/REVERSE_SUBTRACT/关闭）与掩码 15/13/15/7，仅第 0 列得到 (192,96,48,255)/(128,32,48,255)/(48,32,8,255)/(192,128,0,255)，第 1–3 列保持清色；断言捕获状态、blend 缓冲字 0x07800223/0x06822023/0x07842223/0x03800000、前后模板状态、D24S8 视图、全部像素、API readback、保护区与清理）通过共享模型 live 回放。公开 GLES 3.1 双阶段资源组合和独立混合两笔 4×4 绘制通过双 CU GSS6/GJP6 回放。16 个属性、64 个平滑分量和四个 RGBA8 附件同时生效，顶点与片元程序各取 12 个 16 KiB 块末字、默认数组首尾分量和 16 个纹理样本，分别占 502 和 510 字。独立混合叠加裁剪、深度与模板，四个附件全部像素、D24S8、API 读回、保护区、退役与清理均通过。其余普通 GL 渲染状态组合仍待完成；产品级最终验收延后至 P37/P38 仿真速度优化后的最终门槛，不作为本行关闭条件。[普通 GLES 顶点结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-vertex-attributes) · [普通 GLES 四附件结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-draw-buffers-and-color-attachments) · [普通 GLES varying 结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-varying-capacity) · [普通 GLES 默认 uniform 结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-default-uniform-capacity) · [普通 GLES 3.1 资源极限与阶段接口](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-resource-limits-and-stage-interfaces) · [普通 GLES 加法混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-additive-blending) · [普通 GLES 分离混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-separate-rgb-and-alpha-blending) · [普通 GLES 常量混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-constant-colour-blending) · [普通 GLES 混合颜色掩码结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-additive-blending-with-colour-mask) · [普通 GLES 减法混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-separate-subtract-rgb-blending) · [普通 GLES 混合深度结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-additive-blending-with-less-depth-testing) · [普通 GLES 混合深度 scissor 结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-additive-blending-with-less-depth-and-scissor) · [普通 GLES 源 Alpha 混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-source-alpha-blending) · [普通 GLES 反向减法混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-reverse-subtract-rgb-blending) · [普通 GLES 模板测试结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-stencil-test-with-scissored-stencil-clears) · [普通 GLES 分离 MIN/MAX 混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-separate-min-and-max-blending) · [普通 GLES 深度模板组合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-depth-and-stencil-test-combination) · [普通 GLES 混合模板组合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-additive-blending-with-stencil-test) · [普通 GLES 分离 Alpha 减法混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-separate-alpha-subtract-blending) · [普通 GLES 双面模板状态分离结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-two-sided-stencil-state-separation) · [普通 GLES 常量 Alpha 混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-constant-alpha-blending) · [普通 GLES 目标颜色因子混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-destination-colour-blending) · [普通 GLES 模板 NOTEQUAL 结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-stencil-notequal-test) · [普通 GLES 模板 LESS 结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-stencil-less-test) · [普通 GLES 模板 GREATER 结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-stencil-greater-test) · [普通 GLES 模板 GEQUAL 结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-stencil-gequal-test) · [普通 GLES 模板 LEQUAL 结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-stencil-lequal-test) · [普通 GLES 模板 scissor 组合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-stencil-and-scissor-combination) · [普通 GLES 反常量颜色混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-inverse-constant-colour-blending) · [普通 GLES 反常量 Alpha 混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-inverse-constant-alpha-blending) · [普通 GLES 源颜色因子混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-source-colour-blend-factor) · [普通 GLES 反源颜色因子混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-inverse-source-colour-blend-factor) · [普通 GLES 目标 Alpha 因子混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-destination-alpha-blend-factor) · [普通 GLES 反目标 Alpha 因子混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-inverse-destination-alpha-blend-factor) · [普通 GLES 分数源 Alpha 混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-fractional-source-alpha-blending) · [普通 GLES 分离 Alpha 反向减法混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-alpha-reverse-subtract-blending) · [普通 GLES 反目标颜色因子混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-inverse-destination-colour-blend-factor) · [普通 GLES 深度模板 scissor 组合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-depth-stencil-and-scissor-combination) · [普通 GLES 源 Alpha 饱和因子混合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-source-alpha-saturate-blending) · [普通 GLES 混合背面剔除组合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-additive-blending-with-back-face-culling) · [普通 GLES 模板回绕与双面操作码结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-stencil-wrap-and-separate-two-sided-operation-encodings) · [普通 GLES 全关颜色掩码结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-zero-color-mask-draw) · [普通 GLES 模板 ALWAYS 结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-stencil-always-testing) · [普通 GLES 混合常量钳制结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-blend-color-clamping) · [普通 GLES 统一缓冲别名与末绑定结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-uniform-buffer-alias-and-last-binding-draw) · [普通 GLES 全普通资源组合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-full-ordinary-resource-combination-draw) · [普通 GLES 双阶段资源组合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-dual-stage-resource-draws) · [普通 GLES 混合深度模板组合结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-31-additive-blending-with-depth-and-stencil-testing) · [桌面 OpenGL UBO 结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-opengl-uniform-blocks) · [普通 GLES 实例化结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-instanced-draws) · [混合尺寸帧缓冲结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#public-opengl-mixed-size-framebuffers) · [组合结果](MOBILE_GPU_RESOURCE_LIMITS.md#combined-graphics-resources) · [阶段接口与查询](MOBILE_GPU_RESOURCE_LIMITS.md#linked-varyings-and-gallium-resource-queries) · [纹理边界结果与复现](MOBILE_GPU_RESOURCE_LIMITS.md#maximum-sampled-texture-extents) · [#1047](https://github.com/OpenGPGPU/OpenGPU/pull/1047) · [#1049](https://github.com/OpenGPGPU/OpenGPU/pull/1049) · [#1051](https://github.com/OpenGPGPU/OpenGPU/pull/1051) |
| P26 | Shader numeric、flow、helper/derivative 与精确算术 | 真实编译/ISA/validator 的数值、FMA/precise、控制流/终止、helper/discard、derivative、插值/接口语义；独立数值oracle和故障/ordering检查；ISA变化同步独立LLVM仓库 | P05、P14、P17、P39、P40 | 待闭合 |
| P27 | GLES3.0 texture/sampler/mip 全路径 | 原描述符/绑定、维度/layer/mip、wrap/LOD/filter/shadow、格式、size/projective、上传/转移与实际各stage采样；来源、fault和visibility均闭合 | P04、P19、P23 | 待闭合 |
| P28 | Framebuffer状态、copy/transfer 与完整格式覆盖 | typed/float附件、MRT、depth/stencil、mask/dither、MSAA、scissor/clear、缩放/格式/region copies和pixel layout组合；实际结果/尾部/alias/可见性验证 | P06、P20、P21、P27 | 部分验收。公开 OpenGL 在双 CU GSS4 上通过 4× D24S8 双面 stencil、四个 RGBA8 附件和带 scissor 的 resolve。核对了 stencil 与深度清除、前后面掩码、逐样本写回及读回。其余格式、混合和传输组合仍待验收。[结果与复现](SAMPLE_RATE_SHADING.md#public-opengl-two-sided-stencil) |
| P29 | 全资源 robustness、reset 与对象生命周期 | 各owner越界/权限/上下文隔离、原GEM删除/重绑、fault来源、quarantine、reset/cancel/drain及健康复用；不能提前释放活动输入或伪造ACK | P11、P12、P16、P28 | 待闭合 |
| P30 | Visibility/primitive queries 与通用 fence 合同 | 实际query结果、scope/ordering/overflow、completion/fence跨资源/上下文、timeout/error/reset与对象寿命；原API路径及完整host证据 | P11、P29 | 待闭合 |
| P31 | Debug/object API 与 reset/robust 状态交付 | message过滤、标签/group/callback、对象诊断、readn边界与reset cause交付；真实API调用到原driver状态及顺序/溢出/生命周期检查 | P29、P30 | 待补齐 |
| P32 | 编译器/驱动/API 联合入口和真实能力报告 | 原应用/GL/ESSL入口覆盖前述功能，资源/版本/扩展查询只报告已满足的合同；缺callback/lowering/validator接线逐项补齐并用真实调用验收 | P13–P31、P39、P40 | 待闭合 |

各功能 PR 应包含其实际 compiler/driver/API 接线与限定范围测试。P32负责
联合入口和报告的一致性，不是用一个总开关绕过前面未实现或未验证的功能。
本GPU仓库的PR/保护规则不施加到独立LLVM、Yosys或FlashSim仓库。

公开 GLES 3.1 与 3.2 的版本验收使用固定 Mesa 的默认上下文，不设置版本或扩展覆盖。
Mesa 将无附件帧缓冲的层数上限取自屏幕的纹理数组层数，当前数组上限为 256；无附件
采样数则从 `PIPE_FORMAT_NONE` 的 render-target 查询获得。单层 1×、2×、4×
验证见[无附件 visibility 回放](VISIBILITY_QUERIES.md#attachmentless-mesa-draws)。
公开报告需要验证所报层数及采样数组合，包括多层绘制的层选择和越界行为。
另须在默认 API 上验证纹理 gather 的运行时偏移、独立 stencil 纹理和多样本纹理，
并核对版本、扩展及各阶段资源上限。GLES 3.2 还须通过片元 image、SSBO 和原子计数器
的原 API 提交与结果验证，以及 P13–P31 中对应的扩展合同。

双 CU GSS6/GJP6 的联合发现预检中，默认 Mesa 结合图形和计算能力报告 GLES 3.1，并保留顶点和片元各 12 个 uniform blocks。默认图形专用配置报告 GLES 3.0。公开绘制已核对 API 像素读回，公开计算派发已核对原 SSBO 输出。计算结果的 API 读回及完整版本验收仍待完成。
[结果与复现](GALLIUM_COMPUTE.md#default-gles-uniform-blocks-with-compute-discovery)

原 ESSL 3.10 的 `imulExtended` 和 `umulExtended` 已通过双 CU 的普通 Gallium
保护提交和 RGBA32UI 像素核对。默认 GLES 版本验收仍待完成。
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
128 个 SSBO 结果字、保护区和退役清理。原始顶点和片元着色器通过保护提交预检。
[进位借位](GALLIUM_COMPUTE.md#protected-integer-carry-and-borrow) ·
[整数最小值和最大值](GALLIUM_COMPUTE.md#protected-integer-minimum-and-maximum)

原 ESSL 3.10 的有符号 `abs` 和 `sign` 在双 CU 计算派发中核对了 128 个 SSBO 结果字、
保护区和退役清理。原始顶点和片元着色器通过保护提交预检。
[结果与复现](GALLIUM_COMPUTE.md#protected-signed-integer-absolute-value-and-sign)

P31 的默认 Mesa GLES 公开 API 预检已覆盖 `KHR_debug` 的同步 callback、ID 过滤、
debug group 过滤作用域、日志容量及短缓冲区读回。原 Gallium buffer 的标签通过了
读取、截断、清除和删除后拒绝检查。Linux 预检从原 GLES 实例绘制发起受保护提交，
在 ioctl 边界注入 EIO，验证 Gallium 通过 Mesa 发送 API 错误回调，并检查关闭
`GL_DEBUG_OUTPUT` 后的回调计数。桌面 OpenGL 预检已验证有界读取和 Linux DRM 的
逐上下文 reset cause，见[复位与读取边界](CONTEXT_ROBUSTNESS.md)。设备触发复位和
着色器资源级 robustness 仍待验证。用[浮点深度预检](SAMPLE_RATE_SHADING.md#public-opengl-floating-point-depth-attachments)
的 Mesa producer 和 `float-depth.bin` 复现。

```sh
"$OUT/producer/native-gl-vertex" --debug-object-preflight "$OUT/float-depth.bin"
```

默认桌面 OpenGL 的 `glReadnPixelsARB` 预检也已通过。2×2 RGBA8 读回带有行长、
跳行和跳像素设置。51 字节目标被拒绝且保持原样，52 字节目标只写入两个正确的像素行，
行间填充和前后保护区均保持原样。该结果覆盖桌面 ARB 入口的主机读回边界。公开 GLES
robustness 仍按 P31 和 P32 的原有验收条件验证。

```sh
"$OUT/producer/native-gl-vertex" --visibility-preflight "$OUT/float-depth.bin"
```

## 性能、物理与最终验收

P33–P36 的组件/时序性能工作保持各自范围。P37/P38 的六场景 640×480 全帧产品
验收已延后到仿真吞吐优化完成后进行，不作为当前功能 PR 的阻塞目标。

| 编号 | PR 范围 | 验收条件 | 依赖 | 当前状态 / PR |
|---|---|---|---|---|
| P33 | Native texture吞吐与memory ownership资格 | 每cluster长resident conflict-free bilinear RGBA8流达到约定1结果/clock；分别测trilinear、miss、bank conflict、dependent sample与translation/fault，记录实际服务率 | P11、P19、P27 | 已有组件证据，联合验收待执行 |
| P34 | Pixel吞吐、hazard 与attachment locality资格 | 每engine约定4个RGBA8+D24S8 sample updates/clock；blend/depth/stencil模式、same-sample冲突、early/late等价；clear/discard无old读、中间不外写、最终store/resolve正确 | P20、P21、P28 | 已有组件证据，联合验收待执行 |
| P35 | 1→2 CU固定/比例资源 scaling | 同工作、完整CU容量、固定非CU资源的长shader-bound测试；比例资源与真实固定带宽另测，counter解释瓶颈；4CU只作可选扩展 | P26、P33、P34 | 历史结果范围有限，目标联合验收待执行 |
| P36 | 完整host映射时序/面积与匹配频率 | 当前政策下先完成whole-host映射综合，包含I/O约束、SRAM假设、实现阶段、完整配置与源码匹配；按实际达标频率给预算，组件PPA或1GHz假设不可替代最终所需时序证据 | P15–P35、P39/P40的最终合同/实现 | 待执行/闭合 |
| P37 | 六场景2CU VGA60产品资格 | 同一最终host、640×480；六场景完整bin/geometry/render/store/resolve，全部独立图像/sample/guard检查；匹配P36频率/内存假设，逐场满足60FPS预算 | P05–P36、P39、P40 | 延后至仿真吞吐优化后作为最终验收门槛，不作为当前功能 PR 阻塞条件 |
| P38 | H0–H8联合验收与正式覆盖矩阵 | requirement→生产入口→测试→精确factory/source→结果逐项可追溯；功能/容量/故障/ordering/API/rates/六场景/匹配时序全部过关；任一缺项保持未完成 | P01–P37、P39、P40 | 待最终验收；P37/P38 全场景资格延后至仿真吞吐优化后 |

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
