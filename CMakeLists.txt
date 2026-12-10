cmake_minimum_required(VERSION 3.16)
project(STEP VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(step_core STATIC
    src/assembler.cpp
    src/c_compiler.cpp
    src/c_image.cpp
    src/simulator.cpp
    src/snapshot.cpp
    src/pipeline/Instruction.cpp
    src/pipeline/Module/ALU.cpp
)
target_include_directories(step_core PUBLIC src)
target_include_directories(step_core SYSTEM PUBLIC third_party)
target_link_libraries(step_core PRIVATE Threads::Threads)

add_executable(step_sim src/main.cpp)
target_link_libraries(step_sim PRIVATE step_core Threads::Threads)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(step_core PRIVATE -O2 -Wall -Wextra -Wpedantic)
    target_compile_options(step_sim PRIVATE -O2 -pthread -Wall -Wextra -Wpedantic)
    target_link_options(step_sim PRIVATE -pthread)
endif()

# Copy on every build so frontend-only edits do not require relinking the server.
set_target_properties(step_sim PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/$<0:>")
add_custom_target(step_web
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/web" "${CMAKE_CURRENT_BINARY_DIR}/web"
    VERBATIM
)
add_dependencies(step_sim step_web)

include(CTest)
if(BUILD_TESTING)
    add_executable(step_assembler_test tests/assembler_test.cpp)
    target_link_libraries(step_assembler_test PRIVATE step_core)
    add_test(NAME assembler COMMAND step_assembler_test)

    add_executable(step_simulator_test tests/simulator_test.cpp)
    target_link_libraries(step_simulator_test PRIVATE step_core)
    add_test(NAME pipeline COMMAND step_simulator_test)

    add_executable(step_rv32imc_decoder_test tests/rv32imc_decoder_test.cpp)
    target_link_libraries(step_rv32imc_decoder_test PRIVATE step_core)
    add_test(NAME rv32imc_decoder COMMAND step_rv32imc_decoder_test)

    add_executable(step_c_image_test tests/c_image_test.cpp)
    target_link_libraries(step_c_image_test PRIVATE step_core)
    add_test(NAME c_image COMMAND step_c_image_test)

    add_executable(step_c_compiler_test tests/c_compiler_test.cpp)
    target_link_libraries(step_c_compiler_test PRIVATE step_core)
    set(step_ripes_root "$ENV{STEP_RIPES_TOOLCHAIN}")
    if(step_ripes_root STREQUAL "")
        set(step_ripes_root "$ENV{HOME}/.local/opt/riscv64-unknown-elf-gcc-8.3.0-2020.04.1-x86_64-linux-ubuntu14")
    endif()
    if(EXISTS "/usr/bin/bwrap" AND EXISTS "${step_ripes_root}/bin/riscv64-unknown-elf-c++" AND
       EXISTS "${step_ripes_root}/bin/riscv64-unknown-elf-objdump")
        add_test(NAME c_compiler COMMAND step_c_compiler_test)
    endif()
endif()
