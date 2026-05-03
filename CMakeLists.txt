cmake_minimum_required(VERSION 3.14)
project(watchtower C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Compile options
option(USE_OPENSSL "Use OpenSSL for HTTPS" ON)
option(USE_CURL "Use curl command instead of OpenSSL" ON)
option(BUILD_STATIC "Build static binary" OFF)
option(USE_READLINE "Use readline library" ON)

# Fetch and embed tomlc99
include(FetchContent)
set(TOMLC99_GIT_TAG "master" CACHE STRING "tomlc99 git ref to fetch")
FetchContent_Declare(tomlc99_src
    GIT_REPOSITORY https://github.com/cktan/tomlc99.git
    GIT_TAG ${TOMLC99_GIT_TAG}
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(tomlc99_src)

add_library(tomlc99 STATIC
    ${tomlc99_src_SOURCE_DIR}/toml.c
)
target_include_directories(tomlc99 PUBLIC ${tomlc99_src_SOURCE_DIR})

set(CJSON_GIT_TAG "v1.7.18" CACHE STRING "cJSON git ref to fetch")
FetchContent_Declare(cjson_src
    GIT_REPOSITORY https://github.com/DaveGamble/cJSON.git
    GIT_TAG ${CJSON_GIT_TAG}
    GIT_SHALLOW TRUE
)
FetchContent_GetProperties(cjson_src)
if(NOT cjson_src_POPULATED)
    if(POLICY CMP0169)
        cmake_policy(SET CMP0169 OLD)
    endif()
    FetchContent_Populate(cjson_src)
endif()

add_library(cjson STATIC
    ${cjson_src_SOURCE_DIR}/cJSON.c
)
target_include_directories(cjson PUBLIC ${cjson_src_SOURCE_DIR})

# Main executable
add_executable(watchtower
    src/main.c
    src/config.c
    src/util.c
    src/json.c
    src/tools.c
    src/slurm.c
    src/fs.c
    src/system.c
    src/prompt.c
    src/http.c
    src/kb.c
    src/mcp.c
    src/agent.c
    src/rg.c
    src/embedding.c
    src/vector_db.c
    src/query_expand.c
    src/md_render.c
    src/pager.c
    src/chat_history.c
    src/sbatch_lint.c
)

target_include_directories(watchtower PUBLIC include)
target_include_directories(watchtower PRIVATE ${cjson_src_SOURCE_DIR})
target_link_libraries(watchtower tomlc99 cjson)

# Readline support
if(USE_READLINE)
    target_compile_definitions(watchtower PRIVATE USE_READLINE)
endif()

# Static linking if requested
if(BUILD_STATIC)
    set(CMAKE_FIND_LIBRARY_SUFFIXES ".a")
    set_target_properties(watchtower PROPERTIES LINK_SEARCH_START_STATIC ON)
    set_target_properties(watchtower PROPERTIES LINK_SEARCH_END_STATIC ON)
    if(UNIX)
        target_link_libraries(watchtower -static)
    endif()
endif()

# Platform-specific libraries
if(UNIX)
    target_link_libraries(watchtower m)
    if(USE_READLINE AND NOT BUILD_STATIC)
        target_link_libraries(watchtower readline)
    endif()
endif()

# Conditional OpenSSL
if(USE_OPENSSL AND NOT USE_CURL)
    find_package(OpenSSL REQUIRED)
    target_link_libraries(watchtower OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(watchtower PRIVATE USE_OPENSSL)
elseif(USE_CURL)
    find_package(CURL REQUIRED)
    target_link_libraries(watchtower CURL::libcurl)
    target_compile_definitions(watchtower PRIVATE USE_CURL)
endif()

# Detect ripgrep (optional accelerator)
find_program(RG_EXECUTABLE rg)
if(RG_EXECUTABLE)
    message(STATUS "Found ripgrep: ${RG_EXECUTABLE}")
    target_compile_definitions(watchtower PRIVATE RG_PATH="${RG_EXECUTABLE}")
else()
    message(STATUS "ripgrep not found — fallback to find + built-in search")
endif()
