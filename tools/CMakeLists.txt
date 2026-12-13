# The recompiler tools for Burnout CRASH!: XenonRecomp (patched, ../XenonRecomp) and SwitchScan
# (finds the jump tables regen.sh feeds to XenonRecomp). Built by tools\build_tools.bat into
# build\recomp.
cmake_minimum_required(VERSION 3.20)
project(BurnoutRecompTools CXX C)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../XenonRecomp XenonRecomp)
add_executable(SwitchScan switchscan/main.cpp)
target_link_libraries(SwitchScan PRIVATE XenonUtils)
set_target_properties(SwitchScan PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
