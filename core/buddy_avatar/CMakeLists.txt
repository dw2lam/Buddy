idf_component_register(SRCS "buddy_avatar.c" INCLUDE_DIRS "include")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_options(${COMPONENT_LIB} PRIVATE -O3 -ffast-math)
endif()
