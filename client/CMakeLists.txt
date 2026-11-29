cmake_minimum_required(VERSION 3.16)
project(gki_memdrv_client C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_executable(drvctl drvctl.c)
target_include_directories(drvctl PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../driver/include)
target_compile_options(drvctl PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
target_link_options(drvctl PRIVATE -static)
set_target_properties(drvctl PROPERTIES OUTPUT_NAME drvctl)
（内容由AI生成，仅供参考）
