// Copyright 2019 The Bazel Authors. All rights reserved.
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

#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

#include "tools/common/process.h"
#include "tools/cpp/runfiles/runfiles.h"
#include "tools/worker/compile_server_client.h"
#include "tools/worker/compile_with_worker.h"
#include "tools/worker/compile_without_worker.h"

using bazel::tools::cpp::runfiles::Runfiles;

int main(int argc, char* argv[]) {
  std::string index_import_path;
#ifdef BAZEL_CURRENT_REPOSITORY
  std::unique_ptr<Runfiles> runfiles(
      Runfiles::Create(argv[0], BAZEL_CURRENT_REPOSITORY));
#else
  std::unique_ptr<Runfiles> runfiles(Runfiles::Create(argv[0]));
#endif  // BAZEL_CURRENT_REPOSITORY
  if (runfiles != nullptr) {
    // TODO: Remove once we drop support for Xcode 16.x.
    // Determine which version of index-import to use based on the environment
    auto env = GetCurrentEnvironment();
    if (env.find("__RULES_SWIFT_USE_LEGACY_INDEX_IMPORT") != env.end()) {
      index_import_path = runfiles->Rlocation(
          "build_bazel_rules_swift_index_import_5_8/index-import");
    } else {
      index_import_path = runfiles->Rlocation(
          "build_bazel_rules_swift_index_import_6_1/index-import");
    }
  }

  auto args = std::vector<std::string>(argv + 1, argv + argc);

  // Bitrise compile-server forwarding shim.
  //
  // When SWIFTC_COMPILE_SERVER_SOCKET is set in the environment, forward
  // this action's argv (plus current cwd and env) to a long-lived
  // "compile-server" daemon listening on that unix socket, and exit with
  // the daemon's response. This is what amortizes worker-process startup
  // across many actions on a Buildbarn RBE worker.
  //
  // The supervisor's own children are exempted via SWIFTC_COMPILE_SERVER_CHILD
  // (the supervisor sets that env when spawning each child). Local Bazel's
  // --persistent_worker mode is also exempted — it has its own amortization.
  //
  // On any client-side failure (socket missing, IO error, bad response),
  // ForwardToCompileServer returns negative and we fall through to the
  // existing local execution path (decision D7 in
  // bitrise-io/rbe-experiments/option-b-phase1-plan.md). This makes the
  // daemon a perf opt-in, never a build-correctness dependency.
  if (bazel_rules_swift::compile_server_client::ShouldForward(args)) {
    int forwarded =
        bazel_rules_swift::compile_server_client::ForwardToCompileServer(args);
    if (forwarded >= 0) return forwarded;
    // negative: fall through to local execution
  }

  // When Bazel invokes a tool in persistent worker mode, it includes the flag
  // "--persistent_worker" on the command line (typically the first argument,
  // but we don't want to rely on that). Since this "worker" tool also supports
  // a non-worker mode, we can detect the mode based on the presence of this
  // flag.
  auto persistent_worker_it =
      std::find(args.begin(), args.end(), "--persistent_worker");
  if (persistent_worker_it == args.end()) {
    return CompileWithoutWorker(args, index_import_path);
  }

  // Remove the special flag before starting the worker processing loop.
  args.erase(persistent_worker_it);
  return CompileWithWorker(args, index_import_path);
}
