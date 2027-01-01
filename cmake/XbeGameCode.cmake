# <target>_code: the library beside the executable <target> that holds the image's code. Every system and the test
# build_again take it from here, so the rules about its age hold in each of them.
function(xbe_add_game_code target)
    add_library(${target}_code SHARED ${ARGN})
    # relinked after the executable: the executable takes a library without a stamp as current only when it is newer
    set_target_properties(${target}_code PROPERTIES OUTPUT_NAME ${target} PREFIX "" CXX_EXTENSIONS OFF
        LINK_DEPENDS $<TARGET_FILE:${target}>)
    add_dependencies(${target}_code ${target})
    # a stamp from an earlier build on the executable's first start would outrank this library
    add_custom_command(TARGET ${target}_code POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -f $<TARGET_FILE_DIR:${target}_code>/${target}_built.txt)
endfunction()
