cmake_minimum_required(VERSION 3.15)
project(synth_dexed_py LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Find pybind11
find_package(pybind11 CONFIG REQUIRED)

# Stub headers for x86_64 (replace ARM CMSIS-DSP)
set(STUB_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include/stubs")

# Dexed source files (exclude Teensy-specific ones)
set(DEXED_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../src")

set(DEXED_SOURCES
    ${DEXED_SRC_DIR}/dexed.cpp
    ${DEXED_SRC_DIR}/dx7note.cpp
    ${DEXED_SRC_DIR}/env.cpp
    ${DEXED_SRC_DIR}/exp2.cpp
    ${DEXED_SRC_DIR}/fm_core.cpp
    ${DEXED_SRC_DIR}/fm_op_kernel.cpp
    ${DEXED_SRC_DIR}/freqlut.cpp
    ${DEXED_SRC_DIR}/lfo.cpp
    ${DEXED_SRC_DIR}/pitchenv.cpp
    ${DEXED_SRC_DIR}/PluginFx.cpp
    ${DEXED_SRC_DIR}/porta.cpp
    ${DEXED_SRC_DIR}/q24_math.cpp
    ${DEXED_SRC_DIR}/sin.cpp
    ${DEXED_SRC_DIR}/EngineMsfa.cpp
    ${DEXED_SRC_DIR}/EngineMkI.cpp
    ${DEXED_SRC_DIR}/EngineOpl.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/bindings.cpp
)

pybind11_add_module(_synth_dexed ${DEXED_SOURCES})

target_include_directories(_synth_dexed PRIVATE
    ${DEXED_SRC_DIR}
    ${STUB_INCLUDE_DIR}
)

# Undefine TEENSYDUINO if it was set by the environment (the #if defined() guards
# in dexed.h/synth.h will fail even with TEENSYDUINO=0)
target_compile_options(_synth_dexed PRIVATE -UTEENSYDUINO)

install(TARGETS _synth_dexed LIBRARY DESTINATION synth_dexed)
