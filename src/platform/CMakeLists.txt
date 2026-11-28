add_library(platform STATIC
        crash_handler.h
        crash_context.h
        file_utils.h
        paths.h
        dll_loader.h
        thread_utils.h
        directory_watcher.h
        virtual_memory.h
        tcp_socket.h
        clipboard.h
        child_process.h
        vblank_waiter.h
)

if(WIN32)
    target_sources(platform PRIVATE
            crash_handler_win32.cpp
            crash_context_win32.cpp
            file_utils_win32.cpp
            dll_loader_win32.cpp
            thread_utils_win32.cpp
            directory_watcher_win32.cpp
            virtual_memory_win32.cpp
            tcp_socket_win32.cpp
            clipboard_win32.cpp
            child_process_win32.cpp
            vblank_waiter_win32.cpp
            paths.cpp
    )
    target_link_libraries(platform PUBLIC
            core
            dbghelp
            ws2_32
            shell32
            gdi32
            fmt::fmt
            spdlog::spdlog
    )
else()
    target_sources(platform PRIVATE
            crash_handler_linux.cpp
            crash_context_linux.cpp
            paths.cpp
    )
    target_link_libraries(platform PUBLIC
            core
            fmt::fmt
            spdlog::spdlog
    )
endif()

target_include_directories(platform PUBLIC
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/extern
)

