# Layer link checks: each builds one module as a DLL, every object forced in, against only the libraries it may use.

add_custom_target(layer-link-checks)

function(add_layer_link_check module)
    set(check ${module}-link-check)
    add_library(${check} SHARED EXCLUDE_FROM_ALL ${CMAKE_SOURCE_DIR}/src/engine/memory/alloc_tags.cpp)
    target_link_libraries(${check} PRIVATE ${module} ${ARGN})
    target_link_options(${check} PRIVATE "/WHOLEARCHIVE:$<TARGET_FILE:${module}>")
    add_dependencies(layer-link-checks ${check})
endfunction()

add_layer_link_check(core)
add_layer_link_check(platform core)
add_layer_link_check(utils core platform)
add_layer_link_check(physics core)
add_layer_link_check(render core platform utils)
add_layer_link_check(asset-load core platform utils render audio)
if (WILL_ENGINE_BUILD_EDITOR)
    add_layer_link_check(editor core platform utils render asset-load audio)
endif ()
