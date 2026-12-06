set(NAME gyarTests)

set(TEST_SOURCES
  "aim_db_test.cc"
  "audio_engine_test.cc"
  "backup_test.cc"
  "bundle_functional_test.cc"
  "geometry_test.cc"
  "target_test.cc"
  "camera_test.cc"
  "search_test.cc"
  "lazy_cache_test.cc"
  "frame_pacer_test.cc"
  "run_analysis_test.cc"
  "scenario_details_test.cc"
  "ui_scale_test.cc"
  "fuzzy_match_test.cc"
  "crosshair_codes_test.cc"
  "file_system_test.cc"
  "motion_blur_test.cc"
  "name_util_test.cc"
  "playlist_manager_test.cc"
  "history_insights_test.cc"
  "voltaic_benchmarks_test.cc"
  "run_insights_test.cc"
  "kovaaks_bot_test.cc"
  "kovaaks_test.cc"
  "sce_file_test.cc"
  "guide_manager_test.cc"
  "scenario_manager_test.cc"
  "textures_test.cc"
  "times_test.cc"
  "util_test.cc"
  "collections_test.cc"
  "http_test.cc"
  "sensitivity_test.cc"
  "icon_font_test.cc"
)

# Add the test executable
add_executable(${NAME} ${TEST_SOURCES})

# Link your test executable to your library and GTest
target_link_libraries(
    ${NAME}
    GTest::gmock_main
    GTest::gmock
    protobuf-matchers
    aim
)

target_compile_definitions(${NAME} PRIVATE
    TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/testdata"
    GYAR_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/.."
)

include(../aim/warnings.cmake)
target_compile_options(${NAME} PRIVATE ${PROJECT_WARNING_FLAGS})

include(GoogleTest)
gtest_discover_tests(${NAME})
