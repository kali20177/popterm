# Reads a MAJOR/MINOR/PATCH triplet from a C/C++ header.
#
# Several dependencies expose their version only as preprocessor macros, and
# some package managers report a different number (FreeType's pkg-config
# Version field is the libtool revision). Parsing the header we actually
# compile is the reliable check, and keeping it in one function avoids three
# copies of the same file(STRINGS) loop.

function(popterm_header_version header prefix out_var)
    foreach(part MAJOR MINOR PATCH)
        file(STRINGS "${header}" _line
             REGEX "^#define[ \t]+${prefix}${part}[ \t]+[0-9]+")
        if(NOT _line)
            message(FATAL_ERROR
                "cannot parse ${prefix}${part} from ${header}")
        endif()
        string(REGEX MATCH "[0-9]+$" _number "${_line}")
        set(_${part} "${_number}")
    endforeach()

    set(${out_var} "${_MAJOR}.${_MINOR}.${_PATCH}" PARENT_SCOPE)
endfunction()

# Reads a single numeric macro, e.g. IMGUI_VERSION_NUM. Some projects encode
# their version in one integer instead of a MAJOR/MINOR/PATCH triplet.
function(popterm_header_number header macro out_var)
    file(STRINGS "${header}" _line
         REGEX "^#define[ \t]+${macro}[ \t]+[0-9]+")
    if(NOT _line)
        message(FATAL_ERROR "cannot parse ${macro} from ${header}")
    endif()
    string(REGEX MATCH "[0-9]+$" _number "${_line}")
    set(${out_var} "${_number}" PARENT_SCOPE)
endfunction()
