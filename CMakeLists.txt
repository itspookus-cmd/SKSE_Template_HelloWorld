cmake_minimum_required(VERSION 3.21)

# The project name is also the name of the SKSE .dll file.
project(ChestGlow VERSION 1.0.0 LANGUAGES CXX)

# CommonLibSSE-NG (alandtse's maintained fork) as a git submodule, pinned to a release tag.
# It supports Skyrim SE, AE (including 1.7.x and its newer Address Library format) and VR.
# On GitHub's build machines it downloads that release's prebuilt library instead of
# compiling it (see extern/CommonLibSSE-NG/PREBUILT.md).
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(extern/CommonLibSSE-NG commonlib)

add_commonlibsse_plugin(${PROJECT_NAME}
    NAME "ChestGlow"
    AUTHOR "itspookus"
    SOURCES plugin.cpp)
target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)
target_precompile_headers(${PROJECT_NAME} PRIVATE PCH.h)

# Optional: copy the .dll into your mods folder after building (set SKYRIM_MODS_FOLDER).
if(DEFINED ENV{SKYRIM_MODS_FOLDER} AND IS_DIRECTORY "$ENV{SKYRIM_MODS_FOLDER}")
    set(DLL_FOLDER "$ENV{SKYRIM_MODS_FOLDER}/${PROJECT_NAME}/SKSE/Plugins")
    add_custom_command(TARGET "${PROJECT_NAME}" POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${DLL_FOLDER}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:${PROJECT_NAME}>" "${DLL_FOLDER}/$<TARGET_FILE_NAME:${PROJECT_NAME}>"
        VERBATIM)
endif()
