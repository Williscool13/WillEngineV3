//
// Created by William on 2026-02-23.
//

#include "category_logger.h"

#include <cstring>
#include <iterator>

namespace Utils
{
CategoryLogger::CategoryLogger(Core::MemoryManager& memoryManager)
{
    imguiSink = new(memoryManager.PersistentAllocRaw(sizeof(ImGuiSink), Core::AllocTag::EngineLogger)) ImGuiSink(&memoryManager.Persistent(), Core::AllocTag::EngineLogger);
}

void CategoryLogger::Init(Logger* baseLogger)
{
    if (!baseLogger) {
        fmt::println("Engine Logger received nullptr baseLogger");
        return;
    }

    imguiSink->set_pattern("[%n] %v");
    // sink_ptr format but no-op destructor
    baseLogger->AddSink(spdlog::sink_ptr(imguiSink, [](spdlog::sinks::sink*) {}));

    auto& s = baseLogger->GetSinks();

    // Engine logger first, set as default
    // MEM: spdlog allocates internally; not worth custom allocator since logging is disabled in packaged builds
    auto engineLogger = std::make_shared<spdlog::logger>(kCategoryNames[0], s.begin(), s.end());
    engineLogger->set_level(static_cast<spdlog::level::level_enum>(WILL_LOG_DEFAULT_LEVEL));
    engineLogger->flush_on(spdlog::level::warn);
    spdlog::register_logger(engineLogger);
    categoryLoggers[0] = engineLogger;
    spdlog::set_default_logger(engineLogger);

    for (int i = 1; i < static_cast<int>(LogCategory::Count); i++) {
        auto cat = std::make_shared<spdlog::logger>(kCategoryNames[i], s.begin(), s.end());
        cat->set_level(spdlog::default_logger()->level());
        cat->flush_on(spdlog::level::warn);
        spdlog::register_logger(cat);
        categoryLoggers[i] = cat;
    }
}

bool CategoryLogger::SetLevel(const char* levelName, const char* category)
{
    constexpr const char* LEVEL_NAMES[] = {"trace", "debug", "info", "warn", "error", "critical", "off"};
    int32_t levelIndex = -1;
    for (int32_t i = 0; i < static_cast<int32_t>(std::size(LEVEL_NAMES)); ++i) {
        if (std::strcmp(levelName, LEVEL_NAMES[i]) == 0) { levelIndex = i; }
    }
    if (levelIndex < 0) { return false; }
    const auto level = static_cast<spdlog::level::level_enum>(levelIndex);

    if (category == nullptr) {
        spdlog::apply_all([level](const std::shared_ptr<spdlog::logger>& l) { l->set_level(level); });
        return true;
    }
    const std::shared_ptr<spdlog::logger> logger = spdlog::get(category);
    if (!logger) { return false; }
    logger->set_level(level);
    return true;
}

void CategoryLogger::Flush()
{
    spdlog::apply_all([](const std::shared_ptr<spdlog::logger>& l) { l->flush(); });
}

void CategoryLogger::Shutdown() const
{
    Flush();
    spdlog::drop_all();
}

spdlog::logger* CategoryLogger::RegisterGameSubCategory(const char* name)
{
    if (const auto existing = spdlog::get(name)) {
        return existing.get();
    }

    const auto& engineLoggerSinks = categoryLoggers[0]->sinks();
    auto logger = std::make_shared<spdlog::logger>(name, engineLoggerSinks.begin(), engineLoggerSinks.end());
    logger->set_level(spdlog::default_logger()->level());
    logger->flush_on(spdlog::level::warn);
    spdlog::register_or_replace(logger);

    imguiSink->RegisterGameSubCategory(name);

    return logger.get();
}
}
