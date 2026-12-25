# REEV-R as a WCLAP, see circuit-forge/cmake/circuit-forge.cmake for the two configurations. It needs no submodules.
cmake_minimum_required(VERSION 3.25)
project(reevr-wclap VERSION 1.4.0 LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CIRCUIT_FORGE "${CMAKE_CURRENT_LIST_DIR}/../../circuit-forge" CACHE PATH "circuit-forge checkout")

set(CIRCUIT_FORGE_JUCE_DEFINITIONS
    JucePlugin_Name="REEV-R" JucePlugin_Desc="REEV-R" JucePlugin_Manufacturer="Tilr"
    JucePlugin_VersionString="${PROJECT_VERSION}" JucePlugin_IsSynth=0 JucePlugin_WantsMidiInput=1
    JucePlugin_ProducesMidiOutput=1 JucePlugin_IsMidiEffect=0 JucePlugin_EditorRequiresKeyboardFocus=0)
include("${CIRCUIT_FORGE}/cmake/circuit-forge-juce.cmake")

set(ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
set(SRC "${ROOT}/src")
set(BUNDLE "${CMAKE_BINARY_DIR}/reevr.wclap")

file(GLOB PRESETS "${ROOT}/resources/presets/*.xml")
circuit_forge_binary_data(BINARY_DATA BinaryData "${ROOT}/resources/Ubuntu-Medium.ttf"
    "${ROOT}/resources/impulses/Hall Quad.flac" ${PRESETS})
file(GLOB DSP "${SRC}/dsp/*.cpp" "${ROOT}/libs/FFTConvolver/*.cpp")

# The sequencer draws itself, and the processor uses it
add_library(reevr_processor OBJECT "${SRC}/PluginProcessor.cpp" "${SRC}/ui/Sequencer.cpp" "${SRC}/utils/PatternManager.cpp"
    ${DSP} ${BINARY_DATA})
target_include_directories(reevr_processor PUBLIC "${CMAKE_CURRENT_LIST_DIR}/shim" "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${SRC}" "${ROOT}/libs/FFTConvolver")
target_compile_definitions(reevr_processor PUBLIC PROJECT_VERSION="${PROJECT_VERSION}" REEVR_VERSION_NUMBER=0x10400
    REEVR_EMBEDS_FILES=1 $<$<NOT:$<STREQUAL:${CIRCUIT_FORGE_VARIANT},editor>>:REEVR_HEADLESS=1>)
target_compile_options(reevr_processor PRIVATE -w)
target_link_libraries(reevr_processor PUBLIC circuit_forge_juce)

if(CIRCUIT_FORGE_VARIANT STREQUAL "editor")
    file(GLOB UI "${SRC}/ui/*.cpp")
    list(REMOVE_ITEM UI "${SRC}/ui/Sequencer.cpp")
    set(FONTS "${CIRCUIT_FORGE}/.toolchains/fonts/DejaVuSans.ttf" "${CIRCUIT_FORGE}/.toolchains/fonts/DejaVuSans-Bold.ttf")
    circuit_forge_binary_data(WEB_FONTS WebFonts ${FONTS})
    add_executable(reevr_editor editor.cpp "${SRC}/PluginEditor.cpp" ${UI} ${WEB_FONTS})
    target_compile_options(reevr_editor PRIVATE -w)
    target_link_libraries(reevr_editor PRIVATE reevr_processor)
    circuit_forge_editor(reevr_editor BUNDLE "${BUNDLE}" PAGE "${CMAKE_CURRENT_LIST_DIR}/index.html")
else()
    add_executable(reevr_module module.cpp "${CIRCUIT_FORGE}/modules/wclap_juce/plugin.cpp")
    target_link_libraries(reevr_module PRIVATE reevr_processor)
    circuit_forge_module(reevr_module BUNDLE "${BUNDLE}")
    add_custom_command(TARGET reevr_module POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy "${ROOT}/LICENSE" "${BUNDLE}/LICENSE" VERBATIM)
endif()
