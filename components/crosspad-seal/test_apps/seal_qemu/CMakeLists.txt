# Built by run.py from a copy of the tree with a throwaway release key.
cmake_minimum_required(VERSION 3.16)
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(seal_qemu)
