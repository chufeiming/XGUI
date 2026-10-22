# =============================================================================
#  XGUI — 示例层像素黄金快照台（xsnapshot）
#
#  它是 26 篇 §1"界面进黄金快照"的产出器：把六个示例的界面离屏渲染成像素，
#  产出**纯文本**基线（不进 Git LFS ⇒ 本机没装 git-lfs 也能入库与比对）。
#
#  ⚠ **必须排在 examples/ 之后**：本台的桥接文件把六个示例的 `Main.cpp`
#    **include 进自己的翻译单元**（复用示例自己的装配代码 ⇒ 快照拍的是示例
#    自己的界面）⇒ 示例的源文件必须先存在。
#
#  ⚠ **本文件尚未被根 CMakeLists.txt 引用**（根 `CMakeLists.txt` 是负责人的
#    路权 ⇒ 只给 diff 提案，见 README 的"接线提案"）。在此之前，门禁脚本用
#    `tools/xsnapshot/build_local.sh` 现场构建产出器（过渡期手段）。
# =============================================================================
add_executable(xgui_xsnapshot
    "${CMAKE_CURRENT_SOURCE_DIR}/Main.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Snapshot.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Sha256.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/apps/AppTextpad.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/apps/AppRibbon.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/apps/AppWordpad.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/apps/AppSheet.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/apps/AppIdeshell.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/apps/AppCodeview.cpp")

target_link_libraries(xgui_xsnapshot PRIVATE xgui_flags)

# 白盒例外：渲染桥要读**布局层**的绝对矩形与**控件层**的局部盒
# （两者都是层内私有）——与 gallery 同例（"从内部观察引擎正是验收器的存在
# 意义"；公共头与库目标永远不可见）。
target_include_directories(xgui_xsnapshot PRIVATE
    "${XGUI_SRC_DIR}"
    "${CMAKE_SOURCE_DIR}"
    "${CMAKE_SOURCE_DIR}/examples/Support")

foreach(_lvl Core Platform Draw Text Render Input Layout Widget)
    if(TARGET xgui_${_lvl})
        target_link_libraries(xgui_xsnapshot PRIVATE xgui_${_lvl})
    endif()
endforeach()

# Component（功能区 / 命令面板 / 属性表 / 代码编辑器）——示例的装配代码要用。
if(TARGET xgui_component)
    target_link_libraries(xgui_xsnapshot PRIVATE xgui_component)
endif()

# 支撑层（examples/Support：文件读写 / 文本存储）——示例的 Main.cpp 会用到。
if(TARGET xgui_support)
    target_link_libraries(xgui_xsnapshot PRIVATE xgui_support)
else()
    message(FATAL_ERROR "xsnapshot 需要 xgui_support（examples/Support）")
endif()
