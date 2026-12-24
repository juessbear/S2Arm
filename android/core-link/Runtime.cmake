# Android 游戏目标直接链接这些生产 core 对象；不链接诊断 native stub。
get_filename_component(S2A_ANDROID_RUNTIME_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
# 改写器固定依赖目录（钉版 Capstone / LZ4 源码，prepare_deps.py 生成）：按 pack/rewriter.py dependency_dir 同一顺序找：
#   S2A_REWRITER_DEPS（缓存变量或环境）→ 本树 build/rewriter-deps → <S2A_RUN_ROOT 或 ~/.s2arm/run>/s2arm/deps/rewriter-deps；找不到回空串（调用方决定报不报红）
function(s2a_android_find_rewriter_deps result)
    set(repo "${S2A_ANDROID_RUNTIME_ROOT}")
    set(run_root "$ENV{S2A_RUN_ROOT}")
    if(NOT run_root)
        set(run_root "$ENV{HOME}/.s2arm/run")
    endif()
    set(found "")
    foreach(candidate "${S2A_REWRITER_DEPS}" "$ENV{S2A_REWRITER_DEPS}" "${repo}/build/rewriter-deps" "${run_root}/s2arm/deps/rewriter-deps")
        if(candidate AND NOT found AND EXISTS "${candidate}/capstone-5.0.7/src/CMakeLists.txt" AND EXISTS "${candidate}/lz4-4.4.5/lz4libs/lz4.c")
            set(found "${candidate}")
        endif()
    endforeach()
    set(${result} "${found}" PARENT_SCOPE)
endfunction()

function(s2a_android_game_sources output)
    set(repo "${S2A_ANDROID_RUNTIME_ROOT}")
    # Apple 专用触页优化与诊断不用于 Android；Android 使用实际 fault dispatcher。
    set(core alt ap_host boot caps cpatch gdefaults guest_gl guest_why crash det dguard direct_host direct_prompt emul_ld emul_sp emul_st fps gate layout libc lifecycle loader loadprog logcap logcon lowva nrodefer
        glslc_tool oodle_tool os pack_apply pad patch patch_data playtime qladder qladder_host qprompt qprompt_host selfcheck session snapdel snaprelaunch snapshot snapsw svc_mem text_input thread traps vawin web_page widen
        widen_remember xstack)
    set(sources)
    foreach(name IN LISTS core)
        list(APPEND sources "${repo}/runtime/src/${name}.c")
    endforeach()
    list(APPEND sources
        "${repo}/runtime/src/entry.S"
        "${repo}/runtime/src/guest_why.S"   # guest_why.c 的 __cxa_throw 接管桩（s2a_why_throw）
        "${repo}/runtime/src/guest_main.c"
        "${repo}/graphics/track/track.c"
        "${repo}/android/native/runtime/runtime.c"
        # 即时存档：引擎（snapshot / snapdel / snaprelaunch 在上面的 core 列表）+ 安卓无远端实现 + 压缩（snapshot.c 的 snap_plat_lz4_*）用的钉版 LZ4（同改写器那份源码；
        #   lz4.c 在下面按依赖目录加，找不到时由调用方报红：安卓见 s2a_android_link_rewriter，鸿蒙见 ohos/native/CMakeLists.txt）。鸿蒙经同一个函数一起编，开关恒关
        "${repo}/android/native/runtime/snap_far_none.c"
        "${repo}/android/native/runtime/vm/backing.c"
        "${repo}/android/native/runtime/tracking/platform.c"
        "${repo}/android/native/runtime/tracking/readonly_copy.c"
        "${repo}/android/native/fps_provider.c"
        "${repo}/android/native/runtime/tracking/runtime.c"
        "${repo}/android/native/runtime/tracking/registry.c"
        "${repo}/android/native/runtime/fault/fault.c"
        "${repo}/android/native/runtime/fault/trampoline.S"
        "${repo}/android/native/runtime/fault/elf_host.c"
        # #1456 capprobe：GS+遮挡查询探测的 host 单臂运行器（posix_spawn 打包助手；
        # 探测本体 capprobe.c 只编成独立可执行件进 APK lib/，不链进单库）。
        "${repo}/android/native/capprobe/capprobe_host.c"
        "${repo}/android/native/runtime/platform/lifecycle_android.c"
        # nn::ro 包里没有的 NRO 当场改写（loader.c s2a_nro_keep / s2a_nro_map → 改写器静态库，见 s2a_android_link_rewriter）
        "${repo}/android/native/nro_nso.c"
        "${repo}/android/native/nro_rewrite.c")
    s2a_android_find_rewriter_deps(deps)
    if(deps)
        list(APPEND sources "${deps}/lz4-4.4.5/lz4libs/lz4.c")
    endif()
    set(${output} "${sources}" PARENT_SCOPE)
endfunction()

# 即时存档的 LZ4 编译选项（只在真构建里调：set_source_files_properties 在 cmake -P 的源清单求值里不可用）。deps = s2a_android_find_rewriter_deps 的结果。
#   snapshot.c 引 lz4.h（snap_plat.h）：只给 snapshot.c 与 lz4.c 加钉版 LZ4 的头目录，不改游戏目标的全局包含目录。
#   snapshot.c / snapdel.c 是苹果主线的老源码（苹果构建没开 -Werror，clang 的新告警不在那边出）、lz4.c 是第三方：不跟游戏目标的 -Werror，告警照打。
#   lz4.c 的源码路径同改写器的 -ffile-prefix-map（出库可复现）
function(s2a_android_snap_options deps)
    set(repo "${S2A_ANDROID_RUNTIME_ROOT}")
    set(lz4_dir "${deps}/lz4-4.4.5/lz4libs")
    set_source_files_properties("${repo}/runtime/src/snapshot.c" "${lz4_dir}/lz4.c" PROPERTIES INCLUDE_DIRECTORIES "${lz4_dir}")
    set_source_files_properties("${repo}/runtime/src/snapshot.c" "${repo}/runtime/src/snapdel.c" PROPERTIES COMPILE_OPTIONS "-Wno-error")
    set_source_files_properties("${lz4_dir}/lz4.c" PROPERTIES COMPILE_OPTIONS "-Wno-error;-ffile-prefix-map=${deps}/=rewriter-deps/")
endfunction()

# 改写器（runtime/rewriter，C + 钉版 Capstone / LZ4）静态链进游戏库：运行时现场改写包里没有的 NRO（android/native/nro_rewrite.c）。
#   发版 APK 只有这一份改写器（原先另编的独立 JNI 改写库已删）；许可随包（app/build.gradle thirdPartyLicenseAssets，verify-apk.py 按库里的标记核）。
#   固定依赖按 pack/rewriter.py dependency_dir 同一顺序找：S2A_REWRITER_DEPS（缓存变量或环境）→ 本树 build/rewriter-deps →
#   <S2A_RUN_ROOT 或 ~/.s2arm/run>/s2arm/deps/rewriter-deps；都没有就配置报红（构建不下载）。
#   缓存目录按改写器源码指纹分开（rewriter.c / rewriter.h / rewrite_gen.h 各自 SHA-256 拼起来再取 SHA-256 前 16 位，S2A_REWRITER_ID）：改写器改了旧缓存自动不用
function(s2a_android_link_rewriter target)
    set(repo "${S2A_ANDROID_RUNTIME_ROOT}")
    set(run_root "$ENV{S2A_RUN_ROOT}")
    if(NOT run_root)
        set(run_root "$ENV{HOME}/.s2arm/run")
    endif()
    s2a_android_find_rewriter_deps(found)
    if(NOT found)
        message(FATAL_ERROR "游戏库要链改写器（运行时现场改写 NRO），缺固定依赖（钉版 Capstone 5.0.7 / LZ4 4.4.5 源码）：查过 S2A_REWRITER_DEPS、"
            "${repo}/build/rewriter-deps、${run_root}/s2arm/deps/rewriter-deps。先跑 python3 runtime/rewriter/prepare_deps.py <目录>，构建本身不下载")
    endif()
    set(S2A_REWRITER_DEPS "${found}" CACHE PATH "prepare_deps.py 生成的依赖目录（离线构建）" FORCE)
    # 出库可复现（同 android/CMakeLists.txt 顶部）：依赖目录随机器 / 用户名变，Capstone 的断言路径不带它
    add_compile_options("-ffile-prefix-map=${found}/=rewriter-deps/")
    add_subdirectory("${repo}/runtime/rewriter" rewriter-core EXCLUDE_FROM_ALL)
    set_target_properties(s2a_rewriter capstone PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(${target} PRIVATE s2a_rewriter)
    # 改写器与 Capstone（对象库，目标文件并在 libs2a_rewriter.a 里）的符号留在库内，不进游戏库的导出表
    target_link_options(${target} PRIVATE "-Wl,--exclude-libs,libs2a_rewriter.a")
    file(SHA256 "${repo}/runtime/rewriter/rewriter.c" c_hash)
    file(SHA256 "${repo}/runtime/rewriter/rewriter.h" h_hash)
    file(SHA256 "${repo}/runtime/rewriter/rewrite_gen.h" g_hash)   # 改写语义代数与 pac 判据（改写器 include）
    string(SHA256 id "${c_hash}${h_hash}${g_hash}")
    string(SUBSTRING "${id}" 0 16 id)
    set_property(SOURCE "${repo}/android/native/nro_rewrite.c" APPEND PROPERTY COMPILE_DEFINITIONS "S2A_REWRITER_ID=\"${id}\"")
    s2a_android_snap_options("${found}")   # 即时存档用同一份 LZ4 源码（game_sources 里的 lz4.c）
endfunction()
