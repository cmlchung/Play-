include(Header)

project(SH_SDL3)

if(NOT TARGET Framework)
	add_subdirectory(
		${CMAKE_CURRENT_SOURCE_DIR}/../../../deps/Framework/build_cmake/Framework
		${CMAKE_CURRENT_BINARY_DIR}/Framework
	)
endif()
list(APPEND SH_SDL3_PROJECT_LIBS Framework)

if(TARGET SDL3::SDL3-static)
	list(APPEND SH_SDL3_PROJECT_LIBS SDL3::SDL3-static)
elseif(TARGET SDL3::SDL3)
	list(APPEND SH_SDL3_PROJECT_LIBS SDL3::SDL3)
endif()

add_library(sh_sdl3 STATIC
	SH_SDL3.cpp
	SH_SDL3.h
)
target_link_libraries(sh_sdl3 ${SH_SDL3_PROJECT_LIBS})
