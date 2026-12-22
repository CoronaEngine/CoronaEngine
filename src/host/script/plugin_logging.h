#pragma once

#include <CoronaEngineC.h>
#include <host/script/plugin_runtime.h>

#include <format>
#include <string>

// The plugin has no engine C++ link dependency, so its source keeps the
// familiar CFW_LOG_* spelling but routes each record through cp_host_api.log.
#define CFW_LOG_TRACE(fmt, ...) \
    ::Corona::Script::Python::Plugin::log(CP_LOG_TRACE, std::format(fmt, ##__VA_ARGS__))
#define CFW_LOG_DEBUG(fmt, ...) \
    ::Corona::Script::Python::Plugin::log(CP_LOG_DEBUG, std::format(fmt, ##__VA_ARGS__))
#define CFW_LOG_INFO(fmt, ...) \
    ::Corona::Script::Python::Plugin::log(CP_LOG_INFO, std::format(fmt, ##__VA_ARGS__))
#define CFW_LOG_NOTICE(fmt, ...) \
    ::Corona::Script::Python::Plugin::log(CP_LOG_INFO, std::format(fmt, ##__VA_ARGS__))
#define CFW_LOG_WARNING(fmt, ...) \
    ::Corona::Script::Python::Plugin::log(CP_LOG_WARNING, std::format(fmt, ##__VA_ARGS__))
#define CFW_LOG_ERROR(fmt, ...) \
    ::Corona::Script::Python::Plugin::log(CP_LOG_ERROR, std::format(fmt, ##__VA_ARGS__))
#define CFW_LOG_CRITICAL(fmt, ...) \
    ::Corona::Script::Python::Plugin::log(CP_LOG_CRITICAL, std::format(fmt, ##__VA_ARGS__))
#define CFW_LOG_FLUSH() ((void)0)

#define PY_LOG_TRACE(fmt, ...) CFW_LOG_TRACE(fmt, ##__VA_ARGS__)
#define PY_LOG_DEBUG(fmt, ...) CFW_LOG_DEBUG(fmt, ##__VA_ARGS__)
#define PY_LOG_INFO(fmt, ...) CFW_LOG_INFO(fmt, ##__VA_ARGS__)
#define PY_LOG_WARNING(fmt, ...) CFW_LOG_WARNING(fmt, ##__VA_ARGS__)
#define PY_LOG_ERROR(fmt, ...) CFW_LOG_ERROR(fmt, ##__VA_ARGS__)
#define PY_LOG_CRITICAL(fmt, ...) CFW_LOG_CRITICAL(fmt, ##__VA_ARGS__)
