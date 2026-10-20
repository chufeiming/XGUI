#!/usr/bin/env bash
# XGUI — 环境探测：显示服务器 / X11 / Wayland 可用性
set -u
echo "DISPLAY=[${DISPLAY:-<unset>}]"
echo "WAYLAND_DISPLAY=[${WAYLAND_DISPLAY:-<unset>}]"
echo "XDG_RUNTIME_DIR=[${XDG_RUNTIME_DIR:-<unset>}]"
if [ -d /mnt/wslg ]; then echo "WSLg: 有 (/mnt/wslg)"; else echo "WSLg: 无"; fi
echo "--- 运行库 ---"
for lib in libX11.so libxkbcommon.so libwayland-client.so libEGL.so; do
  found=$(ls /usr/lib/x86_64-linux-gnu/ 2>/dev/null | grep -c "^${lib}")
  echo "  ${lib}: ${found}"
done
echo "--- 头文件 ---"
for hdr in /usr/include/X11/Xlib.h /usr/include/wayland-client.h /usr/include/xkbcommon/xkbcommon.h; do
  if [ -f "$hdr" ]; then echo "  有 $hdr"; else echo "  无 $hdr"; fi
done
echo "--- 工具 ---"
for tool in cmake ninja g++ pkg-config xvfb-run; do
  if command -v "$tool" >/dev/null 2>&1; then echo "  $tool: $(command -v "$tool")"; else echo "  $tool: 无"; fi
done
