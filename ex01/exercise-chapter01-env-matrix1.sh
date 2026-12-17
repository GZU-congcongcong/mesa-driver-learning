#!/usr/bin/env bash
# ============================================================================
# 案例 1-02：环境变量对比矩阵 —— 亲眼看见"Mesa 被遥控选后端"
# 对应教程：chapter01.md《图形栈全景：Mesa 到底在哪一层》
# ============================================================================
#
# 【为什么要有这个案例】
#   案例 1-01 一次性打印了 7 层信息，但你看不出"哪些是变量决定的"。
#   这个脚本把同一个探测程序在 7 种环境变量组合下各跑一遍，
#   把每次的 GL_RENDERER / GL_VERSION / 是否成功 抽出来并排成表。
#   跑完你会非常直观地理解：Mesa 不是一个固定的库，而是一堆可插拔后端。
#
# 【本案例是"自包含"的】
#   - 不要求你事先编译 1-01：如果 build/ex01-01 不存在，脚本自己调用 gcc 编译。
#   - 不依赖任何第三个脚本、不 source 任何公共文件。
#   - 没有 GPU 也能跑（全部走 surfaceless + 软件后端）。
#   - 某一组实验失败不会中断脚本，会被记录成"失败"并继续下一组。
#
# 【运行】
#   cd /workspace/mesa3d-tutorial/exercises
#   bash exercise-chapter01-02-env-matrix.sh
#
# 【预期输出（本机 Mesa 25.2.8 实测）】
#   一张 7 行的表，大多数行的 GL_RENDERER = llvmpipe (LLVM 20.1.2, 256 bits)，
#   softpipe 那组可能显示"失败/无输出"——这本身就是知识点：
#   不是所有环境变量组合在你这台机器上都成立。
#
# 【涉及的知识点】
#   1. EGL_PLATFORM / LIBGL_ALWAYS_SOFTWARE / GALLIUM_DRIVER
#      / MESA_LOADER_DRIVER_OVERRIDE / LP_NUM_THREADS 的作用层级
#   2. env -u 清除单个变量（比 env -i 清空整个环境安全，不会丢 PATH/LD_LIBRARY_PATH）
#   3. timeout 防止某个驱动初始化卡死
#   4. 用 grep + sed 从长输出里抽取关键行
#   5. 用数组保存"标签 + 变量赋值串"，循环跑实验
# ============================================================================

# set -u：用到未定义变量就报错，能尽早发现拼写错误。
# 注意这里刻意【不】用 set -e：实验矩阵里允许个别组合失败，脚本要继续跑完。
set -u

# ---------------------------------------------------------------------------
# 第 1 步：定位脚本自身所在目录。
# ${BASH_SOURCE[0]} 是脚本路径，dirname 取目录，cd + pwd 得到绝对路径。
# 这样无论你在哪个目录调用本脚本，都能正确找到同目录的 .c 文件。
# ---------------------------------------------------------------------------
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${SCRIPT_DIR}/build"                       # 编译产物统一放这里
SRC="${SCRIPT_DIR}/exercise-chapter01.c"  # 依赖的探测程序源码
BIN="${BUILD_DIR}/ex01-01"                          # 探测程序可执行文件

echo "============================================================"
echo " 案例 1-02：环境变量 → Mesa 后端 对比矩阵"
echo " 工作目录：${SCRIPT_DIR}"
echo "============================================================"

# ---------------------------------------------------------------------------
# 第 2 步：确保产物目录存在。
# mkdir -p 在目录已存在时不会报错，是幂等的，脚本可重复运行。
# ---------------------------------------------------------------------------
mkdir -p "${BUILD_DIR}"

# ---------------------------------------------------------------------------
# 第 3 步：自包含编译 —— 没有二进制就自己编译一个。
#   -x 判断文件是否可执行；! 表示取反。

#   pkg-config 自动给出 EGL/GLESv2 的头文件路径与 -l 参数，不要手写 -lEGL。
# ---------------------------------------------------------------------------
if [[ ! -x "${BIN}" ]]; then
    echo "[准备] 未找到 ${BIN}，现在自动编译案例 1-01 ..."
    if ! gcc -std=c11 -Wall -Wextra -O0 -g "${SRC}" -o "${BIN}" \
            $(pkg-config --cflags --libs egl glesv2); then
        echo "✗ 编译失败。请先安装：sudo apt install libegl1-mesa-dev libgles2-mesa-dev pkg-config"
        exit 1
    fi
    echo "[准备] 编译成功：${BIN}"
else
    echo "[准备] 复用已编译的 ${BIN}"
fi

# ---------------------------------------------------------------------------
# 第 4 步：定义实验矩阵。
#   用两个平行数组：LABELS 存人类可读的名字，ENVS 存要传给 env 的赋值串。
#   ⚠️ 两个数组元素个数必须一致，下标一一对应。
#   每个赋值串是空格分隔的 KEY=VALUE，后面会用 ${...} 展开成多个参数。
#   空字符串 "" 表示"不额外设置任何变量"。
# ---------------------------------------------------------------------------
LABELS=(
    "① 完全默认（不设任何变量）"
    "② EGL_PLATFORM=surfaceless"
    "③ surfaceless + 强制软件渲染"
    "④ 显式指定 llvmpipe"
    "⑤ 显式指定 softpipe（可能不支持）"
    "⑥ GALLIUM_DRIVER=llvmpipe"
    "⑦ llvmpipe 单线程"
)

ENVS=(
    ""
    "EGL_PLATFORM=surfaceless"
    "EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1"
    "EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 MESA_LOADER_DRIVER_OVERRIDE=llvmpipe"
    "EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 MESA_LOADER_DRIVER_OVERRIDE=softpipe"
    "EGL_PLATFORM=surfaceless GALLIUM_DRIVER=llvmpipe"
    "EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 LP_NUM_THREADS=1"
)

# ---------------------------------------------------------------------------
# 第 5 步：定义"跑一组实验"的函数。
#   参数 $1 = 变量赋值串（可能是空串）
#   输出：把关键字段写进全局变量 R_RENDERER / R_VERSION / R_STATUS
#   为什么不直接 echo 表格行？因为需要先拿到全部字段再统一格式化输出。
# ---------------------------------------------------------------------------
run_one() {
    local assigns="$1"          # local 避免污染全局；$1 是传入的赋值串
    local logfile               # 本组实验的日志，留在 build/ 供你事后查看
    logfile="${BUILD_DIR}/env-matrix-last.log"

    # env -u：从当前环境里【删除】这些变量，保证上一组的设置不会泄漏到下一组。
    #   这一步非常关键：如果不清，实验③设置的 LIBGL_ALWAYS_SOFTWARE
    #   会残留到实验⑤，导致结论完全错误。
    # timeout 20：驱动初始化万一卡住，20 秒后强杀，不让整个脚本挂住。
    # ${assigns} 【故意不加引号】：需要它被 shell 按空格拆成多个 KEY=VALUE 参数。
    #   这是本脚本唯一刻意利用"单词拆分"的地方，其他变量一律加引号。
    # shellcheck disable=SC2086
    timeout 20 env -u EGL_PLATFORM \
                    -u LIBGL_ALWAYS_SOFTWARE \
                    -u GALLIUM_DRIVER \
                    -u MESA_LOADER_DRIVER_OVERRIDE \
                    -u LP_NUM_THREADS \
                    -u MESA_DEBUG \
                    ${assigns} \
                    "${BIN}" > "${logfile}" 2>&1
    local exit_code=$?          # 立刻保存退出码，$? 会被下一条命令覆盖

    # 从日志里抽 GL_RENDERER 那一行：
    #   grep -m1 只取第一条匹配；sed 去掉 "  GL_RENDERER        = " 前缀。
    #   用 || true 保证 grep 没匹配到时不会因为 set -e 之外的原因中断（这里没 set -e，但养成习惯）。
    # ⚠️ 必须锚定行首 '^  GL_RENDERER'：
    #    案例 1-01 的提示语里也出现了 "GL_RENDERER" 这个词，
    #    如果只写 grep 'GL_RENDERER'，grep -m1 会先抓到那句提示，
    #    表格里就会显示一句中文而不是驱动名（这是真实踩过的坑）。
    R_RENDERER="$(grep -m1 '^  GL_RENDERER' "${logfile}" 2>/dev/null | sed 's/^.*= //' || true)"
    R_VERSION="$(grep -m1 '^  GL_VERSION ' "${logfile}" 2>/dev/null | sed 's/^.*= //' || true)"

    # 判定成功：退出码为 0 且日志里含"探测完成"（案例 1-01 成功时的标记）
    if [[ ${exit_code} -eq 0 ]] && grep -q '探测完成' "${logfile}" 2>/dev/null; then
        R_STATUS="OK"
    else
        R_STATUS="失败(exit=${exit_code})"
        # 失败时把 eglInitialize 的错误行也带出来，方便定位
        local errline
        errline="$(grep -m1 '失败' "${logfile}" 2>/dev/null || true)"
        [[ -n "${errline}" ]] && R_RENDERER="${R_RENDERER:-}${errline}"
    fi
    [[ -z "${R_RENDERER}" ]] && R_RENDERER="(驱动未返回)"
    [[ -z "${R_VERSION}"  ]] && R_VERSION="(无)"
}

# ---------------------------------------------------------------------------
# 第 6 步：打印表头，然后循环跑全部实验。
#   printf 的 %-40s 等用于左对齐定宽，输出才像表格。
# ---------------------------------------------------------------------------
printf "\n"
printf "%-38s | %-8s | %s\n" "实验组合" "结果" "GL_RENDERER"
printf "%s-+-%s-+-%s\n" \
    "--------------------------------------" "--------" "------------------------------------------------"

for i in "${!LABELS[@]}"; do
    run_one "${ENVS[$i]}"
    # %.52s 截断过长的 renderer 字符串，避免把表格撑变形
    printf "%-38s | %-8s | %.52s\n" "${LABELS[$i]}" "${R_STATUS}" "${R_RENDERER}"
done

# ---------------------------------------------------------------------------
# 第 7 步：结论与引导。
#   这一段是把"看到的现象"翻译成"chapter01 的知识点"。
# ---------------------------------------------------------------------------
printf "\n"
echo "------------------------------------------------------------"
echo " 怎么读这张表（chap01 要点回顾）"
echo "------------------------------------------------------------"
echo " 1) 只要 GL_RENDERER 出现 llvmpipe / softpipe，就说明像素是 CPU 算出来的，"
echo "    整条链路没有走到内核 DRM 硬件驱动。"
echo " 2) EGL_PLATFORM 决定 EGL 这一层跟谁对接（窗口系统 / 无窗口 / 设备）；"
echo "    surfaceless 表示不需要任何窗口系统，是 headless 渲染的基础。"
echo " 3) LIBGL_ALWAYS_SOFTWARE / GALLIUM_DRIVER / MESA_LOADER_DRIVER_OVERRIDE"
echo "    作用层级不同、优先级也不同，越靠后的越底层、越'霸道'。"
echo " 4) 某一行显示失败不代表你写错了：Mesa 会按当前安装的驱动集合做选择，"
echo "    指定一个没编译进来的驱动名就会初始化失败。"
echo " 5) 第①行（完全默认）通常在服务器上会失败：没有 DISPLAY 时 EGL 默认平台"
echo "    会尝试连接 X11，于是 eglInitialize 返回 0x3001 (EGL_NOT_INITIALIZED)。"
echo "    这正是本教程所有实验都要显式写 EGL_PLATFORM=surfaceless 的原因。"
echo " 6) 第⑤行指定 softpipe 却仍显示 llvmpipe，也不是写错：驱动覆盖变量"
echo "    只在对应的加载路径上生效，有些后端会忽略它或回退到默认驱动。"
echo "    「变量设了不等于一定生效」本身就是重要的一课。"
echo " 7) 完整日志保留在：${BUILD_DIR}/env-matrix-last.log（最后一次实验）"
echo ""
echo " 下一步：打开 exercise-chapter02-01-hello-egl.c，"
echo "         从 #include 开始一行一行敲出你的第一个 Mesa 渲染程序。"
echo "============================================================"

# ============================================================================
# 课后动手（改一行 → 重跑 → 对比表格，理解环境变量的作用层级）
#   1. 把第①行（完全默认）的 EGL_PLATFORM=surfaceless 去掉，
#      观察 eglInitialize 是否返回 0x3001。这就是本教程所有案例都
#      显式写 EGL_PLATFORM 的原因（chap02-02 也会检查这一项）。
#   2. 在实验矩阵里自己加一行：LIBGL_ALWAYS_SOFTWARE=1 +
#      GALLIUM_DRIVER=softpipe，看 GL_RENDERER 是否真的变成 softpipe。
#      和表里第⑤行对比，体会「变量设了 ≠ 一定生效」。
#   3. 把 MESA_LOADER_DRIVER_OVERRIDE 改成一个不存在的驱动名（如 foo），
#      观察是初始化失败还是静默回退 —— 不同 Mesa 版本行为不同。
#   4. 在 run_case() 里加打印 `eglQueryString(dpy, EGL_EXTENSIONS)` 的字段，
#      练一次「从环境变量到实际生效能力」的完整追踪链。
#   5. 【进阶】用 env -i 起一个完全干净的环境再跑，看哪些变量是
#      loader 隐式补上的，哪些必须你自己给。
#   6. 把表格输出重定向到文件，用 diff 对比「改环境变量前后」的差异，
#      这就是 chap14 分层排障里 L0 环境层的标准做法。
#
# 常见错误：
#   - 直接改了脚本里的环境变量却忘了 export，子进程收不到。
#   - 用 `VAR=x cmd` 只对该条命令生效，不要误以为会污染后续行。
#   - grep 表格时别用宽松匹配（如 grep GL_RENDERER），会先命中提示文字；
#     本脚本已用 '^  GL_RENDERER' 锚定行首，改输出格式时记得同步改。
# ============================================================================
