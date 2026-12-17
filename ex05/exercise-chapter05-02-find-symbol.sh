

# ====================================================================================
# 案例 5-02：符号定位器 —— 给一个函数名，告诉你属于 Mesa 的哪一层
# ====================================================================================


# 【目的】
#    读一套百万级别的源码，最实用的就是“顺着符号找到它所在的层”
#    比如看到 pipe_context、nir_shader、eglDisplay、gbm_bo 这些名字，
#    应该要反应过来：它在 Gallium？编辑其？EGL？还是内核接缝？

#  — 有 Mesa 源码树就扫源码树；没有就扫本教程的 exersises 目录

# 【运行】
#    bash exercise-chapter05-02-find-symbol.sh			# 默认查 pipe_context
#    bash exercise-chapter05-02-find-symbol.sh nir_shader
#    bash exercise-chapter05-02-find-symbol.sh eglMakeCurrent /path/to/mesa
#    bash exercise-chapter05-02-find-symbol.sh --help
#    MESA_SRC=/path/to/mesa bash exercise-chapter05-02-find-symbol.sh gbm_bo
#
# 【涉及知识点】
#   1. gerp -rn --include 精确限定文件类型 避免扫二进制
#   2. case 模式匹配做“路径 -> 架构层”分类
#   3. Bash 关联数组做分组计数
#   4. 从 grep 输出的“路径：行号：内容” 里用参数扩展切出三段
#   5. “定义” 与 “调用” 的 grep 模式差异（^struct / ^typedef / ^static）
#
# 【预期输出（本机无 Mesa 源码树时）】
#    明确提示“当前扫名范围 = 本教程 exercise 目录”；
#    打印若干形如 “路径 | 行号 | 分类 | 内容” 的匹配行；
#    按架构层分组计数（如 “Gallium3D 核心 / NIR 编译器 / EGL WSI”）;
#    最后打印“附加：只招定义/声明”的对比结果与读源码套路总结
# =====================================================================================

set -u

# ------------------------------------------------------------------------------------
# 用法说明：初学者常忘参数，给一个清晰的 help
# ------------------------------------------------------------------------------------
usage() {
	cat <<'EOF'
用法： bash exercise-chapter05-02-find-symbol.sh [符号名] [源码根目录]

  符号名	默认  pipe_context (Gallium3D 的核心对象)
  源码根目录    默认按 MESA_SRC 环境变量；未设置则扫描本教程 exercise 目录

示例：
  bash exercise-chapter05-02-find-symbol.sh nir_shader
  bash exercise-chapter05-02-find-symbol.sh eglMakeCurrent /path/to/mesa
  MESA_SRC=/path/to/mesa bash exercise-chapter05-02-find-symbol.sh gbm-bo
EOF
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
	usage
	exit 0
fi

SYM="${1:-pipe_context}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# -----------------------------------------------------------------------------
# 决定扫描范围：命令行第 2 参数 > MESA_SRC > 本教程目录
# ${VAR:-默认值} 是 Bash 的“未设置或为空则取默认”，配合 set -u 也不会报错。
# -----------------------------------------------------------------------------
if [[ $# -ge 2 ]]; then
	ROOT="$2"
	SCOPE="命令行指定的目录"
elif [[ -n "${MESA_SRC:-}" ]]; then
	ROOT="${MESA_SRC}"
	SCOPE="MESA_SRC 环境变量"
else
	ROOT="${SCRIPT_DIR}"
	SCOPE="本教程 exercise 目录（未配置 Mesa 源码树）"
fi

echo "============================================================================"
echo " 案例 5-02：Mesa 符号定位器"
echo " 符号：${SYM}"
echo " 范围：${ROOT}"
echo " 来源：${SCOPE}"
echo "============================================================================"

if [[ ! -d "${ROOT}" ]]; then
	echo "x 目录不存在：${ROOT}"
	echo " 提示：把真实 Mesa 源码路径作为第 2 个参数，或设置 MESA_SRC"
	exit 1
fi

# --------------------------------------------------------------------------------
# classify : 把一条 “路径：行号：内容” 里的路径映射到架构层
# 参数 $1 = 文件路径；用 case 做前缀/子串匹配，顺序很重要；
#    更具体的规则要放在更通用的规则前面
# --------------------------------------------------------------------------------
classify() {
	local p="$1"
	case "${p}" in
		*/src/compiler/*|*/compiler/nir/*|*/nir/*)
			echo "NIR / 编译器（chap08）";;
		*/src/gallium/drivers/*|*/gallium/drivers/*)
			echo "Gallium 驱动后端（chap09/10）";;
		*/src/gallium/winsys/*|*/gallium/winsys/*)
			echo "Gallium winsys / DRM 接缝（chap11）";;
		*/src/gallium/*|*/gallium/*)
			echo "Gallium3D 核心（chap07）";;
		*/src/mesa/state_tracker/*|*/state_tracker/*)
			echo "状态跟踪器 st（chap07）";;
		*/src/mesa/*|*/mesa/main/*)
			echo "经典 GL 状态机（chap03）";;
		*/src/egl/*|*/egl/*)
			echo "EGL / WSI（chap04）";;
		*/src/gbm/*|*/gbm/*)
			echo "GBM（chap11）";;
		*/src/loader/*|*/loader/*|*/src/mapi/*|*/mapi/*)
			echo "加载器 / 分发表（chap01/06）";;
		*/src/util/*|*/util/*)
			echo "通用工具 util";;
		*/src/vulkan/*|*/vulkan/*)
			echo "Vulkan（本教程不涉及）";;
		*/exercise/*|*/chapter*.md)
			echo "本教程案例 / 讲义";;
		*)
			echo "其它 / 未分类";;
	esac
}

# ------------------------------------------------------------------------
# 执行搜索
# -r 递归：-n 带行号；-I 忽略二进制（等价 --binary-files=without-match）
# --include 只扫源码/文档类文件，速度快且不会被 .so 干扰
# -- "$SYM" 里的 -- 表示"后面不再有选项"，防止符号名以 - 开头被当参数
# head - 60 限制输出量，避免真实 Mesa 源码树里刷出上万行
# -----------------------------------------------------------------------
TMP="${TMPDIR:-/tmp}/mesa-find-symbol.$$.txt"
grep -rnI --include='*.c' --include='*.h' --include='*.cc' \
	  --include='*.cpp' --include='*.py' --include='*.md' \
	  --include='*.build' --include='*.meson' \
	  -- "${SYM}" "${ROOT}" 2>/dev/null | head -60 > "${TMP}"
# 用 trap 保证脚本退出时删除临时文件（哪怕被ctrl-c 终端）
trap 'rm -f "${TMP}"' EXIT

TOTAL=$(wc -l < "${TMP}" | tr -d ' ')
echo ""
echo "共找到 ${TOTAL} 条匹配（最多显示 60 条）"

if [[ "${TOTAL}" -eq 0 ]]; then
	echo ""
	echo "没有匹配，可能原因："
	echo "  1) 当前扫描的是本教程目录，而不是 Mesa 源码树"
	echo "     -> 试试： bash $0 ${SYM} /path/to/mesa"
	echo "  2) 符号名拼写不对（Mesa 里很多名字带前缀，如 st_context、nir_shader）"
	echo "  3) 大小写：grep 默认区分大小写，需要时用 grep -i"
	echo ""
	echo "建议在真实 Mesa 源码树里试这些符号（对应各章）："
	printf "  %-24s %s\n" "eglMakerCurrent"		"chap04 EGL/WSI"
	printf "  %-24s %s\n" "pipe_context"		"chap07 Gallium3D"
	printf "  %-24s %s\n" "nir_shader"		"chap08 NIR"
	printf "  %-24s %s\n" "llvmpipe_create_screen"	"chap09 软件渲染"
	printf "  %-24s %s\n" "gbm_bo_get_fd"		"chap11 GBM/dma-buf"
	printf "  %-24s %s\n" "drmModeAtomicCommit"	"内核侧 DRM/KMS"
	exit 0
fi

# ----------------------------------------------------------------------
# 分组打印：关联数组计数 + 逐条输出
#   Bash 4 + 支持 declare -A；Ubuntu 24.04 自带 bash 5，没问题。
# ----------------------------------------------------------------------
declare -A LAYER_COUNT
echo ""
printf "%-38s | %-6s | %s\n" "所在层" "行号" "位置 / 内容"
printf "%s-+-%s-+-%s\n" "----------------------------------" "------" "----------------------------------"

while IFS= read -r line; do
	# grep -rn 输出格式是 "路径：行号：内容"
	# 用 Bash 参数扩展切三段：
        #    ${line%%:*}  从右往左删掉最长匹配 -> 第一个冒号前 = 路径
	#    rest=${{line#*:}} 从左往右删掉最短匹配 -> 剩下的 "行号：内容"
	#    lineno=${rest%%:*} -> 行号
	#    content=${rest#*:} -> 内容
	path="${line%%:*}"
	rest="${line#*:}"
	lineno="${rest%%:*}"
	content="${rest#*:}"

	layer="$(classify "${path}")"
	LAYER_COUNT["${layer}"]=$(( ${LAYER_COUNT["${layer}"]:-0} + 1))
	
	# 去掉路径前缀让输出更短：内容只取前 42 个字符并去掉前空格
	short="${path#"${ROOT}"/}"
	brief="${content#"${content%%[![:space:]]*}"}"
	printf "%-38s | %-6s | %s | %.42s\n" "${layer}" "${lineno}" "${short}" "${brief}"
done < "${TMP}"

# -------------------------------------------------------------------------------------
# 汇总：哪一层出现得最多，通常就是”这个符号的老家“
# -------------------------------------------------------------------------------------
echo ""
echo "--- 按架构层汇总 ---"
for k in "${!LAYER_COUNT[@]}"; do
	printf "  %-40s %3d 条\n" "${k}" "${LAYER_COUNT[$k]}"
done

# ------------------------------------------------------------------------------------
# 附加演示：找“定义”而不是“调用”
# 真实读源码时，先定位定义、再看调用链，效率最高
# 这里的模式很朴素（^struct / ^typedef / ^static / 函数签名行），
# 足以演示思路；真实项目可用 ctags / cscope / clangd。
# ------------------------------------------------------------------------------------
echo ""
echo "--- 附加：只找『定义/声明』（对比上面的全量匹配）---"
grep -rnI --include='*.c' --include='*.h' \
     -E "(^|[^[:alnum:]_])(struct|typedef|enum)[[:space:]]+${SYM}\b|^[[:space:]]*static.*${SYM}[[:space:]]*\(" \
     "${ROOT}" 2>/dev/null | head -8 || true
echo "   (没输出很正常：很多符号的定义是宏生成的，或在 .py 生成的头文件里)"

echo ""
echo "--- 读源码的套路总结（chap05）"
echo "  1) 先用本脚本按目录分类，确定符号属于哪一层"
echo "  2) 找定义：grep '^struct XXX' / ctags / clangd 跳转"
echo "  3) 找调用：grep -rn 'XXX'沿调用链往上/往下走"
echo "  4) 遇到函数指针表（如 pipe_context 全是回调），"
echo "     要找『谁给这张表赋值』——那就是 chap06 分发表 + chap07 后端入口"
echo "===================================================================="




























