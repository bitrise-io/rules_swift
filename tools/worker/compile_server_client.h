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

#ifndef BUILD_BAZEL_RULES_SWIFT_TOOLS_WORKER_COMPILE_SERVER_CLIENT_H_
#define BUILD_BAZEL_RULES_SWIFT_TOOLS_WORKER_COMPILE_SERVER_CLIENT_H_

// Forwarding shim for the Bitrise "compile-server" daemon.
//
// When SWIFTC_COMPILE_SERVER_SOCKET is set in the environment, this worker
// process forwards its WorkRequest (built from argv + cwd + env) to a
// long-lived daemon listening at that unix socket, then exits with the
// daemon's response. This is what lets a Buildbarn RBE worker amortize
// rules_swift worker startup across many actions.
//
// The supervisor's daemon children are exempted via the
// SWIFTC_COMPILE_SERVER_CHILD environment variable (set to "1" by the
// supervisor when it spawns each child), so they don't recursively
// forward to themselves.
//
// See bitrise-io/swiftc-compile-server for the daemon and
// bitrise-io/rbe-experiments/option-b-phase1-plan.md for the design.

#include <string>
#include <vector>

namespace bazel_rules_swift::compile_server_client {

// Whether this invocation should forward to a daemon. Returns true only
// when SWIFTC_COMPILE_SERVER_SOCKET is set, SWIFTC_COMPILE_SERVER_CHILD
// is *not* set, and `args` does not contain `--persistent_worker` (local
// Bazel persistent-worker mode never forwards).
bool ShouldForward(const std::vector<std::string>& args);

// Forward an action's argv to the daemon and return its exit code.
// Returns a negative value on any client-side failure (connection refused,
// protocol error, etc.); callers must fall back to running the action
// locally on negative returns (decision D7 in the plan).
//
// The function writes the response's `output` field to stderr before
// returning, matching the rules_swift worker's convention.
int ForwardToCompileServer(const std::vector<std::string>& args);

}  // namespace bazel_rules_swift::compile_server_client

#endif  // BUILD_BAZEL_RULES_SWIFT_TOOLS_WORKER_COMPILE_SERVER_CLIENT_H_
