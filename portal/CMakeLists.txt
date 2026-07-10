add_executable(hi3516_ap_portal hi3516_ap_portal.c)

target_compile_options(hi3516_ap_portal PRIVATE -Wall -Wextra -Os)

file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/start_ap_portal.sh"
    DESTINATION "${CMAKE_BINARY_DIR}")
