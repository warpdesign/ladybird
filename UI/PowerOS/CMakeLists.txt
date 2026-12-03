# The PowerOS UI: `ladybird`, a window of the system's own gadgets (<poweros/sys.h>, which the PowerOS toolchain's
# compiler finds) for the Hub's pages. The Hub runs as a process of its own, as with the Qt UI on Linux.
add_executable(ladybird
    BrowserWindow.cpp
    Dialog.cpp
    HubConnection.cpp
    main.cpp
)
add_dependencies(ladybird hubipc)
target_include_directories(ladybird PRIVATE
    ${LADYBIRD_SOURCE_DIR}
    ${LADYBIRD_SOURCE_DIR}/Services
    ${CMAKE_BINARY_DIR}
    ${CMAKE_BINARY_DIR}/Services
)
target_link_libraries(ladybird PRIVATE AK LibCore LibGfx LibIPC LibMain LibURL LibWebView hubipc)
