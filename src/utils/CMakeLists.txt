add_library(utils STATIC
        logging/logging.cpp
        logging/logging.h
        logging/engine_assert.h
        logging/log.h
        logging/category_logger.cpp
        logging/category_logger.h
        logging/imgui_sink.h
        logging/log_category.h
        compression/compression.cpp
        compression/compression.h
        image/png_write.cpp
        image/png_write.h
)


target_include_directories(utils PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/extern
)

target_link_libraries(utils PUBLIC
        spdlog::spdlog
        core
        miniz
        lz4
        zstd
)