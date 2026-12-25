# CMakeLists.txt - Anton: the Electra One mk1 firmware on the Linux desktop
# (see PLAN.md and README.md)
#
#   cmake -S . -B build -G Ninja && cmake --build build      -> build/anton
#   options: -DSANITIZE=ON (ASan + UBSan), -DSANITIZE_THREAD=ON (TSan), -DPROFILE=ON,
#            -DZERO_MALLOC=OFF, -DHIRES=OFF, -DJACK=OFF, -DLIBRARY=OFF, -DWIDGET=OFF,
#            -DOPEN_FONTS=OFF (the unit's own 1x faces), -DLV2=OFF
#   install: cmake --install build [--prefix /usr]: lib/libanton.so.1 (+ the dev
#            symlink, include/anton.h, anton_hostio.h, lib/pkgconfig/anton.pc), the
#            AntonWidget module in ANTON_QML_DIR (default lib/zynthian/qml), bin/anton
#            with HIRES, the LV2 plugin in ANTON_LV2_DIR (default lib/lv2/anton.lv2)
#   also build/libanton.so: the core as a library (include/anton.h),
#   build/qml/AntonWidget: the QML module that draws its Lua widgets, and
#   build/anton.lv2: the LV2 plugin's bundle (plugins/lv2, with LV2 headers)
#
# The firmware's source lists and include paths are its Makefile's, as make
# evaluates them for APPPATH=apps/controller (cmake/MakeVars.cmake,
# mk_query). The hardware libraries and the Teensy core are left out and
# replaced by host/.
#
cmake_minimum_required(VERSION 3.20)
project(anton VERSION 0.1.0 LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# the real-time guard (docs/native-timing-plan.md T0): Lua and the
# library's firmware entry points abort on a thread that runs
# MidiCycle::cycle (host/bsp/hostapi.h hostRealtimeGuard). On in every
# build but Release and MinSizeRel (the default RelWithDebInfo, CI's)
if(CMAKE_BUILD_TYPE MATCHES "^(Release|MinSizeRel)$")
	set(RT_GUARD_DEFAULT OFF)
else()
	set(RT_GUARD_DEFAULT ON)
endif()
option(RT_GUARD "abort when Lua or the firmware is entered on a real-time thread" ${RT_GUARD_DEFAULT})
if(RT_GUARD)
	add_compile_definitions(ANTON_RT_GUARD=1)
endif()

set(FW "${CMAKE_CURRENT_SOURCE_DIR}/firmware-mk1")
set(HOST "${CMAKE_CURRENT_SOURCE_DIR}/host")
set(FW_APPPATH apps/controller)

include(cmake/MakeVars.cmake)
mk_query(FW_ "${FW}" "APPPATH=${FW_APPPATH}"
	C_FILES CPP_FILES APPC_FILES APPCPP_FILES TC_FILES TCPP_FILES LC_FILES LCPP_FILES
	INC L_INC L_APP_INC CPPFLAGS CXXFLAGS)

# gnu++17, as the firmware's Makefile
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)

# --- the firmware sources -------------------------------------------------

# the libraries replaced by host/ (PLAN.md 3.1)
# (lib/FT5x16 is kept: it runs on the host i2c_t3, host/input/i2c_t3.h)
set(FW_REPLACED_LIBS ADC BU21072 i2c_t3 RA8876 SdFat SEGGER_RTT USBHost_t36)
list(JOIN FW_REPLACED_LIBS "|" REPLACED)

set(FW_SOURCES ${FW_C_FILES} ${FW_CPP_FILES} ${FW_APPC_FILES} ${FW_APPCPP_FILES}
	${FW_LC_FILES} ${FW_LCPP_FILES})
list(FILTER FW_SOURCES EXCLUDE REGEX "^lib/(${REPLACED})/")
# src/Lua/luaBridge.cpp and src/Lua/luabridge.cpp are the same blob under
# two names (on a case-insensitive file system they are one file); build one
list(REMOVE_ITEM FW_SOURCES src/Lua/luaBridge.cpp)
# the Teensy core (bsp/): only its portable files; the rest is host/bsp
set(FW_CORE_SOURCES bsp/Print.cpp bsp/Stream.cpp)
foreach(F IN LISTS FW_CORE_SOURCES)
	if(NOT F IN_LIST FW_TCPP_FILES)
		message(FATAL_ERROR "${F} is no longer in the firmware Makefile's core list")
	endif()
endforeach()
list(APPEND FW_SOURCES ${FW_CORE_SOURCES})
list(TRANSFORM FW_SOURCES PREPEND "${FW}/")

# include paths: host/ first (it shadows the replaced headers), then the
# firmware's in the Makefile's order
set(FW_INCLUDES)
foreach(FLAG IN LISTS FW_CPPFLAGS FW_INC FW_L_INC FW_L_APP_INC)
	if(FLAG MATCHES "^-I(.*)$")
		get_filename_component(DIR "${CMAKE_MATCH_1}" ABSOLUTE BASE_DIR "${FW}")
		list(APPEND FW_INCLUDES "${DIR}")
	endif()
endforeach()
set(FW_DEFINES)
foreach(FLAG IN LISTS FW_CPPFLAGS)
	if(FLAG MATCHES "^-D(.*)$")
		list(APPEND FW_DEFINES "${CMAKE_MATCH_1}")
	endif()
endforeach()
set(HOST_INCLUDES "${HOST}/bsp" "${HOST}/ra8876" "${HOST}/storage" "${HOST}/input"
	"${HOST}/usbhost")

# the flags of everything that includes firmware headers. -fshort-enums as
# the firmware (it is an ABI: the layouts of classes shared with host/
# depend on it); -funsigned-char as arm-none-eabi, where char is unsigned
set(FW_FLAGS -fshort-enums -funsigned-char -ffunction-sections -fdata-sections
	-include "${HOST}/hostcompat.h")
set(FW_CXX_FLAGS -fexceptions -Wno-reorder)
# clang refuses C++17's removed "register" (lib/TaskScheduler) unless told
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
	list(APPEND FW_CXX_FLAGS -Wno-register)
endif()

option(SANITIZE "AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(ZERO_MALLOC "zeroed allocations (host/bsp/hostmemory.cpp)" ON)
# the firmware's behavioural trace (the Makefile's TRACE=1), written to the
# file given with --trace (host/bsp/hosttrace.cpp): for the compatibility
# harness, tools/compat_replay.py. Use its own build directory.
option(TRACE "the firmware's behavioural trace (build-trace/)" OFF)
# the firmware's 1x faces cut from open typefaces (Liberation Sans, DejaVu Sans
# Mono, Open Sans: firmware-mk1/src/Graphics/Fonts/FontsOpen.inc, makefont.py
# --open) with the unit's cells, baselines and advances; OFF draws the unit's
# own (Fonts.inc), which the device build always does
option(OPEN_FONTS "the open 1x faces (FontsOpen.inc) rather than the unit's" ON)
option(SANITIZE_THREAD "ThreadSanitizer (build-tsan/; not with SANITIZE)" OFF)
# frame pointers everywhere, for perf record --call-graph fp (build-prof/;
# README "Profiling")
option(PROFILE "frame pointers for profiling with perf" OFF)
if(PROFILE)
	add_compile_options(-fno-omit-frame-pointer -mno-omit-leaf-frame-pointer)
endif()
# the libFuzzer harnesses (tests/fuzz, docs/fuzzing.md): clang only, in
# their own build directory (build-fuzz/); everything instrumented for
# libFuzzer, ASan and UBSan (a UBSan report is a crash), and only the
# harnesses built
option(FUZZ "the libFuzzer harnesses with ASan + UBSan (clang; build-fuzz/)" OFF)
if(FUZZ)
	if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
		message(FATAL_ERROR "FUZZ needs clang (-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++)")
	endif()
	set(SANITIZE_FLAGS -fsanitize=fuzzer-no-link,address,undefined
		-fno-sanitize-recover=undefined -fno-omit-frame-pointer)
elseif(SANITIZE)
	set(SANITIZE_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer)
elseif(SANITIZE_THREAD)
	set(SANITIZE_FLAGS -fsanitize=thread -fno-omit-frame-pointer)
	# Lua's errors by __builtin_setjmp/__builtin_longjmp (host/hostcompat.h)
	add_compile_definitions(HOST_TSAN_LUA=1)
endif()

# --- host/ ----------------------------------------------------------------

# the board layer and the replaced libraries: built with the firmware's flags
file(GLOB HOST_BOARD_SOURCES CONFIGURE_DEPENDS
	"${HOST}/bsp/*.cpp" "${HOST}/bsp/*.c" "${HOST}/bsp/usb/*.c"
	"${HOST}/ra8876/*.cpp" "${HOST}/storage/*.cpp" "${HOST}/input/*.cpp"
	"${HOST}/usbhost/*.cpp")

# the firmware's tasks and timer callbacks, counted by host/bsp/hosttasks.cpp
# through --wrap at the link (each is "void name(void)")
set(HOST_TASKS readPots readButtons readPotTouch readLCDTouch processMidi sendMidi
	processSysex repaintGraphics refreshMidiIndicators userTask runScheduled runTimer
	scanUSBHost collectGarbage monitorFreeMemory readMidi readCtrlMidi spinnerTick runMidiClock)
set(HOST_TASKS_INC "")
set(HOST_TASK_WRAPS)
foreach(TASK IN LISTS HOST_TASKS)
	string(LENGTH "${TASK}" LEN)
	string(APPEND HOST_TASKS_INC "#define HOST_TASK_LEN_${TASK} \"${LEN}\"\nHOST_TASK(${TASK})\n")
	list(APPEND HOST_TASK_WRAPS "LINKER:--wrap=_Z${LEN}${TASK}v")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/generated/hosttasks.inc" CONTENT "${HOST_TASKS_INC}")

# the heap (host/bsp/hostmemory.cpp) differs between the standalone (the
# wrapped allocator, the RAM model) and the library (neither): built per
# target, below
list(REMOVE_ITEM HOST_BOARD_SOURCES "${HOST}/bsp/hostmemory.cpp")

# the flags of a target built from firmware headers
function(firmware_flags TARGET)
	target_include_directories(${TARGET} PRIVATE ${HOST_INCLUDES} ${FW_INCLUDES}
		"${CMAKE_BINARY_DIR}/generated")
	if(TRACE)
		target_compile_definitions(${TARGET} PRIVATE ELECTRA_TRACE=1
			ELECTRA_TRACE_BUFFER_SIZE=32768 BUFFER_SIZE_UP=64
			SEGGER_RTT_MAX_NUM_UP_BUFFERS=2 SEGGER_RTT_MAX_NUM_DOWN_BUFFERS=1)
	endif()
	target_compile_definitions(${TARGET} PRIVATE ${FW_DEFINES} ANTON_HOST=1)
	if(OPEN_FONTS)
		target_compile_definitions(${TARGET} PRIVATE ANTON_OPEN_FONTS=1)
	endif()
	target_compile_options(${TARGET} PRIVATE ${FW_FLAGS} ${SANITIZE_FLAGS}
		$<$<COMPILE_LANGUAGE:CXX>:${FW_CXX_FLAGS}> -Wno-deprecated-declarations)
	# the core is built once for the standalone and the library: position
	# independent, its symbols hidden (the library exports only anton_*; Lua's
	# and the Arduino names stay inside it)
	set_target_properties(${TARGET} PROPERTIES POSITION_INDEPENDENT_CODE ON
		C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
endfunction()

add_library(firmware OBJECT ${FW_SOURCES} ${HOST_BOARD_SOURCES})
firmware_flags(firmware)
# warnings: the firmware's own -Wall; none for the third-party libraries
set_source_files_properties(${FW_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")
set_source_files_properties(${HOST_BOARD_SOURCES} PROPERTIES COMPILE_OPTIONS
	"-Wall;-Wno-unused-parameter")
# zynthian's zynmpe (third_party/zynmpe, vendored byte for byte; docs/mpe-plan.md
# B1): the MPE decoder and encoder of host/bsp/hostmpe.h, in the board layer
# (the standalone, the library, the fuzz harnesses)
set(ZYNMPE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zynmpe/mpe_zones.c"
	"${CMAKE_CURRENT_SOURCE_DIR}/third_party/zynmpe/mpe_decode.c"
	"${CMAKE_CURRENT_SOURCE_DIR}/third_party/zynmpe/mpe_alloc.c"
	"${CMAKE_CURRENT_SOURCE_DIR}/third_party/zynmpe/mpe_encode.c")
target_sources(firmware PRIVATE ${ZYNMPE_SOURCES})
set_source_files_properties(${ZYNMPE_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")

# the standalone's heap: wrapped, zeroed unless ZERO_MALLOC is off
add_library(hostmemory OBJECT "${HOST}/bsp/hostmemory.cpp")
firmware_flags(hostmemory)
target_compile_options(hostmemory PRIVATE -Wall -Wno-unused-parameter)
if(NOT ZERO_MALLOC)
	target_compile_definitions(hostmemory PRIVATE HOST_NO_ZERO_MALLOC=1)
endif()
# the library's: the process's own allocator, the "unlimited" RAM model
add_library(hostmemory_lib OBJECT "${HOST}/bsp/hostmemory.cpp")
firmware_flags(hostmemory_lib)
target_compile_options(hostmemory_lib PRIVATE -Wall -Wno-unused-parameter)
target_compile_definitions(hostmemory_lib PRIVATE HOST_NO_ZERO_MALLOC=1 HOST_NO_MALLOC_WRAP=1)

# the core's host side (no firmware headers): the firmware thread
# (host/core), the MIDI ports, the JACK client, the preset loads and the
# state (host/linux); built into both the standalone and the library
set(HOST_PRESETFILES_SOURCES "${HOST}/linux/presetfiles.cpp" "${HOST}/linux/eproj.cpp"
	"${HOST}/linux/pyjson.cpp")
set(HOST_CORE_SOURCES "${HOST}/core/runtime.cpp" "${HOST}/linux/midi.cpp"
	"${HOST}/linux/midicycle.cpp"
	"${HOST}/linux/load.cpp" "${HOST}/linux/state.cpp" "${HOST}/linux/portmap.cpp"
	${HOST_PRESETFILES_SOURCES})
set(HOST_CORE_JACK_SOURCES "${HOST}/linux/jackmidi.cpp")
# the C API (include/anton.h, include/anton_hostio.h)
set(HOST_LIB_SOURCES "${HOST}/lib/anton.cpp" "${HOST}/lib/hostio.cpp")

find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
find_package(PkgConfig)
option(JACK "the JACK MIDI client (--midi jack), when JACK is found" ON)
if(PkgConfig_FOUND AND JACK)
	pkg_check_modules(JACK2 IMPORTED_TARGET jack)
endif()

# build/presetfiles: the card's files for a preset or a state as the core
# writes them (host/linux/presetfiles.h), on the command line with the
# arguments of tools/load_preset.py and tools/state_tool.py restore; the
# comparison test's driver (tests/presetfiles_test.py)
add_executable(presetfiles "${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/presetfiles.cpp"
	${HOST_PRESETFILES_SOURCES})
target_include_directories(presetfiles PRIVATE "${HOST}/linux")
target_compile_options(presetfiles PRIVATE -Wall -Wextra -Wno-unused-parameter ${SANITIZE_FLAGS})
target_link_options(presetfiles PRIVATE ${SANITIZE_FLAGS})
set_target_properties(presetfiles PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

# the fuzz harnesses (FUZZ) and, in the other builds, build/fuzz_replay:
# their regression inputs replayed (tests/fuzz_replay.sh)
include(cmake/Fuzz.cmake)
if(FUZZ)
	return()
endif()

# --- libanton.so: the core as a library, the C API of
# include/anton.h (docs/zynthian-inprocess-plan.md, README "The
# library"). No Qt, no wrapped allocator, only anton_* exported.
option(LIBRARY "libanton.so" ON)
if(LIBRARY)
	add_library(libanton SHARED ${HOST_LIB_SOURCES} ${HOST_CORE_SOURCES}
		$<TARGET_OBJECTS:firmware> $<TARGET_OBJECTS:hostmemory_lib>)
	target_include_directories(libanton PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include"
		"${HOST}/core" "${HOST}/linux" "${HOST}/bsp" "${HOST}/lib")
	target_compile_options(libanton PRIVATE -Wall -Wno-unused-parameter ${SANITIZE_FLAGS})
	# target libanton (the executable is target anton): libanton.so.1, the
	# soname's number the ABI's (bumped on an incompatible change)
	set_target_properties(libanton PROPERTIES OUTPUT_NAME anton VERSION 1.0.0 SOVERSION 1
		C_VISIBILITY_PRESET hidden
		CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
		LINK_DEPENDS "${HOST}/lib/anton.map")
	execute_process(COMMAND git describe --always --dirty
		WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" OUTPUT_VARIABLE ANTON_DESCRIBE
		OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
	target_compile_definitions(libanton PRIVATE "ANTON_BUILD_DESCRIPTION=\"anton-ctrl ${ANTON_DESCRIBE}\"")
	target_link_options(libanton PRIVATE "LINKER:--gc-sections" "LINKER:--as-needed"
		"LINKER:--version-script=${HOST}/lib/anton.map" "LINKER:--no-undefined"
		"LINKER:--exclude-libs,ALL" ${HOST_TASK_WRAPS} ${SANITIZE_FLAGS})
	# no zlib: its one user, the PNG writer of host/ra8876/hostscreen.cpp (screenshots),
	# is not reached in the library, and --gc-sections drops it
	target_link_libraries(libanton PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
	if(JACK AND JACK2_FOUND)
		target_sources(libanton PRIVATE ${HOST_CORE_JACK_SOURCES})
		target_compile_definitions(libanton PRIVATE HOST_WITH_JACK=1)
		target_link_libraries(libanton PRIVATE PkgConfig::JACK2)
	endif()
endif()

# the Linux front end: main loop, control port (no firmware headers)
file(GLOB HOST_LINUX_SOURCES CONFIGURE_DEPENDS "${HOST}/linux/*.cpp" "${HOST}/core/*.cpp")
if(HOST_LINUX_SOURCES)
	add_executable(anton ${HOST_LINUX_SOURCES} $<TARGET_OBJECTS:firmware>
		$<TARGET_OBJECTS:hostmemory>)
	target_include_directories(anton PRIVATE "${HOST}/linux" "${HOST}/core" "${HOST}/bsp")
	target_compile_options(anton PRIVATE -Wall -Wno-unused-parameter ${SANITIZE_FLAGS})
	# the allocator is wrapped (host/bsp/hostmemory.cpp); unused code is
	# dropped, as in the firmware's own link
	# the wrappers have default visibility and are exported (hostmemory.cpp:
	# with musl the linker wraps the shared libraries' unversioned malloc
	# references too, and refuses hidden wrappers), so glibc and musl link
	# alike
	target_link_options(anton PRIVATE "LINKER:--gc-sections"
		"LINKER:--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free"
		"LINKER:--export-dynamic-symbol=__wrap_malloc,--export-dynamic-symbol=__wrap_calloc"
		"LINKER:--export-dynamic-symbol=__wrap_realloc,--export-dynamic-symbol=__wrap_free"
		${HOST_TASK_WRAPS} ${SANITIZE_FLAGS})
	target_link_libraries(anton PRIVATE Threads::Threads ZLIB::ZLIB)
	# the ALSA sequencer client (host/linux/alsamidi.cpp), when ALSA is there
	if(PkgConfig_FOUND)
		pkg_check_modules(ALSA IMPORTED_TARGET alsa)
	endif()
	if(ALSA_FOUND)
		target_compile_definitions(anton PRIVATE HOST_WITH_ALSA=1)
		target_link_libraries(anton PRIVATE PkgConfig::ALSA)
	else()
		message(WARNING "ALSA not found: building without the sequencer client")
		list(REMOVE_ITEM HOST_LINUX_SOURCES "${HOST}/linux/alsamidi.cpp")
		set_property(TARGET anton PROPERTY SOURCES ${HOST_LINUX_SOURCES} $<TARGET_OBJECTS:firmware>
			$<TARGET_OBJECTS:hostmemory>)
	endif()
	# the JACK MIDI client and transport (host/linux/jackmidi.cpp, --midi
	# jack), when JACK (jack2 or pipewire-jack) is there
	if(JACK AND JACK2_FOUND)
		target_compile_definitions(anton PRIVATE HOST_WITH_JACK=1)
		target_link_libraries(anton PRIVATE PkgConfig::JACK2)
	else()
		if(JACK)
			message(WARNING "JACK not found: building without the JACK MIDI client")
		endif()
		get_property(ANTON_SOURCES TARGET anton PROPERTY SOURCES)
		list(REMOVE_ITEM ANTON_SOURCES "${HOST}/linux/jackmidi.cpp")
		set_property(TARGET anton PROPERTY SOURCES ${ANTON_SOURCES})
	endif()
	# the hi-res display (host/hires, --hires N), when Qt 6 is there: built
	# with the host's flags, not the firmware's (Qt's ABI and -fshort-enums
	# do not mix); it meets the firmware side only in host/bsp/hosthires.h
	option(HIRES "the hi-res display with Qt 6 (--hires N), when Qt 6 is found" ON)
	if(HIRES)
		find_package(Qt6 QUIET COMPONENTS Gui)
	endif()
	if(HIRES AND Qt6Gui_FOUND)
		target_sources(anton PRIVATE "${HOST}/hires/hires.cpp" "${HOST}/qt/qtapp.cpp")
		target_include_directories(anton PRIVATE "${HOST}/qt" "${HOST}/hires")
		target_compile_definitions(anton PRIVATE HOST_WITH_HIRES=1)
		target_link_libraries(anton PRIVATE Qt6::Gui)
	elseif(HIRES)
		message(WARNING "Qt 6 not found: building without the hi-res display")
	endif()
	# the window: the Qt Quick front end (host/qt; docs/qt-frontend-plan.md),
	# when Qt 6 Quick is there: QML compiled in (module Anton). Without it
	# the build is headless only
	option(QTQUICK "the window, the Qt Quick front end, when Qt 6 Quick is found" ON)
	if(HIRES AND Qt6Gui_FOUND AND QTQUICK)
		find_package(Qt6 QUIET COMPONENTS Quick Qml)
	endif()
	if(HIRES AND Qt6Gui_FOUND AND QTQUICK AND Qt6Quick_FOUND)
		set_target_properties(anton PROPERTIES AUTOMOC ON)
		foreach(qml Main Knob HwButton)
			set_source_files_properties("${HOST}/qt/qml/${qml}.qml" PROPERTIES
				QT_RESOURCE_ALIAS "${qml}.qml")
		endforeach()
		qt_add_qml_module(anton
			URI Anton
			VERSION 1.0
			NO_RESOURCE_TARGET_PATH
			QML_FILES "${HOST}/qt/qml/Main.qml" "${HOST}/qt/qml/Knob.qml"
				"${HOST}/qt/qml/HwButton.qml"
			SOURCES "${HOST}/qt/ScreenItem.h" "${HOST}/qt/ScreenItem.cpp"
				"${HOST}/qt/PanelBackend.h" "${HOST}/qt/PanelBackend.cpp"
				"${HOST}/qt/frontend.cpp")
		target_compile_definitions(anton PRIVATE HOST_WITH_QTQUICK=1)
		target_link_libraries(anton PRIVATE Qt6::Quick Qt6::Qml)
	elseif(QTQUICK AND HIRES AND Qt6Gui_FOUND)
		message(WARNING "Qt 6 Quick not found: building without the window (headless only)")
	elseif(NOT (HIRES AND Qt6Gui_FOUND))
		message(WARNING "no Qt 6 (or HIRES off): building without the window (headless only)")
	endif()
	set_target_properties(anton PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()

# --- the AntonWidget QML module (host/widget; docs/display-list.md):
# the item that replays libanton's Lua widget display lists, loaded into
# zynthian's PySide6 application from build/qml (import AntonWidget). Qt 6.12
# (the baseline on every target: a plugin built with a newer minor version
# than the Qt it is loaded into is refused), public API only; it links
# neither the library nor Lua, and the core stays Qt-free.
option(WIDGET "the AntonWidget QML module, when Qt 6.12 Quick is found" ON)
if(WIDGET)
	find_package(Qt6 6.12 QUIET COMPONENTS Gui Quick Qml)
endif()
if(WIDGET AND Qt6Quick_FOUND)
	qt_policy(SET QTP0001 NEW)
	qt_add_qml_module(antonwidget
		URI AntonWidget
		VERSION 1.0
		PLUGIN_TARGET antonwidget
		OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/qml/AntonWidget"
		SOURCES "${HOST}/widget/AntonWidget.h" "${HOST}/widget/AntonWidget.cpp"
			"${HOST}/widget/AntonReplay.h" "${HOST}/widget/AntonReplay.cpp")
	set_target_properties(antonwidget PROPERTIES AUTOMOC ON)
	target_include_directories(antonwidget PRIVATE "${HOST}/widget")
	target_compile_options(antonwidget PRIVATE -Wall ${SANITIZE_FLAGS})
	# only the Qt libraries it uses (Qt6::Quick's link interface brings OpenGL and
	# Network)
	target_link_options(antonwidget PRIVATE "LINKER:--as-needed" ${SANITIZE_FLAGS})
	target_link_libraries(antonwidget PRIVATE Qt6::Quick Qt6::Gui Qt6::Qml)
elseif(WIDGET)
	message(WARNING "Qt 6.12 Quick not found: building without the AntonWidget QML module")
endif()

# --- install (packaging/alpine/APKBUILD; nura-builds packages it): the library
# and its header and pkg-config file, the AntonWidget module where zynthian
# looks for it, the emulator when it has its window (HIRES), and the presets.
include(GNUInstallDirs)
set(ANTON_QML_DIR "${CMAKE_INSTALL_LIBDIR}/zynthian/qml" CACHE STRING
	"where the AntonWidget QML module is installed (AntonWidget/ under it)")
if(TARGET libanton)
	install(TARGETS libanton
		LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT runtime NAMELINK_COMPONENT dev)
	install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/include/anton.h"
		"${CMAKE_CURRENT_SOURCE_DIR}/include/anton_hostio.h"
		DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}" COMPONENT dev)
	configure_file("${CMAKE_CURRENT_SOURCE_DIR}/packaging/anton.pc.in"
		"${CMAKE_BINARY_DIR}/anton.pc" @ONLY)
	install(FILES "${CMAKE_BINARY_DIR}/anton.pc"
		DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig" COMPONENT dev)
endif()
if(TARGET antonwidget)
	install(TARGETS antonwidget
		LIBRARY DESTINATION "${ANTON_QML_DIR}/AntonWidget" COMPONENT runtime)
	install(FILES "${CMAKE_BINARY_DIR}/qml/AntonWidget/qmldir"
		"${CMAKE_BINARY_DIR}/qml/AntonWidget/antonwidget.qmltypes"
		DESTINATION "${ANTON_QML_DIR}/AntonWidget" COMPONENT runtime)
endif()
if(TARGET anton AND HIRES)
	install(TARGETS anton RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT emulator)
endif()
# the presets shipped with it (presets/README.md), their bank folders kept:
# /usr/share/anton/presets/Automation/*.eproj, for zynthian's preset browser
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/presets/"
	DESTINATION "${CMAKE_INSTALL_DATADIR}/anton/presets" COMPONENT runtime
	FILES_MATCHING PATTERN "*.eproj" PATTERN "*.epr" PATTERN "*.lua")

# --- anton.lv2: Anton as an LV2 plugin (plugins/lv2, docs/lv2-plugin-plan.md
# P1): build/anton.lv2/ (anton.so with its own copy of libanton.so.1 beside
# it, found by the RPATH $ORIGIN; manifest.ttl, anton.ttl, presets.ttl and the
# shipped presets, tools/make_lv2_presets.py; zynthian's widget,
# plugins/lv2/widget, with zynlibs/anton/anton_shm.py and anton_grid.py),
# installed to ANTON_LV2_DIR; on by default when the LV2 headers are found
option(LV2 "anton.lv2, the LV2 plugin, when the LV2 headers are found" ON)
set(ANTON_LV2_DIR "${CMAKE_INSTALL_LIBDIR}/lv2/anton.lv2" CACHE STRING
	"where the LV2 bundle is installed")
if(LV2 AND TARGET libanton AND PkgConfig_FOUND)
	pkg_check_modules(LV2HEADERS lv2)
	find_program(PYTHON3 python3)
	if(LV2HEADERS_FOUND AND PYTHON3)
		set(LV2_BUNDLE "${CMAKE_BINARY_DIR}/anton.lv2")
		add_library(anton_lv2 MODULE "${CMAKE_CURRENT_SOURCE_DIR}/plugins/lv2/anton_lv2.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/plugins/lv2/shm_publisher.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/plugins/lv2/shm_writer.cpp")
		target_include_directories(anton_lv2 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include"
			"${HOST}/core" ${LV2HEADERS_INCLUDE_DIRS})
		target_compile_options(anton_lv2 PRIVATE -Wall -Wno-unused-parameter ${SANITIZE_FLAGS})
		# libanton.so.1 dynamically: every instance and plugin of a process
		# shares its one runtime; never unloaded (the runtime's threads). The
		# bundle's own copy, by the RPATH $ORIGIN, not the system's (a system
		# with an older anton-ctrl package loaded its libanton of another API)
		target_link_libraries(anton_lv2 PRIVATE libanton Threads::Threads)
		# (DT_RPATH, not RUNPATH: before LD_LIBRARY_PATH too)
		target_link_options(anton_lv2 PRIVATE "LINKER:-z,nodelete" "LINKER:--no-undefined"
			"LINKER:--disable-new-dtags"
			${SANITIZE_FLAGS})
		set_target_properties(anton_lv2 PROPERTIES OUTPUT_NAME anton PREFIX ""
			C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden
			VISIBILITY_INLINES_HIDDEN ON LIBRARY_OUTPUT_DIRECTORY "${LV2_BUNDLE}"
			BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN" SKIP_BUILD_RPATH OFF)
		set(LV2_WIDGET_FILES "${CMAKE_CURRENT_SOURCE_DIR}/plugins/lv2/widget/zynthian_widget_anton.py"
			"${CMAKE_CURRENT_SOURCE_DIR}/zynlibs/anton/anton_shm.py"
			"${CMAKE_CURRENT_SOURCE_DIR}/zynlibs/anton/anton_grid.py")
		file(GLOB LV2_PRESET_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/presets/*/*.eproj"
			"${CMAKE_CURRENT_SOURCE_DIR}/presets/*/*.epr")
		add_custom_command(OUTPUT "${LV2_BUNDLE}/manifest.ttl" "${LV2_BUNDLE}/presets.ttl"
			"${LV2_BUNDLE}/anton.ttl" "${LV2_BUNDLE}/zynthian_widget_anton.py"
			"${LV2_BUNDLE}/anton_shm.py" "${LV2_BUNDLE}/anton_grid.py"
			COMMAND "${PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/make_lv2_presets.py"
				"${LV2_BUNDLE}" --presets "${CMAKE_CURRENT_SOURCE_DIR}/presets"
				--widget "${CMAKE_CURRENT_SOURCE_DIR}/plugins/lv2/widget/manifest.ttl"
			COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_SOURCE_DIR}/plugins/lv2/anton.ttl"
				"${LV2_BUNDLE}/anton.ttl"
			COMMAND "${CMAKE_COMMAND}" -E copy ${LV2_WIDGET_FILES} "${LV2_BUNDLE}/"
			DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/make_lv2_presets.py"
				"${CMAKE_CURRENT_SOURCE_DIR}/plugins/lv2/anton.ttl"
				"${CMAKE_CURRENT_SOURCE_DIR}/plugins/lv2/widget/manifest.ttl"
				${LV2_WIDGET_FILES} ${LV2_PRESET_FILES}
			COMMENT "anton.lv2: manifest, presets, widget")
		# the bundle's libanton.so.1: a copy of build/libanton.so.1.0.0
		add_custom_command(OUTPUT "${LV2_BUNDLE}/libanton.so.1"
			COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:libanton>"
				"${LV2_BUNDLE}/libanton.so.1"
			DEPENDS libanton "$<TARGET_FILE:libanton>"
			COMMENT "anton.lv2: libanton.so.1")
		add_custom_target(anton_lv2_data ALL DEPENDS "${LV2_BUNDLE}/manifest.ttl"
			"${LV2_BUNDLE}/presets.ttl" "${LV2_BUNDLE}/anton.ttl"
			"${LV2_BUNDLE}/zynthian_widget_anton.py" "${LV2_BUNDLE}/libanton.so.1")
		add_dependencies(anton_lv2 anton_lv2_data)
		# the shm writer's files alone with a C interface (ctypes:
		# tests/shm_reader_test.py --writer real, tests/shm_real_writer.py)
		add_library(anton_shm_writer SHARED "${CMAKE_CURRENT_SOURCE_DIR}/plugins/lv2/shm_writer.cpp")
		target_compile_definitions(anton_shm_writer PRIVATE ANTON_SHM_TEST_API=1)
		target_compile_options(anton_shm_writer PRIVATE -Wall ${SANITIZE_FLAGS})
		target_link_options(anton_shm_writer PRIVATE ${SANITIZE_FLAGS})
		set_target_properties(anton_shm_writer PROPERTIES C_VISIBILITY_PRESET hidden
			CXX_VISIBILITY_PRESET hidden LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
		# the host test harness (plugins/lv2/test_harness.c): loads the bundle
		# as a host does, no JACK (tests/lv2plugin_test.sh)
		add_executable(lv2_harness "${CMAKE_CURRENT_SOURCE_DIR}/plugins/lv2/test_harness.c")
		target_include_directories(lv2_harness PRIVATE ${LV2HEADERS_INCLUDE_DIRS})
		target_link_libraries(lv2_harness PRIVATE ${CMAKE_DL_LIBS} m Threads::Threads)
		target_compile_options(lv2_harness PRIVATE -Wall ${SANITIZE_FLAGS})
		target_link_options(lv2_harness PRIVATE ${SANITIZE_FLAGS})
		set_target_properties(lv2_harness PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
		install(TARGETS anton_lv2 LIBRARY DESTINATION "${ANTON_LV2_DIR}" COMPONENT lv2)
		install(FILES "$<TARGET_FILE:libanton>" DESTINATION "${ANTON_LV2_DIR}"
			RENAME libanton.so.1 COMPONENT lv2)
		install(FILES "${LV2_BUNDLE}/manifest.ttl" "${LV2_BUNDLE}/anton.ttl"
			"${LV2_BUNDLE}/presets.ttl" ${LV2_WIDGET_FILES}
			DESTINATION "${ANTON_LV2_DIR}" COMPONENT lv2)
		install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/presets/"
			DESTINATION "${ANTON_LV2_DIR}/presets" COMPONENT lv2
			FILES_MATCHING PATTERN "*.eproj" PATTERN "*.epr")
	elseif(NOT LV2HEADERS_FOUND)
		message(STATUS "LV2 headers not found: no anton.lv2")
	endif()
endif()

# try_read from C (API next, lane lookahead): its own allocation counter, a
# process thread and a contending one (tests/lane_tryread_test.c)
if(TARGET libanton)
	add_executable(lane_tryread_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/lane_tryread_test.c")
	target_include_directories(lane_tryread_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
	target_link_libraries(lane_tryread_test PRIVATE libanton Threads::Threads)
	target_compile_options(lane_tryread_test PRIVATE -Wall ${SANITIZE_FLAGS})
	target_link_options(lane_tryread_test PRIVATE ${SANITIZE_FLAGS})
	set_target_properties(lane_tryread_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
	# MidiCycle::cycle through a host-I/O port: no allocation, no lock; midi.at
	# and the modulation's CCs at their frames (tests/timing_rt_test.c;
	# docs/native-timing-plan.md T0-T2)
	# per-note modulation through a host-I/O port, encoded MPE, the cycle
	# without allocation or lock (tests/pernote_rt_test.c; API 26)
	add_executable(pernote_rt_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/pernote_rt_test.c")
	target_include_directories(pernote_rt_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
	target_link_libraries(pernote_rt_test PRIVATE libanton Threads::Threads ${CMAKE_DL_LIBS} m)
	target_compile_options(pernote_rt_test PRIVATE -Wall ${SANITIZE_FLAGS})
	target_link_options(pernote_rt_test PRIVATE ${SANITIZE_FLAGS})
	set_target_properties(pernote_rt_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
	# parents followed and one note on per id through a host-I/O port, encoded
	# MPE, the cycle without allocation or lock (tests/follow_rt_test.c; API 27)
	add_executable(follow_rt_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/follow_rt_test.c")
	target_include_directories(follow_rt_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
	target_link_libraries(follow_rt_test PRIVATE libanton Threads::Threads ${CMAKE_DL_LIBS} m)
	target_compile_options(follow_rt_test PRIVATE -Wall ${SANITIZE_FLAGS})
	target_link_options(follow_rt_test PRIVATE ${SANITIZE_FLAGS})
	set_target_properties(follow_rt_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
	add_executable(timing_rt_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/timing_rt_test.c")
	target_include_directories(timing_rt_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
	target_link_libraries(timing_rt_test PRIVATE libanton Threads::Threads ${CMAKE_DL_LIBS} m)
	target_compile_options(timing_rt_test PRIVATE -Wall ${SANITIZE_FLAGS})
	target_link_options(timing_rt_test PRIVATE ${SANITIZE_FLAGS})
	set_target_properties(timing_rt_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
	# note ids out of the audio thread into zynthian's note ring, read by a
	# fake reader (tests/note_ring_test.c; docs/mpe-plan.md A4, N1)
	add_executable(note_ring_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/note_ring_test.c")
	target_include_directories(note_ring_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
	target_link_libraries(note_ring_test PRIVATE libanton Threads::Threads m)
	target_compile_options(note_ring_test PRIVATE -Wall ${SANITIZE_FLAGS})
	target_link_options(note_ring_test PRIVATE ${SANITIZE_FLAGS})
	set_target_properties(note_ring_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
	# note ids into Anton from zynthian's router: a fake router writing the
	# chain's output ring and port (tests/note_ring_in_test.c; note-ids-plan N2)
	add_executable(note_ring_in_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/note_ring_in_test.c")
	target_include_directories(note_ring_in_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
	target_link_libraries(note_ring_in_test PRIVATE libanton Threads::Threads ${CMAKE_DL_LIBS})
	target_compile_options(note_ring_in_test PRIVATE -Wall ${SANITIZE_FLAGS})
	target_link_options(note_ring_in_test PRIVATE ${SANITIZE_FLAGS})
	set_target_properties(note_ring_in_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
	# N3's tables alone (host/bsp/hostringexpr.h; tests/ringexpr_unit_test.cpp)
	add_executable(ringexpr_unit_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/ringexpr_unit_test.cpp")
	target_include_directories(ringexpr_unit_test PRIVATE "${HOST}/bsp")
	target_compile_options(ringexpr_unit_test PRIVATE -Wall ${SANITIZE_FLAGS})
	target_link_options(ringexpr_unit_test PRIVATE ${SANITIZE_FLAGS})
	set_target_properties(ringexpr_unit_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
	# a parent's end and its children around it (host/bsp/hostfollow.h;
	# tests/follow_unit_test.cpp)
	add_executable(follow_unit_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/follow_unit_test.cpp")
	target_include_directories(follow_unit_test PRIVATE "${HOST}/bsp")
	target_compile_options(follow_unit_test PRIVATE -Wall ${SANITIZE_FLAGS})
	target_link_options(follow_unit_test PRIVATE ${SANITIZE_FLAGS})
	set_target_properties(follow_unit_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
	# N3 (API 28): a note's expression as a UMP record in the note rings, both
	# ways, against zynthian's own helpers (zynring.h, zynmpe's mpe_ump.c) as a
	# fake router and reader (tests/note_expr_test.c; note-ids-plan "As built (N3)")
	add_executable(note_expr_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/note_expr_test.c"
		"${CMAKE_CURRENT_SOURCE_DIR}/third_party/zynmpe/mpe_ump.c")
	target_include_directories(note_expr_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include"
		"${CMAKE_CURRENT_SOURCE_DIR}/third_party/zynring" "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zynmpe")
	target_link_libraries(note_expr_test PRIVATE libanton Threads::Threads ${CMAKE_DL_LIBS} m)
	target_compile_options(note_expr_test PRIVATE -Wall ${SANITIZE_FLAGS})
	target_link_options(note_expr_test PRIVATE ${SANITIZE_FLAGS})
	set_target_properties(note_expr_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
	# (API 28) channel-wide expression followed: MPE Arp under a zone master's and a
	# plain channel's bend, pressure, CC 74, the ring and encoded mpe
	# (tests/follow_wide_test.c; docs/modulation.md "Parents followed")
	add_executable(follow_wide_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/follow_wide_test.c"
		"${CMAKE_CURRENT_SOURCE_DIR}/third_party/zynmpe/mpe_ump.c")
	target_include_directories(follow_wide_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include"
		"${CMAKE_CURRENT_SOURCE_DIR}/third_party/zynring" "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zynmpe")
	target_link_libraries(follow_wide_test PRIVATE libanton Threads::Threads ${CMAKE_DL_LIBS} m)
	target_compile_options(follow_wide_test PRIVATE -Wall ${SANITIZE_FLAGS})
	target_link_options(follow_wide_test PRIVATE ${SANITIZE_FLAGS})
	set_target_properties(follow_wide_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
	set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/third_party/zynmpe/mpe_ump.c"
		PROPERTIES COMPILE_OPTIONS "-w")
	# the router's thru keeps the input's note ids, midi.thru (API 25): a fake
	# router, a thru-only preset and Echo (tests/thru_ids_test.c)
	add_executable(thru_ids_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/thru_ids_test.c")
	target_include_directories(thru_ids_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
	target_link_libraries(thru_ids_test PRIVATE libanton Threads::Threads)
	target_compile_options(thru_ids_test PRIVATE -Wall ${SANITIZE_FLAGS})
	target_link_options(thru_ids_test PRIVATE ${SANITIZE_FLAGS})
	set_target_properties(thru_ids_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()

# --- tests: ctest --test-dir build (no JACK, no VM: the --jack variants and the
# .sim scripts of tests/run.sh are run by hand). Exit 77 is a skip.
find_program(PYTHON3 python3)
enable_testing()
if(PYTHON3)
	set(T "${CMAKE_CURRENT_SOURCE_DIR}/tests")
	add_test(NAME rename_gate COMMAND "${PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/rename_gate.py")
	add_test(NAME shm_reader_test COMMAND "${PYTHON3}" "${T}/shm_reader_test.py")
	# the vendored headers byte for byte as zynthian-ui's (a skip without a
	# zynthian-ui checkout: $ZYNTHIAN_UI, else ../zynthian-ui)
	add_test(NAME vendored_test COMMAND "${PYTHON3}" "${T}/vendored_test.py")
	# the MPE test streams (tests/fixtures/mpe) what tools/make_mpe_fixtures.py makes
	add_test(NAME mpe_fixtures_test COMMAND "${PYTHON3}"
		"${CMAKE_CURRENT_SOURCE_DIR}/tools/make_mpe_fixtures.py" --check)
	if(TARGET libanton)
		foreach(t anton_test grid_fixtures_test hostio_test lane_lookahead_test output_targets_test mpe_test)
			add_test(NAME ${t} COMMAND "${PYTHON3}" "${T}/${t}.py" --lib "$<TARGET_FILE_DIR:libanton>/libanton.so")
		endforeach()
		add_test(NAME lane_tryread_test COMMAND "$<TARGET_FILE:lane_tryread_test>"
			--fixture "${T}/fixtures/modulation/lookahead.epr")
		add_test(NAME timing_rt_test COMMAND "$<TARGET_FILE:timing_rt_test>"
			--fixture "${T}/fixtures/timing/timing.epr")
		add_test(NAME pernote_rt_test COMMAND "$<TARGET_FILE:pernote_rt_test>"
			--fixture "${T}/fixtures/pernote/pernote.epr")
		add_test(NAME follow_rt_test COMMAND "$<TARGET_FILE:follow_rt_test>"
			--preset "${CMAKE_CURRENT_SOURCE_DIR}/presets/MPE/MPE_Arp.eproj")
		add_test(NAME note_ring_test COMMAND "$<TARGET_FILE:note_ring_test>"
			--preset "${CMAKE_CURRENT_SOURCE_DIR}/presets/MPE/Echo.eproj")
		add_test(NAME note_ring_in_test COMMAND "$<TARGET_FILE:note_ring_in_test>"
			--preset "${T}/fixtures/noteids/noteids.epr")
		add_test(NAME ringexpr_unit_test COMMAND "$<TARGET_FILE:ringexpr_unit_test>")
		add_test(NAME follow_unit_test COMMAND "$<TARGET_FILE:follow_unit_test>")
		add_test(NAME follow_wide_test COMMAND "$<TARGET_FILE:follow_wide_test>"
			--preset "${CMAKE_CURRENT_SOURCE_DIR}/presets/MPE/MPE_Arp.eproj")
		add_test(NAME note_expr_test COMMAND "$<TARGET_FILE:note_expr_test>"
			--preset "${T}/fixtures/noteexpr/noteexpr.epr")
		add_test(NAME thru_ids_test COMMAND "$<TARGET_FILE:thru_ids_test>"
			--thru "${T}/fixtures/thruids/thruids.epr"
			--echo "${CMAKE_CURRENT_SOURCE_DIR}/presets/MPE/Echo.eproj")
		# under a host locale with a decimal comma (de_DE.UTF-8; a skip without one);
		# anton.lv2's part when it is built
		add_test(NAME locale_test COMMAND "${PYTHON3}" "${T}/locale_test.py"
			--lib "$<TARGET_FILE_DIR:libanton>/libanton.so" --build "${CMAKE_BINARY_DIR}")
	endif()
	if(TARGET anton_lv2)
		add_test(NAME shm_reader_test_real COMMAND "${PYTHON3}" "${T}/shm_reader_test.py"
			--writer real --writer-lib "$<TARGET_FILE:anton_shm_writer>")
		foreach(t lv2plugin_test lv2shm_test lv2shm_pages_test lv2bundle_test lv2cv_test)
			add_test(NAME ${t} COMMAND "${PYTHON3}" "${T}/${t}.py" --build "${CMAKE_BINARY_DIR}")
		endforeach()
	endif()
	get_property(ANTON_TESTS DIRECTORY PROPERTY TESTS)
	set_tests_properties(${ANTON_TESTS} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1200
		WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
