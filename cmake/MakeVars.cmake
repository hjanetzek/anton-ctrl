# MakeVars.cmake - the firmware Makefile's variables in CMake.
#
# From cynthian/port cmake/MakeVars.cmake, at 11dc641 (mk_read,
# mk_sources, mk_flag_values, unchanged), plus mk_query for this
# repository.
#
# The firmware Makefile builds its lists with $(wildcard) and $(foreach),
# which mk_read does not evaluate. mk_query has make itself evaluate them:
#
#   mk_query(PREFIX DIR MAKEARGS VAR...)  runs make in DIR with the Makefile
#                                         and cmake/printvars.mk, and sets
#                                         PREFIX<VAR> to each VAR's value as
#                                         a CMake list
#
function(mk_read FILE)
	# a changed source list re-runs CMake
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${FILE}")
	file(READ "${FILE}" TEXT)
	string(REGEX REPLACE "\\\\\n" " " TEXT "${TEXT}")		# continuations
	string(REPLACE ";" "\\;" TEXT "${TEXT}")
	string(REPLACE "\n" ";" LINES "${TEXT}")
	foreach(LINE IN LISTS LINES)
		string(REGEX REPLACE "#.*$" "" LINE "${LINE}")
		if(NOT LINE MATCHES "^([A-Za-z_][A-Za-z0-9_]*)[ \t]*([+?:]?=)(.*)$")
			continue()
		endif()
		set(NAME "${CMAKE_MATCH_1}")
		set(OP "${CMAKE_MATCH_2}")
		set(VALUE "${CMAKE_MATCH_3}")
		# $(VAR) references
		while(VALUE MATCHES "\\$\\(([A-Za-z_][A-Za-z0-9_]*)\\)")
			set(REF "${CMAKE_MATCH_1}")
			list(JOIN ${REF} " " REFVALUE)
			string(REPLACE "$(${REF})" "${REFVALUE}" VALUE "${VALUE}")
		endwhile()
		string(STRIP "${VALUE}" VALUE)
		separate_arguments(VALUE UNIX_COMMAND "${VALUE}")
		if(OP STREQUAL "+=")
			list(APPEND ${NAME} ${VALUE})
		elseif(OP STREQUAL "?=")
			if(NOT DEFINED ${NAME})
				set(${NAME} ${VALUE})
			endif()
		else()
			set(${NAME} ${VALUE})
		endif()
		set(${NAME} "${${NAME}}" PARENT_SCOPE)
	endforeach()
endfunction()

function(mk_sources OUT OBJECTS DIRS)
	set(SOURCES)
	foreach(OBJECT IN LISTS OBJECTS)
		string(REGEX REPLACE "\\.o$" "" STEM "${OBJECT}")
		set(FOUND)
		foreach(DIR IN LISTS DIRS)
			foreach(EXT cpp c)
				if(NOT FOUND AND EXISTS "${DIR}/${STEM}.${EXT}")
					get_filename_component(FOUND "${DIR}/${STEM}.${EXT}" ABSOLUTE)
				endif()
			endforeach()
		endforeach()
		if(NOT FOUND)
			message(FATAL_ERROR "mk_sources: no source for ${OBJECT}")
		endif()
		list(APPEND SOURCES "${FOUND}")
	endforeach()
	set(${OUT} ${SOURCES} PARENT_SCOPE)
endfunction()

function(mk_flag_values OUT FLAG FLAGS)
	set(VALUES)
	set(NEXT FALSE)
	foreach(ITEM IN LISTS FLAGS)
		if(NEXT)
			get_filename_component(ITEM "${ITEM}" ABSOLUTE)
			list(APPEND VALUES "${ITEM}")
			set(NEXT FALSE)
		elseif(ITEM STREQUAL "${FLAG}")
			set(NEXT TRUE)
		elseif(ITEM MATCHES "^${FLAG}(.+)$")
			get_filename_component(VALUE "${CMAKE_MATCH_1}" ABSOLUTE)
			list(APPEND VALUES "${VALUE}")
		endif()
	endforeach()
	set(${OUT} ${VALUES} PARENT_SCOPE)
endfunction()

function(mk_query PREFIX DIR MAKEARGS)
	set(VARS ${ARGN})
	list(JOIN VARS " " VARLIST)
	execute_process(
		COMMAND make --no-print-directory -s -C "${DIR}" -f Makefile
			-f "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/printvars.mk"
			${MAKEARGS} "PRINTVARS=${VARLIST}" printvars
		OUTPUT_VARIABLE OUT
		RESULT_VARIABLE RESULT)
	if(NOT RESULT EQUAL 0)
		message(FATAL_ERROR "mk_query: make in ${DIR} failed (${RESULT})")
	endif()
	# a changed Makefile or app.mk re-runs CMake
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DIR}/Makefile")
	string(REPLACE ";" "\;" OUT "${OUT}")
	string(REPLACE "\n" ";" LINES "${OUT}")
	foreach(LINE IN LISTS LINES)
		if(LINE MATCHES "^([A-Za-z_][A-Za-z0-9_]*)=(.*)$")
			separate_arguments(VALUE UNIX_COMMAND "${CMAKE_MATCH_2}")
			set(${PREFIX}${CMAKE_MATCH_1} "${VALUE}" PARENT_SCOPE)
		endif()
	endforeach()
endfunction()
