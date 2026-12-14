// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include <filesystem>
#include <fstream>
#include <memory>

#include "../../test_includes.hpp"   // include before catch2
#include "../../test_utilities.hpp"  // EnvVarGuard
#include "astl/astl.h"
#include "astl_logger.hpp"
#include "orchestrator/orchestrator.hpp"

/* Test random number generator
 */
TEST_CASE("random number", "[rand_num]") {
  uint64_t random_number = 0;
  random_number          = astl::GetRandomNumber();
  REQUIRE(random_number != 0);
}

/* Scoped test RAII helper class for managing log files and automatically
 * deleting them when the test is done. This ensures not lingering test files
 * are left behind if some tests fail
 */
class LoggerScopedTest {
 public:
  LoggerScopedTest(const std::string &log_name, astl_log_level_t log_level, bool log_console, bool source_loc)
      : logfile_name{log_name},
        modified_srcloc_var{astl::RuntimeOptions().log_source_location, source_loc},
        logger{std::make_shared<astl::Logger>(log_level, log_console, false, log_name, "ASTL")} {}

  LoggerScopedTest(const LoggerScopedTest &)                = delete;
  LoggerScopedTest &operator=(const LoggerScopedTest &)     = delete;
  LoggerScopedTest(LoggerScopedTest &&) noexcept            = delete;
  LoggerScopedTest &operator=(LoggerScopedTest &&) noexcept = delete;
  LoggerScopedTest()                                        = delete;

  ~LoggerScopedTest() {
    if (logfile.is_open()) {
      logfile.close();
      std::filesystem::remove(logfile_name);
    }
  }

  // Opening the file must be done after the first log message is logged
  void OpenLog() {
    logfile.open(logfile_name, std::ios::in);
    if (!logfile.is_open()) {
      throw std::runtime_error("Failed to open log file");
    }
  }

  void LogGetLine(std::string &line) {
    std::string my_line;
    if (logfile.eof()) {
      logfile.clear();  // clear EOF flag to allow reading again
      logfile.seekg(logfile.tellg());
    }
    if (getline(logfile, my_line)) {
      line = my_line;
      getline(logfile, my_line);  // trigger eof
    }
  }

  void RewindLog() {
    logfile.clear();
    logfile.seekg(0, std::ios::beg);
  }

  std::shared_ptr<astl::Logger> GetLogger() { return logger; }

 private:
  std::ifstream logfile;
  std::string   logfile_name;

  ScopedOption<bool>            modified_srcloc_var;
  std::shared_ptr<astl::Logger> logger;
};

/* trace, debug, info, warning, error and critical level should be logged
 * when log level is trace
 */
TEST_CASE("Logger log level trace tests", "[trace]") {
  std::string logfile_name = "trace_test.log";
  const auto  log_level    = ASTL_LOG_LEVEL_TRACE;
  bool        log_console  = false;
  bool        source_loc   = false;

  // test_format should start with the same value as test_string.
  // format strings have to be constexpr for std::format to do compile-time checks on them
  std::string                test_string = "This is a trace level test log message: ";
  constexpr std::string_view test_format = "This is a trace level test log message: {:d}";

  LoggerScopedTest scoped_test = LoggerScopedTest(logfile_name, log_level, log_console, source_loc);

  std::shared_ptr<astl::Logger> logger = scoped_test.GetLogger();
  REQUIRE(logger != nullptr);

  logger->SetDefaultFormatting();

  // LogTrace should be able to log
  logger->LogTrace(test_format, 0);  // NOLINT
  std::string expected_string = "[:::-trace-:::] " + test_string + "0";
  scoped_test.OpenLog();

  std::string line;
  scoped_test.LogGetLine(line);
  REQUIRE(line.rfind("[ASTL] ", 0) == 0);
  REQUIRE(line.find(expected_string) != std::string::npos);

  // LogDebug should be able to log
  logger->LogDebug(test_format, 1);  // NOLINT
  expected_string = "[:::-debug-:::] " + test_string + "1";

  scoped_test.LogGetLine(line);
  REQUIRE(line.rfind("[ASTL] ", 0) == 0);
  REQUIRE(line.find(expected_string) != std::string::npos);

  // LogInfo should be able to log"
  logger->LogInfo(test_format, 2);  // NOLINT
  expected_string = "[:::-info-:::] " + test_string + "2";
  scoped_test.LogGetLine(line);
  REQUIRE(line.rfind("[ASTL] ", 0) == 0);
  REQUIRE(line.find(expected_string) != std::string::npos);

  // LogWarning should be able to log
  logger->LogWarning(test_format, 3);  // NOLINT
  expected_string = "[:::-warning-:::] " + test_string + "3";
  scoped_test.LogGetLine(line);
  REQUIRE(line.rfind("[ASTL] ", 0) == 0);
  REQUIRE(line.find(expected_string) != std::string::npos);

  // LogError should be able to log
  logger->LogError(test_format, 4);  // NOLINT
  expected_string = "[:::-error-:::] " + test_string + "4";
  scoped_test.LogGetLine(line);
  REQUIRE(line.rfind("[ASTL] ", 0) == 0);
  REQUIRE(line.find(expected_string) != std::string::npos);

  // LogCritical should be able to log"
  logger->LogCritical(test_format, 5);  // NOLINT
  expected_string = "[:::-critical-:::] " + test_string + "5";
  scoped_test.LogGetLine(line);
  REQUIRE(line.rfind("[ASTL] ", 0) == 0);
  REQUIRE(line.find(expected_string) != std::string::npos);

  // Write should be able to log runtime string with no formatting
  logger->ClearFormatting();
  logger->Write(test_string);
  expected_string                 = test_string;
  std::string not_expected_string = "[:::-critical-:::] " + test_string;
  scoped_test.LogGetLine(line);
  REQUIRE(line.find(expected_string) != std::string::npos);
  REQUIRE(line.find(not_expected_string) == std::string::npos);
}

/* critical level should be logged when log level is critical.
 * All others should not
 */
TEST_CASE("Logger log level critical tests", "[critcal]") {
  std::string logfile_name = "critical_test.log";
  const auto  log_level    = ASTL_LOG_LEVEL_CRITICAL;
  bool        log_console  = false;
  bool        source_loc   = false;

  // format strings must be constexpr for std::format's compile-time check
  std::string                test_string = "This is a critical level test log message: ";
  constexpr std::string_view test_format = "This is a critical level test log message: {:d}";

  LoggerScopedTest scoped_test = LoggerScopedTest(logfile_name, log_level, log_console, source_loc);

  std::shared_ptr<astl::Logger> logger = scoped_test.GetLogger();
  REQUIRE(logger != nullptr);

  logger->SetDefaultFormatting();

  // LogTrace should not be able to log
  logger->LogTrace(test_format, 0);  // NOLINT
  REQUIRE_FALSE(std::filesystem::exists(logfile_name));

  // LogDebug should not be able to log
  logger->LogDebug(test_format, 1);  // NOLINT
  REQUIRE_FALSE(std::filesystem::exists(logfile_name));

  // LogInfo should not be able to log
  logger->LogInfo(test_format, 2);  // NOLINT
  REQUIRE_FALSE(std::filesystem::exists(logfile_name));

  // LogWarning should not be able to log
  logger->LogWarning(test_format, 3);  // NOLINT
  REQUIRE_FALSE(std::filesystem::exists(logfile_name));

  // LogError should not be able to log
  logger->LogError(test_format, 4);  // NOLINT
  REQUIRE_FALSE(std::filesystem::exists(logfile_name));

  // LogCritical should be able to log
  logger->LogCritical(test_format, 5);  // NOLINT
  std::string expected_string = "[:::-critical-:::] " + test_string + "5";
  scoped_test.OpenLog();
  std::string line;
  scoped_test.LogGetLine(line);
  REQUIRE(line.rfind("[ASTL] ", 0) == 0);
  REQUIRE(line.find(expected_string) != std::string::npos);

  // Write should be able to log with no formatting
  logger->ClearFormatting();
  logger->Write(test_string);
  expected_string                 = test_string;
  std::string not_expected_string = "[:::-critical-:::] " + test_string + "6";
  scoped_test.LogGetLine(line);
  REQUIRE(line.find(expected_string) != std::string::npos);
  REQUIRE(line.find(not_expected_string) == std::string::npos);
}

TEST_CASE("Logger with source location", "[src_loc]") {
  std::string logfile_name = "src_loc_test.log";
  const auto  log_level    = ASTL_LOG_LEVEL_TRACE;
  bool        log_console  = false;
  bool        source_loc   = true;

  std::string                test_string = "This is a src loc test log message: ";
  constexpr std::string_view test_format = "This is a src loc test log message: {:d}";

  LoggerScopedTest scoped_test = LoggerScopedTest(logfile_name, log_level, log_console, source_loc);

  std::shared_ptr<astl::Logger> logger = scoped_test.GetLogger();
  REQUIRE(logger != nullptr);

  logger->SetDefaultFormatting();

  // LogTrace should be able to log
  std::source_location src_loc = std::source_location::current();
  logger->LogTrace(src_loc, test_format, 0);  // NOLINT
  uint32_t    line_number   = src_loc.line();
  std::string function_name = src_loc.function_name();
  std::string file_name     = src_loc.file_name();
  file_name                 = file_name.substr(file_name.find_last_of('/') + 1);

  std::string expected_string =
      "[:::-trace-:" + file_name + ":" + std::to_string(line_number) + ":" + function_name + "] " + test_string + "0";

  scoped_test.OpenLog();
  std::string line;
  scoped_test.LogGetLine(line);
  REQUIRE(line.rfind("[ASTL] ", 0) == 0);
  REQUIRE(line.find(expected_string) != std::string::npos);

  // LogDebug should be able to log
  src_loc = std::source_location::current();
  logger->LogDebug(src_loc, test_format, 1);  // NOLINT
  line_number   = src_loc.line();
  function_name = src_loc.function_name();
  file_name     = src_loc.file_name();
  file_name     = file_name.substr(file_name.find_last_of('/') + 1);  // NOLINT
  expected_string =
      "[:::-debug-:" + file_name + ":" + std::to_string(line_number) + ":" + function_name + "] " + test_string + "1";

  scoped_test.LogGetLine(line);
  REQUIRE(line.rfind("[ASTL] ", 0) == 0);
  REQUIRE(line.find(expected_string) != std::string::npos);

  // LogInfo should be able to log
  src_loc = std::source_location::current();
  logger->LogInfo(src_loc, test_format, 2);  // NOLINT
  line_number   = src_loc.line();
  function_name = src_loc.function_name();
  file_name     = src_loc.file_name();
  file_name     = file_name.substr(file_name.find_last_of('/') + 1);  // NOLINT
  expected_string =
      "[:::-info-:" + file_name + ":" + std::to_string(line_number) + ":" + function_name + "] " + test_string + "2";

  scoped_test.LogGetLine(line);
  REQUIRE(line.rfind("[ASTL] ", 0) == 0);
  REQUIRE(line.find(expected_string) != std::string::npos);

  // LogWarning should be able to log
  src_loc = std::source_location::current();
  logger->LogWarning(src_loc, test_format, 3);  // NOLINT
  line_number   = src_loc.line();
  function_name = src_loc.function_name();
  file_name     = src_loc.file_name();
  file_name     = file_name.substr(file_name.find_last_of('/') + 1);  // NOLINT
  expected_string =
      "[:::-warning-:" + file_name + ":" + std::to_string(line_number) + ":" + function_name + "] " + test_string + "3";

  scoped_test.LogGetLine(line);
  REQUIRE(line.rfind("[ASTL] ", 0) == 0);
  REQUIRE(line.find(expected_string) != std::string::npos);

  // LogError should be able to log
  src_loc = std::source_location::current();
  logger->LogError(src_loc, test_format, 4);  // NOLINT
  line_number   = src_loc.line();
  function_name = src_loc.function_name();
  file_name     = src_loc.file_name();
  file_name     = file_name.substr(file_name.find_last_of('/') + 1);  // NOLINT
  expected_string =
      "[:::-error-:" + file_name + ":" + std::to_string(line_number) + ":" + function_name + "] " + test_string + "4";

  scoped_test.LogGetLine(line);
  REQUIRE(line.rfind("[ASTL] ", 0) == 0);
  REQUIRE(line.find(expected_string) != std::string::npos);

  // LogCritical should be able to log
  src_loc = std::source_location::current();
  logger->LogCritical(src_loc, test_format, 5);  // NOLINT
  line_number     = src_loc.line();
  function_name   = src_loc.function_name();
  file_name       = src_loc.file_name();
  file_name       = file_name.substr(file_name.find_last_of('/') + 1);  // NOLINT
  expected_string = "[:::-critical-:" + file_name + ":" + std::to_string(line_number) + ":" + function_name + "] " +
                    test_string + "5";

  scoped_test.LogGetLine(line);
  REQUIRE(line.rfind("[ASTL] ", 0) == 0);
  REQUIRE(line.find(expected_string) != std::string::npos);
}

TEST_CASE("Logger custom component tag", "[logger_component_tag]") {
  const std::string logfile_name = "custom_component_tag_test.log";

  astl::Logger logger(ASTL_LOG_LEVEL_INFO, false, true, logfile_name, "ATX");
  logger.LogInfo("Tagged message");

  std::ifstream logfile(logfile_name);
  REQUIRE(logfile.is_open());

  std::string line;
  REQUIRE(std::getline(logfile, line));
  REQUIRE(line.rfind("[ATX] ", 0) == 0);
  REQUIRE(line.find("[:::-info-:::] Tagged message") != std::string::npos);

  logfile.close();
  std::filesystem::remove(logfile_name);
}

TEST_CASE("Formatted loggers append to shared file", "[logger_append_shared_file]") {
  const std::string logfile_name = "shared_component_tag_test.log";

  {
    astl::Logger astl_logger(ASTL_LOG_LEVEL_INFO, false, true, logfile_name, "ASTL");
    astl::Logger atx_logger(ASTL_LOG_LEVEL_INFO, false, true, logfile_name, "ATX");
    astl_logger.LogInfo("First message");
    atx_logger.LogInfo("Second message");
  }

  std::ifstream logfile(logfile_name);
  REQUIRE(logfile.is_open());

  std::string contents((std::istreambuf_iterator<char>(logfile)), std::istreambuf_iterator<char>());
  REQUIRE(contents.find("[ASTL]") != std::string::npos);
  REQUIRE(contents.find("First message") != std::string::npos);
  REQUIRE(contents.find("[ATX]") != std::string::npos);
  REQUIRE(contents.find("Second message") != std::string::npos);

  logfile.close();
  std::filesystem::remove(logfile_name);
}

TEST_CASE("Formatted logger creates file only after an emitted message", "[logger_lazy_file_creation]") {
  const std::string logfile_name = "lazy_component_tag_test.log";

  std::filesystem::remove(logfile_name);

  astl::Logger logger(ASTL_LOG_LEVEL_CRITICAL, false, true, logfile_name, "ASTL");
  REQUIRE_FALSE(std::filesystem::exists(logfile_name));

  logger.LogInfo("Filtered message");
  REQUIRE_FALSE(std::filesystem::exists(logfile_name));

  logger.LogCritical("Emitted message");
  REQUIRE(std::filesystem::exists(logfile_name));

  std::ifstream logfile(logfile_name);
  REQUIRE(logfile.is_open());

  std::string line;
  REQUIRE(std::getline(logfile, line));
  REQUIRE(line.find("Emitted message") != std::string::npos);

  logfile.close();
  std::filesystem::remove(logfile_name);
}

TEST_CASE("Default logger does not create a log file unless logging is enabled", "[logger_disabled_by_default]") {
  const std::string logfile_name = "disabled_default_logger_test.log";

  std::filesystem::remove(logfile_name);

  astl::Logger logger(astl::kDefaultLogLevel, astl::kDefaultLogConsole, astl::kDefaultFormatting, logfile_name, "ASTL");
  logger.LogCritical("Logging is not enabled");

  REQUIRE_FALSE(std::filesystem::exists(logfile_name));
}

TEST_CASE("An explicit OFF log level does not create a log file", "[logger_disabled_by_environment]") {
  const std::string logfile_name = "disabled_environment_logger_test.log";

  std::filesystem::remove(logfile_name);

  astl::Logger logger(ASTL_LOG_LEVEL_OFF, false, true, logfile_name, "ASTL");
  logger.LogCritical("Logging is explicitly disabled");

  REQUIRE_FALSE(std::filesystem::exists(logfile_name));
}

TEST_CASE("Unformatted writer logger ignores the configured logging destination", "[logger_writer_ignores_env]") {
  const std::string env_logfile_name    = "shared_logging_destination.log";
  const std::string writer_logfile_name = "writer_output_destination.log";

  {
    astl::Logger writer_logger(ASTL_LOG_LEVEL_INFO, false, false, writer_logfile_name, "WRITER");
    writer_logger.Write("writer line");
  }

  std::ifstream writer_log(writer_logfile_name);
  REQUIRE(writer_log.is_open());
  std::string writer_contents((std::istreambuf_iterator<char>(writer_log)), std::istreambuf_iterator<char>());
  REQUIRE(writer_contents.find("writer line") != std::string::npos);
  writer_log.close();

  std::ifstream shared_log(env_logfile_name);
  if (shared_log.is_open()) {
    std::string shared_contents((std::istreambuf_iterator<char>(shared_log)), std::istreambuf_iterator<char>());
    REQUIRE(shared_contents.find("writer line") == std::string::npos);
    shared_log.close();
  }

  std::filesystem::remove(writer_logfile_name);
  std::filesystem::remove(env_logfile_name);
}
