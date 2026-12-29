# The code editor's third parties (docs/plans/m10-code-editor.md, section 2.3), included from CMakeLists.txt.
#
# - conq_treesitter: the tree-sitter library and the grammars, as one static library.
# - pcre2-8-static: PCRE2, 8-bit, Unicode on, JIT off (the app makes no executable memory).
# - conq_editor: the editor core (src/ed/): the file model, the search, the syntax and the hex reader.
#
# CMake fetches each official release and checks it against its SHA-256. For a grammar, the source is the
# release asset (it has the generated src/parser.c); for tree-sitter and tree-sitter-cpp, the tag archive. The
# tree-sitter-cpp release asset has "./src/" entries that CMake cannot extract, and its tag archive has the same
# src/ and queries/. Where GitHub shows a digest for the asset, the hash below is that digest; each hash was also
# checked with certutil.
# SOURCE_SUBDIR names a folder that is not in the archives, so their own CMakeLists.txt (targets, install rules)
# does not run: FetchContent_MakeAvailable only extracts them.
# To update: change the URL and the hash together, and keep the versions in THIRD_PARTIES.md in step.

include(FetchContent)

# name | version | URL | SHA-256
set(conq_ts_archives
    "treesitter|0.27.3|https://github.com/tree-sitter/tree-sitter/archive/refs/tags/v0.27.3.tar.gz|4aa0c32f52ea3088a26e96caded6c663ff8f10069a0e11011f15f320c0e0e0d7"
    "ts_c|0.24.2|https://github.com/tree-sitter/tree-sitter-c/releases/download/v0.24.2/tree-sitter-c.tar.gz|f3a2cdfbca39c79f60baf2ef62b42084c609782c76485de457ba36ff65d51baf"
    "ts_cpp|0.23.4|https://github.com/tree-sitter/tree-sitter-cpp/archive/refs/tags/v0.23.4.tar.gz|7a2c55afe3028f4105f25762ea58cc16537d1f5a1dcd9cca90410b3cd5d46051"
    "ts_json|0.24.8|https://github.com/tree-sitter/tree-sitter-json/releases/download/v0.24.8/tree-sitter-json.tar.xz|3f53c9d908328ac6004dd51b1e1b617315886e1bd7e772430c5090252ec72fab"
    "ts_markdown|0.5.4|https://github.com/tree-sitter-grammars/tree-sitter-markdown/releases/download/v0.5.4/tree-sitter-markdown.tar.gz|3c71744d49d9fb850057d59d1eb27269873eb16beb9f71bd6f3d7f6fa901660c"
    "ts_python|0.25.0|https://github.com/tree-sitter/tree-sitter-python/releases/download/v0.25.0/tree-sitter-python.tar.gz|7bce887eb2f33e94bf74a69645cf5138d4096720e54fd3269a6124c06b93c584"
    "ts_javascript|0.25.0|https://github.com/tree-sitter/tree-sitter-javascript/releases/download/v0.25.0/tree-sitter-javascript.tar.gz|3385229430f686c6ff6e756168d7e05a01da4c45acb7708239edc9fa9ee41514"
    "ts_rust|0.24.2|https://github.com/tree-sitter/tree-sitter-rust/releases/download/v0.24.2/tree-sitter-rust.tar.gz|953d7a7122cc004d3ad516ae193dde408e633c2da59356ba67e713f3e52d73fc"
    "ts_bash|0.25.1|https://github.com/tree-sitter/tree-sitter-bash/releases/download/v0.25.1/tree-sitter-bash.tar.gz|bd0d72814c6512de190439ce6562635c69ce27fa8bc59eaf381d44263579df36"
    "ts_yaml|0.7.2|https://github.com/tree-sitter-grammars/tree-sitter-yaml/releases/download/v0.7.2/tree-sitter-yaml.tar.gz|2707d9ff0556ee6c36a77299b4c08e5b2dcbd0d35f0b9688bb2ac8e276025f72"
    "ts_lua|0.5.0|https://github.com/tree-sitter-grammars/tree-sitter-lua/releases/download/v0.5.0/tree-sitter-lua.tar.gz|dd6d995634ea7dc2eac687f4890f995f03c421e0c42c34b3cfcfc81c47e48d7e"
    "pcre2|10.50|https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.50/pcre2-10.50.tar.gz|6b82c13aec938cc8187e31d067277160ebd2262524c3ecd2dbf392511d623e4d")
set(conq_ts_names "")
foreach(entry IN LISTS conq_ts_archives)
    string(REPLACE "|" ";" parts "${entry}")
    list(GET parts 0 name)
    list(GET parts 2 url)
    list(GET parts 3 hash)
    FetchContent_Declare(${name}
        URL ${url}
        URL_HASH SHA256=${hash}
        DOWNLOAD_EXTRACT_TIMESTAMP ON
        SOURCE_SUBDIR conq-no-cmake)
    list(APPEND conq_ts_names ${name})
endforeach()
FetchContent_MakeAvailable(${conq_ts_names})

# --- tree-sitter and the grammars -------------------------------------------------------------------------------
# Grammar: language name (as in its tree-sitter.json) | FetchContent name | folder of src/ in the archive.
# Markdown has two grammars in one archive: the block grammar and the inline grammar.
set(conq_ts_grammars
    "c|ts_c|."
    "cpp|ts_cpp|."
    "json|ts_json|."
    "markdown|ts_markdown|tree-sitter-markdown"
    "markdown_inline|ts_markdown|tree-sitter-markdown-inline"
    "python|ts_python|."
    "javascript|ts_javascript|."
    "rust|ts_rust|."
    "bash|ts_bash|."
    "yaml|ts_yaml|."
    "lua|ts_lua|.")

set(conq_ts_sources "${treesitter_SOURCE_DIR}/lib/src/lib.c")
foreach(entry IN LISTS conq_ts_grammars)
    string(REPLACE "|" ";" parts "${entry}")
    list(GET parts 1 fc)
    list(GET parts 2 sub)
    set(src "${${fc}_SOURCE_DIR}/${sub}/src")
    if(NOT EXISTS "${src}/parser.c")
        message(FATAL_ERROR "tree-sitter: ${src}/parser.c doesn't exist")
    endif()
    list(APPEND conq_ts_sources "${src}/parser.c")
    if(EXISTS "${src}/scanner.c")
        list(APPEND conq_ts_sources "${src}/scanner.c")
    endif()
endforeach()
add_library(conq_treesitter STATIC ${conq_ts_sources})
target_include_directories(conq_treesitter SYSTEM PUBLIC "${treesitter_SOURCE_DIR}/lib/include")
target_include_directories(conq_treesitter PRIVATE "${treesitter_SOURCE_DIR}/lib/src")
# TREE_SITTER_HIDE_SYMBOLS: the tree_sitter_<language>() functions are not exported from the .exe.
target_compile_definitions(conq_treesitter PRIVATE TREE_SITTER_HIDE_SYMBOLS)
if(MSVC)
    target_compile_options(conq_treesitter PRIVATE /W0 /utf-8)
else()
    target_compile_options(conq_treesitter PRIVATE -w)
    target_compile_definitions(conq_treesitter PRIVATE _POSIX_C_SOURCE=200112L _DEFAULT_SOURCE)
endif()

# --- PCRE2 ------------------------------------------------------------------------------------------------------
# PCRE2's own CMakeLists.txt, in a function so that its settings stay normal variables of this scope and do not go
# into the cache. EXCLUDE_FROM_ALL keeps its targets out of the build, and its install rules out of the install.
function(conq_add_pcre2)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_STATIC_LIBS ON)
    set(PCRE2_BUILD_PCRE2_8 ON)
    set(PCRE2_BUILD_PCRE2_16 OFF)
    set(PCRE2_BUILD_PCRE2_32 OFF)
    set(PCRE2_SUPPORT_JIT OFF)
    set(PCRE2_SUPPORT_UNICODE ON)
    set(PCRE2_BUILD_PCRE2GREP OFF)
    set(PCRE2_BUILD_TESTS OFF)
    set(PCRE2_SUPPORT_LIBBZ2 OFF)
    set(PCRE2_SUPPORT_LIBZ OFF)
    set(PCRE2_SUPPORT_LIBEDIT OFF)
    set(PCRE2_SUPPORT_LIBREADLINE OFF)
    set(PCRE2_SHOW_REPORT OFF)
    add_subdirectory("${pcre2_SOURCE_DIR}" "${pcre2_BINARY_DIR}" EXCLUDE_FROM_ALL)
endfunction()
conq_add_pcre2()
if(NOT TARGET pcre2-8-static)
    message(FATAL_ERROR "PCRE2: the target pcre2-8-static was not made")
endif()
if(MSVC)
    target_compile_options(pcre2-8-static PRIVATE /W0)
else()
    target_compile_options(pcre2-8-static PRIVATE -w)
endif()

# --- Queries ----------------------------------------------------------------------------------------------------
# conq_ts_queries(<out> <language> <key> <default>): the query files that the grammar's tree-sitter.json lists
# under <key> ("highlights" or "tags"), as full paths. Without an entry, <default> when it exists.
# C++ lists the C query as node_modules/tree-sitter-c/...: that is the C archive here.
function(conq_ts_queries out lang key default)
    set(root "")
    foreach(entry IN LISTS conq_ts_grammars)
        string(REPLACE "|" ";" parts "${entry}")
        list(GET parts 0 name)
        if(name STREQUAL lang)
            list(GET parts 1 fc)
            set(root "${${fc}_SOURCE_DIR}")
        endif()
    endforeach()
    file(READ "${root}/tree-sitter.json" js)
    string(JSON count LENGTH "${js}" grammars)
    math(EXPR last "${count} - 1")
    set(files "")
    foreach(i RANGE ${last})
        string(JSON name GET "${js}" grammars ${i} name)
        if(name STREQUAL lang)
            string(JSON type ERROR_VARIABLE err TYPE "${js}" grammars ${i} ${key})
            if(type STREQUAL "STRING")
                string(JSON f GET "${js}" grammars ${i} ${key})
                list(APPEND files "${f}")
            elseif(type STREQUAL "ARRAY")
                string(JSON n LENGTH "${js}" grammars ${i} ${key})
                math(EXPR n_last "${n} - 1")
                foreach(j RANGE ${n_last})
                    string(JSON f GET "${js}" grammars ${i} ${key} ${j})
                    list(APPEND files "${f}")
                endforeach()
            endif()
        endif()
    endforeach()
    if(NOT files AND default AND EXISTS "${root}/${default}")
        set(files "${default}")
    endif()
    set(paths "")
    foreach(f IN LISTS files)
        if(f MATCHES "^node_modules/tree-sitter-c/(.*)$")
            set(p "${ts_c_SOURCE_DIR}/${CMAKE_MATCH_1}")
        else()
            set(p "${root}/${f}")
        endif()
        if(NOT EXISTS "${p}")
            message(FATAL_ERROR "tree-sitter: the ${key} query ${f} of ${lang} doesn't exist (${p})")
        endif()
        list(APPEND paths "${p}")
    endforeach()
    set(${out} "${paths}" PARENT_SCOPE)
endfunction()

# Conqueror's own symbol queries, for the grammars without queries/tags.scm. The Lua grammar has
# queries/tags.scm, so Lua has no own query.
set(conq_own_tags_markdown "${PROJECT_SOURCE_DIR}/src/ed/queries/markdown_tags.scm")
set(conq_own_tags_json "${PROJECT_SOURCE_DIR}/src/ed/queries/json_tags.scm")
set(conq_own_tags_yaml "${PROJECT_SOURCE_DIR}/src/ed/queries/yaml_tags.scm")
set(conq_own_tags_bash "${PROJECT_SOURCE_DIR}/src/ed/queries/bash_tags.scm")

set(conq_gen "${CMAKE_BINARY_DIR}/gen")
set(conq_manifest "# Generated by cmake/editor.cmake: the input of tools/embed_queries.cmake.\n")
set(conq_query_files "")
set(conq_langs "")
foreach(entry IN LISTS conq_ts_grammars)
    string(REPLACE "|" ";" parts "${entry}")
    list(GET parts 0 lang)
    list(APPEND conq_langs ${lang})
    conq_ts_queries(hl ${lang} highlights "queries/highlights.scm")
    if(NOT hl)
        message(FATAL_ERROR "tree-sitter: ${lang} has no highlights query")
    endif()
    conq_ts_queries(tags ${lang} tags "queries/tags.scm")
    if(NOT tags AND DEFINED conq_own_tags_${lang})
        set(tags "${conq_own_tags_${lang}}")
    endif()
    list(APPEND conq_query_files ${hl} ${tags})
    string(APPEND conq_manifest "set(ED_${lang}_HIGHLIGHTS \"${hl}\")\nset(ED_${lang}_TAGS \"${tags}\")\n")
endforeach()
string(APPEND conq_manifest "set(ED_LANGS \"${conq_langs}\")\n")
# Write the manifest only when it changes, so that a new configure does not embed the queries again.
file(WRITE "${conq_gen}/ed_queries_manifest.cmake.new" "${conq_manifest}")
file(COPY_FILE "${conq_gen}/ed_queries_manifest.cmake.new" "${conq_gen}/ed_queries_manifest.cmake" ONLY_IF_DIFFERENT)

add_custom_command(OUTPUT "${conq_gen}/ed_queries.c" "${conq_gen}/ed_queries.h"
    COMMAND ${CMAKE_COMMAND} -DMANIFEST=${conq_gen}/ed_queries_manifest.cmake -DOUT_DIR=${conq_gen}
            -P "${PROJECT_SOURCE_DIR}/tools/embed_queries.cmake"
    DEPENDS "${PROJECT_SOURCE_DIR}/tools/embed_queries.cmake" "${conq_gen}/ed_queries_manifest.cmake"
            ${conq_query_files}
    COMMENT "Embedding the tree-sitter queries (gen/ed_queries.c)"
    VERBATIM)

# --- The editor core --------------------------------------------------------------------------------------------
# No Bare, so the headless tests link it. The Windows code stays in src/plat/ (splorer_core links it).
add_library(conq_editor STATIC "${conq_gen}/ed_queries.c"
    src/ed/edfile.c src/ed/edtext.c src/ed/eddiff.c src/ed/edmarks.c src/ed/edsearch.c src/ed/edsyntax.c src/ed/edhex.c
    src/ed/edwatch.c src/ed/edbig.c src/ed/edrecover.c
    src/ed/edwords.c src/ed/edlsp.c src/ed/edlsp_read.c src/ed/edconfig.c src/ed/edmd.c)
target_include_directories(conq_editor PUBLIC "${conq_gen}" "${PROJECT_SOURCE_DIR}/src/ed")
target_compile_options(conq_editor PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(conq_editor PUBLIC splorer_core conq_treesitter pcre2-8-static)

# The tests in the foreach list of CMakeLists.txt that also need conq_editor. They are made after this file is
# read, so the link is deferred to the end of the folder. test_edfixture runs tools/make_text_fixture.ps1 from the
# source folder (CONQ_SOURCE_DIR) and makes a 17 MB file, so it gets a longer time limit.
set(conq_editor_tests edlibs edfile edsearch edsyntax eddiff edmarks edrecover edwords edlsp edconfig edmd edfixture edwatch edbig)
function(conq_editor_link_tests)
    foreach(t IN LISTS conq_editor_tests)
        if(TARGET test_${t})
            target_link_libraries(test_${t} PRIVATE conq_editor)
        endif()
    endforeach()
    if(TARGET test_edlsp)
        add_dependencies(test_edlsp lsp_stub)
    endif()
    if(TARGET test_edfixture)
        target_compile_definitions(test_edfixture PRIVATE CONQ_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    endif()
    if(TEST edfixture)
        set_tests_properties(edfixture PROPERTIES TIMEOUT 300)
    endif()
endfunction()
cmake_language(DEFER CALL conq_editor_link_tests)

# tests/lsp_stub.c is a made-up language server, for test_edlsp and tools/test_editor.py.
add_executable(lsp_stub tests/lsp_stub.c)
target_compile_options(lsp_stub PRIVATE ${SPLORER_WARNINGS})
target_link_libraries(lsp_stub PRIVATE conq_editor)

# --- Notices ----------------------------------------------------------------------------------------------------
# "<license file>|<name in licenses/>", added to splorer_notices in cmake/packaging.cmake.
set(conq_editor_notices
    "${treesitter_SOURCE_DIR}/LICENSE|tree-sitter.txt"
    "${ts_c_SOURCE_DIR}/LICENSE|tree-sitter-c.txt"
    "${ts_cpp_SOURCE_DIR}/LICENSE|tree-sitter-cpp.txt"
    "${ts_json_SOURCE_DIR}/LICENSE|tree-sitter-json.txt"
    "${ts_markdown_SOURCE_DIR}/LICENSE|tree-sitter-markdown.txt"
    "${ts_python_SOURCE_DIR}/LICENSE|tree-sitter-python.txt"
    "${ts_javascript_SOURCE_DIR}/LICENSE|tree-sitter-javascript.txt"
    "${ts_rust_SOURCE_DIR}/LICENSE|tree-sitter-rust.txt"
    "${ts_bash_SOURCE_DIR}/LICENSE|tree-sitter-bash.txt"
    "${ts_yaml_SOURCE_DIR}/LICENSE|tree-sitter-yaml.txt"
    "${ts_lua_SOURCE_DIR}/LICENSE.md|tree-sitter-lua.txt"
    "${pcre2_SOURCE_DIR}/LICENCE.md|PCRE2.txt")
