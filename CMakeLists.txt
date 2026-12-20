cmake_minimum_required(VERSION 3.16)
project(CppRayTracer VERSION 2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(RT_BUILD_TESTS "Build the unit tests" ON)
option(RT_PREVIEW "Build the live preview window if OpenGL and GLUT are available" ON)
option(RT_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

set(RT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/RayTracer)

if(EMSCRIPTEN)
  # WebAssembly build for the web version (web/). No threads:
  # the page runs one instance per Web Worker instead. Native wasm exception
  # handling keeps the parser's exceptions cheap.
  add_compile_options(-fwasm-exceptions)
  add_link_options(-fwasm-exceptions)
else()
  find_package(Threads REQUIRED)
endif()

add_library(rtcore STATIC
  ${RT_DIR}/src/math/Transform.cpp
  ${RT_DIR}/src/geometry/Bvh.cpp
  ${RT_DIR}/src/geometry/Csg.cpp
  ${RT_DIR}/src/geometry/Mesh.cpp
  ${RT_DIR}/src/geometry/Primitive.cpp
  ${RT_DIR}/src/geometry/Shape.cpp
  ${RT_DIR}/src/scene/Camera.cpp
  ${RT_DIR}/src/scene/Material.cpp
  ${RT_DIR}/src/scene/Scene.cpp
  ${RT_DIR}/src/scene/Texture.cpp
  ${RT_DIR}/src/sdl/Parser.cpp
  ${RT_DIR}/src/render/Image.cpp
  ${RT_DIR}/src/render/Renderer.cpp
  ${RT_DIR}/src/render/GpuScene.cpp
  ${RT_DIR}/src/stb_impl.cpp
)
target_include_directories(rtcore PUBLIC ${RT_DIR}/src)
if(NOT EMSCRIPTEN)
  target_link_libraries(rtcore PUBLIC Threads::Threads)
endif()

if(MSVC)
  target_compile_options(rtcore PUBLIC /W4 /permissive- /utf-8)
  target_compile_definitions(rtcore PUBLIC _CRT_SECURE_NO_WARNINGS NOMINMAX)
else()
  target_compile_options(rtcore PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(RT_SANITIZE AND NOT MSVC)
  target_compile_options(rtcore PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  target_link_options(rtcore PUBLIC -fsanitize=address,undefined)
endif()

if(EMSCRIPTEN)
  # rtweb.js + rtweb.wasm: the renderer as a module for web/worker.js (and Node, for the tests).
  add_executable(rtweb ${RT_DIR}/src/web/WebApi.cpp)
  target_link_libraries(rtweb PRIVATE rtcore)
  target_link_options(rtweb PRIVATE
    -sMODULARIZE=1 -sEXPORT_NAME=createRayTracer -sENVIRONMENT=web,worker,node
    -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB -sFORCE_FILESYSTEM=1
    "-sEXPORTED_RUNTIME_METHODS=['FS','cwrap','UTF8ToString']")
  return()
endif()

# Command-line renderer, optionally with the GLUT preview window.
set(RT_PREVIEW_SOURCE ${RT_DIR}/src/app/PreviewStub.cpp)
if(RT_PREVIEW)
  find_package(OpenGL QUIET)
  find_package(GLUT QUIET)
  if(OpenGL_FOUND AND GLUT_FOUND)
    # The preview uses freeglut extensions (glutLeaveMainLoop), which the
    # deprecated macOS GLUT framework lacks.
    find_path(RT_FREEGLUT_INCLUDE GL/freeglut.h HINTS ${GLUT_INCLUDE_DIR})
  endif()
  if(OpenGL_FOUND AND GLUT_FOUND AND RT_FREEGLUT_INCLUDE)
    set(RT_PREVIEW_SOURCE ${RT_DIR}/src/app/PreviewGlut.cpp)
    message(STATUS "Live preview window: enabled (freeglut)")
  else()
    message(STATUS "Live preview window: disabled (OpenGL/freeglut not found)")
  endif()
endif()

add_executable(raytracer ${RT_DIR}/src/app/main.cpp ${RT_PREVIEW_SOURCE})
target_link_libraries(raytracer PRIVATE rtcore)
if(RT_PREVIEW_SOURCE MATCHES "PreviewGlut")
  target_link_libraries(raytracer PRIVATE OpenGL::GL GLUT::GLUT)
endif()

if(RT_BUILD_TESTS)
  enable_testing()
  add_executable(rt_tests ${RT_DIR}/tests/tests.cpp)
  target_link_libraries(rt_tests PRIVATE rtcore)
  add_test(NAME unit COMMAND rt_tests WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
  # Every bundled scene must parse and render (tiny image) without errors.
  file(GLOB RT_SCENES ${RT_DIR}/scenes/*.sdl ${RT_DIR}/scenes/classic/*.sdl)
  foreach(scene ${RT_SCENES})
    get_filename_component(name ${scene} NAME_WE)
    # Skip scenes whose meshes are downloaded separately (tools/fetch_dragon.py)
    # and are not there.
    file(STRINGS ${scene} mesh_refs REGEX "file=[^;]+;")
    set(missing "")
    foreach(ref ${mesh_refs})
      string(REGEX MATCH "file=([^;]+);" _ "${ref}")
      if(NOT EXISTS ${RT_DIR}/scenes/meshes/${CMAKE_MATCH_1} AND NOT EXISTS ${RT_DIR}/scenes/${CMAKE_MATCH_1})
        set(missing ${CMAKE_MATCH_1})
      endif()
    endforeach()
    if(missing)
      message(STATUS "Scene test ${name} skipped: ${missing} not downloaded")
      continue()
    endif()
    add_test(NAME scene_${name}
             COMMAND raytracer ${scene} -s 48x48 -q -o ${CMAKE_CURRENT_BINARY_DIR}/test_${name}.png)
  endforeach()
endif()
