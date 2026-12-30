# Programs beside Conqueror on Linux: ConquerorDoc (document previews, with PDFium) and ravager (the Clean screen).
# linux.cmake includes this file.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    set(pdf_name linux-arm64)
    set(pdf_hash f45c3e58b3d1a478533ac19fd8a508e19c6bb847a98de6b320c0e51b14628971)
elseif(CONQUEROR_MUSL)
    set(pdf_name linux-musl-x64)
    set(pdf_hash aa1999f6906661087c09d5c00b4d97ecdf53c7de7415674673e0ef6deb9b6f06)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    set(pdf_name linux-x64)
    set(pdf_hash d9a0530e58ba813240eb699ad47c1c699e4dd6f967941b4a76ca1e9e61f38d89)
endif()
if(pdf_name)
    # The same version and options as on Windows: without V8 and XFA.
    FetchContent_Declare(docpdf
        URL https://github.com/bblanchon/pdfium-binaries/releases/download/chromium/8206/pdfium-${pdf_name}.tgz
        URL_HASH SHA256=${pdf_hash}
        SOURCE_SUBDIR unused)
    FetchContent_Declare(doczip
        URL https://codeload.github.com/richgel999/miniz/tar.gz/refs/tags/3.1.0
        URL_HASH SHA256=09569fc19d060ac9f5999ba9356728c2494ebe6a24ac0eb0a6b6ae3d396cfea6
        SOURCE_SUBDIR unused)
    FetchContent_MakeAvailable(docpdf doczip)
    file(WRITE "${doczip_BINARY_DIR}/miniz_export.h" "#define MINIZ_EXPORT\n")
    add_executable(ConquerorDoc src/doc_worker.c src/doc_text.c src/doc_pic.c src/doc_piclayers.c src/doc_picraw.c src/doc_pic3d.c src/plat/win/apps/doc_pdf.c ${doczip_SOURCE_DIR}/miniz.c
        ${doczip_SOURCE_DIR}/miniz_zip.c ${doczip_SOURCE_DIR}/miniz_tinfl.c)
    target_compile_definitions(ConquerorDoc PRIVATE MINIZ_NO_STDIO MINIZ_NO_DEFLATE_APIS)
    target_include_directories(ConquerorDoc PRIVATE src ${docpdf_SOURCE_DIR}/include ${doczip_SOURCE_DIR} ${doczip_BINARY_DIR} ${stb_SOURCE_DIR})
    target_link_libraries(ConquerorDoc PRIVATE splorer_core "${docpdf_SOURCE_DIR}/lib/libpdfium.so" m)
    set_target_properties(ConquerorDoc PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN")
    add_custom_command(TARGET ConquerorDoc POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${docpdf_SOURCE_DIR}/lib/libpdfium.so" "$<TARGET_FILE_DIR:ConquerorDoc>"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${docpdf_SOURCE_DIR}/licenses" "$<TARGET_FILE_DIR:ConquerorDoc>/licenses/pdfium"
        COMMAND ${CMAKE_COMMAND} -E copy "${docpdf_SOURCE_DIR}/LICENSE" "$<TARGET_FILE_DIR:ConquerorDoc>/licenses/pdfium/LICENSE"
        COMMAND ${CMAKE_COMMAND} -E copy "${doczip_SOURCE_DIR}/LICENSE" "$<TARGET_FILE_DIR:ConquerorDoc>/licenses/miniz.txt" VERBATIM)
    target_sources(Conqueror PRIVATE src/doc_preview.c)
    target_compile_definitions(Conqueror PRIVATE CONQUEROR_DOC_PREVIEW)
    add_dependencies(Conqueror ConquerorDoc)
    include(cmake/docsearch.cmake)
endif()

# Ravager is one static Go program, so the same file runs on each system.
set(SPLORER_RAVAGER_DIR "${CMAKE_SOURCE_DIR}/../Ravager" CACHE PATH "The source folder of Ravager (Go)")
set(SPLORER_RAVAGER_EXE "" CACHE FILEPATH "A ravager that is already built (then Go is not necessary)")
find_program(GO_EXECUTABLE go)
if(SPLORER_RAVAGER_EXE)
    add_custom_command(OUTPUT ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/ravager
        COMMAND ${CMAKE_COMMAND} -E copy ${SPLORER_RAVAGER_EXE} ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/ravager
        DEPENDS ${SPLORER_RAVAGER_EXE} VERBATIM)
    add_custom_target(Ravager ALL DEPENDS ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/ravager)
elseif(GO_EXECUTABLE AND EXISTS "${SPLORER_RAVAGER_DIR}/go.mod")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
        set(go_arch arm64)
    else()
        set(go_arch amd64)
    endif()
    file(GLOB_RECURSE ravager_sources CONFIGURE_DEPENDS "${SPLORER_RAVAGER_DIR}/cmd/*.go" "${SPLORER_RAVAGER_DIR}/internal/*")
    list(FILTER ravager_sources EXCLUDE REGEX "(_test\\.go$)|(/testdata/)")
    add_custom_command(OUTPUT ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/ravager
        COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=0 GOOS=linux GOARCH=${go_arch}
                ${GO_EXECUTABLE} build -trimpath -ldflags=-s -o ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/ravager ./cmd/ravager
        DEPENDS ${ravager_sources} "${SPLORER_RAVAGER_DIR}/go.mod" "${SPLORER_RAVAGER_DIR}/go.sum"
        WORKING_DIRECTORY "${SPLORER_RAVAGER_DIR}"
        COMMENT "Building ravager (go)" USES_TERMINAL VERBATIM)
    add_custom_target(Ravager ALL DEPENDS ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/ravager)
else()
    message(WARNING "ravager is not built: no Go, or no go.mod in ${SPLORER_RAVAGER_DIR}. The Clean screen says that the program is missing.")
endif()
