# Profile-guided optimisation: the compiler decides what to put in line, how to lay code out and how to dispatch a switch by counts of a real run, not by
# guess. Clang's counting instrumentation, for a Zen 2 has no record of branches to sample.
#
#   KYTY_PGO=OFF     without a profile
#   KYTY_PGO=COUNT   an emulator that counts and writes the counts to KYTY_PGO_DIR (src/profileCounts.h); slower, never one to give out
#   KYTY_PGO=USE     (the default) an emulator built with KYTY_PGO_PROFILE, beside all other flags
#
# tools/pgo/kyty-pgo makes the profile out of the counts and says how much of it still fits the source. One that fits badly, or cannot be read, is a
# warning and never an error: what does not fit is compiled as without it.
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
		message(WARNING "KYTY_PGO=${KYTY_PGO} needs clang on Linux: left out")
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

	if(KYTY_PGO STREQUAL "COUNT")
		message(STATUS "Profile: an emulator that counts (${KYTY_PGO_SCOPE}, ${KYTY_PGO_UPDATE})")
		# For the emulator alone: the tests would need the runtime too. (TARGET_PROPERTY: of the target that compiles the source.)
		set(counts "$<BOOL:$<TARGET_PROPERTY:KYTY_PGO_COUNTS>>")
		set_property(SOURCE ${sources} APPEND PROPERTY COMPILE_OPTIONS
			"$<${counts}:-fprofile-generate>" "$<${counts}:-fprofile-update=${KYTY_PGO_UPDATE}>" "$<${counts}:-mllvm>" "$<${counts}:${names}>")
		set_target_properties(kyty_emulator PROPERTIES KYTY_PGO_COUNTS ON)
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
	message(STATUS "Profile: ${KYTY_PGO_PROFILE} (${KYTY_PGO_SCOPE})")
	execute_process(COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/tools/pgo/kyty-pgo" age "${KYTY_PGO_PROFILE}" WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
		RESULT_VARIABLE old OUTPUT_VARIABLE says ERROR_VARIABLE says OUTPUT_STRIP_TRAILING_WHITESPACE)
	if(old EQUAL 0)
		message(STATUS "Profile: ${says}")
	else()
		message(WARNING "Profile: ${says}")
	endif()
	set_property(SOURCE ${sources} APPEND PROPERTY COMPILE_OPTIONS "-fprofile-use=${KYTY_PGO_PROFILE}" -mllvm "${names}")
	set_property(SOURCE ${sources} APPEND PROPERTY OBJECT_DEPENDS "${KYTY_PGO_PROFILE}")
endfunction()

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
