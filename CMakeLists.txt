cmake_minimum_required(VERSION 3.24)
project(ZoroVSTViewer3 VERSION 3.0.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# YSFX provides the JSFX compiler/runtime and its editor graphics host. Pin a
# known source revision so JSFX support is reproducible across clean builds.
include(FetchContent)
set(YSFX_PORTABLE ON CACHE BOOL "Build portable EEL2 support for JSFX hosting" FORCE)
set(YSFX_PLUGIN OFF CACHE BOOL "Do not build the standalone YSFX plugin" FORCE)
set(YSFX_TOOLS OFF CACHE BOOL "Do not build YSFX command-line tools" FORCE)
set(YSFX_TESTS OFF CACHE BOOL "Do not build upstream YSFX tests" FORCE)
set(YSFX_GFX ON CACHE BOOL "Enable JSFX @gfx support" FORCE)
set(YSFX_SKIP_CHECKSUM ON CACHE BOOL "Avoid upstream top-level-path checksum check under FetchContent" FORCE)
FetchContent_Declare(ysfx
    GIT_REPOSITORY https://github.com/jpcima/ysfx.git
    GIT_TAG 8077347ccf4115567aed81400281dca57acbb0cc
    GIT_SHALLOW FALSE
    GIT_SUBMODULES_RECURSE TRUE
)
FetchContent_MakeAvailable(ysfx)
set(YSFX_SOURCE_DIR "${ysfx_SOURCE_DIR}")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PatchYsfxViewerCompat.cmake")

set(JUCE_PATH "C:/Users/User/Code/JUCE" CACHE PATH "Path to the JUCE framework")
add_subdirectory("${JUCE_PATH}" "${CMAKE_BINARY_DIR}/JUCE" EXCLUDE_FROM_ALL)

juce_add_binary_data(ZoroVSTViewerAssets
    SOURCES
        Assets/zoro-vst-viewer-256.png
        Assets/zoro-vst-viewer-64.png
)

juce_add_gui_app(ZoroVSTViewer3
    PRODUCT_NAME "Zoro VST Viewer 3"
    COMPANY_NAME "Romadethat"
    ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/Assets/zoro-vst-viewer-256.png"
    ICON_SMALL "${CMAKE_CURRENT_SOURCE_DIR}/Assets/zoro-vst-viewer-64.png"
    NEEDS_PROJECTBUILD true
)

target_sources(ZoroVSTViewer3 PRIVATE
    Source/Main.cpp
    Source/AppPaths.h
    Source/Analysis.h
    Source/TrackPlayer.h
    Source/ChainEngine.h
    Source/PresetStore.h
    Source/Shell.h
    Source/ShellUI.h
    Source/ChainCanvas.h
    Source/PluginGrid.h
    Source/PresetBuilder.h
    Source/Shootout.h
    Source/ShootoutView.h
    Source/PluginDNA.h
    Source/DnaView.h
    Source/AuditEngine.h
    Source/BoxAudit.h
    Source/BoxContractEditor.h
    Source/PlaybackEngine.h
    Source/AnalysisView.h
    Source/Recorder.h
    Source/Theme.h
    Source/PluginLibrary.h
    Source/ControlServer.h
    Source/JsfxAdapter.h
    "${ysfx_SOURCE_DIR}/plugin/processor.cpp"
    "${ysfx_SOURCE_DIR}/plugin/processor.h"
    "${ysfx_SOURCE_DIR}/plugin/editor.cpp"
    "${ysfx_SOURCE_DIR}/plugin/editor.h"
    "${ysfx_SOURCE_DIR}/plugin/lookandfeel.cpp"
    "${ysfx_SOURCE_DIR}/plugin/lookandfeel.h"
    "${ysfx_SOURCE_DIR}/plugin/parameter.cpp"
    "${ysfx_SOURCE_DIR}/plugin/parameter.h"
    "${ysfx_SOURCE_DIR}/plugin/info.cpp"
    "${ysfx_SOURCE_DIR}/plugin/info.h"
    "${ysfx_SOURCE_DIR}/plugin/components/parameters_panel.cpp"
    "${ysfx_SOURCE_DIR}/plugin/components/parameters_panel.h"
    "${ysfx_SOURCE_DIR}/plugin/components/graphics_view.cpp"
    "${ysfx_SOURCE_DIR}/plugin/components/graphics_view.h"
    "${ysfx_SOURCE_DIR}/plugin/components/ide_view.cpp"
    "${ysfx_SOURCE_DIR}/plugin/components/ide_view.h"
    "${ysfx_SOURCE_DIR}/plugin/utility/async_updater.cpp"
    "${ysfx_SOURCE_DIR}/plugin/utility/async_updater.h"
    "${ysfx_SOURCE_DIR}/plugin/utility/functional_timer.h"
    "${ysfx_SOURCE_DIR}/plugin/utility/rt_semaphore.cpp"
    "${ysfx_SOURCE_DIR}/plugin/utility/rt_semaphore.h"
    "${ysfx_SOURCE_DIR}/plugin/utility/sync_bitset.hpp"
)

target_include_directories(ZoroVSTViewer3 PRIVATE "${ysfx_SOURCE_DIR}/plugin")

# v3: every chain node carries an RMT Node core (meters, trim, mono, optional RMT link).
# Uses the shared RMT sources from OurPlugins when they are present; builds without them otherwise.
set(ZORO_RMT_SHARED "D:/Projects/OurPlugins/Shared" CACHE PATH "OurPlugins Shared folder (contains RMTNode)")
if (EXISTS "${ZORO_RMT_SHARED}/RMTNode/RMTNodeCore.cmake")
    option(ZORO_VIEWER_RMT "Embed the RMT Node core in chain nodes" ON)
else()
    option(ZORO_VIEWER_RMT "Embed the RMT Node core in chain nodes" OFF)
endif()
if (ZORO_VIEWER_RMT)
    set(RMT_SHARED "${ZORO_RMT_SHARED}")
    set(RMT_CORE_VERSION "${PROJECT_VERSION}")
    include("${ZORO_RMT_SHARED}/RMTNode/RMTNodeCore.cmake")
    # The core defaults to the static CRT; the viewer (like JUCE) uses the DLL CRT.
    set_property(TARGET RMTNodeCore PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    target_link_libraries(ZoroVSTViewer3 PRIVATE RMTNodeCore)
    target_compile_definitions(ZoroVSTViewer3 PRIVATE ZORO_VIEWER_RMT=1)
endif()

target_link_libraries(ZoroVSTViewer3 PRIVATE
    ZoroVSTViewerAssets
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_gui_basics
    juce::juce_cryptography
    juce::juce_opengl
    ysfx::ysfx
)

target_compile_definitions(ZoroVSTViewer3 PRIVATE
    JUCE_PLUGINHOST_VST3=1
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0
    JucePlugin_Name="ysfx"
)

if (MSVC)
    target_compile_options(ZoroVSTViewer3 PRIVATE /W4 /permissive- /EHsc /MP /Zi)
    # Release keeps full optimisation but also writes a .pdb, so crash logs have function names.
    target_link_options(ZoroVSTViewer3 PRIVATE /DEBUG /OPT:REF /OPT:ICF)
endif()

include(CTest)
if (BUILD_TESTING)
    add_test(NAME ZoroVSTViewer3.Help COMMAND ZoroVSTViewer3 --help)
    add_test(NAME ZoroVSTViewer3.ValidLayoutContract COMMAND ZoroVSTViewer3
        "--validate-layout-contract=${CMAKE_SOURCE_DIR}/contracts/CymaticsVoxity.layout.json")
    add_test(NAME ZoroVSTViewer3.RejectsInvalidLayoutContract COMMAND ZoroVSTViewer3
        "--validate-layout-contract=${CMAKE_SOURCE_DIR}/tests/invalid-layout-contract.json")
    set_tests_properties(ZoroVSTViewer3.RejectsInvalidLayoutContract PROPERTIES WILL_FAIL TRUE)
    add_test(NAME ZoroVSTViewer3.RendersContractEditor COMMAND ZoroVSTViewer3
        "--layout-contract=${CMAKE_SOURCE_DIR}/contracts/CymaticsVoxity.layout.json"
        "--render-contract-editor=${CMAKE_BINARY_DIR}/contract-editor-proof.png")
    add_test(NAME ZoroVSTViewer3.JSFXStandaloneAudioDiagnosis COMMAND ZoroVSTViewer3
        "${CMAKE_SOURCE_DIR}/tests/fixtures/passthrough.jsfx"
        --no-window --diagnose
        "--json-report=${CMAKE_BINARY_DIR}/jsfx-passthrough-diagnosis.json")
endif()

install(TARGETS ZoroVSTViewer3 RUNTIME DESTINATION .)
install(FILES README.md THIRD_PARTY_NOTICES.md DESTINATION .)
install(DIRECTORY contracts DESTINATION .)
set(CPACK_PACKAGE_NAME "ZoroVSTViewer3")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_GENERATOR "ZIP")
include(CPack)
