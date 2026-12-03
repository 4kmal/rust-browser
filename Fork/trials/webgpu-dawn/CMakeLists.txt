cmake_minimum_required(VERSION 3.25)
project(webgpu_dawn_trial CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Dawn CONFIG REQUIRED)

add_executable(shared-texture-triangle shared-texture-triangle.cpp)
target_link_libraries(shared-texture-triangle PRIVATE dawn::webgpu_dawn d3d12 dxgi dxguid)
target_compile_definitions(shared-texture-triangle PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)

# Asking Dawn for the Direct3D 12 device it made needs functions that are not part of WebGPU's own interface.
option(TRIAL_USES_DAWN_NATIVE "Also compare Dawn's Direct3D 12 device with the program's own" OFF)
if (TRIAL_USES_DAWN_NATIVE)
    target_compile_definitions(shared-texture-triangle PRIVATE TRIAL_USES_DAWN_NATIVE)
endif()

# Dawn's Direct3D 12 backend loads Microsoft's shader compiler by name when it makes a device. Nothing in the program
# refers to it, so nothing copies it next to the program either.
foreach(library dxcompiler dxil)
    add_custom_command(TARGET shared-texture-triangle POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/${library}.dll"
            "$<TARGET_FILE_DIR:shared-texture-triangle>")
endforeach()
