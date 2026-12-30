# GPU backend tests: synthetic guest command buffers executed by the real plugin.

add_executable(gpu_backend_test backend_test.cpp)
target_include_directories(gpu_backend_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(gpu_backend_test PRIVATE rexruntime $<$<BOOL:${WIN32}>:dbghelp>)
add_dependencies(gpu_backend_test rexgpu-xenos)
set_target_properties(gpu_backend_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>
)

if(REXGLUE_USE_D3D11)
    add_executable(d3d11_hardware_profile_test hardware_profile_test.cpp)
    target_include_directories(d3d11_hardware_profile_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
    set_target_properties(d3d11_hardware_profile_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>
    )
    # The plugin has no exports, so the tested parts are compiled into the test.
    add_executable(d3d11_unit_test
        d3d11_unit_test.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/d3d11/dxbc_shader_model_5_0.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/d3d11/dxbc_util.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/d3d11/edram_tracker.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/d3d11/scaled_resolve_memory.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/d3d11/shader_storage.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/gpu_telemetry.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/d3d11/d3d11_fsr.cpp
        ${PROJECT_SOURCE_DIR}/thirdparty/dxbc/DXBCChecksum.cpp
    )
    target_include_directories(d3d11_unit_test PRIVATE
        ${PROJECT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/include
        ${PROJECT_SOURCE_DIR}/src
    )
    target_link_libraries(d3d11_unit_test PRIVATE rexruntime xxHash::xxhash dxguid)
    set_target_properties(d3d11_unit_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>
    )
endif()
