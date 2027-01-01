// SPDX-License-Identifier: MIT
// The quixote program: it runs SQL from -c, a file or stdin, and writes the rows of each statement that returns them
// to stdout as CSV. See docs/design/csv.md, "The command-line program".

#include "csv/write.h"
#include "file_error.h"
#include "path_text.h"
#include "quixote/csv.h"
#include "quixote/error.h"
#include "quixote/file.h"
#include "quixote/query.h"
#include "quixote/runtime.h"
#include "quixote/sql.h"
#include "runtime.h"
#include "sql/ast.h"
#include "write_file.h"
#ifdef QUIXOTE_CLI_PARQUET
#include "quixote/parquet.h"
#endif

#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>

#include "win32.h"
#else
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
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

#ifdef _WIN32
std::string Utf8(const wchar_t* text) {
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  std::string out(size > 0 ? size - 1 : 0, '\0');
  if (size > 1) WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
  return out;
}
#endif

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
  const auto variable = [](const char* name) -> std::optional<std::string> {
#ifdef _WIN32
    const wchar_t* value = _wgetenv(detail::win32::Widen(name).c_str());
    if (!value || !*value) return std::nullopt;
    return Utf8(value);
#else
    const char* value = std::getenv(name);
    if (!value || !*value) return std::nullopt;
    return std::string(value);
#endif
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

// Reads all of a script. False, with errno, if a read fails: a directory, say, or a file system that fails midway.
bool ReadAll(std::FILE* file, std::string& text) {
  char buffer[65536];
  for (;;) {
    const size_t n = std::fread(buffer, 1, sizeof(buffer), file);
    text.append(buffer, n);
    if (n < sizeof(buffer)) break;
  }
  return !std::ferror(file);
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

std::atomic<bool> interrupted{false}, finished{false};
// The session that runs statements, which the interrupt watcher cancels while it holds the lock, so that it stays alive.
// And the spill directory of the program's own choice, which it removes at the end.
std::mutex running_mutex;
Session* running = nullptr;
std::filesystem::path own_spill;

// Ends the program: removes its own spill directory and exits, without tearing down the runtime, whose threads would
// only be joined. Spill files are removed as they are made, so the directory is empty. On POSIX only a directory of this
// user is removed: one of the same name that another user made stays.
//
// After an interrupt a COPY may not be published, and its destructor, which removes its temporary file, does not run, so
// the file is removed here. That can wait for a write that is stalled on a slow disk, so it runs on a thread of its own,
// for at most 200 ms. A run that was not interrupted has published or removed every output.
[[noreturn]] void End(int code) {
  // If no thread can be started, the files stay: removing them here could wait without end.
  if (interrupted.load()) try {
    const auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread([done] {
      detail::DiscardUnpublishedFiles();
      done->store(true);
    }).detach();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    while (!done->load() && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  } catch (...) {
  }
  std::filesystem::path spill;
  {
    std::lock_guard lock(running_mutex);
    spill = own_spill;
  }
  if (!spill.empty()) {
#ifdef _WIN32
    std::error_code ignored;
    std::filesystem::remove(spill, ignored);
#else
    struct stat status;
    if (lstat(spill.c_str(), &status) == 0 && S_ISDIR(status.st_mode) && status.st_uid == geteuid()) rmdir(spill.c_str());
#endif
  }
  std::fflush(stdout);
  std::fflush(stderr);
  std::_Exit(interrupted.load() ? kInterrupted : code);
}
#ifndef _WIN32
// The thread that is in a write to stdout, which may wait for a reader that does not read: the watcher interrupts it.
std::atomic<bool> writing{false};
pthread_t writer{};
#endif

// Standard output, written as the rows come, with no buffer of its own: each write is a slice of the CSV writer.
class Stdout final : public OutputFile {
 public:
  void Write(std::span<const std::byte> bytes, const CancelToken&) override {
    const auto* data = reinterpret_cast<const char*>(bytes.data());
    size_t left = bytes.size();
#ifndef _WIN32
    writer = pthread_self();
    writing.store(true, std::memory_order_release);
    struct Done {
      ~Done() { writing.store(false, std::memory_order_release); }
    } done;
#endif
    while (left) {
      if (interrupted.load()) throw EngineError(ErrorCode::Cancelled, "interrupted");
#ifdef _WIN32
      const int n = _write(1, data, static_cast<unsigned>(std::min<size_t>(left, 1 << 30)));
#else
      const ssize_t n = ::write(1, data, left);
#endif
      if (n < 0) {
        if (errno == EINTR) continue;
        if (errno == EPIPE) throw ClosedPipe();
#ifdef _WIN32
        // Windows says a pipe whose reader has gone is out of data; its C library calls that EINVAL.
        if (_doserrno == ERROR_NO_DATA || _doserrno == ERROR_BROKEN_PIPE) throw ClosedPipe();
#endif
        throw EngineError(ErrorCode::IO, std::string("cannot write to stdout: ") + std::strerror(errno));
      }
      data += n;
      left -= static_cast<size_t>(n);
    }
  }
  void Finish(const CancelToken&) override {}
  void Abandon() noexcept override {}
};

// After an interrupt: cancel what runs, again and again, since a statement may start just after a cancel, and wake a
// write to stdout that waits, until the program has finished its statements. If they have not finished a second later,
// the program ends anyway: a thread can wait where nothing wakes it, as in COPY's own write to a stdout that nobody
// reads, or in a read of a stdin where no data comes.
void CancelUntilFinished() {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (!finished.load()) {
    {
      std::lock_guard lock(running_mutex);
      if (running) running->Cancel();
#ifndef _WIN32
      if (writing.load(std::memory_order_acquire)) pthread_kill(writer, SIGUSR1);
#endif
    }
    if (std::chrono::steady_clock::now() >= deadline) End(kInterrupted);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

#ifndef _WIN32
void Wake(int) {}

// SIGINT is blocked in every thread, and this one waits for it: it cancels the session, which a signal handler cannot.
// Then it lets the next SIGINT through, which ends the program at once.
void WatchInterrupts(sigset_t set) {
  int signal = 0;
  while (sigwait(&set, &signal) != 0) {
  }
  interrupted.store(true);
  pthread_sigmask(SIG_UNBLOCK, &set, nullptr);
  CancelUntilFinished();
}
#else
// Windows runs one control handler at a time, so this one returns at once and cancels from a thread of its own; a second
// Ctrl-C ends the program at once.
BOOL WINAPI OnControl(DWORD kind) {
  if (kind != CTRL_C_EVENT && kind != CTRL_BREAK_EVENT) return FALSE;
  if (interrupted.exchange(true)) End(kInterrupted);
  std::thread(CancelUntilFinished).detach();
  return TRUE;
}
#endif

// Whether an error is a closed pipe on stdout, which COPY ... TO '/dev/stdout' writes to by its own descriptor.
bool ClosedStdout(const std::exception& error) {
  const auto* file = dynamic_cast<const detail::FileError*>(&error);
  return file && file->error() == std::errc::broken_pipe && detail::DescriptorOf(file->path()) == 1;
}

int Run(int argc, char** argv) {
#ifdef _WIN32
  _setmode(1, _O_BINARY);
  SetConsoleOutputCP(CP_UTF8);
  SetConsoleCtrlHandler(OnControl, TRUE);
#else
  // A closed stdout is EPIPE from write(), not a signal that ends the program.
  signal(SIGPIPE, SIG_IGN);
#ifdef F_SETPIPE_SZ
  // Linux gives a pipe 64 KiB, and a write waits each time that is full. This is the most that it gives any user; the call
  // fails, and changes nothing, when stdout is no pipe.
  fcntl(1, F_SETPIPE_SZ, 1 << 20);
#endif
#endif
  const Arguments args = Parse(argc, argv);

  std::string text;
  if (args.sql) {
    text = *args.sql;
  } else {
    const bool from_stdin = !args.script || *args.script == "-";
    const std::string name = from_stdin ? "stdin" : "'" + *args.script + "'";
#ifdef _WIN32
    std::FILE* file = from_stdin ? stdin : _wfopen(detail::win32::Widen(*args.script).c_str(), L"rb");
#else
    std::FILE* file = from_stdin ? stdin : std::fopen(args.script->c_str(), "rb");
#endif
    if (!file) {
      Print(stderr, "quixote: cannot open " + name + ": " + std::strerror(errno) + "\n");
      return kFailed;
    }
    errno = 0;
    const bool read = ReadAll(file, text);
    const int error = errno;
    if (!from_stdin) std::fclose(file);
    if (!read) {
      Print(stderr, "quixote: cannot read " + name + ": " + std::strerror(error ? error : EIO) + "\n");
      return kFailed;
    }
  }

#ifndef _WIN32
  // Before any other thread starts, so that all of them leave SIGINT to the watcher. A SIGINT that the parent ignores, as
  // a shell does for a job in the background, stays ignored. SIGUSR1 wakes a write that waits, without SA_RESTART.
  struct sigaction current {};
  if (sigaction(SIGINT, nullptr, &current) == 0 && current.sa_handler != SIG_IGN) {
    struct sigaction wake {};
    wake.sa_handler = Wake;
    sigemptyset(&wake.sa_mask);
    sigaction(SIGUSR1, &wake, nullptr);
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    pthread_sigmask(SIG_BLOCK, &set, nullptr);
    std::thread(WatchInterrupts, set).detach();
  }
#endif

  int status = 0;
  // Every statement has ended and its output is written.
  const auto end = [](int code) {
    finished.store(true);
    End(code);
  };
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
      options.spill_directory = detail::PathFromText(*args.spill_dir);
    } else {
      // A directory of this process alone, made at the first spill and removed at exit; spill files are removed as they
      // are made. Most runs never spill, and making and checking it took a quarter of a millisecond. So a query that
      // does not spill also runs where it cannot be made, as on a read-only file system; one that spills reports why.
      // Resolved, because the runtime refuses a path through a link, such as /var on macOS.
      std::error_code error;
      auto base = std::filesystem::temp_directory_path(error);
      if (!error) base = std::filesystem::canonical(base, error);
      if (!error) {
#ifdef _WIN32
        auto spill = base / ("quixote-" + std::to_string(GetCurrentProcessId()));
#else
        auto spill = base / ("quixote-" + std::to_string(getpid()));
#endif
        options.spill_directory = spill;
        std::lock_guard lock(running_mutex);
        own_spill = std::move(spill);
      }
    }
    // A directory that is given is checked now, as by any runtime.
    auto runtime = detail::RuntimeAccess::MakeForProgram(options, !args.spill_dir);
    Session session(runtime, RuntimeOptions::DefaultQueryMemoryLimit(options.memory_limit));
    // One query runs at a time, and nothing it calls starts another, so it can have some of what those would get.
    detail::RuntimeAccess::LetQueriesGrow(session);
    EnableCsvSql(session);
#ifdef QUIXOTE_CLI_PARQUET
    EnableParquetSql(session);
#endif
    {
      std::lock_guard lock(running_mutex);
      running = &session;
    }
    struct Clear {
      ~Clear() {
        std::lock_guard lock(running_mutex);
        running = nullptr;
      }
    } clear;

    const auto statements = Blank(text) ? std::vector<sql::StatementAst>{} : sql::ParseScript(text);
    const auto out = std::make_shared<Stdout>();
    const CsvWriteOptions csv;
    const std::function<bool()> cancelled = [] { return interrupted.load(); };
    for (const auto& statement : statements) {
      if (interrupted.load()) break;
      if (sql::ProducesRows(statement)) {
        detail::csv::WriteToFile(sql::PlanStatement(session, statement, {}), out, csv, {}, false);
        continue;
      }
      const auto result = sql::ExecuteStatement(session, statement, {}, {}, {}, cancelled);
      if (result.table) detail::csv::WriteToFile(session.FromTable(*result.table), out, csv, {}, false);
    }
    end(0);
  } catch (const ClosedPipe&) {
    status = 0;
  } catch (const std::exception& error) {
    if (!interrupted.load() && !ClosedStdout(error)) {
      Print(stderr, std::string("quixote: ") + error.what() + "\n");
      status = kFailed;
    }
  }
  end(status);
  return status;  // not reached
}

}  // namespace

#ifdef _WIN32
// The arguments as UTF-16, converted to UTF-8, which is what SQL and paths are within the program.
int wmain(int argc, wchar_t** wargv) {
  std::vector<std::string> args;
  for (int i = 0; i < argc; ++i) args.push_back(Utf8(wargv[i]));
  std::vector<char*> argv;
  for (auto& arg : args) argv.push_back(arg.data());
  argv.push_back(nullptr);
  return Run(argc, argv.data());
}
#else
int main(int argc, char** argv) { return Run(argc, argv); }
#endif
