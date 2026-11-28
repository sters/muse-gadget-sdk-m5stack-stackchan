# The StackChan layer: Muse's ESP32 SDK on the M5Stack CoreS3, plus the
# robot body (components/stackchan_body). Include it from a project's
# top-level CMakeLists.txt, before project():
#
#   cmake_minimum_required(VERSION 3.16)
#   set(STACKCHAN_OVERLAYS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.mine")   # optional
#   include(path/to/stackchan.cmake)
#   project(my-stackchan)
#   stackchan_validate()
#
# Optional inputs, all set before the include:
#   STACKCHAN_OVERLAYS   sdkconfig overlays loaded after this layer's, so
#                        they win (model id, guide, signing key, ...)
#   PRODUCT_CONTROL_COMPONENT, PRODUCT_CONTROL_EXTENSION_HEADER,
#   PRODUCT_CONTROL_EXTENSION_IMPL
#                        a control component of your own that composes
#                        stackchan's commands (see examples/my-stackchan)
#   STACKCHAN_SDK_REF    the SDK branch, tag or commit to build on; main by
#                        default, fetched again at every configure
#   GADGET_SDK_DIR       an SDK checkout's esp32/ of your own: nothing is
#                        fetched or updated
#   EXTRA_COMPONENT_DIRS your own component directories, as usual
include_guard(GLOBAL)

set(STACKCHAN_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(STACKCHAN_SDK_URL "https://github.com/facebookincubator/muse-gadget-sdk.git" CACHE STRING
    "The Muse SDK repository")
set(STACKCHAN_SDK_REF "main" CACHE STRING "The SDK branch, tag or commit to build on")

# The SDK isn't vendored or pinned: every configure fetches STACKCHAN_SDK_REF
# into one shallow checkout that every firmware on this layer shares. Offline,
# the checkout already there is used as it is.
function(stackchan_fetch_sdk dir)
    find_package(Git REQUIRED)
    if(NOT EXISTS "${dir}/.git")
        message(STATUS "StackChan: fetching the Muse SDK (${STACKCHAN_SDK_REF})")
        execute_process(COMMAND "${GIT_EXECUTABLE}" init -q "${dir}" RESULT_VARIABLE rc)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${dir}" remote add origin "${STACKCHAN_SDK_URL}")
    else()
        execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${dir}" remote set-url origin "${STACKCHAN_SDK_URL}")
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${dir}" fetch -q --depth 1 origin "${STACKCHAN_SDK_REF}"
                    RESULT_VARIABLE fetched ERROR_VARIABLE fetch_err)
    if(fetched EQUAL 0)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${dir}" checkout -q --force --detach FETCH_HEAD
                        RESULT_VARIABLE rc ERROR_VARIABLE checkout_err)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "StackChan: can't check out the SDK in ${dir}: ${checkout_err}")
        endif()
    elseif(EXISTS "${dir}/esp32/cmake/project.cmake")
        message(WARNING "StackChan: can't update the SDK (${fetch_err}); building on the copy already in ${dir}")
    else()
        message(FATAL_ERROR "StackChan: can't fetch the SDK from ${STACKCHAN_SDK_URL}: ${fetch_err}")
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${dir}" log -1 "--format=%h %cs %s"
                    OUTPUT_VARIABLE head OUTPUT_STRIP_TRAILING_WHITESPACE)
    message(STATUS "StackChan: Muse SDK at ${head}")
endfunction()

if(NOT GADGET_SDK_DIR)
    stackchan_fetch_sdk("${STACKCHAN_DIR}/.muse-sdk")
    set(GADGET_SDK_DIR "${STACKCHAN_DIR}/.muse-sdk/esp32")
endif()
get_filename_component(GADGET_SDK_DIR "${GADGET_SDK_DIR}" ABSOLUTE)
if(NOT EXISTS "${GADGET_SDK_DIR}/cmake/project.cmake")
    message(FATAL_ERROR "No Muse SDK at ${GADGET_SDK_DIR}: GADGET_SDK_DIR must name an SDK checkout's esp32/")
endif()

# Built from this directory, ESP-IDF finds components/ by itself.
if(NOT CMAKE_SOURCE_DIR STREQUAL STACKCHAN_DIR)
    list(APPEND EXTRA_COMPONENT_DIRS "${STACKCHAN_DIR}/components")
endif()

if(NOT PRODUCT_CONTROL_COMPONENT AND NOT PRODUCT_CONTROL_EXTENSION_HEADER AND NOT PRODUCT_CONTROL_EXTENSION_IMPL)
    set(PRODUCT_CONTROL_COMPONENT stackchan_body)
    set(PRODUCT_CONTROL_EXTENSION_HEADER stackchan_control.h)
    set(PRODUCT_CONTROL_EXTENSION_IMPL stackchan_control.inc)
endif()

# ESP-IDF resolves these relative to the project being built, which differs
# per layer, so pin them to absolute paths in a generated overlay. An overlay
# in STACKCHAN_OVERLAYS can still replace any of them.
set(_stackchan_paths "${CMAKE_BINARY_DIR}/sdkconfig.stackchan-paths")
file(WRITE "${_stackchan_paths}.tmp"
    "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME=\"${GADGET_SDK_DIR}/partitions_muse.csv\"\n"
    "CONFIG_SECURE_BOOT_SIGNING_KEY=\"${GADGET_SDK_DIR}/dev_signing_key.pem\"\n"
    "CONFIG_MUSE_DEVICE_GUIDE=\"${STACKCHAN_DIR}/guide.md\"\n")
configure_file("${_stackchan_paths}.tmp" "${_stackchan_paths}" COPYONLY)

if(NOT SDKCONFIG_DEFAULTS)
    set(SDKCONFIG_DEFAULTS
        "${GADGET_SDK_DIR}/sdkconfig.defaults"
        "${GADGET_SDK_DIR}/devices/sdkconfig.muse"
        "${GADGET_SDK_DIR}/devices/sdkconfig.muse-m5stack-cores3"
        "${STACKCHAN_DIR}/sdkconfig.stackchan"
        "${_stackchan_paths}"
        ${STACKCHAN_OVERLAYS})
endif()

# ESP-IDF would otherwise look for version.txt in the project being built.
if(NOT PROJECT_VER)
    file(READ "${GADGET_SDK_DIR}/version.txt" PROJECT_VER)
    string(STRIP "${PROJECT_VER}" PROJECT_VER)
endif()

include("${GADGET_SDK_DIR}/cmake/project.cmake")

macro(stackchan_validate)
    include("${GADGET_SDK_DIR}/cmake/validate_config.cmake")
endmacro()
