cmake_minimum_required(VERSION 3.22)
project(AgentTrace VERSION 0.1.0 LANGUAGES C CXX)
include(CTest)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(WIN32)
  enable_language(RC)
  add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
endif()
if(MINGW)
  add_link_options(-municode -static -static-libgcc -static-libstdc++ $<$<CONFIG:Release>:-s>)
endif()

add_library(sqlite STATIC third_party/sqlite/sqlite3.c)
target_include_directories(sqlite SYSTEM PUBLIC third_party/sqlite)
target_compile_definitions(sqlite PRIVATE SQLITE_OMIT_LOAD_EXTENSION SQLITE_THREADSAFE=1 SQLITE_DQS=0)
if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(sqlite PRIVATE Threads::Threads)
endif()

# Upstream decoder only; keep third-party C flags separate from our C++ flags.
add_library(zstd_decoder OBJECT third_party/zstd/zstddeclib.c)
set_target_properties(zstd_decoder PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)

add_library(agenttrace_core STATIC
  $<TARGET_OBJECTS:zstd_decoder>
  src/domain/core.cpp src/paths/paths.cpp src/index/database.cpp
  src/domain/models.cpp src/domain/display.cpp src/sources/discovery.cpp src/sources/adapters.cpp src/index/search.cpp
  src/index/store.cpp src/evidence/evidence.cpp src/export/exporter.cpp
  src/rules/myers_diff.cpp src/rules/managed_block.cpp src/rules/rule_sync.cpp)
target_include_directories(agenttrace_core PUBLIC include)
target_include_directories(agenttrace_core SYSTEM PRIVATE third_party)
target_compile_definitions(agenttrace_core PRIVATE AGENTTRACE_VERSION="${PROJECT_VERSION}")
target_compile_options(agenttrace_core PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(agenttrace_core PRIVATE sqlite)

add_executable(agenttrace_cli apps/cli/main.cpp apps/cli/rules_commands.cpp)
target_include_directories(agenttrace_cli SYSTEM PRIVATE third_party)
target_compile_options(agenttrace_cli PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(agenttrace_cli PRIVATE agenttrace_core)
install(TARGETS agenttrace_cli RUNTIME DESTINATION .)
install(FILES THIRD_PARTY_NOTICES.txt DESTINATION .)
if(BUILD_TESTING)
  add_executable(agenttrace_tests tests/main.cpp tests/test_basics.cpp tests/test_core_engine.cpp tests/test_rules.cpp
    tests/test_gui_backend.cpp tests/test_editor.cpp apps/gui/real_backend.cpp apps/gui/gui_panels.cpp
    third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp)
  add_dependencies(agenttrace_tests agenttrace_cli)
  set_source_files_properties(tests/main.cpp tests/test_basics.cpp tests/test_core_engine.cpp
    tests/test_rules.cpp tests/test_gui_backend.cpp tests/test_editor.cpp apps/gui/real_backend.cpp apps/gui/gui_panels.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic")
  target_include_directories(agenttrace_tests SYSTEM PRIVATE third_party third_party/imgui)
  target_include_directories(agenttrace_tests SYSTEM PRIVATE third_party/sqlite)
  target_compile_definitions(agenttrace_tests PRIVATE AGENTTRACE_PANEL_TESTS AGENTTRACE_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  target_link_libraries(agenttrace_tests PRIVATE agenttrace_core)
  if(WIN32)
    target_sources(agenttrace_tests PRIVATE apps/gui/win_dialogs.cpp)
    target_link_libraries(agenttrace_tests PRIVATE shell32 ole32 uuid)
  endif()
  if(NOT CMAKE_CROSSCOMPILING)
    foreach(suite sha256 unicode paths sqlite core_adapters core_search core_evidence core_stream core_export core_persistence rules editor)
      add_test(NAME ${suite} COMMAND agenttrace_tests ${suite})
    endforeach()
  endif()
endif()

if(WIN32)
  set(IMGUI third_party/imgui)
  add_library(imgui STATIC ${IMGUI}/imgui.cpp ${IMGUI}/imgui_widgets.cpp
    ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_draw.cpp
    ${IMGUI}/backends/imgui_impl_win32.cpp ${IMGUI}/backends/imgui_impl_dx11.cpp)
  target_include_directories(imgui SYSTEM PUBLIC ${IMGUI} ${IMGUI}/backends)
  target_compile_definitions(imgui PUBLIC IMGUI_ENABLE_WIN32_DEFAULT_IME_FUNCTIONS)
  target_link_libraries(imgui PUBLIC d3d11 dxgi d3dcompiler_47 imm32 user32 gdi32 dwmapi)
  configure_file(apps/gui/AgentTrace.rc.in AgentTrace.rc @ONLY)
  set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/AgentTrace.rc PROPERTIES
    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/apps/gui/AgentTrace.ico")
  add_executable(AgentTrace WIN32 apps/gui/main.cpp apps/gui/win_dialogs.cpp
    apps/gui/gui_panels.cpp apps/gui/real_backend.cpp ${CMAKE_CURRENT_BINARY_DIR}/AgentTrace.rc)
  target_include_directories(AgentTrace SYSTEM PRIVATE third_party)
  target_link_libraries(AgentTrace PRIVATE agenttrace_core imgui comdlg32 shell32 ole32 uuid imm32 advapi32)
  target_compile_options(AgentTrace PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic;-Werror>)
  install(TARGETS AgentTrace RUNTIME DESTINATION .)
endif()
