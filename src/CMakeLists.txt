set(NAME "gyar")

set(PROJECT_SOURCES
    main.cc
)

if(WIN32)
    list(APPEND PROJECT_SOURCES "logo.rc")
endif()

add_subdirectory(aim)
add_executable(
    ${NAME}
    ${PROJECT_SOURCES})

if(APPLE)
    # Leaves out the code and data nothing references (much of the libraries).
    target_link_options(${NAME} PRIVATE -Wl,-dead_strip)
    # The app loads no plugins, so nothing links against its symbols. Without this every inline
    # function and template it instantiates is exported (a 250 KB export table) and dyld checks
    # each against the system libraries at launch. None of them is defined by a library the app
    # links, so which code runs does not change.
    target_link_options(${NAME} PRIVATE -Wl,-no_exported_symbols)
endif()

if(WIN32)
    set_target_properties(${NAME}
    PROPERTIES
        LINK_FLAGS_DEBUG "/SUBSYSTEM:CONSOLE"
        LINK_FLAGS_RELEASE "/SUBSYSTEM:windows /ENTRY:mainCRTStartup"
        LINK_FLAGS_RELWITHDEBINFO "/SUBSYSTEM:windows /ENTRY:mainCRTStartup"
        LINK_FLAGS_MINSIZEREL "/SUBSYSTEM:windows /ENTRY:mainCRTStartup"
    )
    target_link_libraries(${NAME} PRIVATE shell32)
endif(WIN32)

target_link_libraries(${NAME} PUBLIC aim absl::cleanup absl::flags_parse SDL3::SDL3)
target_include_directories(${NAME} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

set (OUTPUT_DIR "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/resources")

file(COPY resources/bundles DESTINATION "${OUTPUT_DIR}")
file(COPY resources/themes DESTINATION "${OUTPUT_DIR}")
file(COPY resources/fonts DESTINATION "${OUTPUT_DIR}")
file(COPY resources/textures DESTINATION "${OUTPUT_DIR}")
file(COPY resources/images DESTINATION "${OUTPUT_DIR}")
file(COPY resources/sounds DESTINATION "${OUTPUT_DIR}")
file(COPY resources/crosshairs DESTINATION "${OUTPUT_DIR}")

file(COPY aim/graphics/shaders/compiled DESTINATION "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/shaders")

add_subdirectory(tests)
