// SPDX-License-Identifier: MIT
#pragma once
#include <exception>
#include "cancel_token.h"
#include "quixote/file.h"
#include "write_file.h"

namespace quixote::detail {
// A file of the application, which outlives the calls of this class.
class HostWriteFile final : public WriteFile {
 public:
  // `calls_application`: whether the file can start another query, and wait for it.
  explicit HostWriteFile(OutputFile& file, WriteFileNames names = kParquetFile, bool calls_application = true)
      : file_(file), names_(names), calls_application_(calls_application) {}
  void Write(std::span<const std::byte>) override;
  void Finish() override;
  bool CallsApplication() const noexcept override { return calls_application_; }
  void RequestCancel() noexcept override;
  // For whoever waits for the write, once it is over: whether Finish() was called, and what it threw.
  bool finish_called() const { return finish_called_; }
  std::exception_ptr finish_error() const { return finish_error_; }
 private:
  OutputFile& file_;
  WriteFileNames names_;
  bool calls_application_;
  CancelSource cancel_;
  bool finish_called_ = false;
  std::exception_ptr finish_error_;
};
}  // namespace quixote::detail
