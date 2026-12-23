include(FetchContent)
include(GNUInstallDirs)

# Pin a single Slang build for both rtlq and slang-netlist. Slang v12.2
# requires CMake 3.28 or later. Each content name supports a local
# FETCHCONTENT_SOURCE_DIR_<NAME> override for offline builds.
set(SLANG_INCLUDE_TESTS OFF)
set(SLANG_INCLUDE_TOOLS OFF)
set(SLANG_INCLUDE_INSTALL OFF)
set(SLANG_USE_MIMALLOC OFF)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
set(JSON_MultipleHeaders OFF CACHE BOOL "" FORCE)

FetchContent_Declare(slang
    URL https://github.com/MikePopoloski/slang/archive/1130e4d42f799d2915b3253dfa9ff429f8cd3e14.tar.gz)
FetchContent_Declare(json
    URL https://github.com/nlohmann/json/archive/55f93686c01528224f448c19128836e7df245f72.tar.gz)
# Match Slang's transitive dependency tags, including its standalone regex fork.
FetchContent_Declare(fmt
    URL https://github.com/fmtlib/fmt/archive/1be298e1bd68957e4cd352e1f676f00e07dcfb57.tar.gz)
FetchContent_Declare(boost_regex
    URL https://github.com/MikePopoloski/regex/archive/2b3ac0834f31086c6e3c0e0ceb8516e427d5c39d.tar.gz
    SOURCE_SUBDIR _no_build_)
FetchContent_Declare(tomlplusplus
    URL https://github.com/marzer/tomlplusplus/archive/30172438cee64926dc41fdd9c11fb3ba5b2ba9de.tar.gz)

# Import only the v0.14.0 library. The upstream top-level project enables
# its own packaging, command-line tools and another copy of Slang.
FetchContent_Declare(slang_netlist
    URL https://github.com/jameshanlon/slang-netlist/archive/2cef7399924a45a739d94b1969d4f3fb771be399.tar.gz
    SOURCE_SUBDIR _no_build_)
FetchContent_MakeAvailable(slang json slang_netlist)

function(rtlq_add_netlist)
    # Their source/CMakeLists.txt uses PROJECT_SOURCE_DIR for public headers.
    set(PROJECT_SOURCE_DIR "${slang_netlist_SOURCE_DIR}")
    add_subdirectory("${slang_netlist_SOURCE_DIR}/source"
                     "${slang_netlist_BINARY_DIR}/source" EXCLUDE_FROM_ALL)
endfunction()
rtlq_add_netlist()
