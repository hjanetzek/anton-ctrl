# CMakeLists.txt - the Electra One mk1 firmware on the Linux desktop
# (see PLAN.md and README.md)
#
#   cmake -S . -B build -G Ninja && cmake --build build      -> build/electra
#   options: -DSANITIZE=ON (ASan + UBSan), -DSANITIZE_THREAD=ON (TSan), -DPROFILE=ON,
#            -DZERO_MALLOC=OFF, -DHIRES=OFF, -DJACK=OFF
#
# The firmware's source lists and include paths are its Makefile's, as make
# evaluates them for APPPATH=apps/controller (cmake/MakeVars.cmake,
# mk_query). The hardware libraries and the Teensy core are left out and
# replaced by host/.
#
cmake_minimum_required(VERSION 3.20)
project(electra C CXX)

if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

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

option(SANITIZE "AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(ZERO_MALLOC "zeroed allocations (host/bsp/hostmemory.cpp)" ON)
# the firmware's behavioural trace (the Makefile's TRACE=1), written to the
# file given with --trace (host/bsp/hosttrace.cpp): for the compatibility
# harness, tools/compat_replay.py. Use its own build directory.
option(TRACE "the firmware's behavioural trace (build-trace/)" OFF)
option(SANITIZE_THREAD "ThreadSanitizer (build-tsan/; not with SANITIZE)" OFF)
# frame pointers everywhere, for perf record --call-graph fp (build-prof/;
# README "Profiling")
option(PROFILE "frame pointers for profiling with perf" OFF)
if(PROFILE)
	add_compile_options(-fno-omit-frame-pointer -mno-omit-leaf-frame-pointer)
endif()
if(SANITIZE)
	set(SANITIZE_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer)
elseif(SANITIZE_THREAD)
	set(SANITIZE_FLAGS -fsanitize=thread -fno-omit-frame-pointer)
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

add_library(firmware OBJECT ${FW_SOURCES} ${HOST_BOARD_SOURCES})
target_include_directories(firmware PRIVATE ${HOST_INCLUDES} ${FW_INCLUDES}
	"${CMAKE_BINARY_DIR}/generated")
if(NOT ZERO_MALLOC)
	target_compile_definitions(firmware PRIVATE HOST_NO_ZERO_MALLOC=1)
endif()
if(TRACE)
	target_compile_definitions(firmware PRIVATE ELECTRA_TRACE=1
		ELECTRA_TRACE_BUFFER_SIZE=32768 BUFFER_SIZE_UP=64
		SEGGER_RTT_MAX_NUM_UP_BUFFERS=2 SEGGER_RTT_MAX_NUM_DOWN_BUFFERS=1)
endif()
target_compile_definitions(firmware PRIVATE ${FW_DEFINES} ELECTRA_HOST=1)
target_compile_options(firmware PRIVATE ${FW_FLAGS} ${SANITIZE_FLAGS}
	$<$<COMPILE_LANGUAGE:CXX>:${FW_CXX_FLAGS}> -Wno-deprecated-declarations)
# warnings: the firmware's own -Wall; none for the third-party libraries
set_source_files_properties(${FW_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")
set_source_files_properties(${HOST_BOARD_SOURCES} PROPERTIES COMPILE_OPTIONS
	"-Wall;-Wno-unused-parameter")

# the Linux front end: main loop, control port (no firmware headers)
file(GLOB HOST_LINUX_SOURCES CONFIGURE_DEPENDS "${HOST}/linux/*.cpp")
if(HOST_LINUX_SOURCES)
	find_package(Threads REQUIRED)
	add_executable(electra ${HOST_LINUX_SOURCES} $<TARGET_OBJECTS:firmware>)
	target_include_directories(electra PRIVATE "${HOST}/linux" "${HOST}/bsp")
	target_compile_options(electra PRIVATE -Wall -Wno-unused-parameter ${SANITIZE_FLAGS})
	# the allocator is wrapped (host/bsp/hostmemory.cpp); unused code is
	# dropped, as in the firmware's own link
	target_link_options(electra PRIVATE "LINKER:--gc-sections"
		"LINKER:--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free"
		${HOST_TASK_WRAPS} ${SANITIZE_FLAGS})
	find_package(ZLIB REQUIRED)
	target_link_libraries(electra PRIVATE Threads::Threads ZLIB::ZLIB)
	find_package(PkgConfig)
	# the ALSA sequencer client (host/linux/alsamidi.cpp), when ALSA is there
	if(PkgConfig_FOUND)
		pkg_check_modules(ALSA IMPORTED_TARGET alsa)
	endif()
	if(ALSA_FOUND)
		target_compile_definitions(electra PRIVATE HOST_WITH_ALSA=1)
		target_link_libraries(electra PRIVATE PkgConfig::ALSA)
	else()
		message(WARNING "ALSA not found: building without the sequencer client")
		list(REMOVE_ITEM HOST_LINUX_SOURCES "${HOST}/linux/alsamidi.cpp")
		set_property(TARGET electra PROPERTY SOURCES ${HOST_LINUX_SOURCES} $<TARGET_OBJECTS:firmware>)
	endif()
	# the JACK MIDI client and transport (host/linux/jackmidi.cpp, --midi
	# jack), when JACK (jack2 or pipewire-jack) is there
	option(JACK "the JACK MIDI client (--midi jack), when JACK is found" ON)
	if(PkgConfig_FOUND AND JACK)
		pkg_check_modules(JACK2 IMPORTED_TARGET jack)
	endif()
	if(JACK AND JACK2_FOUND)
		target_compile_definitions(electra PRIVATE HOST_WITH_JACK=1)
		target_link_libraries(electra PRIVATE PkgConfig::JACK2)
	else()
		if(JACK)
			message(WARNING "JACK not found: building without the JACK MIDI client")
		endif()
		get_property(ELECTRA_SOURCES TARGET electra PROPERTY SOURCES)
		list(REMOVE_ITEM ELECTRA_SOURCES "${HOST}/linux/jackmidi.cpp")
		set_property(TARGET electra PROPERTY SOURCES ${ELECTRA_SOURCES})
	endif()
	# the hi-res display (host/hires, --hires N), when Qt 6 is there: built
	# with the host's flags, not the firmware's (Qt's ABI and -fshort-enums
	# do not mix); it meets the firmware side only in host/bsp/hosthires.h
	option(HIRES "the hi-res display with Qt 6 (--hires N), when Qt 6 is found" ON)
	if(HIRES)
		find_package(Qt6 QUIET COMPONENTS Gui)
	endif()
	if(HIRES AND Qt6Gui_FOUND)
		target_sources(electra PRIVATE "${HOST}/hires/hires.cpp" "${HOST}/qt/qtapp.cpp")
		target_include_directories(electra PRIVATE "${HOST}/qt" "${HOST}/hires")
		target_compile_definitions(electra PRIVATE HOST_WITH_HIRES=1)
		target_link_libraries(electra PRIVATE Qt6::Gui)
	elseif(HIRES)
		message(WARNING "Qt 6 not found: building without the hi-res display")
	endif()
	# the window: the Qt Quick front end (host/qt; docs/qt-frontend-plan.md),
	# when Qt 6 Quick is there: QML compiled in (module Electra). Without it
	# the build is headless only
	option(QTQUICK "the window, the Qt Quick front end, when Qt 6 Quick is found" ON)
	if(HIRES AND Qt6Gui_FOUND AND QTQUICK)
		find_package(Qt6 QUIET COMPONENTS Quick Qml)
	endif()
	if(HIRES AND Qt6Gui_FOUND AND QTQUICK AND Qt6Quick_FOUND)
		set_target_properties(electra PROPERTIES AUTOMOC ON)
		foreach(qml Main Knob HwButton)
			set_source_files_properties("${HOST}/qt/qml/${qml}.qml" PROPERTIES
				QT_RESOURCE_ALIAS "${qml}.qml")
		endforeach()
		qt_add_qml_module(electra
			URI Electra
			VERSION 1.0
			NO_RESOURCE_TARGET_PATH
			QML_FILES "${HOST}/qt/qml/Main.qml" "${HOST}/qt/qml/Knob.qml"
				"${HOST}/qt/qml/HwButton.qml"
			SOURCES "${HOST}/qt/ScreenItem.h" "${HOST}/qt/ScreenItem.cpp"
				"${HOST}/qt/PanelBackend.h" "${HOST}/qt/PanelBackend.cpp"
				"${HOST}/qt/frontend.cpp")
		target_compile_definitions(electra PRIVATE HOST_WITH_QTQUICK=1)
		target_link_libraries(electra PRIVATE Qt6::Quick Qt6::Qml)
	elseif(QTQUICK AND HIRES AND Qt6Gui_FOUND)
		message(WARNING "Qt 6 Quick not found: building without the window (headless only)")
	elseif(NOT (HIRES AND Qt6Gui_FOUND))
		message(WARNING "no Qt 6 (or HIRES off): building without the window (headless only)")
	endif()
	set_target_properties(electra PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()
