# Which Mesa an archive is, in its own words ("Mesa 26.3.1 (git-ba43479f64)",
# from nvk_physical_device.c), and the commit build-mesa-switch.sh pins, as long
# as Mesa writes it. Sets WINE_NX_MESA_VERSION, WINE_NX_MESA_COMMIT and
# WINE_NX_MESA_PINNED; "unknown" where there is nothing to read.
function(wine_nx_mesa_driver archive recipe)
    set(version unknown)
    set(commit unknown)
    set(pinned unknown)
    file(STRINGS "${archive}" names REGEX "Mesa [0-9][0-9.a-z-]* [(]git-[0-9a-f]+[)]")
    if("${names}" MATCHES "Mesa ([0-9][0-9.a-z-]*) [(]git-([0-9a-f]+)[)]")
        set(version "${CMAKE_MATCH_1}")
        set(commit "${CMAKE_MATCH_2}")
    endif()
    file(STRINGS "${recipe}" line REGEX "^commit=[0-9a-f]+$")
    if("${line}" MATCHES "^commit=([0-9a-f]+)$")
        string(SUBSTRING "${CMAKE_MATCH_1}" 0 10 pinned)
    endif()
    message(STATUS "Mesa: ${version}, commit ${commit}; build-mesa-switch.sh pins ${pinned}")
    set(WINE_NX_MESA_VERSION "${version}" PARENT_SCOPE)
    set(WINE_NX_MESA_COMMIT "${commit}" PARENT_SCOPE)
    set(WINE_NX_MESA_PINNED "${pinned}" PARENT_SCOPE)
endfunction()
