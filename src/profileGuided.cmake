# Profile-guided optimisation: the compiler decides what to put in line, how to lay code out and how to dispatch a switch by counts of a real run, not by
# guess. Clang's counting instrumentation, for a Zen 2 has no record of branches to sample.
#
#   KYTY_PGO=OFF     without a profile
#   KYTY_PGO=COUNT   an emulator that counts and writes the counts to KYTY_PGO_DIR (src/profileCounts.h); slower, never one to give out
#   KYTY_PGO=USE     (the default) an emulator built with KYTY_PGO_PROFILE, beside all other flags
#
# tools/pgo/kyty-pgo makes the profile out of the counts and says how much of it still fits the source. One that fits badly, or cannot be read, is a
# warning and never an error: what does not fit is compiled as without it. The compiler names each function that does not in the build's log
# (`kyty-pgo fits <profile> <log>` adds them up).
# A compiler older than the one that wrote the profile may not be able to read it: the present one is clang 23's, and clang 21 builds without it.
set(KYTY_PGO "USE" CACHE STRING "Profile-guided optimisation: OFF, COUNT or USE")
set_property(CACHE KYTY_PGO PROPERTY STRINGS OFF COUNT USE)
set(KYTY_PGO_PROFILE "${CMAKE_CURRENT_SOURCE_DIR}/tools/pgo/kyty.profdata" CACHE FILEPATH "The profile for KYTY_PGO=USE")
# What is counted, and compiled by the counts: the path of the game's GPU commands and of its pictures, on the threads that a game waits for. A run of a
# few minutes says what matters there. It does not for the rest, a codec or a file system: a function that no run has entered is left out of the profile and
# compiled as ever, but in one that was entered every branch that was not taken counts as cold. ALL is for finding out where the time of a new kind of
# run goes. Libraries (3rdparty) are never among them.
set(KYTY_PGO_SCOPE "GRAPHICS" CACHE STRING "GRAPHICS or ALL of Kyty's own sources")
set_property(CACHE KYTY_PGO_SCOPE PROPERTY STRINGS GRAPHICS ALL)
set(KYTY_PGO_UPDATE "single" CACHE STRING "How threads count together: single (some counts are lost) or atomic (slower)")

if(NOT KYTY_PGO MATCHES "^(OFF|COUNT|USE)$")
	message(FATAL_ERROR "KYTY_PGO must be OFF, COUNT or USE")
endif()

# kyty_pgo(<the emulator's sources>), in the folder of its target.
function(kyty_pgo)
	if(KYTY_PGO STREQUAL "OFF")
		return()
	endif()
	if(NOT CLANG OR NOT LINUX)
		message(STATUS "Profile: none, for KYTY_PGO=${KYTY_PGO} needs clang on Linux")
		return()
	endif()
	set(sources ${ARGN})
	list(FILTER sources INCLUDE REGEX "\\.cpp$")
	if(KYTY_PGO_SCOPE STREQUAL "GRAPHICS")
		list(FILTER sources INCLUDE REGEX "/src/graphics/")
		list(FILTER sources EXCLUDE REGEX "/src/graphics/shader/") # (the recompiler: at a game's start)
	endif()
	# A function of one file is known by its file's path: from the source folder on, so that a profile fits in every checkout.
	string(REGEX MATCHALL "/" slashes "${CMAKE_CURRENT_SOURCE_DIR}/")
	list(LENGTH slashes depth)
	set(names "-static-func-strip-dirname-prefix=${depth}") # (behind an -mllvm)
	# For the emulator alone. The tests compile many of the same sources, each for itself: they would need the runtime that counts, and by the profile they are another
	# program, whose functions it does not fit. (TARGET_PROPERTY: of the target that compiles the source.)
	set(emulator "$<BOOL:$<TARGET_PROPERTY:KYTY_PGO_TARGET>>")
	set_target_properties(kyty_emulator PROPERTIES KYTY_PGO_TARGET ON)

	if(KYTY_PGO STREQUAL "COUNT")
		message(STATUS "Profile: an emulator that counts (${KYTY_PGO_SCOPE}, ${KYTY_PGO_UPDATE}): slower, and not one to give out")
		set_property(SOURCE ${sources} APPEND PROPERTY COMPILE_OPTIONS
			"$<${emulator}:-fprofile-generate>" "$<${emulator}:-fprofile-update=${KYTY_PGO_UPDATE}>" "$<${emulator}:-mllvm>" "$<${emulator}:${names}>")
		target_compile_definitions(kyty_emulator PRIVATE KYTY_PGO_COUNT=1)
		target_link_options(kyty_emulator PRIVATE -fprofile-generate)
		return()
	endif()

	set(probe "${CMAKE_CURRENT_BINARY_DIR}/kytyPgoProbe.cpp")
	file(WRITE "${probe}" "int KytyPgoProbe() { return 0; }\n")
	if(NOT EXISTS "${KYTY_PGO_PROFILE}")
		message(WARNING "KYTY_PGO=USE: there is no ${KYTY_PGO_PROFILE}: built without a profile")
		return()
	endif()
	execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -fprofile-use=${KYTY_PGO_PROFILE} -Wno-everything -c "${probe}" -o "${probe}.o" RESULT_VARIABLE bad ERROR_VARIABLE why)
	if(bad)
		message(WARNING "KYTY_PGO=USE: this compiler cannot read ${KYTY_PGO_PROFILE}: built without a profile\n${why}")
		return()
	endif()
	# The probe reads the head of the file alone, and clang ends in a crash over damaged counts. The tool that belongs to the compiler reads all of it.
	execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -print-prog-name=llvm-profdata OUTPUT_VARIABLE profdata OUTPUT_STRIP_TRAILING_WHITESPACE)
	if(IS_ABSOLUTE "${profdata}" AND EXISTS "${profdata}")
		execute_process(COMMAND "${profdata}" show --all-functions --counts "${KYTY_PGO_PROFILE}" RESULT_VARIABLE bad OUTPUT_QUIET ERROR_VARIABLE why)
		if(bad)
			message(WARNING "KYTY_PGO=USE: ${KYTY_PGO_PROFILE} is damaged: built without a profile\n${why}")
			return()
		endif()
	endif()
	message(STATUS "Profile: ${KYTY_PGO_PROFILE} (${KYTY_PGO_SCOPE})")
	execute_process(COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/tools/pgo/kyty-pgo" age "${KYTY_PGO_PROFILE}" WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
		RESULT_VARIABLE old OUTPUT_VARIABLE says ERROR_VARIABLE says OUTPUT_STRIP_TRAILING_WHITESPACE)
	if(old EQUAL 0)
		message(STATUS "Profile: ${says}")
	else()
		message(WARNING "Profile: ${says}")
	endif()
	# (By default clang is silent about an inline function or a template that does not fit: then nobody could tell how much does.)
	set_property(SOURCE ${sources} APPEND PROPERTY COMPILE_OPTIONS "$<${emulator}:-fprofile-use=${KYTY_PGO_PROFILE}>" "$<${emulator}:-mllvm>" "$<${emulator}:${names}>"
		"$<${emulator}:-mllvm>" "$<${emulator}:-no-pgo-warn-mismatch-comdat-weak=false>")
	# Another profile compiles the emulator's sources anew, by its hash among their flags, and not the tests'.
	file(SHA256 "${KYTY_PGO_PROFILE}" hash)
	string(SUBSTRING "${hash}" 0 12 hash)
	set_property(SOURCE ${sources} APPEND PROPERTY COMPILE_OPTIONS "$<${emulator}:-DKYTY_PGO_PROFILE_HASH=${hash}>")
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${KYTY_PGO_PROFILE}")
endfunction()

if(BUILD_TESTING)
	find_package(Python3 COMPONENTS Interpreter QUIET)
	if(Python3_Interpreter_FOUND)
		add_test(NAME kyty_pgo COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/pgo/test_kyty_pgo.py")
	endif()
endif()

# The writer of the counts, with the compiler's runtime (tests/ProfileCountsTests.cpp).
if(CLANG AND LINUX)
	find_package(Threads REQUIRED)
	add_executable(profile_counts_tests EXCLUDE_FROM_ALL "${KYTY_TESTS_DIR}/ProfileCountsTests.cpp" "${KYTY_SOURCE_DIR}/profileCounts.cpp")
	target_include_directories(profile_counts_tests PRIVATE "${KYTY_SOURCE_DIR}")
	target_compile_definitions(profile_counts_tests PRIVATE KYTY_PGO_COUNT=1)
	target_compile_options(profile_counts_tests PRIVATE -fprofile-generate)
	target_link_options(profile_counts_tests PRIVATE -fprofile-generate)
	target_link_libraries(profile_counts_tests PRIVATE Threads::Threads)
	if(BUILD_TESTING)
		add_test(NAME profile_counts COMMAND $<TARGET_FILE:profile_counts_tests>)
		add_dependencies(kyty_tests profile_counts_tests)
	endif()
endif()
