# A firmware of your own on the StackChan layer. Copy this directory into a
# repository of yours and point the include at this repository (a submodule
# works well): it then builds with `idf.py build` from that directory.
cmake_minimum_required(VERSION 3.16)

set(STACKCHAN_OVERLAYS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.mine")
set(PRODUCT_CONTROL_COMPONENT my_control)
set(PRODUCT_CONTROL_EXTENSION_HEADER my_control.h)
set(PRODUCT_CONTROL_EXTENSION_IMPL my_control.inc)

include("${CMAKE_CURRENT_LIST_DIR}/../../stackchan.cmake")
project(my-stackchan)
stackchan_validate()
