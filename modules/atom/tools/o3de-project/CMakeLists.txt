# Minimal O3DE project that builds the parts of Atom that Godot needs. ../build.ps1 points CMAKE_MODULE_PATH at O3DE,
# so the engine does not have to be registered.

if(NOT PROJECT_NAME)
    cmake_minimum_required(VERSION 3.25)

    include(cmake/EngineFinder.cmake OPTIONAL)
    find_package(o3de REQUIRED)
    project(SpeedAtomProbe
        LANGUAGES C CXX
        VERSION 0.1.0
    )
    o3de_initialize()
endif()
