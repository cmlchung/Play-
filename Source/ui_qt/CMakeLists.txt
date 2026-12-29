cmake_minimum_required(VERSION 3.18)

set(CMAKE_MODULE_PATH
	${CMAKE_CURRENT_SOURCE_DIR}/../../deps/Dependencies/cmake-modules
	${CMAKE_MODULE_PATH}
)
include(Header)

project(PlayUI)

add_definitions(-DPLAY_VERSION="${PROJECT_Version}")

set(USE_GSH_VULKAN OFF)
find_package(Vulkan)
if(Vulkan_FOUND)
	set(USE_GSH_VULKAN ON)
	message("Building with Vulkan support.")
else()
	message("Building without Vulkan support. If you want to enable Vulkan, please make sure VULKAN_SDK is set.")
endif()

if(NOT TARGET PlayCore)
	add_subdirectory(
		${CMAKE_CURRENT_SOURCE_DIR}/../
		${CMAKE_CURRENT_BINARY_DIR}/Source
	)
endif()
list(APPEND UI_QT_PROJECT_LIBS PlayCore)

if(NOT TARGET gsh_opengl)
	add_subdirectory(
		${CMAKE_CURRENT_SOURCE_DIR}/../gs/GSH_OpenGL
		${CMAKE_CURRENT_BINARY_DIR}/gs/GSH_OpenGL
	)
endif()
list(INSERT UI_QT_PROJECT_LIBS 0 gsh_opengl)

if(USE_GSH_VULKAN)
	if(NOT TARGET gsh_vulkan)
		add_subdirectory(
			${CMAKE_CURRENT_SOURCE_DIR}/../gs/GSH_Vulkan
			${CMAKE_CURRENT_BINARY_DIR}/gs/GSH_Vulkan
		)
	endif()
	list(INSERT UI_QT_PROJECT_LIBS 0 gsh_vulkan)
	list(APPEND UI_QT_DEFINITIONS_LIST HAS_GSH_VULKAN=1)
	set(GSH_VULKAN_QT_SRC
		GSH_VulkanQt.cpp
		GSH_VulkanQt.h
		vulkanwindow.cpp
		vulkanwindow.h
	)
	set(GSH_VULKAN_QT_MOC
		vulkanwindow.h
	)
endif()

set(USE_SDL3_DEFAULT OFF)
if(TARGET_PLATFORM_WIN32 OR TARGET_PLATFORM_UNIX)
	set(USE_SDL3_DEFAULT ON)
endif()
option(USE_SDL3 "Use SDL3 for gamepad input" ${USE_SDL3_DEFAULT})
if(USE_SDL3)
	find_package(SDL3 QUIET)
	if(NOT SDL3_FOUND)
		include(FetchContent)
		set(SDL_SHARED OFF CACHE BOOL "" FORCE)
		set(SDL_STATIC ON CACHE BOOL "" FORCE)
		set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
		set(SDL_TESTS OFF CACHE BOOL "" FORCE)
		set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
		set(SDL_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
		if(TARGET_PLATFORM_WIN32)
			set(SDL_AUDIO ON CACHE BOOL "" FORCE)
		else()
			set(SDL_AUDIO OFF CACHE BOOL "" FORCE)
		endif()
		set(SDL_VIDEO OFF CACHE BOOL "" FORCE)
		set(SDL_RENDER OFF CACHE BOOL "" FORCE)
		set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
		set(SDL_GPU OFF CACHE BOOL "" FORCE)
		set(SDL_DIALOG OFF CACHE BOOL "" FORCE)
		set(SDL_TRAY OFF CACHE BOOL "" FORCE)
		set(SDL_SENSOR OFF CACHE BOOL "" FORCE)
		set(SDL_POWER OFF CACHE BOOL "" FORCE)
		set(SDL_OPENGL OFF CACHE BOOL "" FORCE)
		set(SDL_OPENGLES OFF CACHE BOOL "" FORCE)
		set(SDL_VULKAN OFF CACHE BOOL "" FORCE)
		set(SDL_OFFSCREEN OFF CACHE BOOL "" FORCE)
		set(SDL_JOYSTICK ON CACHE BOOL "" FORCE)
		set(SDL_HAPTIC ON CACHE BOOL "" FORCE)
		set(SDL_HIDAPI ON CACHE BOOL "" FORCE)
		FetchContent_Declare(
			SDL3
			GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
			GIT_TAG release-3.4.22
			GIT_SHALLOW TRUE
		)
		FetchContent_MakeAvailable(SDL3)
	endif()
	if(TARGET SDL3::SDL3-static)
		list(APPEND UI_QT_PROJECT_LIBS SDL3::SDL3-static)
	else()
		list(APPEND UI_QT_PROJECT_LIBS SDL3::SDL3)
	endif()
	list(APPEND UI_QT_DEFINITIONS_LIST HAS_SDL3=1)
	set(SDL3_QT_SRC
		InputProviderSDL.cpp
		InputProviderSDL.h
	)
	message("Building with SDL3 gamepad support.")
endif()

if(TARGET_PLATFORM_UNIX)
	find_package(LIBEVDEV)
	if(LIBEVDEV_FOUND)
		list(APPEND UI_QT_PROJECT_LIBS ${LIBEVDEV_LIBRARY})
		list(APPEND UI_QT_DEFINITIONS_LIST HAS_LIBEVDEV=1)
	endif()

	list(APPEND UI_QT_PROJECT_LIBS "-static-libgcc")
	list(APPEND UI_QT_PROJECT_LIBS "-static-libstdc++")

	if(${CMAKE_SYSTEM_NAME} MATCHES "FreeBSD")
		# most unix system seem to implicitly link to libinotify, but not FreeBSD
		list(APPEND UI_QT_PROJECT_LIBS "libinotify.so")
	endif()
endif()

if(TARGET_PLATFORM_WIN32)
	if(NOT TARGET sh_waveout)
		add_subdirectory(
			${CMAKE_CURRENT_SOURCE_DIR}/../sound/SH_WaveOut
			${CMAKE_CURRENT_BINARY_DIR}/SH_WaveOut
		)
	endif()
	list(APPEND UI_QT_PROJECT_LIBS sh_waveout)
	if(USE_SDL3)
		if(NOT TARGET sh_sdl3)
			add_subdirectory(
				${CMAKE_CURRENT_SOURCE_DIR}/../sound/SH_SDL3
				${CMAKE_CURRENT_BINARY_DIR}/SH_SDL3
			)
		endif()
		list(APPEND UI_QT_PROJECT_LIBS sh_sdl3)
		list(APPEND UI_QT_DEFINITIONS_LIST HAS_SDL3_AUDIO=1)
	endif()
endif()

if(TARGET_PLATFORM_MACOS OR TARGET_PLATFORM_UNIX)
	if(NOT TARGET sh_openal)
		add_subdirectory(
			${CMAKE_CURRENT_SOURCE_DIR}/../sound/SH_OpenAL
			${CMAKE_CURRENT_BINARY_DIR}/SH_OpenAL
		)
	endif()
	list(APPEND UI_QT_PROJECT_LIBS sh_openal)
endif()

if(NOT TARGET ui_shared)
	add_subdirectory(
		${CMAKE_CURRENT_SOURCE_DIR}/../ui_shared
		${CMAKE_CURRENT_BINARY_DIR}/ui_shared
	)
endif()
list(APPEND UI_QT_PROJECT_LIBS ui_shared)

option(ENABLE_EMBEDDED_LOBBY "Build with embedded native Qt GSD Lobby" ${TARGET_PLATFORM_UNIX})

set(QT_SOURCES
	BootableModel.cpp
	BootableModel.h
	BootableModelProxy.cpp
	BootableModelProxy.h
	ControllerConfig/controllerconfigdialog.cpp
	ControllerConfig/controllerconfigdialog.h
	ControllerConfig/inputbindingmodel.cpp
	ControllerConfig/inputbindingmodel.h
	ControllerConfig/inputeventselectiondialog.cpp
	ControllerConfig/inputeventselectiondialog.h
	CoverUtils.cpp
	CoverUtils.h
	main.cpp
	mainwindow.cpp
	mainwindow.h
	ContinuationChecker.cpp
	ContinuationChecker.h
	ElidedLabel.cpp
	ElidedLabel.h
	GSH_OpenGLQt.cpp
	GSH_OpenGLQt.h
	InputProviderQtKey.cpp
	InputProviderQtKey.h
	InputProviderQtMouse.cpp
	InputProviderQtMouse.h
	settingsdialog.cpp
	settingsdialog.h
	openglwindow.cpp
	openglwindow.h
	outputwindow.cpp
	outputwindow.h
	memorycardmanagerdialog.cpp
	memorycardmanagerdialog.h
	PreferenceDefs.h
	QBootablesView.cpp
	QBootablesView.h
	QStringUtils.cpp
	QStringUtils.h
	QtUtils.cpp
	QtUtils.h
	vfsmanagerdialog.cpp
	vfsmanagerdialog.h
	vfsmodel.cpp
	vfsmodel.h
	vfsdiscselectordialog.cpp
	vfsdiscselectordialog.h
	VfsDevice.cpp
	VfsDevice.h
	${GSH_VULKAN_QT_SRC}
	${SDL3_QT_SRC}
)
if(ENABLE_AMAZON_S3)
	set(QT_SOURCES
		${QT_SOURCES}
		S3FileBrowser.cpp
		S3FileBrowser.h
	)
	set(AMAZON_S3_QT_MOC
		S3FileBrowser.h
	)
endif()
if(LIBEVDEV_FOUND)
	set(QT_SOURCES
		${QT_SOURCES}
		unix/GamePadDeviceListener.cpp
		unix/GamePadDeviceListener.h
		unix/GamePadInputEventListener.cpp
		unix/GamePadInputEventListener.h
		unix/GamePadUtils.cpp
		unix/GamePadUtils.h
		unix/InputProviderEvDev.cpp
		unix/InputProviderEvDev.h
	)
endif()
if(TARGET_PLATFORM_WIN32)
	if(NOT TARGET Framework_Win32)
		add_subdirectory(
			${CMAKE_CURRENT_SOURCE_DIR}/../../deps/Framework/build_cmake/FrameworkWin32
			${CMAKE_CURRENT_BINARY_DIR}/Framework_Win32
		)
	endif()
	list(APPEND UI_QT_PROJECT_LIBS Framework_Win32)

	if(TARGET_PLATFORM_WIN32_X86)
		set(MANIFEST win32/Play-x86.manifest)
	else()
		set(MANIFEST win32/Play-x64.manifest)
	endif()

	set(RESOURCE_FILE win32/Resources/Res.rc)
	set(CMAKE_RC_FLAGS "/d PLAY_VERSION=${PROJECT_Version}")

	set(QT_SOURCES
		${QT_SOURCES}
		${RESOURCE_FILE}
		${MANIFEST}
	)
	
	if(NOT USE_SDL3)
		list(APPEND UI_QT_PROJECT_LIBS dinput8)
		list(APPEND UI_QT_PROJECT_LIBS xinput9_1_0)
	endif()
endif()
	
if(DEBUGGER_INCLUDED)
	if(NOT TARGET PlayDebugSupport)
		add_subdirectory(
			${CMAKE_CURRENT_SOURCE_DIR}/DebugSupport
			${CMAKE_CURRENT_BINARY_DIR}/PlayDebugSupport
		)
	endif()
	list(APPEND UI_QT_PROJECT_LIBS PlayDebugSupport)
endif()
	
set(QT_MOC_HEADERS
	BootableModel.h
	BootableModelProxy.h
	ControllerConfig/controllerconfigdialog.h
	ControllerConfig/inputbindingmodel.h
	ControllerConfig/inputeventselectiondialog.h
	mainwindow.h
	ContinuationChecker.h
	ElidedLabel.h
	settingsdialog.h
	openglwindow.h
	outputwindow.h
	QBootablesView.h
	memorycardmanagerdialog.h
	vfsmanagerdialog.h
	vfsmodel.h
	vfsdiscselectordialog.h
	${AMAZON_S3_QT_MOC}
	${GSH_VULKAN_QT_MOC}
)

set(QT_UIS
	Qt_ui/bootableview.ui
	Qt_ui/controllerconfigdialog.ui
	Qt_ui/debugdockmenu.ui
	Qt_ui/debugmenu.ui
	Qt_ui/inputeventselectiondialog.ui
	Qt_ui/mainwindow.ui
	Qt_ui/memorycardmanager.ui
	Qt_ui/s3filebrowser.ui
	Qt_ui/settingsdialog.ui
	Qt_ui/vfsmanagerdialog.ui
	Qt_ui/vfsdiscselectordialog.ui
)

set(QT_RESOURCES
	Qt_ui/resources.qrc
)

set(QT_COMPONENTS Widgets Core)

if(ENABLE_EMBEDDED_LOBBY)
	# Embedded GSD Lobby build configuration (credentials via env/CMake vars, never in git)
	set(LOBBY_SUBMODULE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../deps/gsd-lobby-client")
	set(LOBBY_CLIENT_VERSION "1.1.4")
	if(EXISTS "${LOBBY_SUBMODULE_DIR}/client.py")
		file(STRINGS "${LOBBY_SUBMODULE_DIR}/client.py" _lobby_ver_lines REGEX "^APP_VERSION[ \t]*=")
		if(_lobby_ver_lines)
			list(GET _lobby_ver_lines 0 _lobby_ver_line)
			string(REGEX REPLACE ".*APP_VERSION[ \t]*=[ \t]*\"([^\"]+)\".*" "\\1" LOBBY_CLIENT_VERSION "${_lobby_ver_line}")
		endif()
	endif()

	set(_lobby_server_url "${LOBBY_SERVER_URL}")
	if("${_lobby_server_url}" STREQUAL "" AND DEFINED ENV{SERVER_URL})
		set(_lobby_server_url "$ENV{SERVER_URL}")
	endif()
	set(_lobby_secret "${LOBBY_SECRET}")
	if("${_lobby_secret}" STREQUAL "" AND DEFINED ENV{LOBBY_SECRET})
		set(_lobby_secret "$ENV{LOBBY_SECRET}")
	endif()

	string(REPLACE "\\" "\\\\" _lobby_server_url_esc "${_lobby_server_url}")
	string(REPLACE "\"" "\\\"" _lobby_server_url_esc "${_lobby_server_url_esc}")
	string(REPLACE "\\" "\\\\" _lobby_secret_esc "${_lobby_secret}")
	string(REPLACE "\"" "\\\"" _lobby_secret_esc "${_lobby_secret_esc}")

	set(_lobby_cfg_header "${CMAKE_CURRENT_BINARY_DIR}/LobbyBuildConfig.h")
	set(_lobby_cfg_content "#pragma once\n#define LOBBY_SERVER_URL \"${_lobby_server_url_esc}\"\n#define LOBBY_SECRET \"${_lobby_secret_esc}\"\n#define LOBBY_CLIENT_VERSION \"${LOBBY_CLIENT_VERSION}\"\n")
	set(_lobby_cfg_write TRUE)
	if(EXISTS "${_lobby_cfg_header}")
		file(READ "${_lobby_cfg_header}" _lobby_cfg_existing)
		if("${_lobby_cfg_existing}" STREQUAL "${_lobby_cfg_content}")
			set(_lobby_cfg_write FALSE)
		endif()
	endif()
	if(_lobby_cfg_write)
		file(WRITE "${_lobby_cfg_header}" "${_lobby_cfg_content}")
	endif()

	set(_lobby_res_dir "${CMAKE_CURRENT_BINARY_DIR}/lobby_res")
	set(_lobby_qrc "${_lobby_res_dir}/lobby.qrc")
	file(MAKE_DIRECTORY "${_lobby_res_dir}/backupram")
	if(EXISTS "${LOBBY_SUBMODULE_DIR}/backupram/gundzaft2.backupram")
		configure_file(
			"${LOBBY_SUBMODULE_DIR}/backupram/gundzaft2.backupram"
			"${_lobby_res_dir}/backupram/gundzaft2.backupram"
			COPYONLY
		)
		file(WRITE "${_lobby_qrc}" "<RCC>\n    <qresource prefix=\"/lobby\">\n        <file>backupram/gundzaft2.backupram</file>\n    </qresource>\n</RCC>\n")
	else()
		file(WRITE "${_lobby_qrc}" "<RCC/>\n")
	endif()

	list(APPEND QT_SOURCES
		Lobby/LobbyP2PProber.cpp
		Lobby/LobbyP2PProber.h
		Lobby/LobbyRomUtils.cpp
		Lobby/LobbyRomUtils.h
		Lobby/LobbySocketClient.cpp
		Lobby/LobbySocketClient.h
		Lobby/LobbyWidget.cpp
		Lobby/LobbyWidget.h
	)
	list(APPEND QT_MOC_HEADERS
		Lobby/LobbyP2PProber.h
		Lobby/LobbySocketClient.h
		Lobby/LobbyWidget.h
	)
	list(APPEND QT_RESOURCES ${_lobby_qrc})
	list(APPEND QT_COMPONENTS Network)
	list(APPEND UI_QT_DEFINITIONS_LIST HAS_EMBEDDED_LOBBY=1)
	message("Building with embedded GSD Lobby.")
endif()

find_package(Qt6 COMPONENTS ${QT_COMPONENTS})
if(NOT Qt6_FOUND)
	if(TARGET_PLATFORM_UNIX)
		list(APPEND QT_COMPONENTS X11Extras)
	endif()

	find_package(Qt5 REQUIRED COMPONENTS ${QT_COMPONENTS})
endif()

list(APPEND UI_QT_PROJECT_LIBS Qt::Widgets Qt::Core)
if(ENABLE_EMBEDDED_LOBBY)
	list(APPEND UI_QT_PROJECT_LIBS Qt::Network)
endif()
if(TARGET_PLATFORM_UNIX AND Qt5_FOUND)
	list(APPEND UI_QT_PROJECT_LIBS Qt::X11Extras)
endif()

add_definitions(${QT_DEFINITIONS})

QT_ADD_RESOURCES(QT_RES_SOURCES ${QT_RESOURCES})
QT_WRAP_UI(QT_UI_HEADERS ${QT_UIS})
QT_WRAP_CPP(QT_MOC_SRCS ${QT_MOC_HEADERS})

if(TARGET_PLATFORM_MACOS)
	set(QT_SOURCES
		${QT_SOURCES}
		macos/InputProviderMacOsHid.cpp
		macos/InputProviderMacOsHid.h
		macos/LayerFromView.mm
		macos/LayerFromView.h
	)
	FILE(GLOB ARCADE_DEFS ${CMAKE_CURRENT_SOURCE_DIR}/../../arcadedefs/*.arcadedef)
	set(OSX_RES
		${CMAKE_CURRENT_SOURCE_DIR}/macos/AppIcon.icns
		${CMAKE_CURRENT_SOURCE_DIR}/../../GameConfig.xml
	)
	if(DEBUGGER_INCLUDED)
		list(APPEND OSX_RES ${CMAKE_CURRENT_SOURCE_DIR}/../../ee_functions.xml)
	endif()
	if(USE_GSH_VULKAN)
		cmake_path(GET Vulkan_LIBRARY PARENT_PATH VULKAN_LIB_DIR)
		list(APPEND OSX_RES ${VULKAN_LIB_DIR}/libMoltenVK.dylib)
		list(APPEND UI_QT_PROJECT_LIBS "-framework QuartzCore")
	endif()
	add_executable(Play MACOSX_BUNDLE ${QT_SOURCES} ${QT_MOC_SRCS} ${QT_RES_SOURCES} ${QT_UI_HEADERS} ${OSX_RES} ${ARCADE_DEFS})
	# Set a custom plist file for the app bundle
	# NOTE: for these values to be used Info.plist has to be edited
	# NOTE: from cmake 3.7.0 you can use %b for month name abbreviations
	string(TIMESTAMP DATE "%d-%m-%Y")
	set_target_properties(
		Play
		PROPERTIES
			MACOSX_BUNDLE_INFO_STRING "${PROJECT_NAME}"
			MACOSX_BUNDLE_GUI_IDENTIFIER "com.virtualapplications.Play"
			MACOSX_BUNDLE_LONG_VERSION_STRING "${PROJECT_NAME} Version ${PROJECT_Version}"
			MACOSX_BUNDLE_BUNDLE_NAME ${PROJECT_NAME}
			MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_Version}"
			MACOSX_BUNDLE_BUNDLE_VERSION ${DATE}
			MACOSX_BUNDLE_COPYRIGHT "© Virtual Applications, 2019"
			MACOSX_BUNDLE_ICON_FILE "AppIcon.icns"
			MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/macos/Info.plist.in"
		RESOURCE "${OSX_RES}"
	)
	SET_SOURCE_FILES_PROPERTIES(${ARCADE_DEFS} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/arcadedefs")
	list(APPEND UI_QT_PROJECT_LIBS "-framework IOKit -framework CoreFoundation")
elseif(TARGET_PLATFORM_WIN32)
	if(NOT USE_SDL3)
		set(QT_SOURCES
			${QT_SOURCES}
			win32/InputProviderDirectInput.cpp
			win32/InputProviderDirectInput.h
			win32/InputProviderXInput.cpp
			win32/InputProviderXInput.h
		)
	endif()
	add_executable(Play WIN32 ${QT_SOURCES} ${QT_MOC_SRCS} ${QT_RES_SOURCES} ${QT_UI_HEADERS})
elseif(TARGET_PLATFORM_UNIX)
	add_executable(Play ${QT_SOURCES} ${QT_MOC_SRCS} ${QT_RES_SOURCES} ${QT_UI_HEADERS})

	install(TARGETS Play DESTINATION ${CMAKE_INSTALL_BINDIR}
		PERMISSIONS OWNER_EXECUTE OWNER_WRITE OWNER_READ GROUP_EXECUTE GROUP_READ WORLD_EXECUTE WORLD_READ
		RENAME Play
	)
	install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../../icons/icon_base_512x512.png
		DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/512x512/apps
		RENAME org.purei.Play.png
	)
	install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../../icons/icon.svg
		DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/scalable/apps
		RENAME org.purei.Play.svg
	)
	install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../../installer_unix/org.purei.Play.desktop
		DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications
	)
	install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../../installer_unix/org.purei.Play.metainfo.xml
		DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/metainfo
	)
	FILE(GLOB ARCADE_DEFS ${CMAKE_CURRENT_SOURCE_DIR}/../../arcadedefs/*.arcadedef)
	install(FILES ${ARCADE_DEFS}
		DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/arcadedefs
	)
	if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../states.db")
		install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../../states.db
			DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/
		)
	else()
		message(WARNING "didn't find states.db")
	endif()
else()
	add_executable(Play ${QT_SOURCES} ${QT_MOC_SRCS} ${QT_RES_SOURCES} ${QT_UI_HEADERS})
endif()

target_link_libraries(Play ${UI_QT_PROJECT_LIBS})
target_compile_definitions(Play PRIVATE ${UI_QT_DEFINITIONS_LIST})

target_include_directories(Play PRIVATE
	./
	../../
	${CMAKE_CURRENT_BINARY_DIR}
)

if(LIBEVDEV_FOUND)
	target_include_directories(Play PRIVATE ${LIBEVDEV_INCLUDE_DIR})
endif()

if(TARGET_PLATFORM_WIN32)
	find_program(WINDEPLOYQT_EXE windeployqt HINTS "${QT_BINARY_DIRECTORY}")
	add_custom_command(TARGET Play POST_BUILD
		COMMAND "${WINDEPLOYQT_EXE}" $<IF:$<CONFIG:Debug>,--debug,--release>
									 --no-translations
									 --no-compiler-runtime
									 "$<TARGET_FILE:Play>"
	)
	if(MSVC)
		set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
		include(InstallRequiredSystemLibraries)
		set(_GSD_CRT_DLLS)
		foreach(_rt_lib ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS})
			get_filename_component(_rt_name "${_rt_lib}" NAME)
			string(TOLOWER "${_rt_name}" _rt_lower)
			if(_rt_lower MATCHES "^(msvcp140(_1)?|vcruntime140(_1)?)\\.dll$")
				list(APPEND _GSD_CRT_DLLS "${_rt_lib}")
			endif()
		endforeach()
		if(_GSD_CRT_DLLS)
			add_custom_command(TARGET Play POST_BUILD
				COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_GSD_CRT_DLLS} "$<TARGET_FILE_DIR:Play>"
			)
		endif()
	endif()
endif()
