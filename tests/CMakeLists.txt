# GoogleTest wiring. Append ONE test source per line at the END of the list.
set(CG_TEST_SOURCES
    cli_records_test.cpp
    geo_math_test.cpp
    job_files_test.cpp
    area_tool_test.cpp
    wx_store_test.cpp
    cli_runner_test.cpp
    wx_env.cpp
    messages_test.cpp
    ocpn_fakes.cpp
    test_guards_test.cpp
    cli_name_test.cpp
    cli_text_test.cpp
    plugin_version_test.cpp
    contract_test.cpp
    guard_test.cpp
    strip_place_test.cpp
    sources_folder_test.cpp
    toolbar_icons_test.cpp
    session_log_test.cpp
    job_progress_test.cpp
    portable_test.cpp
    float_text_test.cpp
    chart_folder_test.cpp
    plugin_conf_test.cpp
    stall_meter_test.cpp
    rescan_throttle_test.cpp
    frame_timer_watch_test.cpp
    folder_facts_test.cpp
    folder_id_test.cpp
)

# Window tests (see the rule in wx_env.h): a second binary with a GUI wxApp, ctest label "gui".
set(CG_GUI_TEST_SOURCES
    progress_strip_test.cpp
    gui_env_test.cpp
    ocpn_fakes.cpp
    job_controller_test.cpp
    settings_dialog_test.cpp
    main_dialog_test.cpp
    new_chart_panel_test.cpp
    my_charts_panel_test.cpp
    sources_dialog_test.cpp
    look_test.cpp
    chartgrabber_pi_test.cpp
    question_test.cpp
    plugin_log_test.cpp
    close_during_job_test.cpp
    open_folder_test.cpp
    frame_timer_revive_test.cpp
)

if(CG_TEST_SOURCES)
    add_executable(cg_tests ${CG_TEST_SOURCES})
    # wx_store_test.cpp builds src/wx/config_store.cpp and look.cpp; area_tool_test.cpp builds area_tool.cpp;
    # cli_runner_test.cpp builds cli_runner.cpp.
    # The OpenCPN API and GL are faked in the tests.
    target_sources(cg_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/src/wx/area_tool.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/cli_runner.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/config_store.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/look.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/messages.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/plugin_log.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/stall_watch.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/frame_timer_revive.cpp
    )
    target_include_directories(cg_tests SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/api ${wxWidgets_INCLUDE_DIRS})
    target_include_directories(cg_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/wx)
    target_compile_definitions(cg_tests PRIVATE ${wxWidgets_DEFINITIONS})
    if(APPLE)
        target_compile_definitions(cg_tests PRIVATE GL_SILENCE_DEPRECATION) # OpenGL immediate mode is deprecated there
    endif()
    target_compile_definitions(cg_tests PRIVATE CG_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
        CG_VERSION_MAJOR=${PROJECT_VERSION_MAJOR} CG_VERSION_MINOR=${PROJECT_VERSION_MINOR}
        CG_VERSION_PATCH=${PROJECT_VERSION_PATCH} "CG_VERSION_STRING=\"${PROJECT_VERSION}\""
        CG_BUILD_DIR="${CMAKE_BINARY_DIR}" CG_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_link_libraries(cg_tests PRIVATE
        cg_core
        cg_options
        ${wxWidgets_LIBRARIES}
        GTest::gtest_main
    )
    include(GoogleTest)
    # The test of the 4 MiB cap in the final read needs four writers that keep a pipe full while the reader drains it
    # as fast as it can; on a loaded machine (ctest -j beside many window tests) the writers starve and the pipe runs
    # empty before the cap. It runs alone (RUN_SERIAL), so it does not depend on the load of the other tests.
    gtest_discover_tests(cg_tests DISCOVERY_TIMEOUT 60 TEST_FILTER -*TheFinalReadAfterTheEndStopsAt4Mib*)
    gtest_discover_tests(cg_tests DISCOVERY_TIMEOUT 60 TEST_FILTER *TheFinalReadAfterTheEndStopsAt4Mib*
        PROPERTIES RUN_SERIAL TRUE)
endif()

if(CG_GUI_TEST_SOURCES)
    # settings_dialog_test.cpp reads a GTK label where the toolkit is GTK 3 (wxGTK); wxOSX (Cocoa) builds without GTK.
    add_executable(cg_gui_tests ${CG_GUI_TEST_SOURCES} wx_env.cpp)
    target_sources(cg_gui_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/src/wx/look.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/messages.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/progress_strip.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/area_tool.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/cli_runner.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/config_store.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/job_controller.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/settings_dialog.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/main_dialog.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/new_chart_panel.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/my_charts_panel.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/sources_dialog.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/chartgrabber_pi.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/question.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/plugin_log.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/open_folder.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/stall_watch.cpp
        ${CMAKE_SOURCE_DIR}/src/wx/frame_timer_revive.cpp
    )
    target_include_directories(cg_gui_tests SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/api ${wxWidgets_INCLUDE_DIRS})
    target_include_directories(cg_gui_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/wx)
    target_compile_definitions(cg_gui_tests PRIVATE ${wxWidgets_DEFINITIONS} CG_WX_GUI_TESTS
        CG_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
        CG_VERSION_MAJOR=${PROJECT_VERSION_MAJOR} CG_VERSION_MINOR=${PROJECT_VERSION_MINOR}
        CG_VERSION_PATCH=${PROJECT_VERSION_PATCH} "CG_VERSION_STRING=\"${PROJECT_VERSION}\"")
    target_link_libraries(cg_gui_tests PRIVATE cg_core cg_options ${wxWidgets_LIBRARIES} OpenGL::GL GTest::gtest_main)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        # The tests open private members with `#define private public`; clang (-Wpedantic) warns about it.
        # A target's own options come before the -Wpedantic of cg_options, which would switch the warning on
        # again; options of a source file come last.
        set_source_files_properties(job_controller_test.cpp settings_dialog_test.cpp new_chart_panel_test.cpp
            PROPERTIES COMPILE_OPTIONS -Wno-keyword-macro)
    endif()
    if(APPLE)
        target_compile_definitions(cg_gui_tests PRIVATE GL_SILENCE_DEPRECATION)
    else()
        target_link_libraries(cg_gui_tests PRIVATE PkgConfig::GTK3)
    endif()
    include(GoogleTest)
    # Every window test runs on its own private Xvfb through tools/xvfb_test.sh, so ctest -j runs them side by side;
    # label "gui" selects them (ctest -L gui). Discovery goes through it too. TEST_LAUNCHER needs CMake 3.29;
    # older CMake (Debian 12: 3.25) gets the same launcher through CROSSCOMPILING_EMULATOR (command = launcher + binary).
    if(APPLE)
        # No launcher: the tests need a logged-in GUI session and run in it (never X11: that would test wxGTK).
    elseif(CMAKE_VERSION VERSION_LESS 3.29)
        set_property(TARGET cg_gui_tests PROPERTY CROSSCOMPILING_EMULATOR ${CMAKE_SOURCE_DIR}/tools/xvfb_test.sh)
    else()
        set_property(TARGET cg_gui_tests PROPERTY TEST_LAUNCHER ${CMAKE_SOURCE_DIR}/tools/xvfb_test.sh)
    endif()
    gtest_discover_tests(cg_gui_tests DISCOVERY_TIMEOUT 60
        PROPERTIES LABELS gui)
endif()
