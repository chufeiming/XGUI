# 示例层像素黄金快照台（Example Pixel Snapshot / xsnapshot）

> **归属**：② 引擎配套工具（`tools/`）——26 篇 §0 的判据：
> 输入 = **引擎 + 示例界面**的状态，输出 = **像素级回归资产**。
> 它检验的是"引擎把示例画对了没有"，不展示"引擎好不好用"。
>
> **它兑现的是 26 篇 §1 的"界面进黄金快照"**：此前公共面没有"控件树 → 像素"
> 的入口（只有层内白盒的 `XgWidgetCore_PaintTree`）⇒ 示例层无法产出像素级
> 快照 ⇒ E5 的 6 项验收只能"部分通过"。
> 公共面补上 `XgWidget_PaintTree`（`include/XGUI/Widget/Widget.h:397`）之后，
> **本台是它的第一个真实使用者**。

## 对标

对标 Skia `gm` / Chromium `torture` / Qt `QWidget::grab()` 的**回归侧**：
把界面渲染成像素，与入库基线逐像素比对。

## 输入

- 六个示例的界面（textpad / ribbon / wordpad / sheet / ideshell / codeview），
  由**示例自己的装配代码**产出（`BuildSnapshotUi()`）；
- 宿主样式表（应用层，优先级 100）——样式是**宿主**的职责。

## 输出

- `tests/Golden/examples/<app>.snap`：**纯文本**基线（逐像素 sha256 + 尺寸 +
  64×64 块的内容像素统计 + 逐控件记录 + 跳过项及原因）。

## 压到的子系统

L0 句柄表 · L2 绘制 · L4 渲染（CPU 光栅）· L6 布局 · L7 控件/样式

---

## 现状（2026-10-22：可常驻门禁的像素级黄金快照已落地）

### 为什么基线是**文本**而不是 PNG

`.gitattributes` 把 `*.png` 交给 Git LFS，而**本机没装 git-lfs** ⇒
`tests/Golden/drawbench.png` 在本机是 **132 字节的 LFS 指针** ⇒
`tools/golden.py` 的门禁在本机**恒 SKIPPED（rc=77）** ⇒ "门禁在跑"是假的。

⇒ 本台的基线落成**纯文本**（`.snap`）：

| 维度 | PNG 基线 | 本台的文本基线 |
|---|---|---|
| 入库 | 需要 git-lfs（本机提交会失败） | **纯文本 ⇒ 直接入库** |
| 比对 | 逐像素 + 容差分档 | 逐像素 sha256 + 尺寸 + 分块统计 |
| 可评审 | 看图（要工具） | **直接 diff**（文本） |
| 门禁 | 本机恒 SKIPPED | **本机真能判红** |

⚠ **代价（如实记账）**：文本基线存的是**哈希**而不是像素 ⇒ 门禁能告诉你
"哪个示例、哪个控件、哪一块变了"，但**不能**告诉你"差了几个像素、差在哪个
通道"。若将来需要"像素级差分报告"，两条路：① 把 PNG 编码器也接上（需
git-lfs，或把 PNG 编码结果再转成 base64 存进文本——体积大 33%）；② 维持哈希
+ 关键区域统计（当前口径）。**本台选了后者**，因为它的判据强度（任一像素变化
⇒ 哈希必变）对**回归检测**已经足够，而"差了几个像素"对**定位**的价值有限。

### 渲染桥：画布由**引擎自己合成**，逐控件记录仍"一格一块"

引擎此前"把控件按控件原点平移"的渲染桥**尚未落地**（与 `tools/gallery/README.md`
记录的同一条缺口）⇒ 本台当时只能"逐格手工合成"：

1. 逐控件取**绝对矩形**（布局层的几何；`placeFlex` 用父矩形原点作主轴起点
   ⇒ 逐层累加后是窗口坐标）；
2. 把该控件的 bounds 置成**局部盒**（0,0,w,h），把它的**后代**置成**空盒**
   （0,0,0,0）——所有控件的默认绘制器都以"未完成布局"为由跳过 ⇒ 这一格只含
   该控件自己的内容；
3. 把这一格合成到总画布的**绝对位置**（父先子后 ⇒ z 序正确；裁剪 = 祖先交集）。

**引擎侧补上"树的空间合成"之后（E8 批次 1），本台改为**：

1. 把控件树的 bounds 置成**父坐标系**下的矩形（布局层给的是绝对矩形 ⇒ 减去
   父的绝对原点）⇒ 引擎按"父累计偏移 + 子 bounds 原点"把整棵树摆到正确的
   绝对位置 ⇒ **画布 = 引擎的真实输出**（不再由本台替引擎干活）；
2. **逐控件记录**仍按"一格一块"渲染（后代置空 ⇒ 这一格只含该控件自己的内容）
   ⇒ 门禁能把差异**定位到具体控件**（这一层是本台的定位能力，与画布怎么
   合成无关）。

⇒ 结果既是一张**按真实几何摆放**的界面图，又**不再遮蔽**引擎的空间合成
（此前"逐格手工合成"等于替引擎摆位 ⇒ 引擎把子控件画歪了，像素门禁也**看不见**）。

⚠ **副作用（已核对）**：逐控件记录的像素/命令数**不变**（那一格里 bounds 的
原点恒为 0 ⇒ 局部盒与旧口径一致）⇒ 六个 `.snap` 基线**逐字节不变**。

### 判据

| 项 | 口径 |
|---|---|
| 比对范围 | 画布**全部像素**（RGBA8，预乘 alpha）的 sha256 |
| 逐控件 | 每个控件"自己那一块"的 sha256 + 尺寸 + 矩形 + 绘制命令数 + 内容像素数 |
| 关键区域统计 | 64×64 块的非透明像素数（块内哪一块变了 ⇒ 差异被定位到 64×64） |
| 容差 | **±0（逐位相同）**——渲染是确定性的（同一输入两次光栅产出逐位相同） |
| 跳过项 | 无几何 / 矩形退化的控件**逐条列出并带原因**（不静默放过） |
| 失败信息 | 哪个示例、哪一行变了（哈希 / 尺寸 / 内容像素数 / 命令数 / 矩形 / 跳过项） |

### 用法

```bash
# 产出当前渲染（六个示例各一个 .snap）
./build/<dir>/xsnapshot/xgui_examplesnap --out-dir=<目录>

# 门禁（判红返回 1；基线缺失返回 77 = SKIPPED）
python3 tools/examplesnap_gate.py --check --build-dir=build/<dir>

# 录基线 / 只报告
python3 tools/examplesnap_gate.py --record --build-dir=build/<dir>
python3 tools/examplesnap_gate.py --report --build-dir=build/<dir>

# 负例验证：人为改动一个像素 ⇒ 门禁必须判红
python3 tools/examplesnap_gate.py --check --build-dir=build/<dir> --fault=textpad:100,10

# 门禁自验证（正例绿 / 负例红 / 三次逐字节一致）
bash tools/xsnapshot/verify_gate.sh build/<dir>
```

### 接线提案（**根 `CMakeLists.txt` 是负责人的路权 ⇒ 本台只给提案，不自行提交**）

```diff
--- a/CMakeLists.txt
+++ b/CMakeLists.txt
@@ -357,6 +357,15 @@
         add_subdirectory("${XGUI_TOOLS_DIR}/${_b2tool}")
     endif()
 endforeach()
+
+# 示例层像素黄金快照台（xsnapshot）：E5 示例的"界面进黄金快照"的产出器。
+#  ⚠ 它**把六个示例的 Main.cpp include 进自己的翻译单元**⇒ 必须排在
+#    examples/ 之后（示例的装配代码要先存在）。
+#  ⚠ 本目录已用 RUNTIME_OUTPUT_DIRECTORY 把产物固定到 <构建树>/xsnapshot/
+#    ⇒ 下面的门禁条目按这一路径找产出器。
+if(EXISTS "${XGUI_TOOLS_DIR}/xsnapshot/CMakeLists.txt")
+    add_subdirectory("${XGUI_TOOLS_DIR}/xsnapshot")
+endif()
@@ -418,6 +427,18 @@
                  COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/golden.py" --check
                  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
     endif()
+
+    # 示例层像素黄金快照门禁：必须显式传 --check（三模式互斥）。
+    # 产出器路径 = <构建树>/xsnapshot/xgui_examplesnap（由 tools/xsnapshot/CMakeLists.txt
+    # 的 RUNTIME_OUTPUT_DIRECTORY 固定）⇒ 无需额外参数。
+    # SKIP_RETURN_CODE 77 由下方"所有门禁测试统一声明 SKIP 语义"的循环自动带上
+    # （本名匹配 ^xgui_(gate|abi|support)）。
+    if(EXISTS "${XGUI_TOOLS_DIR}/examplesnap_gate.py")
+        add_test(NAME xgui_gate_examplesnap
+                 COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/examplesnap_gate.py"
+                         --check --build-dir=${CMAKE_BINARY_DIR}
+                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
+    endif()
```

**这份 diff 已实测**（**不动真仓库**的前提下）：探针把顶层目录用符号链接指回真
仓库（include/src/tests/examples/tools/txt/docs），只把根 `CMakeLists.txt`
**复制一份**并打上上面两处补丁 ⇒ 在独立构建树里跑完整条链：

| 环节 | 实测结果 |
|---|---|
| `cmake -S <探针源> -B <探针构建树> -G Ninja` | Configuring done / Generating done |
| `cmake --build <树> --target xgui_xsnapshot` | 产物落在 `<构建树>/xsnapshot/xgui_examplesnap` |
| `ctest -R xgui_gate_examplesnap`（干净基线） | **Passed** |
| 把基线**副本**里一个哈希字符改掉后再跑同一条 ctest | **Failed**（报"画布 hash 03415d…→3415d…"） |
| 该测试的 `SKIP_RETURN_CODE` | **77**（根 CMakeLists.txt 末尾"所有门禁测试统一声明 SKIP 语义"的循环自动带上：本名匹配 `^xgui_(gate\|abi\|support)`） |

⚠ **产出器落位**：本目录用 `RUNTIME_OUTPUT_DIRECTORY` 把产物**固定**到
`<构建树>/xsnapshot/`（目标名 `xgui_xsnapshot`，**输出名** `xgui_examplesnap`）
⇒ 门禁脚本按这一路径找它。即便有人用别的方式接（CMake 对"绝对路径
add_subdirectory"的默认落位是 `<构建树>/tools/xsnapshot/`），门禁也认
（两种候选路径都试）⇒ 接线方式与门禁之间不耦合。

### 已知缺口（实测，非猜测）

1. **控件不画文字**：L3 文本层已落地，但**各控件的默认绘制器尚未发出字形命令**
   ⇒ 快照里没有文字（与 `tools/gallery/README.md` 记录的同一条缺口）。
   ⇒ 快照当前覆盖的是**几何与外观**，不是**排版结果**。
2. **分割器的面板没有几何**：`Splitter` 的面板矩形由它自己的算法给出
   （`XgSplitter_AddPane` 的期望宽度），而该矩形**没有写进控件层** ⇒
   ideshell 的树 / 标签页 / 错误列表当前**不参与快照**（快照里逐条列出，
   带原因）。**这是引擎侧缺口，已如实记账**（不拿"另一套布局"冒充）。
3. **表格的行/单元格不是控件树的一部分**：sheet 的 116 个内部项没有几何 ⇒
   不参与快照（逐条列出，带原因）。
4. **示例尚未自己装宿主样式**：本台以宿主身份装样式表 ⇒ 快照记录的是
   "引擎默认样式 + 本台宿主底色"下的外观；示例一旦自己装样式 ⇒ 快照变化 ⇒
   门禁判红 ⇒ **这正是回归网该干的事**。

### 与其它门禁的关系

- `tools/golden.py`（PNG 基线）：**本机恒 SKIPPED**（LFS 指针）⇒ 本台是
  **本机真能跑**的那条像素级门禁；两者互补（一个比图、一个比哈希）。
- `tests/Unit/Examples/TestExampleBoundary.cpp`：断言示例层"只组装、不造控件"
  ⇒ 本台的桥接文件在 `tools/` 下，**不在** `examples/` ⇒ 不触发该门禁；
  且本台**只调用公共 API**（`XgWidget_PaintTree` 等），不碰绘制命令内部。

*设计见 `txt/XGUI/26_示例工程设计.md`（§1 作用、§6 工程义务、§8 E5）；
本工具的实现见 `tools/xsnapshot/`。*
