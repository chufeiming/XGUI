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
#    （该 diff 提案已按 README 的探针办法实测通过：configure / build / ctest
#      条目注册 / 判绿 / 判红，全绿可复现。）
# =============================================================================
# 仓库根：**不依赖 CMAKE_SOURCE_DIR**——本目录可能被以不同方式
# （相对路径 / 绝对路径 / 显式 binary_dir）add_subdirectory 引入 ⇒
# 由本目录上溯两级得出仓库根才是稳的。
get_filename_component(XGUI_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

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

# 产物落位：**固定**到 <构建树>/xsnapshot/ ⇒ 门禁脚本（tools/examplesnap_gate.py）
# 按这一路径找产出器，与"本目录被 add_subdirectory 引入时"CMake 的默认落位
# （<构建树>/tools/xsnapshot/）无关 ⇒ 根 CMakeLists.txt 怎么接都能被找到。
set_target_properties(xgui_xsnapshot PROPERTIES
    OUTPUT_NAME xgui_examplesnap
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/xsnapshot"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/xsnapshot"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/xsnapshot"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}/xsnapshot"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_BINARY_DIR}/xsnapshot")

# 白盒例外：渲染桥要读**布局层**的绝对矩形与**控件层**的局部盒
# （两者都是层内私有）——与 gallery 同例（"从内部观察引擎正是验收器的存在
# 意义"；公共头与库目标永远不可见）。
target_include_directories(xgui_xsnapshot PRIVATE
    "${XGUI_SRC_DIR}"
    "${XGUI_REPO_ROOT}"
    "${XGUI_REPO_ROOT}/examples/Support")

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
