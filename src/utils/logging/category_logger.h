#ifndef WILL_ENGINE_CATEGORY_LOGGER_H
#define WILL_ENGINE_CATEGORY_LOGGER_H

#include <spdlog/spdlog.h>
#include "imgui_sink.h"
#include "log_category.h"
#include "utils/logging/logging.h"
#include "core/containers/array.h"
#include "core/memory/memory_manager.h"


namespace Utils
{
class CategoryLogger
{
public:
    CategoryLogger() = default;
    explicit CategoryLogger(Core::MemoryManager& memoryManager);
    ~CategoryLogger() = default;
    void Init(Logger* baseLogger);

    /**
     * @param levelName trace, debug, info, warn, error, critical or off
     * @param category a logger name (engine category or game sub-category); nullptr sets every logger
     * @return false for an unknown level or category
     */
    static bool SetLevel(const char* levelName, const char* category);

    static void Flush();

    void Shutdown() const;

    spdlog::logger* GetLogger(LogCategory cat) { return categoryLoggers[static_cast<int>(cat)].get(); }
    ImGuiSink* GetImGuiSink() const { return imguiSink; }

    /** Registers a Game sub-category logger (e.g. "Player", "UI"). Asserts name doesn't collide with an engine LogCategory. */
    spdlog::logger* RegisterGameSubCategory(const char* name);

private:
    ImGuiSink* imguiSink;
    Core::Array<std::shared_ptr<spdlog::logger>, static_cast<size_t>(LogCategory::Count)> categoryLoggers;
};

} // Utils

#endif //WILL_ENGINE_CATEGORY_LOGGER_H