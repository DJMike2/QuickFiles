# Build the Qt window and the app.core.api extension with python tools/build_ui.py.
cmake_minimum_required(VERSION 3.21...3.24)
project(QuickFiles LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Qt 6.12 is the last release series supporting Windows 10.
find_package(Qt6 REQUIRED COMPONENTS Widgets)
find_package(pybind11 CONFIG REQUIRED)

# Put the window in the build folder with both single- and multi-configuration generators.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${config} ${CMAKE_BINARY_DIR})
endforeach()

add_library(quickfiles_ui STATIC
  app/ui/backend.cpp
  app/ui/first_run_dialog.cpp
  app/ui/qt_messages.cpp
  app/ui/main_window.cpp
  app/ui/preview_panel.cpp
  app/ui/preview_tree.cpp
  app/ui/search_graph.cpp
  app/ui/search_panel.cpp
  app/ui/settings_dialog.cpp
  app/ui/startup.cpp
  app/ui/theme.cpp
  app/ui/title_bar.cpp
)
target_include_directories(quickfiles_ui PUBLIC app/ui)
# pybind11 keeps its types out of the symbol table; the code that holds them must do the same.
set_target_properties(quickfiles_ui PROPERTIES CXX_VISIBILITY_PRESET hidden)
target_link_libraries(quickfiles_ui PUBLIC Qt6::Widgets pybind11::embed)

add_executable(quickfiles app/ui/main.cpp app/ui/quickfiles.manifest)
target_link_libraries(quickfiles PRIVATE quickfiles_ui)
# A packaged program finds Qt and Python in the folders shipped beside it (release/package.py).
set_target_properties(quickfiles PROPERTIES WIN32_EXECUTABLE TRUE)
if(NOT APPLE)
  set_target_properties(quickfiles PROPERTIES BUILD_RPATH "\$ORIGIN/lib;\$ORIGIN/python/lib")
endif()

# SQLite is compiled in from its single-file source.
include(FetchContent)
FetchContent_Declare(sqlite
  URL https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip
  URL_HASH SHA3_256=d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214
)
FetchContent_MakeAvailable(sqlite)
find_package(Threads REQUIRED)
add_library(sqlite STATIC ${sqlite_SOURCE_DIR}/sqlite3.c)
target_include_directories(sqlite PUBLIC ${sqlite_SOURCE_DIR})
target_compile_definitions(sqlite PRIVATE SQLITE_OMIT_LOAD_EXTENSION SQLITE_DEFAULT_MEMSTATUS=0)
if(NOT WIN32)
  # Enable data-only sync and subsecond busy waits on POSIX.
  target_compile_definitions(sqlite PRIVATE HAVE_FDATASYNC=1 HAVE_USLEEP=1)
endif()
set_target_properties(sqlite PROPERTIES AUTOMOC OFF POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
target_link_libraries(sqlite PRIVATE Threads::Threads)

# zlib supplies ZIP decompression and PNG checksums.
set(ZLIB_BUILD_TESTING OFF)
set(ZLIB_BUILD_SHARED OFF)
set(ZLIB_INSTALL OFF)
FetchContent_Declare(zlib
  URL https://github.com/madler/zlib/releases/download/v1.4/zlib-1.4.tar.gz
  URL_HASH SHA256=02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584
)
FetchContent_MakeAvailable(zlib)
set_target_properties(zlibstatic PROPERTIES AUTOMOC OFF POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)

# Keep the exact source and notices alongside the standalone InkSkim worker for packaging.
set(inkskim_archive "${CMAKE_BINARY_DIR}/inkskim/source.tar.gz")
file(DOWNLOAD https://codeload.github.com/DJMike2/inkskim/tar.gz/8ec3b737ab2d3b7aa81460de5fe6aac6ed3f2ed7
  "${inkskim_archive}"
  EXPECTED_HASH SHA256=3ddce19871ef281b6d82ba8acd0be04a404dacd7581bae6fe4eab87ca06d8d5f
  TLS_VERIFY ON)
FetchContent_Declare(inkskim URL "${inkskim_archive}")
FetchContent_MakeAvailable(inkskim)
include(tools/inkskim/worker.cmake)
file(COPY "${inkskim_SOURCE_DIR}/LICENSE" "${inkskim_SOURCE_DIR}/NOTICE.md" "${inkskim_SOURCE_DIR}/licenses"
  DESTINATION "${CMAKE_BINARY_DIR}/inkskim")
set_target_properties(inkskim-poppler inkskim-deflate pdftotext-batch PROPERTIES AUTOMOC OFF)
configure_file("${inkskim_SOURCE_DIR}/native/deflate/COPYING" "${CMAKE_BINARY_DIR}/inkskim/licenses/libdeflate-MIT.txt" COPYONLY)
set_target_properties(pdftotext-batch PROPERTIES OUTPUT_NAME inkskim-worker
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/app/core/scan/bin")
foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
  set_target_properties(pdftotext-batch PROPERTIES RUNTIME_OUTPUT_DIRECTORY_${config} "${CMAKE_SOURCE_DIR}/app/core/scan/bin")
endforeach()

# PDFium renders scans and supplies a fallback for text extraction.
if(WIN32)
  set(pdfium_build win-x64)
  set(pdfium_hash 808d36da9bc5a3104315fb307c80998121f565ee53953633bf33e80d7429e5ac)
elseif(APPLE)
  set(pdfium_build mac-univ)
  set(pdfium_hash 3bdb93e229298dfdf083dc8ccc7d1a8cf87790b6917e5073335504fe2ff0bdc1)
else()
  set(pdfium_build linux-x64)
  set(pdfium_hash d9d67bc40af03aef4fe28a60b19b1086f28ace019c8c9caf19cb7fe3d14ceca3)
endif()
FetchContent_Declare(pdfium
  URL https://github.com/bblanchon/pdfium-binaries/releases/download/chromium/8076/pdfium-${pdfium_build}.tgz
  URL_HASH SHA256=${pdfium_hash}
)
FetchContent_MakeAvailable(pdfium)
find_package(PDFium REQUIRED PATHS ${pdfium_SOURCE_DIR} NO_DEFAULT_PATH)

# The core: plain C++ that takes its text functions from QtCore and knows nothing of Python.
add_library(quickfiles_core STATIC
  app/core/apply/executor.cpp
  app/core/apply/journal.cpp
  app/core/apply/undo.cpp
  app/core/checks/blocked_paths.cpp
  app/core/checks/folders.cpp
  app/core/checks/naming.cpp
  app/core/checks/paths.cpp
  app/core/checks/validator.cpp
  app/core/core.cpp
  app/core/filesystem/file_kinds.cpp
  app/core/filesystem/hash.cpp
  app/core/filesystem/location.cpp
  app/core/json.cpp
  app/core/organizer/arrival.cpp
  app/core/organizer/duplicates.cpp
  app/core/organizer/grouping.cpp
  app/core/organizer/planner.cpp
  app/core/organizer/preparation.cpp
  app/core/reading/file_reading.cpp
  app/core/reading/inkskim.cpp
  app/core/reading/media_facts.cpp
  app/core/reading/pdf.cpp
  app/core/reading/zip.cpp
  app/core/scan/folder_policy.cpp
  app/core/scan/scanner.cpp
  app/core/search/search.cpp
  app/core/search/search_scope.cpp
  app/core/storage/cache.cpp
  app/core/storage/database.cpp
  app/core/text.cpp
)
if(WIN32)
  target_sources(quickfiles_core PRIVATE app/core/filesystem/files_windows.cpp)
else()
  target_sources(quickfiles_core PRIVATE app/core/filesystem/files_posix.cpp)
endif()
target_include_directories(quickfiles_core PUBLIC app/core)
# NOMINMAX keeps windows.h, which PDFium includes, from replacing min and max with its own macros;
# QT_NO_KEYWORDS keeps Qt from taking the word "slots".
target_compile_definitions(quickfiles_core PRIVATE QT_NO_CAST_FROM_ASCII QT_NO_KEYWORDS NOMINMAX)
set_target_properties(quickfiles_core PROPERTIES AUTOMOC OFF POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden)
target_link_libraries(quickfiles_core PUBLIC Qt6::Core PRIVATE sqlite ZLIB::ZLIBSTATIC pdfium)

# The core as the Python module app.core.api, built into app/core where the backend imports it.
pybind11_add_module(api MODULE app/core/binding/module.cpp app/core/binding/python_model.cpp)
pybind11_add_module(_preview MODULE NO_EXTRAS app/core/reading/preview_resize.cpp)
pybind11_add_module(_pngdecode MODULE NO_EXTRAS app/core/reading/unpng.cpp)
target_compile_definitions(_preview PRIVATE NOMINMAX)
if(NOT MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(_preview PRIVATE -ffp-contract=off)
endif()
target_compile_definitions(_pngdecode PRIVATE NOMINMAX)
# InkSkim's trimmed decoder omits CRC32. Reuse our static zlib for checksums.
# On MSVC the worker uses /MT while Python uses /MD, so use zlib for both operations.
target_link_libraries(_pngdecode PRIVATE ZLIB::ZLIBSTATIC)
if(NOT MSVC)
  set_target_properties(inkskim-deflate PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_compile_definitions(_pngdecode PRIVATE INKSKIM_DEFLATE)
  target_link_libraries(_pngdecode PRIVATE inkskim-deflate)
endif()
add_dependencies(api pdftotext-batch _preview _pngdecode)
target_link_libraries(api PRIVATE quickfiles_core)
set_target_properties(api _preview _pngdecode PROPERTIES AUTOMOC OFF LIBRARY_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/app/core)
foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
  set_target_properties(api _preview _pngdecode PROPERTIES LIBRARY_OUTPUT_DIRECTORY_${config} ${CMAKE_SOURCE_DIR}/app/core)
endforeach()
# The module finds PDFium beside itself, here and in a packaged program.
if(APPLE)
  set_target_properties(api PROPERTIES BUILD_RPATH "@loader_path")
  target_link_options(quickfiles PRIVATE -Wl,-headerpad_max_install_names)
else()
  set_target_properties(api PROPERTIES BUILD_RPATH "\$ORIGIN")
endif()
add_custom_command(TARGET api POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:pdfium> ${CMAKE_SOURCE_DIR}/app/core)

# Local verification is kept out of the public tree; it builds only where it exists.
if(EXISTS ${CMAKE_SOURCE_DIR}/tests/ui/CMakeLists.txt)
  add_subdirectory(tests/ui)
endif()
