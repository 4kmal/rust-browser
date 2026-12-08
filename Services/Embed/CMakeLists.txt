# The embed helper draws pages for another program, which reaches it over a named pipe. So far that is Windows only.
if (NOT WIN32)
    return()
endif()

set(CMAKE_AUTOMOC OFF)
set(CMAKE_AUTORCC OFF)
set(CMAKE_AUTOUIC OFF)

set(SOURCES
    Application.cpp
    Keys.cpp
    Pipe.cpp
    Server.cpp
    Surface.cpp
    View.cpp
    main.cpp
)

add_executable(OxideEmbed ${SOURCES})
add_dependencies(OxideEmbed ladybird_build_resource_files ${ladybird_helper_processes})

target_include_directories(OxideEmbed PRIVATE ${LADYBIRD_SOURCE_DIR}/Services/)
target_include_directories(OxideEmbed PRIVATE $<BUILD_INTERFACE:${PTHREAD_INCLUDE_DIR}>)
target_link_libraries(OxideEmbed PRIVATE AK LibCore LibDevTools LibFileSystem LibGfx LibIPC LibMain LibRequests LibThreading LibURL LibWeb LibWebView)

set_target_properties(OxideEmbed PROPERTIES OUTPUT_NAME oxide-embed)
# A console program, as the browser and the engine's processes are: a host starts it with CREATE_NO_WINDOW, and they
# all share the one console that has no window. Were it not one, each engine process would open a console of its own.
ladybird_windows_bin(OxideEmbed CONSOLE)
