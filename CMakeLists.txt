# The QuickFiles window: Qt Widgets in C++, with the Python backend embedded through pybind11.
cmake_minimum_required(VERSION 3.21)
project(QuickFiles LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Qt 6.12 is the last release series supporting Windows 10.
find_package(Qt6 REQUIRED COMPONENTS Widgets)
find_package(pybind11 CONFIG REQUIRED)

add_library(quickfiles_ui STATIC
  app/ui/backend.cpp
  app/ui/first_run_dialog.cpp
  app/ui/host_services.cpp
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
