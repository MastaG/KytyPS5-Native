# BC-250 native GPU backend (fork-only). Included once from the top-level CMakeLists.txt so the
# fork touches upstream build files in a single line.

add_executable(native_gpu_shader_patcher_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuShaderPatcherTests.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderPatcher.cpp"
)
target_include_directories(native_gpu_shader_patcher_tests PRIVATE ${inc_headers})

if(BUILD_TESTING)
	add_test(NAME native_gpu_shader_patcher COMMAND $<TARGET_FILE:native_gpu_shader_patcher_tests>)
	add_dependencies(kyty_tests native_gpu_shader_patcher_tests)
endif()

# Shader scanner test: synthetic gfx10 words only (no title's shader bytes), CPU only, so it runs on the dev
# machine too. shaderScanNative.cpp (shader.cpp's registry, xxHash) is the emulator's and is not part of it.
add_executable(native_gpu_shader_scan_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuShaderScanTests.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderScan.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderPatcher.cpp"
)
target_include_directories(native_gpu_shader_scan_tests PRIVATE ${inc_headers})

if(BUILD_TESTING)
	add_test(NAME native_gpu_shader_scan COMMAND $<TARGET_FILE:native_gpu_shader_scan_tests>)
	add_dependencies(kyty_tests native_gpu_shader_scan_tests)
endif()

# The render size plan of a start (picture/titles/startPlan.h): for which output it was made. CPU only.
add_executable(native_upscaler_render_preset_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/RenderPresetReferenceTests.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/titles/startPlan.cpp"
)
target_include_directories(native_upscaler_render_preset_tests PRIVATE ${inc_headers})
target_link_libraries(native_upscaler_render_preset_tests nlohmann_json::nlohmann_json)

if(BUILD_TESTING)
	add_test(NAME native_upscaler_render_preset COMMAND $<TARGET_FILE:native_upscaler_render_preset_tests>)
	add_dependencies(kyty_tests native_upscaler_render_preset_tests)
endif()

# Mapping metadata and synchronization regressions run entirely on the CPU.
find_package(Threads REQUIRED)
add_executable(native_gpu_mapping_index_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuMappingIndexTests.cpp"
)
target_include_directories(native_gpu_mapping_index_tests PRIVATE ${inc_headers})
target_link_libraries(native_gpu_mapping_index_tests PRIVATE Threads::Threads)
if(BUILD_TESTING)
	add_test(NAME native_gpu_mapping_index COMMAND $<TARGET_FILE:native_gpu_mapping_index_tests>)
	add_dependencies(kyty_tests native_gpu_mapping_index_tests)
endif()

add_executable(native_gpu_ring_points_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuRingPointsTests.cpp"
)
target_include_directories(native_gpu_ring_points_tests PRIVATE ${inc_headers})
target_link_libraries(native_gpu_ring_points_tests PRIVATE Threads::Threads)
if(BUILD_TESTING)
	add_test(NAME native_gpu_ring_points COMMAND $<TARGET_FILE:native_gpu_ring_points_tests>)
	add_dependencies(kyty_tests native_gpu_ring_points_tests)
endif()

if(LINUX)
	add_executable(native_gpu_mapping_sync_tests EXCLUDE_FROM_ALL
		"${KYTY_TESTS_DIR}/NativeGpuMappingSyncTests.cpp"
		"${KYTY_SOURCE_DIR}/common/liveFlags.cpp" # gemBacking.h's live switches
	)
	target_include_directories(native_gpu_mapping_sync_tests PRIVATE ${inc_headers})
	target_link_libraries(native_gpu_mapping_sync_tests PRIVATE Threads::Threads)
	target_link_options(native_gpu_mapping_sync_tests PRIVATE "-Wl,--wrap=ioctl")
	if(BUILD_TESTING)
		add_test(NAME native_gpu_mapping_sync COMMAND $<TARGET_FILE:native_gpu_mapping_sync_tests>)
		add_dependencies(kyty_tests native_gpu_mapping_sync_tests)
	endif()
endif()

# GEM backing is header-only; this hardware test skips cleanly off the board.
add_executable(native_gpu_gem_backing_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuGemBackingTests.cpp"
	"${KYTY_SOURCE_DIR}/common/liveFlags.cpp" # gemBacking.h's live switches
)
target_include_directories(native_gpu_gem_backing_tests PRIVATE ${inc_headers})
target_link_libraries(native_gpu_gem_backing_tests PRIVATE Threads::Threads)

if(BUILD_TESTING)
	add_test(NAME native_gpu_gem_backing COMMAND $<TARGET_FILE:native_gpu_gem_backing_tests>)
	add_dependencies(kyty_tests native_gpu_gem_backing_tests)
endif()

# PM4 translator test: pure data transform (no hardware), so it runs everywhere including the dev
# machine.
add_executable(native_gpu_pm4_translator_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuPm4TranslatorTests.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativePm4.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/control/ledgerSwitch.cpp"
	"${KYTY_SOURCE_DIR}/common/liveFlags.cpp"
	"${KYTY_TESTS_DIR}/NativeTimestampLogOff.cpp"
)
target_include_directories(native_gpu_pm4_translator_tests PRIVATE ${inc_headers})
find_package(Threads REQUIRED)
target_link_libraries(native_gpu_pm4_translator_tests PRIVATE Threads::Threads)

if(BUILD_TESTING)
	add_test(NAME native_gpu_pm4_translator COMMAND $<TARGET_FILE:native_gpu_pm4_translator_tests>)
	add_dependencies(kyty_tests native_gpu_pm4_translator_tests)
endif()

# Safe-forms scan (nativeSafeForms.h, superkeka 8bdeda063): which PM4 the stock CP runs as written. Synthetic packets,
# CPU only; nativePm4.cpp is linked for the UCONFIG list the module mirrors (here Pm4Translator::UconfigAllowed).
# sk-native-poc: the scan runs beside the translator only (KYTY_NATIVE_GPU_SCAN_SHADOW).
add_executable(native_gpu_safe_forms_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuSafeFormsTests.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativePassthrough.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativeSafeForms.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativePm4.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/control/ledgerSwitch.cpp"
	"${KYTY_SOURCE_DIR}/common/liveFlags.cpp"
	"${KYTY_TESTS_DIR}/NativeTimestampLogOff.cpp"
	"${KYTY_TESTS_DIR}/NativeGpuPm4LinkStubs.cpp"
)
target_include_directories(native_gpu_safe_forms_tests PRIVATE ${inc_headers})
target_link_libraries(native_gpu_safe_forms_tests PRIVATE Threads::Threads)

if(BUILD_TESTING)
	add_test(NAME native_gpu_safe_forms COMMAND $<TARGET_FILE:native_gpu_safe_forms_tests>)
	add_dependencies(kyty_tests native_gpu_safe_forms_tests)
endif()

# What our CPU work on a title's frame costs, on its recorded buffers (nativeRecord.h; superkeka's, aab8ba46a). Not a
# ctest: the recordings are the titles' data and stay on the machine that made them.
if(LINUX)
	add_executable(native_gpu_frame_replay EXCLUDE_FROM_ALL
		"${KYTY_TESTS_DIR}/NativeGpuFrameReplay.cpp"
		"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativePassthrough.cpp"
		"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativeSafeForms.cpp"
		"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativePm4.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/control/ledgerSwitch.cpp"
		"${KYTY_SOURCE_DIR}/common/liveFlags.cpp"
		"${KYTY_TESTS_DIR}/NativeTimestampLogOff.cpp"
	)
	target_include_directories(native_gpu_frame_replay PRIVATE ${inc_headers})
	target_link_libraries(native_gpu_frame_replay PRIVATE Threads::Threads)
endif()

# sk-native-poc: the first feature cut (R_PSSR, Options::kyty_features) in the scan. CPU only.
add_executable(native_scan_feature_cut_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeScanFeatureCutTests.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativePassthrough.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativeSafeForms.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativePm4.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/control/ledgerSwitch.cpp"
	"${KYTY_SOURCE_DIR}/common/liveFlags.cpp"
	"${KYTY_TESTS_DIR}/NativeTimestampLogOff.cpp"
	"${KYTY_TESTS_DIR}/NativeGpuPm4LinkStubs.cpp"
)
target_include_directories(native_scan_feature_cut_tests PRIVATE ${inc_headers})
target_link_libraries(native_scan_feature_cut_tests PRIVATE Threads::Threads)

if(BUILD_TESTING)
	add_test(NAME native_scan_feature_cut COMMAND $<TARGET_FILE:native_scan_feature_cut_tests>)
	add_dependencies(kyty_tests native_scan_feature_cut_tests)
endif()

# The translator's cost on a synthetic flip (tests/NativeGpuPm4TranslateBench.cpp): a benchmark, built on request only.
# --compare checks KYTY_NATIVE_GPU_TRANSLATE_FAST against the switched-off translator on the same buffers.
add_executable(native_gpu_pm4_translate_bench EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuPm4TranslateBench.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativePm4.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/control/ledgerSwitch.cpp"
	"${KYTY_SOURCE_DIR}/common/liveFlags.cpp"
	"${KYTY_TESTS_DIR}/NativeTimestampLogOff.cpp"
)
target_include_directories(native_gpu_pm4_translate_bench PRIVATE ${inc_headers})
target_link_libraries(native_gpu_pm4_translate_bench PRIVATE Threads::Threads)

# PSSR packets on the native path (picture/adapters/pssr/packetCheck.h): the linear checks, the temporal report, the probe's log
# policy. Header-only and pure.
add_executable(native_gpu_pssr_bridge_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuPssrBridgeTests.cpp"
)
target_include_directories(native_gpu_pssr_bridge_tests PRIVATE ${inc_headers})
target_link_libraries(native_gpu_pssr_bridge_tests nlohmann_json::nlohmann_json)
target_compile_definitions(native_gpu_pssr_bridge_tests PRIVATE KYTY_TITLE_PROFILES="${CMAKE_CURRENT_SOURCE_DIR}/beta/title-profiles")

if(BUILD_TESTING)
	add_test(NAME native_gpu_pssr_bridge COMMAND $<TARGET_FILE:native_gpu_pssr_bridge_tests>)
	add_dependencies(kyty_tests native_gpu_pssr_bridge_tests)
endif()

# What the translator tests with a made-up upscaler are linked with: the ledger's hooks and the stamp (frameLedgerStamp.h), and what those need.
set(translator_with_ledger_src
	"${KYTY_TESTS_DIR}/FrameLedgerStampTests.cpp"
	"${KYTY_TESTS_DIR}/NativeTimestampLogOff.cpp"
	"${KYTY_SOURCE_DIR}/common/liveFlags.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/frameLedgerHooks.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/frameLedgerStamp.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/frameLedgerWriters.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativePm4.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/control/ledgerSwitch.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderPatcher.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderScan.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderStoresOf.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/gpu/codeCreated.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/gpu/controlPage.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/gpu/emit.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/gpu/guestRead.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/gpu/kfd.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/ledger/stamp.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/base/base.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/ledger/frameLedger.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/ledger/flipLedger.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/ledger/passTrail.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/ledger/writerSearch.cpp"
)
# The frame ledger's switch and hooks (frameLedgerHooks.h), and where the translator puts a stamp, with the upscaler's answers given by the test. The ledger
# itself is tested in picture_tests.
add_executable(frame_ledger_hooks_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/FrameLedgerHooksTests.cpp"
	"${KYTY_TESTS_DIR}/FrameLedgerCostTests.cpp"
	"${KYTY_TESTS_DIR}/FrameLedgerTranslatorTests.cpp"
	"${KYTY_TESTS_DIR}/FrameLedgerWritersTests.cpp"
	${translator_with_ledger_src}
)
target_include_directories(frame_ledger_hooks_tests PRIVATE ${inc_headers} "${KYTY_TESTS_DIR}")
target_compile_definitions(frame_ledger_hooks_tests PRIVATE KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER)
target_link_libraries(frame_ledger_hooks_tests PRIVATE Threads::Threads)

if(BUILD_TESTING)
	add_test(NAME frame_ledger_hooks COMMAND $<TARGET_FILE:frame_ledger_hooks_tests>)
	add_dependencies(kyty_tests frame_ledger_hooks_tests)
endif()

# A buffer of commands of Kyty's own in the title's frame (Boundary::call): what is let in, where it stands, and that every register is the title's again. Made-up
# buffers, CPU only.
add_executable(native_gpu_library_call_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuLibraryCallTests.cpp"
	${translator_with_ledger_src}
)
target_include_directories(native_gpu_library_call_tests PRIVATE ${inc_headers} "${KYTY_TESTS_DIR}")
target_compile_definitions(native_gpu_library_call_tests PRIVATE KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER)
target_link_libraries(native_gpu_library_call_tests PRIVATE Threads::Threads)

if(BUILD_TESTING)
	add_test(NAME native_gpu_library_call COMMAND $<TARGET_FILE:native_gpu_library_call_tests>)
	add_dependencies(kyty_tests native_gpu_library_call_tests)
endif()

# Hang watchdog decisions (nativeWatch.h, ringWatch.h, the stream's chain in nativeStreamFlush.h): pure, so it runs everywhere.
add_executable(native_gpu_watch_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuWatchTests.cpp"
)
target_include_directories(native_gpu_watch_tests PRIVATE ${inc_headers})
target_link_libraries(native_gpu_watch_tests PRIVATE Threads::Threads)

if(BUILD_TESTING)
	add_test(NAME native_gpu_watch COMMAND $<TARGET_FILE:native_gpu_watch_tests>)
	add_dependencies(kyty_tests native_gpu_watch_tests)
endif()

# The APU's render node (renderNode.h): header-only, on a made-up /sys/class/drm.
add_executable(native_gpu_render_node_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuRenderNodeTests.cpp"
)
target_include_directories(native_gpu_render_node_tests PRIVATE ${inc_headers})
if(BUILD_TESTING)
	add_test(NAME native_gpu_render_node COMMAND $<TARGET_FILE:native_gpu_render_node_tests>)
	add_dependencies(kyty_tests native_gpu_render_node_tests)
endif()

# Which buffers go ahead of a graphics buffer being translated (nativeJobsAhead.h): header-only and pure.
add_executable(native_gpu_jobs_ahead_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuJobsAheadTests.cpp"
)
target_include_directories(native_gpu_jobs_ahead_tests PRIVATE ${inc_headers})

if(BUILD_TESTING)
	add_test(NAME native_gpu_jobs_ahead COMMAND $<TARGET_FILE:native_gpu_jobs_ahead_tests>)
	add_dependencies(kyty_tests native_gpu_jobs_ahead_tests)
endif()

# KYTY_QSSR_MEASURE without the library (libraryMeasure.h), and where the translator puts its GPU clocks. Made-up packets, CPU only.
add_executable(native_gpu_library_measure_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuLibraryMeasureTests.cpp"
	"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativePm4.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/control/ledgerSwitch.cpp"
	"${KYTY_SOURCE_DIR}/common/liveFlags.cpp"
	"${KYTY_TESTS_DIR}/NativeTimestampLogOff.cpp"
)
target_include_directories(native_gpu_library_measure_tests PRIVATE ${inc_headers})
target_link_libraries(native_gpu_library_measure_tests PRIVATE Threads::Threads)

if(BUILD_TESTING)
	add_test(NAME native_gpu_library_measure COMMAND $<TARGET_FILE:native_gpu_library_measure_tests>)
	add_dependencies(kyty_tests native_gpu_library_measure_tests)
endif()

# The order between the ACB thread and Kyty's own submissions (nativeAcbNullGate.h): header-only and pure.
add_executable(native_gpu_acb_null_gate_tests EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/NativeGpuAcbNullGateTests.cpp"
)
target_include_directories(native_gpu_acb_null_gate_tests PRIVATE ${inc_headers})

if(BUILD_TESTING)
	add_test(NAME native_gpu_acb_null_gate COMMAND $<TARGET_FILE:native_gpu_acb_null_gate_tests>)
	add_dependencies(kyty_tests native_gpu_acb_null_gate_tests)
endif()

# The root helper (tools/bc250-lodhw): the privileged registers the native backend needs (LOD
# statistics, KFD TLB flushes). Built with the emulator and shipped next to it with its service
# and installer (sudo ./install-helper.sh).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
	add_executable(kyty-lodhw "${CMAKE_CURRENT_SOURCE_DIR}/tools/bc250-lodhw/kyty-lodhw.c")
	target_link_libraries(kyty-lodhw PRIVATE Threads::Threads)
	cmake_language(DEFER CALL add_dependencies kyty_emulator kyty-lodhw)
	install(TARGETS kyty-lodhw DESTINATION .)
	# The starter with the right to a GPU queue of high priority: without a C library (kyty-gpu-right.c says why).
	add_executable(kyty-gpu-right "${CMAKE_CURRENT_SOURCE_DIR}/tools/bc250-gpu-right/kyty-gpu-right.c")
	set_target_properties(kyty-gpu-right PROPERTIES POSITION_INDEPENDENT_CODE OFF INTERPROCEDURAL_OPTIMIZATION OFF COMPILE_OPTIONS "" LINK_OPTIONS "")
	target_compile_options(kyty-gpu-right PRIVATE -Os -ffreestanding -fno-stack-protector -fno-pie -fno-lto)
	target_link_options(kyty-gpu-right PRIVATE -static -nostdlib -no-pie -fno-lto)
	cmake_language(DEFER CALL add_dependencies kyty_emulator kyty-gpu-right)
	install(TARGETS kyty-gpu-right DESTINATION .)
	install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/tools/bc250-gpu-right/kyty-gpu-right.sh" DESTINATION .)
	install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/tools/bc250-lodhw/install-helper.sh" DESTINATION .)
	install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/tools/bc250-lodhw/kyty-lodhw.service" DESTINATION .)
	# What the Steam shortcuts (the Decky plugin adds them) start: unloads Steam, boot and exit videos.
	install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/tools/kytyps5-native/kytyps5-run.sh" DESTINATION .)
	# Its gamescope-session-plus wrapper (Bazzite): kytyps5-run.sh --install-session-wrapper copies it.
	install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/tools/kytyps5-native/kytyps5-session.sh" DESTINATION .)
	# HLX DLSS, once per PC (kytyps5-native / the AppImage --setup-helix-dlss)
	install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/tools/kytyps5-native/kytyps5-setup-helix-dlss.sh" DESTINATION .)
	# Called by it: its progress and the time left, for the screen and the Decky plugin.
	install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/tools/kytyps5-native/kytyps5-setup-progress.py" DESTINATION .)
	# Called by it for HelixSR's Vulkan kernels: builds the five its Linux DXC crashes on through spirv-opt.
	install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/tools/kytyps5-native/kytyps5-dxc-vk" DESTINATION .)
	# Called by it: turns the Decky plugins off while the game runs and back on after.
	install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/tools/kytyps5-native/kytyps5-decky.py" DESTINATION .)
	# KytyLink's switch, for the plugin and for kytyps5-run.sh --kytylink: beside the Kyty whose service it starts.
	install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/tools/kytyps5-native/kytyps5-link.py" DESTINATION .)
	# KytyLink's port in the firewall: for install-helper.sh, the plugin (which has its own copy) and the player.
	install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/tools/kytyps5-native/kytylink-firewall.sh" DESTINATION .)
endif()

add_executable(native_gpu_integer_patcher_tests EXCLUDE_FROM_ALL
    "${KYTY_TESTS_DIR}/NativeGpuIntegerPatcherTests.cpp"
    "${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderIntegerPatcher.cpp"
    "${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderPatcher.cpp"
    "${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderScan.cpp")
target_include_directories(native_gpu_integer_patcher_tests PRIVATE ${inc_headers})
if(BUILD_TESTING)
    add_test(NAME native_gpu_integer_patcher COMMAND $<TARGET_FILE:native_gpu_integer_patcher_tests>)
    add_dependencies(kyty_tests native_gpu_integer_patcher_tests)
endif()

add_executable(native_gpu_atomic_patcher_tests EXCLUDE_FROM_ALL
    "${KYTY_TESTS_DIR}/NativeGpuAtomicPatcherTests.cpp"
    "${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderIntegerPatcher.cpp"
    "${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderPatcher.cpp"
    "${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderScan.cpp")
target_include_directories(native_gpu_atomic_patcher_tests PRIVATE ${inc_headers})
if(BUILD_TESTING)
    add_test(NAME native_gpu_atomic_patcher COMMAND $<TARGET_FILE:native_gpu_atomic_patcher_tests>)
    add_dependencies(kyty_tests native_gpu_atomic_patcher_tests)
endif()

add_executable(native_gpu_float_patcher_tests EXCLUDE_FROM_ALL
    "${KYTY_TESTS_DIR}/NativeGpuFloatPatcherTests.cpp"
    "${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderFloatPatcher.cpp"
    "${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderIntegerPatcher.cpp"
    "${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderPatcher.cpp"
    "${KYTY_SOURCE_DIR}/graphics/native_gpu/shaderScan.cpp")
target_include_directories(native_gpu_float_patcher_tests PRIVATE ${inc_headers})
if(BUILD_TESTING)
    add_test(NAME native_gpu_float_patcher COMMAND $<TARGET_FILE:native_gpu_float_patcher_tests>)
    add_dependencies(kyty_tests native_gpu_float_patcher_tests)
endif()

# The picture path (src/graphics/picture): one program with a file of tests a module. No game, no GPU, no settings: what a module needs is handed to it.
file(GLOB picture_tests_src CONFIGURE_DEPENDS
	"${KYTY_TESTS_DIR}/picture/*.cpp"
	"${KYTY_SOURCE_DIR}/common/childLauncher.cpp"
	"${KYTY_SOURCE_DIR}/common/standstill.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/base/*.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/gpu/*.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/memory/*.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/ledger/*.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/upscale/*.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/framegen/*.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/adapters/*.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/adapters/*/*.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/titles/*.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/control/*.cpp"
	"${KYTY_SOURCE_DIR}/loader/drsGridCode.cpp"
	"${KYTY_SOURCE_DIR}/loader/fadePatternCode.cpp"
	"${KYTY_SOURCE_DIR}/loader/noiseOrderCode.cpp"
	"${KYTY_SOURCE_DIR}/loader/taaJitterOrderCode.cpp"
)
# What memory each frame generator needs (framegen/'s folders): framegen/memoryNeed.cpp asks them all, so every test with that file has them.
file(GLOB framegen_need_src CONFIGURE_DEPENDS "${KYTY_SOURCE_DIR}/graphics/picture/framegen/*/memoryNeed.cpp")
# Of MAKO FG and FSR 3 besides only what needs neither Vulkan nor FidelityFX.
list(APPEND picture_tests_src ${framegen_need_src}
	"${KYTY_SOURCE_DIR}/graphics/picture/framegen/mako/channel.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/framegen/mako/history.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/framegen/mako/model.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/framegen/mako/motion.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/framegen/mako/protocol.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/framegen/fsr3/dumpFormat.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/framegen/hud/rules.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/upscale/fsr31/connection.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/upscale/fsr31/frameTimes.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/upscale/fsr31/host.cpp"
)
add_executable(picture_tests EXCLUDE_FROM_ALL ${picture_tests_src})
target_include_directories(picture_tests PRIVATE ${inc_headers} "${KYTY_TESTS_DIR}")
target_link_libraries(picture_tests PRIVATE nlohmann_json::nlohmann_json fmt::fmt xbyak::xbyak Threads::Threads)
target_compile_definitions(picture_tests PRIVATE KYTY_TITLE_PROFILES="${CMAKE_CURRENT_SOURCE_DIR}/beta/title-profiles")

if(BUILD_TESTING)
	add_test(NAME picture COMMAND $<TARGET_FILE:picture_tests>)
	add_dependencies(kyty_tests picture_tests)
endif()

# By hand, with a scan of one's own copy of a game: tests/ScannedProfileTest.cpp says how.
add_executable(scanned_profile_test EXCLUDE_FROM_ALL
	"${KYTY_TESTS_DIR}/ScannedProfileTest.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/base/base.cpp"
	"${KYTY_SOURCE_DIR}/graphics/picture/titles/profileReader.cpp"
)
target_include_directories(scanned_profile_test PRIVATE ${inc_headers})
target_link_libraries(scanned_profile_test PRIVATE nlohmann_json::nlohmann_json)

# Kyty's own FSR 3.1 server with a made-up GPU: every Vulkan function and FidelityFX's are the test's. Only their headers are needed.
if(LINUX)
	add_executable(fsr31_server_tests EXCLUDE_FROM_ALL
		"${KYTY_TESTS_DIR}/Fsr31ServerTests.cpp"
		"${KYTY_TESTS_DIR}/picture/main.cpp"
		"${KYTY_SOURCE_DIR}/common/standstill.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/base/base.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/upscale/helperLink.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/upscale/fsr31/connection.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/upscale/fsr31/context.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/upscale/fsr31/device.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/upscale/fsr31/frameTimes.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/upscale/fsr31/gpuJob.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/upscale/fsr31/images.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/upscale/fsr31/server.cpp"
	)
	target_include_directories(fsr31_server_tests PRIVATE ${inc_headers} "${KYTY_TESTS_DIR}" "${KYTY_THIRD_PARTY_DIR}/fidelityfx/include")
	target_link_libraries(fsr31_server_tests PRIVATE fmt::fmt Vulkan::Headers Threads::Threads ${CMAKE_DL_LIBS})

	if(BUILD_TESTING)
		add_test(NAME fsr31_server COMMAND $<TARGET_FILE:fsr31_server_tests>)
		add_dependencies(kyty_tests fsr31_server_tests)
	endif()
endif()

# The QSSR library as a file (picture/upscale/qssr/library.h): what is taken for a known build, and the copy that Kyty keeps. Made-up files only.
if(LINUX)
	add_executable(picture_qssr_library_tests EXCLUDE_FROM_ALL
		"${KYTY_TESTS_DIR}/PictureQssrLibraryTests.cpp"
		"${KYTY_TESTS_DIR}/picture/main.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/base/base.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/upscale/qssr/library.cpp"
		"${KYTY_SOURCE_DIR}/loader/selfImage.cpp"
	)
	target_include_directories(picture_qssr_library_tests PRIVATE ${inc_headers} "${KYTY_TESTS_DIR}")
	target_link_libraries(picture_qssr_library_tests PRIVATE common ZArchive::zarchive nlohmann_json::nlohmann_json Threads::Threads)
	target_compile_definitions(picture_qssr_library_tests PRIVATE KYTY_QSSR_KNOWN_BUILDS="${CMAKE_CURRENT_SOURCE_DIR}/beta/qssr/known-builds.json")

	if(BUILD_TESTING)
		add_test(NAME picture_qssr_library COMMAND $<TARGET_FILE:picture_qssr_library_tests>)
		add_dependencies(kyty_tests picture_qssr_library_tests)
	endif()
endif()

# The rules of the picture path's source (src/graphics/picture/README.md), checked on the files themselves.
add_executable(picture_rules_tests EXCLUDE_FROM_ALL "${KYTY_TESTS_DIR}/PictureRulesTests.cpp")
target_compile_definitions(picture_rules_tests PRIVATE
	KYTY_RULES_SOURCE_DIR="${KYTY_SOURCE_DIR}" KYTY_RULES_KNOWN="${KYTY_TESTS_DIR}/picture-rules-known.txt")

if(BUILD_TESTING)
	add_test(NAME picture_rules COMMAND $<TARGET_FILE:picture_rules_tests>)
	add_dependencies(kyty_tests picture_rules_tests)
endif()

# The upscaler's commands, tables and decisions for made-up frames of every route, compared word for word with
# tests/picture-golden, without a GPU, a game or a helper program. The modules are linked as they are, a new one without an edit here;
# systemMemory.cpp is not (the cases say what memory there is), nor are the backends, which need Vulkan or FidelityFX.
if(LINUX)
	file(GLOB picture_golden_src CONFIGURE_DEPENDS # (not framegen/'s folders: they need Vulkan, but for what is named below)
		"${KYTY_SOURCE_DIR}/graphics/picture/*/*.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/adapters/*/*.cpp")
	list(FILTER picture_golden_src EXCLUDE REGEX "/memory/systemMemory\.cpp$")
	list(APPEND picture_golden_src ${framegen_need_src} "${KYTY_SOURCE_DIR}/graphics/picture/framegen/mako/motion.cpp" "${KYTY_SOURCE_DIR}/common/standstill.cpp")
	add_executable(picture_golden_tests EXCLUDE_FROM_ALL
		"${KYTY_TESTS_DIR}/PictureGoldenTests.cpp"
		${picture_golden_src}
		"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativeUpscaler.cpp"
		"${KYTY_SOURCE_DIR}/graphics/native_gpu/frameLedgerHooks.cpp"
		"${KYTY_SOURCE_DIR}/graphics/native_gpu/frameLedgerStamp.cpp"
		"${KYTY_SOURCE_DIR}/common/liveFlags.cpp"
	)
	target_include_directories(picture_golden_tests PRIVATE ${inc_headers})
	target_compile_definitions(picture_golden_tests PRIVATE KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER=1
		KYTY_GOLDEN_DIR="${KYTY_TESTS_DIR}/picture-golden" KYTY_GOLDEN_PROFILES="${CMAKE_CURRENT_SOURCE_DIR}/beta/title-profiles")
	target_link_libraries(picture_golden_tests PRIVATE nlohmann_json::nlohmann_json fmt::fmt Vulkan::Headers Threads::Threads ${CMAKE_DL_LIBS})

	if(BUILD_TESTING)
		add_test(NAME picture_golden COMMAND $<TARGET_FILE:picture_golden_tests>)
		add_dependencies(kyty_tests picture_golden_tests)
	endif()

	# What a pass that nobody wants costs the thread that scans and translates the game's commands: no lock, no memory, no look at the game's, and a
	# bound on the instructions. In the same made-up machine.
	add_executable(picture_cost_tests EXCLUDE_FROM_ALL
		"${KYTY_TESTS_DIR}/PictureCostTests.cpp"
		${picture_golden_src}
		"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativeSafeForms.cpp"
		"${KYTY_SOURCE_DIR}/graphics/native_gpu/nativeUpscaler.cpp"
		"${KYTY_SOURCE_DIR}/graphics/native_gpu/frameLedgerHooks.cpp"
		"${KYTY_SOURCE_DIR}/graphics/native_gpu/frameLedgerStamp.cpp"
		"${KYTY_SOURCE_DIR}/common/liveFlags.cpp"
	)
	target_include_directories(picture_cost_tests PRIVATE ${inc_headers})
	target_compile_definitions(picture_cost_tests PRIVATE KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER=1
		KYTY_GOLDEN_PROFILES="${CMAKE_CURRENT_SOURCE_DIR}/beta/title-profiles")
	target_link_libraries(picture_cost_tests PRIVATE nlohmann_json::nlohmann_json fmt::fmt Vulkan::Headers Threads::Threads ${CMAKE_DL_LIBS})

	if(BUILD_TESTING)
		add_test(NAME picture_cost COMMAND $<TARGET_FILE:picture_cost_tests>)
		add_dependencies(kyty_tests picture_cost_tests)
	endif()

	# The same run with threads, over an emulator of the test's own: what the menu, the automatic start, the game and the worker do at the same time.
	add_executable(picture_run_tests EXCLUDE_FROM_ALL
		"${KYTY_TESTS_DIR}/PictureRunTests.cpp"
		"${KYTY_TESTS_DIR}/picture/main.cpp"
		${picture_golden_src}
		"${KYTY_SOURCE_DIR}/common/childLauncher.cpp"
	)
	target_include_directories(picture_run_tests PRIVATE ${inc_headers} "${KYTY_TESTS_DIR}")
	target_compile_definitions(picture_run_tests PRIVATE KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER=1 KYTY_UPSCALER_STARTS="${KYTY_TESTS_DIR}/upscaler-start.txt"
		KYTY_TITLE_PROFILES="${CMAKE_CURRENT_SOURCE_DIR}/beta/title-profiles")
	target_link_libraries(picture_run_tests PRIVATE nlohmann_json::nlohmann_json fmt::fmt Vulkan::Headers Threads::Threads)

	if(BUILD_TESTING)
		add_test(NAME picture_run COMMAND $<TARGET_FILE:picture_run_tests>)
		add_dependencies(kyty_tests picture_run_tests)
	endif()

	# Frame generation's side of the presenter against a scripted display. Its files are linked as they are; the pool, the scheduler, the
	# generators and the stage are the test's own.
	file(GLOB presenter_framegen_src CONFIGURE_DEPENDS "${KYTY_SOURCE_DIR}/graphics/presentation/window/frameGen*.cpp")
	# What a title is told by video out, with the pacing and without: the real videoOut.cpp with its thread on the test's own clock. It names most of the
	# emulator and the test calls little of it: what is not called is left without a definition (address 0, hence no PIE), what is called and missing crashes.
	add_executable(video_out_title_tests EXCLUDE_FROM_ALL "${KYTY_TESTS_DIR}/VideoOutTitleTests.cpp"
	"${KYTY_SOURCE_DIR}/common/liveFlags.cpp")
	target_include_directories(video_out_title_tests PRIVATE ${inc_headers})
	target_compile_options(video_out_title_tests PRIVATE -fno-pie)
	target_link_options(video_out_title_tests PRIVATE -no-pie LINKER:--unresolved-symbols=ignore-all)
	target_link_libraries(video_out_title_tests PRIVATE fmt::fmt Vulkan::Headers Threads::Threads)
	if(BUILD_TESTING)
		add_test(NAME video_out_title COMMAND $<TARGET_FILE:video_out_title_tests>)
		add_dependencies(kyty_tests video_out_title_tests)
	endif()

	# Who has the headset's controllers while Kyty's menu is open: the real gameMenu.cpp, linked in the same way.
	add_executable(menu_headset_tests EXCLUDE_FROM_ALL "${KYTY_TESTS_DIR}/MenuHeadsetTests.cpp")
	target_include_directories(menu_headset_tests PRIVATE ${inc_headers} "${KYTY_THIRD_PARTY_DIR}/imgui")
	target_compile_options(menu_headset_tests PRIVATE -fno-pie)
	target_link_options(menu_headset_tests PRIVATE -no-pie LINKER:--unresolved-symbols=ignore-all)
	target_link_libraries(menu_headset_tests PRIVATE common imgui fmt::fmt Vulkan::Headers SDL3::SDL3-static nlohmann_json::nlohmann_json Threads::Threads)
	if(BUILD_TESTING)
		add_test(NAME menu_headset COMMAND $<TARGET_FILE:menu_headset_tests>)
		add_dependencies(kyty_tests menu_headset_tests)
	endif()

	# What the menu writes for the next start: the real gameMenu.cpp with the real rules of its rows, linked in the same way.
	add_executable(menu_choices_tests EXCLUDE_FROM_ALL "${KYTY_TESTS_DIR}/MenuChoicesTests.cpp" ${kyty_image_options_src}
		"${KYTY_SOURCE_DIR}/graphics/presentation/overlayRules.cpp"
		"${KYTY_SOURCE_DIR}/graphics/presentation/overlayStates.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/control/cadenceSwitches.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/control/helixSwitches.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/control/lsfgSwitches.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/control/xefgSwitches.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/control/makoSwitches.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/control/switches.cpp")
	target_include_directories(menu_choices_tests PRIVATE ${inc_headers} "${KYTY_THIRD_PARTY_DIR}/imgui")
	target_compile_definitions(menu_choices_tests PRIVATE KYTY_TITLE_PROFILES="${CMAKE_CURRENT_SOURCE_DIR}/beta/title-profiles")
	target_compile_options(menu_choices_tests PRIVATE -fno-pie)
	target_link_options(menu_choices_tests PRIVATE -no-pie LINKER:--unresolved-symbols=ignore-all)
	target_link_libraries(menu_choices_tests PRIVATE common imgui fmt::fmt Vulkan::Headers SDL3::SDL3-static nlohmann_json::nlohmann_json Threads::Threads)
	if(BUILD_TESTING)
		add_test(NAME menu_choices COMMAND $<TARGET_FILE:menu_choices_tests>)
		add_dependencies(kyty_tests menu_choices_tests)
	endif()

	# The shipped patches from their files to their rows in the menu: the real gamePatch.cpp and gameMenu.cpp, linked in the same way.
	add_executable(menu_patches_tests EXCLUDE_FROM_ALL "${KYTY_TESTS_DIR}/MenuPatchesTests.cpp"
		"${KYTY_SOURCE_DIR}/loader/elf.cpp"
		"${KYTY_SOURCE_DIR}/loader/gamePatch.cpp"
		"${KYTY_SOURCE_DIR}/loader/timer.cpp")
	target_include_directories(menu_patches_tests PRIVATE ${inc_headers} "${KYTY_THIRD_PARTY_DIR}/imgui")
	target_compile_definitions(menu_patches_tests PRIVATE KYTY_PATCH_DIR="${CMAKE_CURRENT_SOURCE_DIR}/beta/patches")
	target_compile_options(menu_patches_tests PRIVATE -fno-pie)
	target_link_options(menu_patches_tests PRIVATE -no-pie LINKER:--unresolved-symbols=ignore-all)
	target_link_libraries(menu_patches_tests PRIVATE common imgui fmt::fmt Vulkan::Headers SDL3::SDL3-static nlohmann_json::nlohmann_json Zydis::Zydis Threads::Threads)
	if(BUILD_TESTING)
		add_test(NAME menu_patches COMMAND $<TARGET_FILE:menu_patches_tests>)
		add_dependencies(kyty_tests menu_patches_tests)
	endif()

	# The title's headset and its sources: the real headset.cpp and openxrHeadset.cpp with OpenXR's loader, linked in the same way.
	add_library(headset_made_up_runtime SHARED EXCLUDE_FROM_ALL "${KYTY_TESTS_DIR}/HeadsetMadeUpRuntime.cpp")
	set_target_properties(headset_made_up_runtime PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/headset")
	add_executable(headset_tests EXCLUDE_FROM_ALL "${KYTY_TESTS_DIR}/HeadsetTests.cpp" "${KYTY_SOURCE_DIR}/graphics/presentation/headset.cpp"
		"${KYTY_SOURCE_DIR}/graphics/presentation/openxrHeadset.cpp")
	set_target_properties(headset_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/headset")
	target_include_directories(headset_tests PRIVATE ${inc_headers})
	target_compile_options(headset_tests PRIVATE -fno-pie)
	target_link_options(headset_tests PRIVATE -no-pie LINKER:--unresolved-symbols=ignore-all)
	target_link_libraries(headset_tests PRIVATE common fmt::fmt Vulkan::Headers SDL3::SDL3-static OpenXR::openxr_loader Threads::Threads)
	add_dependencies(headset_tests headset_made_up_runtime)
	if(BUILD_TESTING)
		add_test(NAME headset COMMAND $<TARGET_FILE:headset_tests>)
		add_dependencies(kyty_tests headset_tests)
	endif()

	# Which start has a headset, and what a title's second executable keeps of it: the real main.cpp, emulator.cpp and loadExec.cpp, linked in the same way.
	add_executable(vr_start_tests EXCLUDE_FROM_ALL "${KYTY_TESTS_DIR}/VrStartTests.cpp" "${KYTY_SOURCE_DIR}/emulator.cpp" "${KYTY_SOURCE_DIR}/loader/loadExec.cpp"
		"${KYTY_SOURCE_DIR}/loader/elf.cpp" "${KYTY_SOURCE_DIR}/loader/vrSupport.cpp")
	target_include_directories(vr_start_tests PRIVATE ${inc_headers} "${PROJECT_BINARY_DIR}")
	target_compile_options(vr_start_tests PRIVATE -fno-pie)
	target_link_options(vr_start_tests PRIVATE -no-pie LINKER:--unresolved-symbols=ignore-all)
	target_link_libraries(vr_start_tests PRIVATE common fmt::fmt Vulkan::Headers nlohmann_json::nlohmann_json Threads::Threads)
	if(BUILD_TESTING)
		add_test(NAME vr_start COMMAND $<TARGET_FILE:vr_start_tests>)
		add_dependencies(kyty_tests vr_start_tests)
	endif()

	# The frame rate that the former performance overlay shows (KYTY_OVERLAY_NEW=0): the real performanceOverlay.cpp, linked in the same way.
	add_executable(performance_overlay_tests EXCLUDE_FROM_ALL "${KYTY_TESTS_DIR}/PerformanceOverlayTests.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/control/fallbacks.cpp" "${KYTY_SOURCE_DIR}/graphics/picture/control/fallbackStore.cpp" "${KYTY_SOURCE_DIR}/graphics/picture/control/optionRows.cpp")
	target_include_directories(performance_overlay_tests PRIVATE ${inc_headers} "${KYTY_THIRD_PARTY_DIR}/imgui") # (its headers: the test catches the text itself)
	target_compile_options(performance_overlay_tests PRIVATE -fno-pie)
	target_link_options(performance_overlay_tests PRIVATE -no-pie LINKER:--unresolved-symbols=ignore-all)
	target_link_libraries(performance_overlay_tests PRIVATE fmt::fmt Vulkan::Headers Threads::Threads)
	if(BUILD_TESTING)
		add_test(NAME performance_overlay COMMAND $<TARGET_FILE:performance_overlay_tests>)
		add_dependencies(kyty_tests performance_overlay_tests)
	endif()

	# The new one (overlayLive.h), fed from threads as in Kyty.
	add_executable(overlay_live_tests EXCLUDE_FROM_ALL "${KYTY_TESTS_DIR}/OverlayLiveTests.cpp"
		"${KYTY_SOURCE_DIR}/graphics/presentation/overlayRules.cpp" "${KYTY_SOURCE_DIR}/graphics/presentation/overlayLayout.cpp" "${KYTY_SOURCE_DIR}/graphics/presentation/overlayPaint.cpp"
		"${KYTY_SOURCE_DIR}/graphics/presentation/overlayStates.cpp" "${KYTY_SOURCE_DIR}/graphics/picture/control/fallbacks.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/control/fallbackStore.cpp" "${KYTY_SOURCE_DIR}/graphics/picture/control/optionRows.cpp" "${KYTY_SOURCE_DIR}/graphics/picture/control/optionValues.cpp")
	target_include_directories(overlay_live_tests PRIVATE ${inc_headers} "${KYTY_THIRD_PARTY_DIR}/imgui")
	target_compile_options(overlay_live_tests PRIVATE -fno-pie)
	target_link_options(overlay_live_tests PRIVATE -no-pie LINKER:--unresolved-symbols=ignore-all)
	target_link_libraries(overlay_live_tests PRIVATE imgui fmt::fmt Vulkan::Headers Threads::Threads)
	if(BUILD_TESTING)
		add_test(NAME overlay_live COMMAND $<TARGET_FILE:overlay_live_tests>)
		add_dependencies(kyty_tests overlay_live_tests)
	endif()

	# KytyLink's figures there, drawn by the real ImGui.
	add_executable(performance_overlay_link_tests EXCLUDE_FROM_ALL "${KYTY_TESTS_DIR}/PerformanceOverlayLinkTests.cpp"
		"${KYTY_SOURCE_DIR}/graphics/picture/control/fallbacks.cpp" "${KYTY_SOURCE_DIR}/graphics/picture/control/fallbackStore.cpp" "${KYTY_SOURCE_DIR}/graphics/picture/control/optionRows.cpp")
	target_include_directories(performance_overlay_link_tests PRIVATE ${inc_headers} "${KYTY_THIRD_PARTY_DIR}/imgui")
	target_compile_options(performance_overlay_link_tests PRIVATE -fno-pie)
	target_link_options(performance_overlay_link_tests PRIVATE -no-pie LINKER:--unresolved-symbols=ignore-all)
	target_link_libraries(performance_overlay_link_tests PRIVATE common imgui fmt::fmt Vulkan::Headers SDL3::SDL3-static Threads::Threads)
	if(BUILD_TESTING)
		add_test(NAME performance_overlay_link COMMAND $<TARGET_FILE:performance_overlay_link_tests>)
		add_dependencies(kyty_tests performance_overlay_link_tests)
	endif()

	# Three programs over one world (tests/presenterWorld.h): what may happen, how even the pictures are, and what becomes of an uneven game.
	foreach(name presenter_framegen presenter_pace presenter_uneven)
		string(REGEX REPLACE "^presenter_framegen$" "PresenterFrameGenTests" main ${name})
		string(REGEX REPLACE "^presenter_pace$" "PresenterPaceTests" main ${main})
		string(REGEX REPLACE "^presenter_uneven$" "PresenterUnevenTests" main ${main})
		add_executable(${name}_tests EXCLUDE_FROM_ALL
			"${KYTY_TESTS_DIR}/${main}.cpp"
			${presenter_framegen_src}
			"${KYTY_SOURCE_DIR}/graphics/picture/base/base.cpp"
			"${KYTY_SOURCE_DIR}/graphics/picture/control/cadenceSwitches.cpp"
			"${KYTY_SOURCE_DIR}/graphics/picture/control/fsr3Settings.cpp"
			"${KYTY_SOURCE_DIR}/graphics/picture/control/lsfgSwitches.cpp"
			"${KYTY_SOURCE_DIR}/graphics/picture/control/xefgSwitches.cpp"
			"${KYTY_SOURCE_DIR}/graphics/picture/control/makoSwitches.cpp"
			"${KYTY_SOURCE_DIR}/graphics/picture/control/makoVariant.cpp"
			"${KYTY_SOURCE_DIR}/graphics/picture/control/optionValues.cpp"
			"${KYTY_SOURCE_DIR}/graphics/picture/framegen/dynamicCadence.cpp"
			"${KYTY_SOURCE_DIR}/graphics/picture/framegen/paceLog.cpp"
			"${KYTY_SOURCE_DIR}/graphics/picture/framegen/realFramePace.cpp"
			"${KYTY_SOURCE_DIR}/graphics/picture/framegen/shownCounts.cpp"
			"${KYTY_SOURCE_DIR}/graphics/picture/framegen/slotPace.cpp")
		target_include_directories(${name}_tests PRIVATE ${inc_headers} "${KYTY_TESTS_DIR}")
		target_compile_definitions(${name}_tests PRIVATE KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER=1 KYTY_FLIP_DATA="${KYTY_TESTS_DIR}/data/flips")
		target_link_libraries(${name}_tests PRIVATE fmt::fmt Vulkan::Headers Threads::Threads)
		if(BUILD_TESTING)
			add_test(NAME ${name} COMMAND $<TARGET_FILE:${name}_tests>)
			add_dependencies(kyty_tests ${name}_tests)
		endif()
	endforeach()
endif()
