// SPDX-License-Identifier: MIT
#include "output_file.h"
#include "memory.h"
#include "profile.h"
#include "quixote/error.h"

namespace quixote::detail {
void HostWriteFile::Write(std::span<const std::byte> bytes) {
  if (bytes.empty()) return;
  if (cancel_.token().cancelled()) ThrowCancelled();
  ProfileScope io(ProfileScope::Current(), names_.profile, ProfilePhase::Write);
  const ApplicationCall call;
  file_.Write(bytes, cancel_.token());
  io.bytes += bytes.size();
}
void HostWriteFile::Finish() {
  finish_called_ = true;
  try {
    const ApplicationCall call;
    file_.Finish(cancel_.token());
  } catch (...) {
    finish_error_ = std::current_exception();
    throw;
  }
  cancel_.End();
}
void HostWriteFile::RequestCancel() noexcept {
  CancelledTokens cancelled;
  cancel_.Cancel(cancelled);
  cancelled.Tell();
}
}  // namespace quixote::detail
