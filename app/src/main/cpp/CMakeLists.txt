cmake_minimum_required(VERSION 3.22)
project(grimhour C)
file(GLOB ENGINE engine/*.c)
add_library(engine STATIC ${ENGINE} watch.c)
target_include_directories(engine PUBLIC engine ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(engine PUBLIC FEATURE_SOUND NORMALUNIX LINUX _DEFAULT_SOURCE)
# Doom predates strict aliasing and assumes signed char (ARM's is unsigned) and wrapping ints.
target_compile_options(engine PUBLIC -O2 -fsigned-char -fwrapv -fno-strict-aliasing -fcommon)
set_source_files_properties(${ENGINE} PROPERTIES COMPILE_OPTIONS -w)
if(ANDROID)
  add_library(grimhour SHARED jni.c)
  target_link_libraries(grimhour engine android aaudio log m)
  target_link_options(grimhour PRIVATE -Wl,-z,max-page-size=16384)     # devices with 16 KB memory pages
else()
  find_package(Threads)
  add_executable(hosttest ${CMAKE_CURRENT_SOURCE_DIR}/../../../../hosttest/hosttest.c)
  target_link_libraries(hosttest engine Threads::Threads m)
  target_compile_definitions(engine PUBLIC HOSTTEST)       # reports every text drawn
endif()
