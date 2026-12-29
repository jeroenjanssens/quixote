// SPDX-License-Identifier: MIT
// The quixote program: it runs SQL from -c, a file or stdin, and writes the rows of each statement that returns them
// to stdout as CSV. See docs/design/csv.md, "The command-line program".

#include "quixote/csv.h"
#include "quixote/error.h"
#include "quixote/file.h"
#include "quixote/query.h"
#include "quixote/runtime.h"
#include "quixote/sql.h"
#include "sql/ast.h"
#ifdef QUIXOTE_CLI_PARQUET
#include "quixote/parquet.h"
#endif

#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#endif

#ifndef QUIXOTE_VERSION
#define QUIXOTE_VERSION "unknown"
#endif

namespace {

using namespace quixote;

constexpr int kFailed = 1, kWrongArguments = 2, kInterrupted = 130;

constexpr const char* kHelp =
    "Usage: quixote [options] [-c SQL | script.sql | -]\n"
    "\n"
    "Runs SQL statements in order and writes the rows of each one that returns rows to stdout\n"
    "as CSV with a header. The statements come from -c, from a file, or from stdin.\n"
    "Other formats are written with COPY ... TO 'file'.\n"
    "\n"
    "Options:\n"
    "  -c SQL               run these statements\n"
    "  --threads N          use N CPU threads (QUIXOTE_THREADS); by default those of the host\n"
    "  --memory-limit SIZE  use at most SIZE of memory, such as 8GB or 512MiB\n"
    "                       (QUIXOTE_MEMORY_LIMIT); by default 80% of the host's\n"
    "  --spill-dir DIR      write temporary files to DIR (QUIXOTE_SPILL_DIR); by default a\n"
    "                       directory under $TMPDIR that is removed at exit\n"
    "  --version            print the version\n"
    "  --help               print this help\n"
    "\n"
    "Exit status: 0 on success, also when the reader of stdout stops early; 1 when a statement\n"
    "fails; 2 for a wrong argument; 130 when interrupted.\n";

void Print(std::FILE* file, std::string_view text) { std::fwrite(text.data(), 1, text.size(), file); }

[[noreturn]] void WrongArgument(const std::string& message) {
  Print(stderr, "quixote: " + message + "\nTry 'quixote --help'.\n");
  std::exit(kWrongArguments);
}

// A size such as 1000, 64MB, 1.5GB or 512MiB: units of 1000 or of 1024 bytes, as in DuckDB.
std::optional<uint64_t> ParseSize(std::string_view text) {
  size_t digits = 0;
  while (digits < text.size() && ((text[digits] >= '0' && text[digits] <= '9') || text[digits] == '.')) ++digits;
  if (!digits) return std::nullopt;
  // strtod, since macOS before 26 has no from_chars for doubles; the program never sets a locale.
  const std::string number_text(text.substr(0, digits));
  char* end = nullptr;
  const double number = std::strtod(number_text.c_str(), &end);
  if (end != number_text.c_str() + number_text.size()) return std::nullopt;
  std::string unit;
  for (char c : text.substr(digits))
    if (c != ' ') unit += static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
  struct Unit {
    const char* name;
    double bytes;
  };
  static constexpr Unit units[] = {{"", 1},          {"B", 1},          {"KB", 1e3},       {"MB", 1e6},
                                   {"GB", 1e9},      {"TB", 1e12},      {"KIB", 1024.0},   {"MIB", 1048576.0},
                                   {"GIB", 1073741824.0}, {"TIB", 1099511627776.0}};
  for (const auto& u : units)
    if (unit == u.name) {
      const double bytes = number * u.bytes;
      if (bytes < 1 || bytes > 1.8e19) return std::nullopt;
      return static_cast<uint64_t>(bytes);
    }
  return std::nullopt;
}

std::optional<size_t> ParseThreads(std::string_view text) {
  size_t threads = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), threads);
  if (error != std::errc() || end != text.data() + text.size() || threads == 0 || threads > 4096) return std::nullopt;
  return threads;
}

struct Arguments {
  std::optional<std::string> sql, script;
  std::optional<size_t> threads;
  std::optional<uint64_t> memory_limit;
  std::optional<std::string> spill_dir;
};

Arguments Parse(int argc, char** argv) {
  Arguments args;
  for (int i = 1; i < argc; ++i) {
    std::string_view arg = argv[i];
    std::optional<std::string_view> inline_value;
    if (arg.rfind("--", 0) == 0) {
      if (const auto equals = arg.find('='); equals != std::string_view::npos) {
        inline_value = arg.substr(equals + 1);
        arg = arg.substr(0, equals);
      }
    }
    const auto value = [&]() -> std::string_view {
      if (inline_value) return *inline_value;
      if (i + 1 >= argc) WrongArgument(std::string(arg) + " needs a value");
      return argv[++i];
    };
    if (arg == "--help" || arg == "-h") {
      Print(stdout, kHelp);
      std::exit(0);
    } else if (arg == "--version") {
      Print(stdout, "quixote " QUIXOTE_VERSION "\n");
      std::exit(0);
    } else if (arg == "-c") {
      if (args.sql || args.script) WrongArgument("give one of -c and a script");
      args.sql = std::string(value());
    } else if (arg == "--threads") {
      const auto text = value();
      args.threads = ParseThreads(text);
      if (!args.threads) WrongArgument("--threads is a number of threads from 1, not '" + std::string(text) + "'");
    } else if (arg == "--memory-limit") {
      const auto text = value();
      args.memory_limit = ParseSize(text);
      if (!args.memory_limit) WrongArgument("--memory-limit is a size such as 8GB or 512MiB, not '" + std::string(text) + "'");
    } else if (arg == "--spill-dir") {
      args.spill_dir = std::string(value());
      if (args.spill_dir->empty()) WrongArgument("--spill-dir needs a directory");
    } else if (arg != "-" && arg.size() > 1 && arg[0] == '-') {
      WrongArgument("unknown option '" + std::string(arg) + "'");
    } else {
      if (args.sql || args.script) WrongArgument("give one of -c and a script");
      args.script = std::string(arg);
    }
  }
  // The variables, where no option is given.
  const auto variable = [](const char* name) -> std::optional<std::string_view> {
    const char* value = std::getenv(name);
    if (!value || !*value) return std::nullopt;
    return std::string_view(value);
  };
  if (!args.threads)
    if (const auto text = variable("QUIXOTE_THREADS")) {
      args.threads = ParseThreads(*text);
      if (!args.threads) WrongArgument("QUIXOTE_THREADS is a number of threads from 1, not '" + std::string(*text) + "'");
    }
  if (!args.memory_limit)
    if (const auto text = variable("QUIXOTE_MEMORY_LIMIT")) {
      args.memory_limit = ParseSize(*text);
      if (!args.memory_limit)
        WrongArgument("QUIXOTE_MEMORY_LIMIT is a size such as 8GB or 512MiB, not '" + std::string(*text) + "'");
    }
  if (!args.spill_dir)
    if (const auto text = variable("QUIXOTE_SPILL_DIR")) args.spill_dir = std::string(*text);
  return args;
}

std::string ReadAll(std::FILE* file) {
  std::string text;
  char buffer[65536];
  for (;;) {
    const size_t n = std::fread(buffer, 1, sizeof(buffer), file);
    text.append(buffer, n);
    if (n < sizeof(buffer)) break;
  }
  return text;
}

// Whether a script has nothing but spaces, semicolons and comments, which is nothing to run.
bool Blank(std::string_view text) {
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v' || c == ';') continue;
    if (text.substr(i, 2) == "--") {
      i = text.find('\n', i);
      if (i == std::string_view::npos) return true;
      continue;
    }
    if (text.substr(i, 2) == "/*") {
      i = text.find("*/", i + 2);
      if (i == std::string_view::npos) return false;  // the parser reports it
      ++i;
      continue;
    }
    return false;
  }
  return true;
}

// The reader of stdout has gone away, as with `| head`: the query is cancelled and the program ends quietly.
struct ClosedPipe : std::exception {
  const char* what() const noexcept override { return "stdout was closed"; }
};

// Standard output, written as the rows come, with no buffer of its own: each write is a slice of the CSV writer.
class Stdout final : public OutputFile {
 public:
  void Write(std::span<const std::byte> bytes, const CancelToken&) override {
    const auto* data = reinterpret_cast<const char*>(bytes.data());
    size_t left = bytes.size();
    while (left) {
#ifdef _WIN32
      const int n = _write(1, data, static_cast<unsigned>(std::min<size_t>(left, 1 << 30)));
#else
      const ssize_t n = ::write(1, data, left);
#endif
      if (n < 0) {
        if (errno == EINTR) continue;
        if (errno == EPIPE) throw ClosedPipe();
        throw EngineError(ErrorCode::IO, std::string("cannot write to stdout: ") + std::strerror(errno));
      }
      data += n;
      left -= static_cast<size_t>(n);
    }
  }
  void Finish(const CancelToken&) override {}
  void Abandon() noexcept override {}
};

std::atomic<bool> interrupted{false};
std::atomic<Session*> running{nullptr};

#ifndef _WIN32
// SIGINT is blocked in every thread, and this one waits for it: it cancels the session, which a signal handler cannot.
// A second SIGINT ends the program at once.
void WatchInterrupts(sigset_t set) {
  for (;;) {
    int signal = 0;
    if (sigwait(&set, &signal) != 0) continue;
    if (interrupted.exchange(true)) _exit(kInterrupted);
    if (auto* session = running.load()) session->Cancel();
  }
}
#else
BOOL WINAPI OnControl(DWORD kind) {
  if (kind != CTRL_C_EVENT && kind != CTRL_BREAK_EVENT) return FALSE;
  if (interrupted.exchange(true)) _exit(kInterrupted);
  if (auto* session = running.load()) session->Cancel();
  return TRUE;
}
#endif

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
  _setmode(1, _O_BINARY);
  SetConsoleOutputCP(CP_UTF8);
  SetConsoleCtrlHandler(OnControl, TRUE);
#else
  // A closed stdout is EPIPE from write(), not a signal that ends the program.
  signal(SIGPIPE, SIG_IGN);
#endif
  const Arguments args = Parse(argc, argv);

  std::string text;
  if (args.sql) {
    text = *args.sql;
  } else if (args.script && *args.script != "-") {
    std::FILE* file = std::fopen(args.script->c_str(), "rb");
    if (!file) {
      Print(stderr, "quixote: cannot open '" + *args.script + "': " + std::strerror(errno) + "\n");
      return kFailed;
    }
    text = ReadAll(file);
    std::fclose(file);
  } else {
    text = ReadAll(stdin);
  }

#ifndef _WIN32
  // Before any other thread starts, so that all of them leave SIGINT to the watcher. A SIGINT that the parent ignores, as
  // a shell does for a job in the background, stays ignored.
  struct sigaction current {};
  if (sigaction(SIGINT, nullptr, &current) == 0 && current.sa_handler != SIG_IGN) {
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    pthread_sigmask(SIG_BLOCK, &set, nullptr);
    std::thread(WatchInterrupts, set).detach();
  }
#endif

  int status = 0;
  std::filesystem::path own_spill;
  try {
    auto options = RuntimeOptions::HostDefaults();
    if (args.threads) {
      options.cpu_threads = *args.threads;
      options.io_threads = RuntimeOptions::DefaultIoThreads(*args.threads);
    }
    if (args.memory_limit) {
      options.memory_limit = *args.memory_limit;
      options.kept_memory_limit = RuntimeOptions::DefaultKeptMemoryLimit(*args.memory_limit);
    }
    if (args.spill_dir) {
      options.spill_directory = *args.spill_dir;
    } else {
      // A directory of this process alone, removed at exit. Spill files are removed as they are made.
      // Resolved, because the runtime refuses a path through a link, such as /var on macOS.
      std::error_code error;
      auto base = std::filesystem::temp_directory_path(error);
      if (!error) base = std::filesystem::canonical(base, error);
      if (!error) {
#ifdef _WIN32
        own_spill = base / ("quixote-" + std::to_string(GetCurrentProcessId()));
#else
        own_spill = base / ("quixote-" + std::to_string(getpid()));
#endif
        options.spill_directory = own_spill;
      }
    }
    auto runtime = Runtime::Make(options);
    Session session(runtime, RuntimeOptions::DefaultQueryMemoryLimit(options.memory_limit));
    EnableCsvSql(session);
#ifdef QUIXOTE_CLI_PARQUET
    EnableParquetSql(session);
#endif
    running.store(&session);
    struct Clear {
      ~Clear() { running.store(nullptr); }
    } clear;

    const auto statements = Blank(text) ? std::vector<sql::StatementAst>{} : sql::ParseScript(text);
    const auto out = std::make_shared<Stdout>();
    const CsvWriteOptions csv;
    for (const auto& statement : statements) {
      if (interrupted.load()) break;
      if (sql::ProducesRows(statement)) {
        WriteCsv(sql::PlanStatement(session, statement, {}), out, csv);
        continue;
      }
      const auto result = sql::ExecuteStatement(session, statement, {}, {});
      if (result.table) WriteCsv(session.FromTable(*result.table), out, csv);
    }
  } catch (const ClosedPipe&) {
    status = 0;
  } catch (const std::exception& error) {
    if (!interrupted.load()) {
      Print(stderr, std::string("quixote: ") + error.what() + "\n");
      status = kFailed;
    }
  }
  if (!own_spill.empty()) {
    std::error_code ignored;
    std::filesystem::remove(own_spill, ignored);
  }
  if (interrupted.load()) return kInterrupted;
  return status;
}
