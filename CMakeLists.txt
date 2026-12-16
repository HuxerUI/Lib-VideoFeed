cmake_minimum_required(VERSION 3.20)

# CMake initializes Apple deployment defaults during the first project() call.
# Explicit settings and toolchains retain ownership of their target platform.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(video_feed VERSION 0.1.0 LANGUAGES NONE)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")
if (HUXERUI_PROJECT_PLAN_ONLY)
    return()
endif ()

file(GLOB_RECURSE VIDEOFEED_UI_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/*.cxx"
)

huxerui_add_library(huxerui_videofeed
        SOURCES
            ${VIDEOFEED_UI_SOURCE_FILES}
        PUBLIC_INCLUDES
            "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
            "$<INSTALL_INTERFACE:include>"
)

add_library(HuxerUI::VideoFeed ALIAS huxerui_videofeed)

huxerui_add_resources(huxerui_videofeed
        ROOT resources
        NAMESPACE huxerui_videofeed
)

set(VIDEOFEED_LIB_MEDIA_SOURCE_DIR "" CACHE PATH "Optional local Lib-Media source checkout")
if (TARGET HuxerUI::Media)
    huxerui_use_library(huxerui_videofeed PUBLIC TARGET HuxerUI::Media)
elseif (VIDEOFEED_LIB_MEDIA_SOURCE_DIR)
    huxerui_use_library(huxerui_videofeed PUBLIC
            TARGET HuxerUI::Media
            PATH "${VIDEOFEED_LIB_MEDIA_SOURCE_DIR}"
    )
elseif (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../Lib-Media/CMakeLists.txt")
    huxerui_use_library(huxerui_videofeed PUBLIC
            TARGET HuxerUI::Media
            PATH "${CMAKE_CURRENT_SOURCE_DIR}/../Lib-Media"
    )
else ()
    huxerui_use_library(huxerui_videofeed PUBLIC
            TARGET HuxerUI::Media
            URL "https://github.com/HuxerUI/Lib-Media.git"
    )
endif ()

if (HUXERUI_LIBRARY_GRAPH_ONLY)
    return()
endif ()

file(GLOB_RECURSE VIDEOFEED_POLICY_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/core/policy/*.cpp"
)
file(GLOB_RECURSE VIDEOFEED_ENGINE_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/core/engine/*.cpp"
)

add_library(videofeed_policy OBJECT ${VIDEOFEED_POLICY_SOURCE_FILES})
target_compile_features(videofeed_policy PUBLIC cxx_std_20)
set_target_properties(videofeed_policy PROPERTIES
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON
)
target_include_directories(videofeed_policy
        PUBLIC
            "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>"
)
if (WIN32)
    target_compile_definitions(videofeed_policy PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif ()

target_sources(huxerui_videofeed PRIVATE
        $<TARGET_OBJECTS:videofeed_policy>
        ${VIDEOFEED_ENGINE_SOURCE_FILES}
)
target_compile_features(huxerui_videofeed PUBLIC cxx_std_20)
target_include_directories(huxerui_videofeed PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
if (MSVC)
    target_compile_options(huxerui_videofeed PUBLIC "$<$<COMPILE_LANGUAGE:CXX>:/utf-8>")
endif ()
if (WIN32)
    target_compile_definitions(huxerui_videofeed PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif ()

set(HUXERUI_VIDEOFEED_DEFAULT_TESTS OFF)
if (NOT CMAKE_CROSSCOMPILING AND CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(HUXERUI_VIDEOFEED_DEFAULT_TESTS ON)
endif ()
option(HUXERUI_VIDEOFEED_BUILD_TESTS "Build VideoFeed policy and UI test suites" ${HUXERUI_VIDEOFEED_DEFAULT_TESTS})

if (HUXERUI_VIDEOFEED_BUILD_TESTS)
    enable_testing()

    add_executable(videofeed_policy_tests
            tests/test_core_policy.cpp
    )
    target_compile_features(videofeed_policy_tests PRIVATE cxx_std_20)
    target_include_directories(videofeed_policy_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
    target_link_libraries(videofeed_policy_tests PRIVATE videofeed_policy)
    add_test(NAME videofeed_policy_tests COMMAND videofeed_policy_tests)

    if (NOT TARGET HuxerUI::testing)
        if (HUXERUI_HOME)
            find_package(HuxerUI CONFIG REQUIRED COMPONENTS testing
                    PATHS "${HUXERUI_HOME}"
                    NO_DEFAULT_PATH
                    NO_CMAKE_FIND_ROOT_PATH
            )
        else ()
            find_package(HuxerUI CONFIG REQUIRED COMPONENTS testing)
        endif ()
    endif ()

    add_executable(videofeed_ui_tests
            tests/test_engine_and_ui.cpp
    )
    target_compile_features(videofeed_ui_tests PRIVATE cxx_std_20)
    target_include_directories(videofeed_ui_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
    target_link_libraries(videofeed_ui_tests PRIVATE
            HuxerUI::VideoFeed
            HuxerUI::testing
    )
    add_test(NAME videofeed_ui_tests COMMAND videofeed_ui_tests)
endif ()
