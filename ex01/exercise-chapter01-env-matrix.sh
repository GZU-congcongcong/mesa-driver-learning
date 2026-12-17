




# 用到未定义变量就报错，尽早发现拼写错误
# 不用set -e是因为允许出现个别组合失败，让脚本继续跑完
set -u

#------------------------------------------------------------------
# 1、定位脚本自身所在目录
# ${BASH_SOURCE[0]} 是脚本路径， dirname取目录，cd + pwd取得绝对路径
#-------------------------------------------------------------------
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${SCRIPT_DIR}/build"			#编译产物统一放这里
SRC="${SCRIPT_DIR}/exercise-chapter01.c"	#依赖的探测程序源码
BIN="${BUILD_DIR}/ex01-01"			#探测程序可执行文件

echo "=============================================================="
echo "案例 1-02 ： 环境变量 -> Mesa后端  对比矩阵"
echo "工作目录：${SCRIPT_DIR}"
echo "=============================================================="

#-------------------------------------------------------------------
# 2、确保产物目录存在
#mkdir -p 在目录已存在时不会报错 ， 脚本可重复运行
#-------------------------------------------------------------------
mkdir -p "${BUILD_DIR}"

#-------------------------------------------------------------------
#3、 自包含编译 -- 没有二进制就自己编译一个
# -x 判断文件是否可执行
# pkg-config 自动给出 EGL/GLESv2的头文件路径与 -l参数，不要手写 -lEGL
#-------------------------------------------------------------------
if [[ ! -x "${BIN}" ]]; then
	echo "[准备] 未找到 ${BIN}, 现在自动编译案例 1-01..."
	if ! gcc -std=c11 -Wall -Wextra -O0 -g "${SRC}" -o "${BIN}" $(pkg-config --cflags --libs egl glesv2); then
		echo "X 编译失败。请先安装：sudo apt install libegl1-mesa-dev libgles2-mesa-dev pkg-config"
		exit 1
	fi
	echo "[准备] 编译成功：${BIN}"
else
	echo "[准备] 复用已编译的${BIN}"
fi

#------------------------------------------------------------------
# 4、定义实验矩阵。
# 用两个平行数据：LABELS存字面意思，ENVS存要传给env的赋值串
# 每个赋值串是空格分隔的 KEY=VALUE， 后面会用 ${...}展开成多个参数
#------------------------------------------------------------------
LABELS=(
	"1 完全默认（不设任何变量）"
	"2 EGL_PLATFORM=surfaceless"
	"3 surfaceless + 强制软件渲染"
	"4 显示指定 llvmpipe"
	"5 显示制定 softpipe(可能不支持)"
	"6 GALLIUM_DRIVER=llvmpipe"
	"7 llvmpipe 单线程"
	"8 显示制定softpipe + 强制软件渲染"
	"9 显示制定softpipe（不强制软件渲染）"
)

ENVS=(
	""
	"EGL_PLATFORM=surfaceless"
	"LIBGL_ALWAYS_SOFTWARE=1"
	"LIBGL_ALWAYS_SOFTWARE=1 MESA_LOADER_DRIVER_OVERRIDE=llvmpipe"
	"LIBGL_ALWAYS_SOFTWARE=1 MESA_LOADER_DRIVER_OVERRIDE=softpipe"
	"GALLIUM_DRIVER=llvmpipe"
	"LIBGL_ALWAYS_SOFTWARE=1 LP_NUM_THREADS=1"
	"LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=softpipe"
	"GALLIUM_DRIVER=softpipe"
)

#-------------------------------------------------------------------
# 5、定义“跑一组实验”的函数
# 参数 $1 = 变量赋值串
# 输出：把关键字段写进全局变量 R_RENDERER / R_VERSION / R_STATUS
# 先拿到所有字段再统一格式化输出
#-------------------------------------------------------------------
run_one() {
	local assigns="$1"	#local避免污染全局；$1是传入的赋值串
	local logfile		#本组实验的日志，留在build/
	logfile="${BUILD_DIR}/env-matrix-last.log"

	# env -u: 从当前环境里【删除】这些变量，保证上一组的设置不会泄漏到下一组
	# 如果不清，实验3设置的LIBGL_ALWAYS_SOFTWARE会残留到实验5，导致结论完全错误
	# timeout 20：驱动初始化万一卡住，20秒后强杀，不让整个脚本挂住
	timeout 20 env -u EGL_PLATFORM \
			-u LIBGL_ALWAYS_DRIVER \
			-u GALLIUM_DRIVER \
			-u MESA_LOADER_DRUVER_OVERRIDE \
			-u LP_NUM_THREADS \
			-u MESA_DEBUG \
			${assigns} \
			"${BIN}" > "${logfile}" 2>&1
	local exit_code=$?		#立刻保存退出码，$? 会被下一条命令覆盖

	# 从日志里抽 GL_RENDERER 那一行
	# grep -ml 只取第一条匹配：sed去掉"	GL_RENDERER	="前缀
	# 用 || true 保证grep 没匹配到时不会因为set -e之外的原因中断
	R_RENDERER="$(grep -m1 '^  GL_RENDERER' "${logfile}" 2>/dev/null | sed 's/^.*= //' || true)"
	R_VERSION="$(grep -m1 '^  GL_VERSION' "${logfile}" 2>/dev/null | sed 's/^.*= //' || true)"

	#判定和层共：退出码为0且日志含“探测完成”
	if [[ ${exit_code} -eq 0 ]] && grep -q '探测完成' "${logfile}" 2>/dev/null; then
		R_STATUS="OK"
	else
		R_STATUS="失败(exit=${exit_code})"

		#失败时把eglInitialize的错误行也带出来，方便定位
		local errline
		errline="$(grep -m1 '失败' "${logfile}" 2>/dev/null || true)"
		[[ -n "${errline}" ]] && R_RENDERER="${R_RENDERER:-}${errline}"
	fi
	[[ -z "${R_RENDERER}" ]] && R_RENDERER="(驱动未返回)"
	[[ -z "${R_VERSION}" ]] && R_VERSION="(无)"
}


# 6、打印表头， 然后循环跑完实验
printf "\n"
printf "%-38s | %-8s | %s\n" "实验组合" "结束" "GL_RENDERER"
printf "%s-+-%s-+-%s\n" "--------------------------------------" "--------" "--------------------------------------------------"

for i in "${!LABELS[@]}"; do
	run_one "${ENVS[$i]}"
	printf "%-38s | %-8s | %.52s\n" "${LABELS[$i]}" "${R_STATUS}" "${R_RENDERER}"
done

#----------------------------------------------------------------------------
# 7、结论与引导
#----------------------------------------------------------------------------
printf "\n"
echo "---------------------------------------------------------------------"
echo "怎么读这张表（chapter-1）"
echo "---------------------------------------------------------------------"
echo "1) 只要GL_RENDERER出现 llvmpipe / softpipe,就说明像素是CPU算出来的"
echo "	  整条链路没有走到内核DRM硬件驱动"
echo "2) EGL_PLATFORM 决定EGL 这一层跟谁对接（窗口系统/无窗口/设备）"
echo "	 surfaceless表示不需要任何窗口系统荣， 是headless渲染的基础"
echo "3) LIBGL_ALWAYS_SOFTWARE / GALLIUM_DRIVER / MESA_LOADER_DRIVER_OVERRIDE"
echo "	 作用层级不同、优先层级也不同，越靠后越底层"
echo "4) 某一行显示失败不一定是写错了：Mesa会按当前安装的驱动集合作选择"
echo "	 指定一个没编译近来的驱动名就会初始化失败"
echo "5) 第1行（默认）通常在服务器上会失败：没有DISPLAY时EGL默认平台"
echo "   会尝试连接X11， 于是eglInitialize返回0x3001（EGL_NOT_INITIALIZED)"
echo "6) 第5行制定softpipe仍显示llvmpipe，不是写错：驱动覆盖变量"
echo "	 只在对应的加载路径上生效，有些后端会忽略它或会退到默认驱动"
echo "   也就是【变量设置了也不一定生效】"
echo "7) 完整日志保留在：${BUILD_DRI}/env-matrix-last.log"
echo "---------------------------------end---------------------------------"




















































