# The 32-bit dialog DLL (cmake/dialogs.cmake). The main build configures this folder with -A Win32.
cmake_minimum_required(VERSION 3.24)
project(ConquerorDialog32 VERSION ${DIALOG_VERSION} LANGUAGES C)
set(CMAKE_C_STANDARD 17)
set(DIALOG_BITS 32)
include(${CMAKE_CURRENT_LIST_DIR}/../dialogs.cmake)
