


set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${SCRIPT_DIR}/build"
mkdir -p "${BUILD_DIR}"

# 三个计数 函数里累加，最后汇总
N_OK=0
N_WARN=0
N_FAIL=0

#-----------------------------------------------------------------
# 输出辅助函数
# ok ： 通过
# warn : 不致命，但要知道
# fail : 会挡住后面实验，必须修
# hint : 缩进的补充说明， 缩进让报告有层次
ok()   { printf " [ OK ] %s\n" "$1"; N_OK=$((N_OK + 1)); printf "N_OK = %d\n" "$N_OK"; }
warn() { printf " [WARN] %s\n" "$1"; N_WARN=$((N_WARN + 1)); printf "N_WARN = %d\n" "$N_WARN";}
fail() { printf " [FAIL] %s\n" "$1"; N_FAIL=$((N_FAIL + 1)); printf "N_FAIL = %d\n" "$N_FAIL";}
hint() { printf " 	  -- %s\n" "$1";}

#------------------------------------------------------------------
# check_cmd :检查一个可执行命令是否在 PATH 里
# command -v 是 POSIX 内置命令，比 which 更可靠（不受 alias/函数干扰）
# "$1" 是命令名， "$2" 是失败时的安装建议
#------------------------------------------------------------------
check_cmd() {
	local name="$1" advice="$2"
	if command -v "${name}" >/dev/null 2>$1; then
		ok "命令 ${name}: $("${name}"} --version 2>/dev/null | head -1 || echo '已安装')"
	else
		fail "缺少命令 ${name}"
		hint "安装建议：${advice}"
	fi
}

#------------------------------------------------------------------
#check_pkg : 用 pkg_config 检查一个开发库
# pkg-config --exists 只判断"能不能找到 .pc 文件"
# --modversion 给版本号：--cflags / --libs 给编译参数
# 三者一起打印，看清楚 pkg-config 到底帮我们省了什么
#------------------------------------------------------------------
check_pkg() {
	local pkg="$1" advice="$2"
	if pkg-config --exists "${pkg}"; then
		local ver cflags libs
		ver="$(pkg-config --modversion "${pkg}")"
		cflags="$(pkg-config --cflags "${pkg}")"
		libs="$(pkg-config --libs "${pkg}")"
		ok "库${pkg} 版本${ver}"
		hint "cflags: ${cflags:- (无) }  libs: ${libs}"
	else
		fail "pkg-config 找不到 ${pkg} (说明只装了运行库， 没装 -dev 包)"
		hint "安装建议：${advice}"
	fi
}

#-------------------------------------------------------------------
# checl_header:直接检查头文件是否落盘
#	为什么 pkg-config 查过了还要查头文件 因为.pc文件存在 ！= 头文件存在
#	半安装/被误删的情况很常见，双保险可以省很多排查时间
#-------------------------------------------------------------------
check_header() {
	local hdr="$1"
	if [[ -f "${hdr}" ]]; then
		ok "头文件 ${hdr}"
	else
		fail "头文件确实 ${hdr}"
	fi
}

echo "=============================================================="
echo "案例 02 Mesa3D 学习环境体验"
echo "时间：$(date '+%Y-%m-%d %H:%M:%S')"
echo "系统：$(uname -srm)"
echo "=============================================================="

#===========================第1组：工具链===========================
echo ""
echo "[1/6]基础工具链"
check_cmd "gcc"		"sudo apt install build-essential"
check_cmd "make"	"sudo apt install build-essential"
check_cmd "pkg-config"	"sudo apt install pkg-config"
check_cmd "python3"	"sudo apt install python3"
check_cmd "git"		"sudo apt install git"

if command -v meson >/dev/null 2>&1; then
	ok "命令 meson : $(meson --version)"
else
	warn "缺少 meson（chap15 的 meson构建需要，可用pip3 install meson 补上）"
fi

#===========================第2组：图形开发库======================
echo ""
echo " [2/6] pkg-config 图形库（-dev 包）"
check_pkg "egl"		"sudo apt install libegl1-mesa-dev"
check_pkg "glesv2"	"sudo apt install libgles2-mesa-dev"
check_pkg "gl"		"sudo apt install libgl1-mesa-dev"
check_pkg "x11"		"sudo apt install libx11-dev"
check_pkg "gbm"		"sudo apt install libgbm-dev"
check_pkg "libdrm"	"sudo apt install libdrm-dev"
# epoxy 是可选的 GL 函数加载库
if pkg-config  --exists epoxy; then
	ok "库 epoxy 版本 $(pkg-condig --modversion epoxy)"
else
	warn "缺少可选库 epoxy（可用：sudo apt install libepoxy-dev）"
fi

#==========================第3组：关键头文件=======================
echo ""
echo " [3/6]关键头文件"
check_header "/usr/include/EGL/egl.h"
check_header "/usr/include/EGL/eglext.h"
check_header "/usr/include/GLES2/gl2.h"
check_header "/usr/include/GLES2/gl2ext.h"
check_header "/usr/include/GL/gl.h"
check_header "/usr/include/gbm.h"
check_header "/usr/include/libdrm/drm_fourcc.h"

#=========================第4组：DRM设备节点======================
echo ""
echo " [4/6] 内核 DRM 设备（决定能否走硬件驱动）"
if [[ -d /dev/dri ]]; then
	ok "/dev/dri 目录存在"
	for n in /dev/dri/*; do
		hint "发现设备节点：${n}"
	done
else
	warn "/dev/dri 不存在 ——本机没有可用的GPU设备节点"
	hint "这【不影响】本教程：chap02～14的实验全用surfaceless + llvmpipe"
	hint "chap11 的 GBM/dam-buf 案例内置了无设备时的降级路径，照样能跑通"
fi

#========================第5组：真实演绎 + 运行探测==============
# 这是最硬的一项检查：前面查的是“文件在不在”，这里验证“能不能真的编译并跑起来”
echo ""
echo " [5/6] 最小 EGL 程序：编译 + 链接 + 运行（端到端验证）"
PROBE_SRC="${BUILD_DIR}/dep-check-probe.c"
PROBE_BIN="${BUILD_DIR}/dep-check-probe"

#用heredoc现场生成一个最小C程序
#注意：这是脚本【自己生成】的源码，不依赖任何文件，证明自包含
cat > "${PROBE_SRC}" << 'EOF'
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
int main(void) {
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (d == EGL_NO_DISPLAY) { printf("NO_DISPLAY\n"); return 1;}
	EGLint a = 0, b = 0;
	if(!eglInitialize(d, &a, &b)) {printf("INT_FAILED\n"); return 2;}
	printf("EGL %d.%d | %s | %s\n", a, b, eglQueryString(d, EGL_VENDOR),
						eglQueryString(d, EGL_CLIENT_APIS));
	eglTerminate(d);
	return 0;
}
EOF

if gcc -std=c11 -Wall -Wextra -O0 "${PROBE_SRC}" -o "${PROBE_BIN}" $(pkg-config --cflags --libs egl glesv2) 2>"${BUILD_DIR}/dep-check-gcc.log"; then
	ok "最小 EGL 程序编译 + 链接成功（头文件与库都可用）"
else
	fail "最小 EGL 程序编译失败"
	hint "编译日至：${BUILD_DIR}/dep-check-gcc.log"
fi

if [[ -x "${PROBE_BIN}" ]]; then
	#用timeout防止驱动初始化卡死：显示设置 surfaceless 保证无窗口也能跑
	PROBE_OUT="$(EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 timeout 20 "${PROBE_BIN}" 2>&1)"
	PROBE_RC=$?
	if [[ ${PROBE_RC} -eq 0 ]]; then
		ok "surfaceless EGL初始化成功：${PROBE_OUT}"
	else
		fail "EGL 运行时初始化失败（exit=${PROBE_RC}）:${PROBE_OUT}"
		hint "常见原因：EGL_PLATFORM 设成了x11/wayland但没有对应显示服务"
		hint "修复：EGL_PLATFORM=surfaceless 或干脆 unset EGL_PLATFORM"
	fi
else
	fail "探测程序可执行文件不存在（编译阶段已失败）"
fi

#顺带打印Mesa版本来源，让初学者知道版本号从哪里读出来
echo ""
echo " [6/6] Mesa运行时信息（能读到说明驱动已加载）"
if command -v dpkg >/dev/null 2>&1; then
	MESA_VER="$(dpkg-query -W -f='${Version}' libgl1-mesa-dri 2>/dev/null || true)"
	if [[ -n "${MESA_VER}" ]]; then
		ok "libgl1-mesa-dri 版本：${MESA_VER}"
	else
		warn "读不到 libgl1-mesa-dri 版本（不影响实验）"
	fi
fi
#打印当前会影响 Mesa 的环境变量， 便于复现问题
echo "  当前生效的相关环境变量："
for v in EGL_PLATFORM LIBGL_ALWAYS_SOFTWARE GALLIUM_DEIVER MESA_LOADER_DRIVER_OVERRIDE LP_NUM_THREADS MESA_DEBUG; do
	printf "	%-34s = %s\n" "${v}" "${!v:-(未设置)}"
done

#=================================汇总=========================
echo ""
echo "==========================================================="
printf " 汇总：[ OK ] %d 项 | 【warn】%d 项 | 【FAIL】%d项\n" "${N_OK}" "${N_WARN}" "${N_FAIL}"
echo "========================================================="
if [[ ${N_FAIL} -eq 0 ]]; then
	echo " 环境就绪，可以开始一行一行敲 exercise-chapter02-01-hello-egl.c"
else
	echo " 还有 ${N_FAIL}项阻塞，一次性补齐（Ubuntu/Debian）："
	echo " sudo apt update"
	echo " sudo apt install -y build-essential pkg-config git python3-pip \\"
	echo " 		libegl1-mesa-dev libgles2-mesa-dev libgl1-mesa-dev \\"
	echo "		libgbm-dev libdrm-dev libx11-dev libepoxy-dev mesa-utils"
	echo " 装完重新运行本脚本确认。"
fi
echo ""
echo " 说明：WARN 不等于失败。没有 /dev/dri时 Mesa 会自动用llvmpipe，"
echo "		本教程全部实验都是为了这种无GPU环境设计的。"
echo "==========================================================="

[[ ${N_FAIL} -eq 0 ]] && exit 0 || exit 1



















