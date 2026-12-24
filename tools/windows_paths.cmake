# 仅处理 Windows 中文路径，保留原组件、编译选项和链接库。
# esp_wifi 借用另一个组件的空文件，CMake 默认会把整个中文路径嵌入 .obj 文件名。
idf_component_get_property(wifi_target esp_wifi COMPONENT_LIB)
get_target_property(wifi_sources ${wifi_target} SOURCES)
if(wifi_sources MATCHES "/espressif__esp_wifi_remote/dummy_src[.]c$")
    get_target_property(wifi_build ${wifi_target} BINARY_DIR)
    configure_file("${wifi_sources}" "${wifi_build}/dummy_src.c" COPYONLY)
    set_property(TARGET ${wifi_target} PROPERTY SOURCES "${wifi_build}/dummy_src.c")
endif()

# IDF 5.5.3 的 ldgen 按 UTF-8 解码 objdump 的输出。用相对路径避免工具回显本地码页的目录名。
set(camera_paths "${CMAKE_CURRENT_LIST_DIR}/windows_paths.py")
add_custom_target(camera_ldgen_paths
    COMMAND "${PYTHON}" "${camera_paths}" ldgen
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    VERBATIM)
add_dependencies(__ldgen_output_sections.ld camera_ldgen_paths)

# Ninja 的 UTF-8 响应文件也要处理。仅调整应用链接命令，不修改 SDK 或托管组件。
set_property(TARGET ${PROJECT_NAME}.elf PROPERTY CXX_LINKER_LAUNCHER "${PYTHON};${camera_paths};link")
set_property(TARGET ${PROJECT_NAME}.elf APPEND PROPERTY LINK_DEPENDS "${camera_paths}")
