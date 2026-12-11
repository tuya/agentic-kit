cmake_minimum_required(VERSION 3.20)
project(agentic_kit_biz_services_example C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Built standalone on purpose: examples/posix/CMakeLists.txt fetches QR/imaging
# dependencies for the pairing demos, and these two demos need none of that.
if(NOT TARGET tuya_biz_client)
    set(AGENTIC_KIT_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(AGENTIC_KIT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../.."
        "${CMAKE_BINARY_DIR}/_agentic_kit" EXCLUDE_FROM_ALL)
endif()

set(BIZ_SERVICES_COMMON demo_support.c)

add_executable(weather_demo weather_demo.c ${BIZ_SERVICES_COMMON})
target_link_libraries(weather_demo PRIVATE tuya_biz_client)
target_compile_options(weather_demo PRIVATE -Wall -Wextra -Werror)

add_executable(time_demo time_demo.c ${BIZ_SERVICES_COMMON})
target_link_libraries(time_demo PRIVATE tuya_biz_client)
target_compile_options(time_demo PRIVATE -Wall -Wextra -Werror)
