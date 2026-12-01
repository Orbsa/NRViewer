cmake_minimum_required(VERSION 3.24)

project(nrviewer VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

set(NRVIEWER_LINUX_HEADERS "" CACHE PATH "Linux kernel headers containing linux/videodev2.h")
if(NOT NRVIEWER_LINUX_HEADERS AND DEFINED ENV{NRVIEWER_LINUX_HEADERS})
  set(NRVIEWER_LINUX_HEADERS "$ENV{NRVIEWER_LINUX_HEADERS}" CACHE PATH "" FORCE)
endif()
if(NOT NRVIEWER_LINUX_HEADERS)
  find_path(NRVIEWER_LINUX_HEADERS linux/videodev2.h)
endif()
if(NOT NRVIEWER_LINUX_HEADERS)
  message(FATAL_ERROR "linux/videodev2.h not found; set NRVIEWER_LINUX_HEADERS or use the Nix dev shell")
endif()

set(WAYLAND_PROTOCOLS_DIR "" CACHE PATH "wayland-protocols data directory")
if(NOT WAYLAND_PROTOCOLS_DIR AND DEFINED ENV{WAYLAND_PROTOCOLS_DIR})
  set(WAYLAND_PROTOCOLS_DIR "$ENV{WAYLAND_PROTOCOLS_DIR}" CACHE PATH "" FORCE)
endif()
if(NOT WAYLAND_PROTOCOLS_DIR)
  message(FATAL_ERROR "WAYLAND_PROTOCOLS_DIR is required")
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(ALSA REQUIRED IMPORTED_TARGET alsa)
pkg_check_modules(CAIRO REQUIRED IMPORTED_TARGET cairo)
find_package(Vulkan REQUIRED)
find_package(tomlplusplus CONFIG REQUIRED)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
find_program(GLSL_COMPILER glslc REQUIRED)

set(NRVIEWER_NGX_INCLUDE_DIR "" CACHE PATH "NVIDIA DLSS SDK include directory")
set(NRVIEWER_NGX_LIBRARY "" CACHE FILEPATH "libnvsdk_ngx.a")
set(NRVIEWER_NGX_RUNTIME_DIR "" CACHE PATH "Directory containing libnvidia-ngx-dlssg.so.*")
if(NOT NRVIEWER_NGX_INCLUDE_DIR AND DEFINED ENV{NRVIEWER_NGX_INCLUDE_DIR})
  set(NRVIEWER_NGX_INCLUDE_DIR "$ENV{NRVIEWER_NGX_INCLUDE_DIR}" CACHE PATH "" FORCE)
endif()
if(NOT NRVIEWER_NGX_LIBRARY AND DEFINED ENV{NRVIEWER_NGX_LIBRARY})
  set(NRVIEWER_NGX_LIBRARY "$ENV{NRVIEWER_NGX_LIBRARY}" CACHE FILEPATH "" FORCE)
endif()
if(NOT NRVIEWER_NGX_RUNTIME_DIR AND DEFINED ENV{NRVIEWER_NGX_RUNTIME_DIR})
  set(NRVIEWER_NGX_RUNTIME_DIR "$ENV{NRVIEWER_NGX_RUNTIME_DIR}" CACHE PATH "" FORCE)
endif()
set(NRVIEWER_HAVE_NGX OFF)
if(NRVIEWER_NGX_INCLUDE_DIR AND NRVIEWER_NGX_LIBRARY AND NRVIEWER_NGX_RUNTIME_DIR)
  set(NRVIEWER_HAVE_NGX ON)
endif()

set(NRVIEWER_VFX_LIB_DIR "" CACHE PATH "Directory containing NVIDIA VFX SDK libraries and models")
if(NOT NRVIEWER_VFX_LIB_DIR AND DEFINED ENV{NRVIEWER_VFX_LIB_DIR})
  set(NRVIEWER_VFX_LIB_DIR "$ENV{NRVIEWER_VFX_LIB_DIR}" CACHE PATH "" FORCE)
endif()

set(PROTOCOL_DIR ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${PROTOCOL_DIR})
set(XDG_SHELL_XML ${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml)
add_custom_command(
  OUTPUT ${PROTOCOL_DIR}/xdg-shell-client-protocol.h
  COMMAND ${WAYLAND_SCANNER} client-header ${XDG_SHELL_XML} ${PROTOCOL_DIR}/xdg-shell-client-protocol.h
  DEPENDS ${XDG_SHELL_XML}
)
add_custom_command(
  OUTPUT ${PROTOCOL_DIR}/xdg-shell-protocol.c
  COMMAND ${WAYLAND_SCANNER} private-code ${XDG_SHELL_XML} ${PROTOCOL_DIR}/xdg-shell-protocol.c
  DEPENDS ${XDG_SHELL_XML} ${PROTOCOL_DIR}/xdg-shell-client-protocol.h
)

set(SPV_DIR ${CMAKE_CURRENT_BINARY_DIR}/spv)
file(MAKE_DIRECTORY ${SPV_DIR})
function(add_shader target_name stage source)
  add_custom_command(
    OUTPUT ${SPV_DIR}/${target_name}.spv
    COMMAND ${GLSL_COMPILER} --target-env=vulkan1.3 -fshader-stage=${stage}
            ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${source} -o ${SPV_DIR}/${target_name}.spv
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${source}
  )
endfunction()
add_shader(convert_comp comp convert.comp)
add_shader(present_vert vert present.vert)
add_shader(present_frag frag present.frag)
add_shader(flow_input_comp comp flow_input.comp)
add_custom_command(
  OUTPUT ${SPV_DIR}/flow_convert_fixed5.spv
  COMMAND ${GLSL_COMPILER} --target-env=vulkan1.3 -fshader-stage=comp
          -DFLOW_FIXED5=1 ${CMAKE_CURRENT_SOURCE_DIR}/shaders/flow_convert.comp
          -o ${SPV_DIR}/flow_convert_fixed5.spv
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/flow_convert.comp
)
add_custom_command(
  OUTPUT ${SPV_DIR}/flow_convert_float.spv
  COMMAND ${GLSL_COMPILER} --target-env=vulkan1.3 -fshader-stage=comp
          -DFLOW_FIXED5=0 ${CMAKE_CURRENT_SOURCE_DIR}/shaders/flow_convert.comp
          -o ${SPV_DIR}/flow_convert_float.spv
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/flow_convert.comp
)
add_custom_command(
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/shader_spv.h
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_spirv.py
          ${CMAKE_CURRENT_BINARY_DIR}/shader_spv.h
          convert_comp ${SPV_DIR}/convert_comp.spv
          present_vert ${SPV_DIR}/present_vert.spv
          present_frag ${SPV_DIR}/present_frag.spv
          flow_input_comp ${SPV_DIR}/flow_input_comp.spv
          flow_convert_fixed5 ${SPV_DIR}/flow_convert_fixed5.spv
          flow_convert_float ${SPV_DIR}/flow_convert_float.spv
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_spirv.py
          ${SPV_DIR}/convert_comp.spv ${SPV_DIR}/present_vert.spv ${SPV_DIR}/present_frag.spv
          ${SPV_DIR}/flow_input_comp.spv ${SPV_DIR}/flow_convert_fixed5.spv
          ${SPV_DIR}/flow_convert_float.spv
)

add_executable(nrviewer
  src/main.cpp
  src/app.cpp
  src/config.cpp
  src/capture.cpp
  src/gpu.cpp
  src/output/capture_source.cpp
  src/output/audio_player.cpp
  src/output/wayland_window.cpp
  src/output/vulkan_renderer.cpp
  src/output/frame_generator.cpp
  src/output/vfg_generator.cpp
  ${PROTOCOL_DIR}/xdg-shell-client-protocol.h
  ${PROTOCOL_DIR}/xdg-shell-protocol.c
  ${CMAKE_CURRENT_BINARY_DIR}/shader_spv.h
)

set_source_files_properties(src/output/wayland_window.cpp PROPERTIES
  OBJECT_DEPENDS ${PROTOCOL_DIR}/xdg-shell-client-protocol.h
)
set_source_files_properties(src/output/vulkan_renderer.cpp PROPERTIES
  OBJECT_DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/shader_spv.h
)
set_source_files_properties(src/output/frame_generator.cpp PROPERTIES
  OBJECT_DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/shader_spv.h
)

target_include_directories(nrviewer PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${CMAKE_CURRENT_BINARY_DIR}
  ${PROTOCOL_DIR}
  ${NRVIEWER_LINUX_HEADERS}
  ${WAYLAND_CLIENT_INCLUDE_DIRS}
  ${ALSA_INCLUDE_DIRS}
  ${CAIRO_INCLUDE_DIRS}
)
if(NRVIEWER_HAVE_NGX)
  target_include_directories(nrviewer PRIVATE ${NRVIEWER_NGX_INCLUDE_DIR})
endif()

target_link_libraries(nrviewer PRIVATE
  Vulkan::Vulkan
  tomlplusplus::tomlplusplus
  PkgConfig::WAYLAND_CLIENT
  PkgConfig::ALSA
  PkgConfig::CAIRO
  ${CMAKE_DL_LIBS}
)
if(NRVIEWER_HAVE_NGX)
  target_link_libraries(nrviewer PRIVATE ${NRVIEWER_NGX_LIBRARY})
endif()

target_compile_definitions(nrviewer PRIVATE
  NRVIEWER_VERSION="${PROJECT_VERSION}"
  VK_USE_PLATFORM_WAYLAND_KHR
)
if(NRVIEWER_HAVE_NGX)
  target_compile_definitions(nrviewer PRIVATE
    NRVIEWER_HAVE_NGX=1
    NRVIEWER_NGX_RUNTIME_DIR="${NRVIEWER_NGX_RUNTIME_DIR}"
  )
endif()
if(NRVIEWER_VFX_LIB_DIR)
  target_compile_definitions(nrviewer PRIVATE
    NRVIEWER_VFX_LIB_DIR="${NRVIEWER_VFX_LIB_DIR}"
  )
endif()

target_compile_options(nrviewer PRIVATE -Wall -Wextra -Wpedantic)

install(TARGETS nrviewer RUNTIME DESTINATION bin)
