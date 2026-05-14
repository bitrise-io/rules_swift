// Copyright 2026 The Bazel Authors. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//    http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "tools/worker/compile_server_client.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

extern char** environ;

namespace bazel_rules_swift::compile_server_client {

namespace {

constexpr const char* kSocketEnv = "SWIFTC_COMPILE_SERVER_SOCKET";
constexpr const char* kChildEnv = "SWIFTC_COMPILE_SERVER_CHILD";
constexpr int kConnectAttempts = 3;

// Build a process-env map from the current environ array. The daemon's
// children will setenv these per request, replacing whatever the daemon
// itself was started with. See the workingDirectory + env extensions on
// the bitrise/protocol-extensions branch.
std::map<std::string, std::string> CurrentEnvMap() {
  std::map<std::string, std::string> env;
  for (char** e = environ; *e != nullptr; ++e) {
    const char* eq = strchr(*e, '=');
    if (eq == nullptr) continue;
    std::string key(*e, eq - *e);
    // Don't forward the compile-server control vars to the daemon (the
    // daemon's children would re-enter forwarding mode otherwise).
    if (key == kSocketEnv || key == kChildEnv) continue;
    env.emplace(std::move(key), std::string(eq + 1));
  }
  return env;
}

// Open AF_UNIX SOCK_STREAM to socket_path; retries briefly on ENOENT to
// tolerate a daemon that's still launching. Returns -1 on failure with
// errno set; caller falls back to local execution.
int Connect(const std::string& socket_path) {
  if (socket_path.size() + 1 > sizeof(((sockaddr_un*)nullptr)->sun_path)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::strncpy(addr.sun_path, socket_path.c_str(), sizeof(addr.sun_path) - 1);

  for (int attempt = 0; attempt < kConnectAttempts; ++attempt) {
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
      return fd;
    }
    int saved = errno;
    ::close(fd);
    if (saved != ENOENT && saved != ECONNREFUSED) {
      errno = saved;
      return -1;
    }
    // Brief retry; daemon may still be launching.
    usleep(50 * 1000);  // 50ms
  }
  return -1;
}

// Send bytes fully or fail.
bool WriteAll(int fd, const std::string& data) {
  const char* p = data.data();
  size_t n = data.size();
  while (n > 0) {
    ssize_t w = ::write(fd, p, n);
    if (w < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    p += w;
    n -= w;
  }
  return true;
}

// Read until '\n' or EOF. Returns false on EOF before any newline or on
// IO error. The daemon's response is exactly one JSON line.
bool ReadLine(int fd, std::string& out) {
  char buf[4096];
  for (;;) {
    ssize_t r = ::read(fd, buf, sizeof(buf));
    if (r < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (r == 0) {
      // EOF — accept whatever we have if it ends with a newline.
      return !out.empty() && out.back() == '\n';
    }
    out.append(buf, buf + r);
    if (out.find('\n') != std::string::npos) return true;
  }
}

}  // namespace

bool ShouldForward(const std::vector<std::string>& args) {
  if (std::getenv(kSocketEnv) == nullptr) return false;
  if (std::getenv(kChildEnv) != nullptr) return false;
  // Local Bazel persistent-worker mode is its own thing — never forward.
  auto it = std::find(args.begin(), args.end(),
                      std::string("--persistent_worker"));
  return it == args.end();
}

int ForwardToCompileServer(const std::vector<std::string>& args) {
  const char* socket_path_env = std::getenv(kSocketEnv);
  if (socket_path_env == nullptr) return -1;
  const std::string socket_path = socket_path_env;

  // Build the WorkRequest. The bitrise/protocol-extensions branch added
  // workingDirectory + env; daemon's children read those to chdir/setenv
  // per request.
  std::error_code ec;
  std::string cwd = std::filesystem::current_path(ec).string();
  if (ec) cwd = "";

  nlohmann::json req;
  req["arguments"] = args;
  req["workingDirectory"] = cwd;
  req["env"] = CurrentEnvMap();
  // requestId 0 = singleplex; the daemon handles serialization.
  req["requestId"] = 0;

  std::string line = req.dump();
  line.push_back('\n');

  int fd = Connect(socket_path);
  if (fd < 0) {
    std::fprintf(
        stderr,
        "swift_worker: compile-server connect(%s) failed: %s — falling back\n",
        socket_path.c_str(), std::strerror(errno));
    return -1;
  }

  bool ok = WriteAll(fd, line);
  std::string resp_line;
  if (ok) ok = ReadLine(fd, resp_line);
  ::close(fd);
  if (!ok) {
    std::fprintf(stderr,
                 "swift_worker: compile-server IO failed: %s — falling back\n",
                 std::strerror(errno));
    return -1;
  }

  try {
    auto resp = nlohmann::json::parse(resp_line);
    if (resp.contains("output") && resp["output"].is_string()) {
      const std::string& out = resp["output"].get_ref<const std::string&>();
      if (!out.empty()) std::cerr << out;
    }
    int exit_code = resp.value("exitCode", 1);
    return exit_code;
  } catch (const nlohmann::json::exception& e) {
    std::fprintf(stderr,
                 "swift_worker: compile-server response parse failed: %s — "
                 "falling back\n",
                 e.what());
    return -1;
  }
}

}  // namespace bazel_rules_swift::compile_server_client
