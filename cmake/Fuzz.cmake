# cmake/Fuzz.cmake - the fuzz harnesses of tests/fuzz (docs/fuzzing.md),
# included from CMakeLists.txt once the firmware objects and the core's
# source lists are defined.
#
#   -DFUZZ=ON (clang, build-fuzz/): build-fuzz/fuzz_<target>, libFuzzer
#       executables (staging, load, midi, sysexapi, api, display)
#   otherwise (FUZZ_REPLAY, on with LIBRARY): build/fuzz_replay, the same
#       harnesses with a main that runs given inputs once each, for the
#       regression inputs (tests/fuzz/regressions, tests/fuzz_replay.sh)

set(FUZZ_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz")
set(FUZZ_RUNTIME_TARGETS load midi sysexapi api)

# the core without JACK (the harnesses make no clients) as objects: the C
# API, the firmware thread, the MIDI ports, the loads and the state
function(fuzz_core_objects NAME)
	add_library(${NAME} OBJECT "${HOST}/lib/zynelectra.cpp" ${HOST_CORE_SOURCES})
	target_include_directories(${NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include"
		"${HOST}/core" "${HOST}/linux" "${HOST}/bsp")
	target_compile_options(${NAME} PRIVATE -Wall -Wno-unused-parameter ${SANITIZE_FLAGS})
	target_compile_definitions(${NAME} PRIVATE "ZE_BUILD_DESCRIPTION=\"electra-one fuzz\"")
endfunction()

# what a harness needs to compile against
function(fuzz_harness_flags TARGET)
	target_include_directories(${TARGET} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include"
		"${HOST}/core" "${HOST}/linux" "${HOST}/bsp" "${HOST}/widget" "${FUZZ_SRC}" "${FUZZ_SRC}/include")
	target_compile_definitions(${TARGET} PRIVATE
		"FUZZ_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
	target_compile_options(${TARGET} PRIVATE -Wall -Wno-unused-parameter)
	target_link_libraries(${TARGET} PRIVATE Threads::Threads ZLIB::ZLIB ${CMAKE_DL_LIBS})
	set_target_properties(${TARGET} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
endfunction()

# (WIDGET and LIBRARY are defined after this file: set when given)
if(FUZZ OR NOT DEFINED WIDGET OR WIDGET)
	find_package(Qt6 QUIET COMPONENTS Gui)
endif()

if(FUZZ)
	fuzz_core_objects(fuzzcore)
	set(FUZZ_LINK -fsanitize=fuzzer,address,undefined)
	set(FUZZ_FLAGS -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined
		-fno-omit-frame-pointer)

	add_executable(fuzz_staging "${FUZZ_SRC}/fuzz_staging.cpp" ${HOST_PRESETFILES_SOURCES})
	fuzz_harness_flags(fuzz_staging)
	target_compile_options(fuzz_staging PRIVATE ${FUZZ_FLAGS})
	target_link_options(fuzz_staging PRIVATE ${FUZZ_LINK})

	foreach(T IN LISTS FUZZ_RUNTIME_TARGETS)
		add_executable(fuzz_${T} "${FUZZ_SRC}/fuzz_${T}.cpp" "${FUZZ_SRC}/fuzz_common.cpp"
			$<TARGET_OBJECTS:fuzzcore> $<TARGET_OBJECTS:firmware>
			$<TARGET_OBJECTS:hostmemory_lib>)
		fuzz_harness_flags(fuzz_${T})
		target_compile_options(fuzz_${T} PRIVATE ${FUZZ_FLAGS})
		target_link_options(fuzz_${T} PRIVATE ${FUZZ_LINK} ${HOST_TASK_WRAPS})
	endforeach()

	if(Qt6Gui_FOUND)
		add_executable(fuzz_display "${FUZZ_SRC}/fuzz_display.cpp"
			"${HOST}/widget/ElectraReplay.cpp")
		fuzz_harness_flags(fuzz_display)
		target_compile_options(fuzz_display PRIVATE ${FUZZ_FLAGS})
		target_link_options(fuzz_display PRIVATE ${FUZZ_LINK})
		target_link_libraries(fuzz_display PRIVATE Qt6::Gui)
	else()
		message(WARNING "Qt 6 Gui not found: no fuzz_display")
	endif()
else()
	set(FUZZ_REPLAY_DEFAULT ON)
	if(DEFINED LIBRARY AND NOT LIBRARY)
		set(FUZZ_REPLAY_DEFAULT OFF)
	endif()
	option(FUZZ_REPLAY "build/fuzz_replay: the fuzz harnesses' regression inputs replayed"
		${FUZZ_REPLAY_DEFAULT})
	if(FUZZ_REPLAY)
		fuzz_core_objects(replaycore)
		set(REPLAY_SOURCES "${FUZZ_SRC}/replay_main.cpp" "${FUZZ_SRC}/fuzz_common.cpp"
			"${FUZZ_SRC}/fuzz_staging.cpp")
		foreach(T IN LISTS FUZZ_RUNTIME_TARGETS)
			list(APPEND REPLAY_SOURCES "${FUZZ_SRC}/fuzz_${T}.cpp")
		endforeach()
		add_executable(fuzz_replay ${REPLAY_SOURCES} $<TARGET_OBJECTS:replaycore>
			$<TARGET_OBJECTS:firmware> $<TARGET_OBJECTS:hostmemory_lib>)
		fuzz_harness_flags(fuzz_replay)
		target_compile_definitions(fuzz_replay PRIVATE FUZZ_REPLAY=1)
		target_compile_options(fuzz_replay PRIVATE ${SANITIZE_FLAGS})
		target_link_options(fuzz_replay PRIVATE ${SANITIZE_FLAGS} ${HOST_TASK_WRAPS})
		if(Qt6Gui_FOUND)
			target_sources(fuzz_replay PRIVATE "${FUZZ_SRC}/fuzz_display.cpp"
				"${HOST}/widget/ElectraReplay.cpp")
			target_compile_definitions(fuzz_replay PRIVATE FUZZ_WITH_DISPLAY=1)
			target_link_libraries(fuzz_replay PRIVATE Qt6::Gui)
		endif()
	endif()
endif()
