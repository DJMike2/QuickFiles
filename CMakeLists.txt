# The QuickFiles window: Qt Widgets in C++.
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

add_library(quickfiles_ui STATIC
  app/ui/preview_panel.cpp
  app/ui/preview_tree.cpp
  app/ui/search_graph.cpp
  app/ui/search_panel.cpp
  app/ui/theme.cpp
  app/ui/title_bar.cpp
)
target_include_directories(quickfiles_ui PUBLIC app/ui)
target_link_libraries(quickfiles_ui PUBLIC Qt6::Widgets)
