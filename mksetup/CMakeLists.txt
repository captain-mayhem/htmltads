# mksetup: builds a Windows installer for a TADS game (a reimplementation of
# the original TADS mksetup, whose sources were never published).
#
#   mksetup.exe      the command line tool the Workbench runs ("Compile
#                    Installer"): builds the game's .exe with maketrx32, then
#                    writes the installer: setupstub.dat with the game's files
#                    appended.
#   setupstub.dat    the installer program (target tadssetup): the setup
#                    wizard when it carries files, and the uninstaller
#                    (TADSUINS.EXE) that the setup copies to the game's folder.
#
# The installer runs on players' computers, so it links the C runtime and
# zlib's decompressor statically.

add_executable(mksetup
	mksetup.cpp
	instdata.h
)
target_link_libraries(mksetup PRIVATE ZLIB::ZLIB)
target_compile_definitions(mksetup PRIVATE _CRT_SECURE_NO_WARNINGS)
set_target_properties(mksetup PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

# zlib's decompressor for the installer, with the static C runtime
get_target_property(_mksetup_zlib ZLIB::ZLIB ALIASED_TARGET)
if (NOT _mksetup_zlib)
	set(_mksetup_zlib ZLIB::ZLIB)
endif()
get_target_property(_mksetup_zlib_src ${_mksetup_zlib} SOURCE_DIR)
get_target_property(_mksetup_zlib_bin ${_mksetup_zlib} BINARY_DIR)
add_library(tadssetup_zlib STATIC
	${_mksetup_zlib_src}/adler32.c
	${_mksetup_zlib_src}/crc32.c
	${_mksetup_zlib_src}/inffast.c
	${_mksetup_zlib_src}/inflate.c
	${_mksetup_zlib_src}/inftrees.c
	${_mksetup_zlib_src}/zutil.c
)
target_include_directories(tadssetup_zlib PUBLIC ${_mksetup_zlib_src} ${_mksetup_zlib_bin})
target_compile_definitions(tadssetup_zlib PRIVATE _CRT_SECURE_NO_DEPRECATE _CRT_NONSTDC_NO_DEPRECATE)
set_target_properties(tadssetup_zlib PROPERTIES
	MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(tadssetup WIN32
	setup.cpp
	setup.rc
	setupres.h
	setup.manifest
	instdata.h
)
target_link_libraries(tadssetup PRIVATE tadssetup_zlib comctl32 shell32 ole32 uuid advapi32)
target_compile_definitions(tadssetup PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
# the original setup's pictures, which setup.rc includes
target_include_directories(tadssetup PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../htmltads/win32)
# the UAC level (administrator) comes from setup.manifest
target_link_options(tadssetup PRIVATE /MANIFESTUAC:NO)
set_target_properties(tadssetup PROPERTIES
	CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
	MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
	# mksetup finds it next to itself under this name
	OUTPUT_NAME setupstub
	SUFFIX .dat)

# mksetup needs the installer next to it, also in the build tree
add_dependencies(mksetup tadssetup)

install(TARGETS mksetup tadssetup
	RUNTIME DESTINATION .
	COMPONENT Classic
)
