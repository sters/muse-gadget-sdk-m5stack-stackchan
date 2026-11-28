# The plain StackChan firmware. Your own firmware on top of it: see
# examples/my-stackchan.
cmake_minimum_required(VERSION 3.16)
include("${CMAKE_CURRENT_LIST_DIR}/stackchan.cmake")
project(m5stack-stackchan)
stackchan_validate()
