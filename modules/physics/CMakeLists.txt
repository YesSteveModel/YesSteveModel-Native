add_library(ysm-physics STATIC
        src/asset.cc
        src/debug.cc
        src/joints.cc
        src/world.cc)
set_property(TARGET ysm-physics PROPERTY CXX_STANDARD 23)
target_include_directories(ysm-physics PUBLIC include PRIVATE src)
target_link_libraries(ysm-physics PRIVATE ysm-core Jolt::Jolt)
