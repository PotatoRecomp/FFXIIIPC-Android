/* Out-of-tree DXVK log.cpp replacement (refs/ stays read-only).
 * Routes DXVK Info/Warn/Error messages to Android logcat ("DXVK") in addition to
 * DXVK_LOG_PATH (<game_root>/Logs/ffxiiiimg_d3d9.log) so Vulkan diagnostics are always captured.
 */
#include "log/log.h"

#include "util_env.h"

#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace dxvk {

  namespace {
    std::string g_baseFileName;
    std::string g_openedLogPath;

    void tryOpenLogFileLocked(std::ofstream& fs, const std::string& path) {
      if (path.empty()) return;
      if (fs.is_open() && g_openedLogPath == path) return;
      if (fs.is_open()) fs.close();
#ifdef _WIN32
      fs.open(str::tows(path.c_str()).c_str(), std::ios::out | std::ios::trunc);
#else
      fs.open(path.c_str(), std::ios::out | std::ios::trunc);
#endif
      if (fs.is_open()) {
        g_openedLogPath = path;
      }
    }
  }

  Logger::Logger(const std::string& file_name)
  : m_minLevel(getMinLogLevel()) {
    g_baseFileName = file_name;
    if (m_minLevel != LogLevel::None) {
      auto path = getFileName(file_name);
      tryOpenLogFileLocked(m_fileStream, path);
    }
  }


  Logger::~Logger() { }


  void Logger::trace(const std::string& message) {
    s_instance.emitMsg(LogLevel::Trace, message);
  }


  void Logger::debug(const std::string& message) {
    s_instance.emitMsg(LogLevel::Debug, message);
  }


  void Logger::info(const std::string& message) {
    s_instance.emitMsg(LogLevel::Info, message);
  }


  void Logger::warn(const std::string& message) {
    s_instance.emitMsg(LogLevel::Warn, message);
  }


  void Logger::err(const std::string& message) {
    s_instance.emitMsg(LogLevel::Error, message);
  }


  void Logger::log(LogLevel level, const std::string& message) {
    s_instance.emitMsg(level, message);
  }


  void Logger::emitMsg(LogLevel level, const std::string& message) {
    if (level >= m_minLevel) {
      std::lock_guard<dxvk::mutex> lock(m_mutex);

      /* Lazily open DXVK_LOG_PATH when libdxvk_d3d9.so was loaded before
       * entry_android.c / AppSettings exported the workspace Logs directory. */
      if (!m_fileStream.is_open() && !g_baseFileName.empty()) {
        auto path = getFileName(g_baseFileName);
        tryOpenLogFileLocked(m_fileStream, path);
      }

      static std::array<const char*, 5> s_prefixes
        = {{ "trace: ", "debug: ", "info:  ", "warn:  ", "err:   " }};

      const char* prefix = s_prefixes.at(static_cast<uint32_t>(level));

#ifdef __ANDROID__
      int prio = ANDROID_LOG_INFO;
      if (level == LogLevel::Warn)       prio = ANDROID_LOG_WARN;
      else if (level == LogLevel::Error) prio = ANDROID_LOG_ERROR;
      else if (level < LogLevel::Info)   prio = ANDROID_LOG_DEBUG;
#endif

      std::stringstream stream(message);
      std::string       line;

      while (std::getline(stream, line, '\n')) {
#ifdef __ANDROID__
        __android_log_print(prio, "DXVK", "%s", line.c_str());
#else
        std::cerr << prefix << line << std::endl;
#endif
        if (m_fileStream)
          m_fileStream << prefix << line << std::endl;
      }
    }
  }


  LogLevel Logger::getMinLogLevel() {
    const std::array<std::pair<const char*, LogLevel>, 6> logLevels = {{
      { "trace", LogLevel::Trace },
      { "debug", LogLevel::Debug },
      { "info",  LogLevel::Info  },
      { "warn",  LogLevel::Warn  },
      { "error", LogLevel::Error },
      { "none",  LogLevel::None  },
    }};

    const std::string logLevelStr = env::getEnvVar("DXVK_LOG_LEVEL");

    for (const auto& pair : logLevels) {
      if (logLevelStr == pair.first)
        return pair.second;
    }

    return LogLevel::Info;
  }


  std::string Logger::getFileName(const std::string& base) {
    std::string path = env::getEnvVar("DXVK_LOG_PATH");

    if (path.empty() || path == "none")
      return "";

    if (*path.rbegin() != '/')
      path += '/';

    std::string exeName = env::getExeBaseName();
    path += exeName + "_" + base;
    return path;
  }

}
