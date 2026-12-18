cmake_minimum_required(VERSION 3.25)
project(LumeNativeRebuild VERSION 1.1.7 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
endif()

include(CTest)
include(cmake/NativeWarnings.cmake)
include(cmake/WebView2Sdk.cmake)

set(LUME_SIGNED_TASKBAR_SOURCE "" CACHE PATH "Verified and signed taskbar payload prepared by the package script")
set(lume_taskbar_source "${CMAKE_CURRENT_SOURCE_DIR}/vendor/taskbar-runtime/2026.1")
if(LUME_SIGNED_TASKBAR_SOURCE)
  set(lume_taskbar_source "${LUME_SIGNED_TASKBAR_SOURCE}")
endif()

include(cmake/LayerCore.cmake)
include(cmake/LayerPlatform.cmake)
include(cmake/LayerSessions.cmake)
include(cmake/LayerApps.cmake)

add_subdirectory(tests/unit)

# Packaging consumes exact paths for a focused release probe set. Broader
# developer tests remain available through CTest and are not a release gate.
set(lume_acceptance_probe_targets
  lume-webview-page-window-test lume-organizer-icon-fixture lume-ui-integrity-test
  lume-application-settings-protocol-test
  lume-application-settings-file-test lume-application-settings-session-test
  lume-local-settings-file-store-test
  lume-control-center-native-test lume-application-tray-menu-test
  lume-desktop-dock-settings-test lume-dock-context-menu-test
  lume-dock-interaction-test lume-dock-application-layer-test
  lume-organizer-drop-target-test lume-organizer-icons-test lume-organizer-session-test
  lume-desktop-icons-session-test lume-taskbar-runtime-test lume-taskbar-session-test
  lume-taskbar-payload-test lume-taskbar-frameworks-test
  lume-installer-shutdown-test lume-application-settings-installer-test
  lume-shell-activation-test)
set(lume_acceptance_probe_json "{\n")
set(lume_acceptance_probe_separator "")
foreach(probe IN LISTS lume_acceptance_probe_targets)
  string(APPEND lume_acceptance_probe_json
    "${lume_acceptance_probe_separator}  \"${probe}\": \"$<TARGET_FILE:${probe}>\"")
  set(lume_acceptance_probe_separator ",\n")
endforeach()
string(APPEND lume_acceptance_probe_json "\n}\n")
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/acceptance-probes-$<CONFIG>.json"
  CONTENT "${lume_acceptance_probe_json}")
