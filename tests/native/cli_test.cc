// SPDX-License-Identifier: MIT
// What a user of the quixote program sees: rows as CSV on stdout, errors on stderr, exit statuses, statements from -c,
// a file and stdin, the options and their variables, and a reader that stops early. The first argument is the
// program, the second the folder of CSV fixtures.

#include "check.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

extern char** environ;

namespace {

std::string program, fixtures;

struct Run {
  int status = -1;  // the exit status, or 128 + the signal
  std::string out, err;
};

struct Spawn {
  std::vector<std::string> args;
  std::string input;
  std::vector<std::string> env;  // added to the environment
  // Close stdout after this many bytes, as `| head -c` does.
  std::size_t read_at_most = std::string::npos;
  // Keep stdout open without reading it, as a pager does that waits for a key.
  bool hold_stdout = false;
  // Keep stdin open after the input, as a terminal does where nothing more is typed.
  bool hold_stdin = false;
  // Send SIGINT after this long, as Ctrl-C does.
  std::optional<std::chrono::milliseconds> interrupt_after;
};

Run Start(const Spawn& spawn) {
  int in[2], out[2], err[2];
  CHECK(pipe(in) == 0 && pipe(out) == 0 && pipe(err) == 0);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, in[0], 0);
  posix_spawn_file_actions_adddup2(&actions, out[1], 1);
  posix_spawn_file_actions_adddup2(&actions, err[1], 2);
  for (int fd : {in[0], in[1], out[0], out[1], err[0], err[1]}) posix_spawn_file_actions_addclose(&actions, fd);
  std::vector<std::string> args{program};
  args.insert(args.end(), spawn.args.begin(), spawn.args.end());
  std::vector<char*> argv;
  for (auto& arg : args) argv.push_back(arg.data());
  argv.push_back(nullptr);
  // The environment without QUIXOTE_ variables, and with those of the test in place of any of the same name.
  const auto set_here = [&](const char* entry) {
    for (const auto& own : spawn.env) {
      const auto name = own.substr(0, own.find('=') + 1);
      if (std::strncmp(entry, name.c_str(), name.size()) == 0) return true;
    }
    return false;
  };
  std::vector<std::string> env;
  for (char** e = environ; *e; ++e)
    if (std::strncmp(*e, "QUIXOTE_", 8) != 0 && !set_here(*e)) env.emplace_back(*e);
  env.insert(env.end(), spawn.env.begin(), spawn.env.end());
  std::vector<char*> envp;
  for (auto& e : env) envp.push_back(e.data());
  envp.push_back(nullptr);
  // SIGINT as at a terminal, whatever this test inherited.
  posix_spawnattr_t attributes;
  posix_spawnattr_init(&attributes);
  sigset_t defaults;
  sigemptyset(&defaults);
  sigaddset(&defaults, SIGINT);
  posix_spawnattr_setsigdefault(&attributes, &defaults);
  posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGDEF);
  pid_t pid;
  CHECK(posix_spawn(&pid, program.c_str(), &actions, &attributes, argv.data(), envp.data()) == 0);
  posix_spawn_file_actions_destroy(&actions);
  posix_spawnattr_destroy(&attributes);
  const auto started = std::chrono::steady_clock::now();
  bool interrupted = false;
  close(in[0]);
  close(out[1]);
  close(err[1]);
  // The parent must not die of a write to a program that has exited.
  signal(SIGPIPE, SIG_IGN);
  std::size_t written = 0;
  if (spawn.input.empty() && !spawn.hold_stdin) close(in[1]);
  Run run;
  int out_fd = out[0], err_fd = err[0], in_fd = spawn.input.empty() ? -1 : in[1];
  const int held_in = spawn.hold_stdin ? in[1] : -1;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (out_fd >= 0 || err_fd >= 0) {
    CHECK(std::chrono::steady_clock::now() < deadline);
    if (spawn.interrupt_after && !interrupted && std::chrono::steady_clock::now() - started >= *spawn.interrupt_after) {
      kill(pid, SIGINT);
      interrupted = true;
    }
    std::vector<pollfd> fds;
    if (out_fd >= 0 && !spawn.hold_stdout) fds.push_back({out_fd, POLLIN, 0});
    if (spawn.hold_stdout && err_fd < 0 && out_fd >= 0) {
      close(out_fd);
      out_fd = -1;
      break;
    }
    if (err_fd >= 0) fds.push_back({err_fd, POLLIN, 0});
    if (in_fd >= 0) fds.push_back({in_fd, POLLOUT, 0});
    CHECK(poll(fds.data(), fds.size(), 50) >= 0);
    for (const auto& p : fds) {
      if (!p.revents) continue;
      if (p.fd == in_fd) {
        const auto n = write(in_fd, spawn.input.data() + written, spawn.input.size() - written);
        if (n > 0) written += static_cast<std::size_t>(n);
        if (n <= 0 || written == spawn.input.size()) {
          if (in_fd != held_in) close(in_fd);
          in_fd = -1;
        }
        continue;
      }
      char buffer[65536];
      const auto n = read(p.fd, buffer, sizeof(buffer));
      auto& text = p.fd == out_fd ? run.out : run.err;
      if (n > 0) text.append(buffer, static_cast<std::size_t>(n));
      if (n <= 0 || (p.fd == out_fd && run.out.size() >= spawn.read_at_most)) {
        close(p.fd);
        (p.fd == out_fd ? out_fd : err_fd) = -1;
      }
    }
  }
  if (in_fd >= 0) close(in_fd);
  if (held_in >= 0) close(held_in);
  int status = 0;
  CHECK(waitpid(pid, &status, 0) == pid);
  run.status = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  return run;
}

Run Sql(const std::string& sql, std::vector<std::string> env = {}) {
  return Start({.args = {"-c", sql}, .env = std::move(env)});
}

bool Contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void Expect(const Run& run, int status, const std::string& out, const std::string& what) {
  if (run.status != status || run.out != out) {
    std::fprintf(stderr, "%s\n  status %d (want %d)\n  stdout '%s'\n  want   '%s'\n  stderr '%s'\n", what.c_str(),
                 run.status, status, run.out.substr(0, 400).c_str(), out.substr(0, 400).c_str(),
                 run.err.substr(0, 400).c_str());
  }
  CHECK(run.status == status && run.out == out);
}

}  // namespace

int main(int argc, char** argv) {
  CHECK(argc == 3);
  program = argv[1];
  fixtures = argv[2];
  const auto folder = std::filesystem::temp_directory_path() /
                      ("quixote_cli_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(folder);

  // Rows go to stdout as CSV with a header, and nothing goes to stderr.
  {
    const auto run = Sql("SELECT 1 AS one, 'x,y' AS b, NULL AS c, 2.5 AS d");
    Expect(run, 0, "one,b,c,d\n1,\"x,y\",,2.5\n", "one row");
    CHECK(run.err.empty());
  }
  // A result without rows has its header.
  Expect(Sql("SELECT 1 AS a WHERE false"), 0, "a\n", "no rows");
  // The statements run in order; each that returns rows writes its own table.
  Expect(Sql("CREATE TABLE t AS SELECT 7 AS a; SELECT a FROM t; INSERT INTO t VALUES (8); SELECT count(*) AS n FROM t"),
         0, "a\n7\nn\n2\n", "several statements");
  // Many rows, in order.
  {
    std::string want = "i\n";
    for (int i = 0; i < 200000; ++i) want += std::to_string(i) + "\n";
    Expect(Sql("SELECT range AS i FROM range(200000)"), 0, want, "many rows");
  }
  // A CSV file, by its path.
  Expect(Sql("SELECT count(*) AS n FROM '" + fixtures + "/plain.csv'"), 0, "n\n3\n", "a CSV file");
  // CSV on stdin, also in gzip, which is inflated as it is read.
  {
    std::ifstream file(fixtures + "/plain.csv.gz", std::ios::binary);
    const std::string gzip{std::istreambuf_iterator<char>(file), {}};
    Expect(Start({.args = {"-c", "SELECT count(*) AS n FROM '/dev/stdin'"}, .input = gzip}), 0, "n\n3\n", "gzip on stdin");
    Expect(Start({.args = {"-c", "SELECT count(*) AS n FROM '/dev/stdin'"}, .input = "a\n1\n2\n"}), 0, "n\n2\n",
           "CSV on stdin");
    // Stdin can be read only once.
    const auto twice = Start({.args = {"-c", "SELECT count(*) AS n FROM '/dev/stdin' x, '/dev/stdin' y"}, .input = "a\n1\n"});
    CHECK(twice.status == 1 && Contains(twice.err, "can be read only once"));
  }
  // A query that needs only the first rows of stdin ends without waiting for the rest, which never comes here.
  {
    std::string rows = "a,b\n";
    while (rows.size() < (uint64_t{20} << 20)) rows += "1234567,abcdefgh\n";
    // Also after a filter, where the scan reads ahead, and a read that waits for the writer has to stop.
    for (const std::string sql : {"SELECT a FROM '/dev/stdin' LIMIT 2", "SELECT a FROM '/dev/stdin' WHERE a > 0 LIMIT 2"}) {
      const auto started = std::chrono::steady_clock::now();
      Expect(Start({.args = {"-c", sql}, .input = rows, .hold_stdin = true}), 0, "a\n1234567\n1234567\n",
             "the first rows of stdin: " + sql);
      CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(10));
    }
  }
  // COPY writes a file and nothing to stdout.
  {
    const auto path = (folder / "out.csv").string();
    Expect(Sql("COPY (SELECT 1 AS a) TO '" + path + "'"), 0, "", "COPY");
    std::ifstream file(path);
    CHECK(std::string(std::istreambuf_iterator<char>(file), {}) == "a\n1\n");
  }
  // EXPLAIN and DESCRIBE return rows too.
  CHECK(Contains(Sql("DESCRIBE SELECT 1 AS a").out, "a"));

  // Statements from a file, and from stdin.
  {
    const auto path = folder / "script.sql";
    std::ofstream(path) << "SELECT 1 AS a;\n-- a comment\nSELECT 2 AS b;\n";
    Expect(Start({.args = {path.string()}}), 0, "a\n1\nb\n2\n", "a script file");
    Expect(Start({.input = "SELECT 3 AS c;\n"}), 0, "c\n3\n", "stdin");
    Expect(Start({.args = {"-"}, .input = "SELECT 4 AS d"}), 0, "d\n4\n", "stdin as -");
  }
  // An empty script does nothing.
  Expect(Sql(""), 0, "", "empty");
  Expect(Start({.input = "  -- nothing\n"}), 0, "", "only a comment");

  // An error goes to stderr with status 1. Rows written before it stay, and later statements do not run.
  {
    const auto run = Sql("SELECT 1 AS a; SELECT nope; SELECT 3 AS c");
    Expect(run, 1, "a\n1\n", "an error after rows");
    CHECK(Contains(run.err, "nope"));
    CHECK(run.err.back() == '\n');
  }
  {
    const auto run = Sql("SELECT * FROM 'missing.csv'");
    Expect(run, 1, "", "a missing file");
    CHECK(Contains(run.err, "missing.csv"));
  }
  // An error in the middle of the rows: what was written before it stays, which can be nothing yet.
  {
    const auto run = Sql("SELECT 10 % (range - 150000) AS q FROM range(200000)");
    CHECK(run.status == 1 && !run.err.empty());
    CHECK(run.out.empty() || run.out.rfind("q\n", 0) == 0);
  }
  {
    const auto run = Start({.args = {(folder / "missing.sql").string()}});
    CHECK(run.status == 1 && Contains(run.err, "missing.sql"));
    // A script that cannot be read is no empty script.
    const auto directory = Start({.args = {folder.string()}});
    CHECK(directory.status == 1 && Contains(directory.err, folder.string()));
  }

  // A wrong argument exits with 2.
  for (const auto& args : std::vector<std::vector<std::string>>{
           {"--bogus"}, {"-c"}, {"--threads", "x"}, {"--threads", "0"}, {"--threads"}, {"--memory-limit", "lots"},
           {"--memory-limit", "-1"}, {"a.sql", "b.sql"}, {"-c", "SELECT 1", "a.sql"}}) {
    const auto run = Start({.args = args});
    std::string joined;
    for (const auto& arg : args) joined += arg + " ";
    Expect(run, 2, "", "wrong arguments " + joined);
    CHECK(!run.err.empty());
  }
  {
    const auto run = Sql("SELECT 1", {"QUIXOTE_THREADS=many"});
    CHECK(run.status == 2 && Contains(run.err, "QUIXOTE_THREADS"));
  }

  // Without a temporary directory to write to, a query that does not spill still runs.
  {
    const auto locked = folder / "locked";
    std::filesystem::create_directories(locked);
    std::filesystem::permissions(locked, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
    Expect(Sql("SELECT 1 AS a", {"TMPDIR=" + locked.string()}), 0, "a\n1\n", "an unwritable TMPDIR");
    // The directory is made at the first spill, so a query that spills says why it cannot. Root can write there.
    if (geteuid() != 0) {
      const auto spill = Start({.args = {"--memory-limit", "64MB", "-c",
                                         "SELECT count(*) AS n FROM (SELECT md5(range::VARCHAR) AS h FROM range(3000000) ORDER BY h)"},
                                .env = {"TMPDIR=" + locked.string()}});
      Expect(spill, 1, spill.out.empty() ? "" : "n\n", "a spill to an unwritable TMPDIR");  // perhaps the header
      CHECK(Contains(spill.err, std::filesystem::canonical(locked).string()));
      // A query that is alone gets up to half of the limit before it goes there. This one needs more than a quarter.
      Expect(Start({.args = {"--threads", "2", "--memory-limit", "320MB", "-c",
                             "SELECT count(*) AS n FROM (SELECT md5(range::VARCHAR) AS h FROM range(1000000) ORDER BY h)"},
                    .env = {"TMPDIR=" + locked.string()}}), 0, "n\n1000000\n", "a sort in more than a quarter of the memory");
      // Also if it reads a compressed file, or a pipe.
      const auto rows = (folder / "hashes.csv").string();
      Expect(Sql("COPY (SELECT md5(range::VARCHAR) AS h FROM range(1000000)) TO '" + rows + "'"), 0, "", "hashes");
      CHECK(std::system(("gzip -1 -k -f '" + rows + "'").c_str()) == 0);
      std::ostringstream text;
      text << std::ifstream(rows, std::ios::binary).rdbuf();
      Expect(Start({.args = {"--threads", "2", "--memory-limit", "320MB", "-c",
                             "SELECT count(*) AS n FROM (SELECT h FROM '/dev/stdin' ORDER BY h)"},
                    .input = text.str(), .env = {"TMPDIR=" + locked.string()}}), 0, "n\n1000000\n", "a sort of a pipe");
      Expect(Start({.args = {"--threads", "2", "--memory-limit", "320MB", "-c",
                             "SELECT count(*) AS n FROM (SELECT h FROM '" + rows + ".gz' ORDER BY h)"},
                    .env = {"TMPDIR=" + locked.string()}}), 0, "n\n1000000\n", "a sort of a compressed file");
    }
    std::filesystem::permissions(locked, std::filesystem::perms::owner_all);
  }

  // --version and --help.
  {
    const auto run = Start({.args = {"--version"}});
    CHECK(run.status == 0 && run.out.rfind("quixote ", 0) == 0 && run.out.back() == '\n');
    const auto help = Start({.args = {"--help"}});
    CHECK(help.status == 0 && Contains(help.out, "-c") && Contains(help.out, "--threads") &&
          Contains(help.out, "--memory-limit") && Contains(help.out, "--spill-dir"));
  }

  // The options and their variables.
  Expect(Start({.args = {"--threads", "1", "-c", "SELECT 1 AS a"}}), 0, "a\n1\n", "--threads");
  Expect(Start({.args = {"--threads=2", "--memory-limit", "64MB", "-c", "SELECT 1 AS a"}}), 0, "a\n1\n", "--memory-limit");
  Expect(Sql("SELECT 1 AS a", {"QUIXOTE_THREADS=1", "QUIXOTE_MEMORY_LIMIT=1GiB"}), 0, "a\n1\n", "variables");

  // A reader that stops early, as `| head` does: the query is cancelled, and the program exits with 0 and no message.
  {
    const auto started = std::chrono::steady_clock::now();
    const auto run = Start({.args = {"-c", "SELECT range AS i FROM range(1000000000); SELECT 1 AS later"},
                            .read_at_most = 100});
    CHECK(run.status == 0);
    if (!run.err.empty()) std::fprintf(stderr, "stderr after a closed pipe: %s\n", run.err.c_str());
    CHECK(run.err.empty());
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(20));
    // The same through COPY to /dev/stdout, which writes to the descriptor itself.
    const auto copy = Start({.args = {"-c", "COPY (SELECT range AS i FROM range(1000000000)) TO '/dev/stdout' (FORMAT CSV, DELIMITER ';')"},
                             .read_at_most = 100});
    CHECK(copy.status == 0 && copy.err.empty());
  }

  // Also when stdout is full and its reader does not read: the write that waits is woken.
  {
    const auto started = std::chrono::steady_clock::now();
    const auto run = Start({.args = {"-c", "SELECT range AS i FROM range(1000000000)"}, .hold_stdout = true,
                            .interrupt_after = std::chrono::milliseconds(500)});
    CHECK(run.status == 130 && run.err.empty());
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(10));
  }
  // And wherever else the program waits: COPY's own write to stdout, and a read of stdin where no data comes.
  for (const auto& spawn : {Spawn{.args = {"-c", "COPY (SELECT range AS i FROM range(1000000000)) TO '/dev/stdout' (FORMAT CSV)"},
                                  .hold_stdout = true},
                            Spawn{.args = {"-c", "SELECT count(*) AS n FROM '/dev/stdin'"}, .hold_stdin = true}}) {
    const auto started = std::chrono::steady_clock::now();
    auto interrupted = spawn;
    interrupted.interrupt_after = std::chrono::milliseconds(500);
    const auto run = Start(interrupted);
    CHECK(run.status == 130 && run.err.empty());
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(10));
  }
  // An interrupted COPY to a file leaves nothing beside it. (write_stream_test removes the file of one that never ends.)
  {
    const auto target = folder / "interrupted.csv";
    std::string rows = "a\n";
    for (int i = 0; i < 200000; ++i) rows += std::to_string(i) + "\n";
    const auto run = Start({.args = {"-c", "COPY (SELECT * FROM read_csv('/dev/stdin', header=true)) TO '" + target.string() + "'"},
                            .input = rows, .hold_stdin = true, .interrupt_after = std::chrono::milliseconds(1000)});
    CHECK(run.status == 130 && run.err.empty() && !std::filesystem::exists(target));
    for (const auto& entry : std::filesystem::directory_iterator(folder)) {
      if (entry.path().filename().string().starts_with("interrupted.csv")) std::fprintf(stderr, "left: %s\n", entry.path().c_str());
      CHECK(!entry.path().filename().string().starts_with("interrupted.csv"));
    }
  }

  // Ctrl-C cancels the query and exits with 130, without a message. The later statements do not run.
  {
    const auto started = std::chrono::steady_clock::now();
    const auto run = Start({.args = {"-c", "SELECT sum(range % 7) AS s FROM range(100000000000); SELECT 1 AS later"},
                            .interrupt_after = std::chrono::milliseconds(300)});
    CHECK(run.status == 130 && run.err.empty() && run.out.find("later") == std::string::npos);
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(10));
  }

  std::filesystem::remove_all(folder);
  return 0;
}
