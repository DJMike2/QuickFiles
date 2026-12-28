# Keep the upstream source tree and archive unchanged. Build the optional PDF1
# layout hints into an isolated copy of the standalone worker.
set(worker_src "${inkskim_SOURCE_DIR}/native")
set(worker_out "${CMAKE_BINARY_DIR}/inkskim")
set(worker_file "${worker_out}/pdftotext-batch.cpp")
file(READ "${worker_src}/pdftotext-batch.cpp" worker)
function(edit_worker before after)
  string(FIND "${worker}" "${before}" position)
  if(position EQUAL -1)
    message(FATAL_ERROR "InkSkim source changed. Review layout support before updating it.")
  endif()
  string(REPLACE "${before}" "${after}" result "${worker}")
  set(worker "${result}" PARENT_SCOPE)
endfunction()

edit_worker([=[#include "paths.h"]=]
            [=[#include "paths.h"
// QuickFiles extension to the standalone worker, December 2026.
#include "layout.h"]=])
edit_worker([=[bool warned = false;]=]
            [=[bool warned = false;
LayoutHint layout;]=])
edit_worker([=[    omit_output_profile(doc.getXRef());]=]
            [=[    layout.remaining = last_page;
    omit_output_profile(doc.getXRef());]=])
edit_worker([=[            if (DrawingCheck(nullptr).only_paths(commands))]=]
            [=[            const bool only_paths = DrawingCheck(nullptr).only_paths(commands);
            if (layout.enabled)
                layout.inspect(commands, only_paths);
            if (only_paths)]=])
edit_worker([=[        if (diagnostics) {]=]
            [=[        layout = LayoutHint{};
        layout.enabled = argc == 2 && std::string_view(argv[1]) == "--layout";
        if (diagnostics || layout.enabled) {]=])
edit_worker([=[        else if (paths_only)]=]
            [=[        else if (layout.enabled && !warned && paths_only && layout.painted)
            std::puts("PDF1 painted");
        else if (paths_only)]=])
edit_worker([=[std::puts(warned ? "PDF1 warn paths"]=]
            [=[std::puts(diagnostics && warned ? "PDF1 warn paths"]=])
edit_worker([=[std::printf(warned ? "PDF1 warn %zu\n" : "PDF1 %zu\n", text.size());]=]
            [=[if (layout.enabled && !warned && layout.remaining == 0 && layout.no_images && !text.empty())
                std::printf("PDF1 plain %zu\n", text.size());
            else
                std::printf(diagnostics && warned ? "PDF1 warn %zu\n" : "PDF1 %zu\n", text.size());]=])

configure_file("${CMAKE_CURRENT_LIST_DIR}/layout.h" "${worker_out}/layout.h" COPYONLY)
file(CONFIGURE OUTPUT "${worker_file}" CONTENT "${worker}" @ONLY)

set_property(TARGET pdftotext-batch PROPERTY SOURCES "${worker_file}" "${worker_src}/alloc.cpp")
target_include_directories(pdftotext-batch PRIVATE "${worker_src}")
