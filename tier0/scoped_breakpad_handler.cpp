// Copyright Valve Corporation, All rights reserved.

#include "stdafx.h"
#include "tier0/scoped_breakpad_handler.h"

#include <climits>
#include <string>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

// dimhotepus: Breakpad has in-process clients only for Windows, Linux (incl.
// Android) and macOS.  iOS (client/ios is a different API) and FreeBSD (no
// client) used to hit #error; they now get a no-op handler.
#if defined(_WIN32)
#define S1_BREAKPAD_WINDOWS 1
#include "client/windows/handler/exception_handler.h"
#elif defined(_LINUX)
#define S1_BREAKPAD_LINUX 1
#include "client/linux/handler/exception_handler.h"
#elif defined(OSX) && !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
#define S1_BREAKPAD_MAC 1
#include "client/mac/handler/exception_handler.h"
#else
#define S1_BREAKPAD_NONE 1
#endif

#include "tier0/dbg.h"

#include "tier0/memdbgon.h"

namespace s1::breakpad {

class ScopedBreakpadHandler::Impl final {
 public:
  explicit Impl(std::string_view dump_path)
      :
#if defined(S1_BREAKPAD_WINDOWS)
        exception_handler_{
            UTF8ToWide(dump_path), nullptr, MinidumpCallback,
            nullptr,
            // Exception, invalid parameter and pure call.
            google_breakpad::ExceptionHandler::HANDLER_ALL,
            static_cast<MINIDUMP_TYPE>(
                MiniDumpNormal | MiniDumpWithDataSegs | MiniDumpWithHandleData |
                MiniDumpWithThreadInfo | MiniDumpWithProcessThreadData |
                MiniDumpWithUnloadedModules |
                MiniDumpWithIndirectlyReferencedMemory),
            L"", nullptr}
#elif defined(S1_BREAKPAD_LINUX)
        // dimhotepus: MinidumpDescriptor's ctor is explicit and takes
        // std::string (string_view doesn't convert), and the handler was
        // built from an undeclared "descriptor": Linux didn't compile.
        minidump_descriptor_{std::string{dump_path}},
        exception_handler_{minidump_descriptor_, nullptr, MinidumpCallback,
                           nullptr,    true,    -1}
#elif defined(S1_BREAKPAD_MAC)
        // dimhotepus: Breakpad takes const std::string&, no string_view.
        exception_handler_{std::string{dump_path}, nullptr, MinidumpCallback,
                           nullptr,   true,    nullptr}
#else
        dump_path_{dump_path}
#endif
  {
  }

  [[nodiscard]] bool WriteMinidump() {
#if defined(S1_BREAKPAD_NONE)
    // No breakpad client on this platform.
    return false;
#else
    return exception_handler_.WriteMinidump();
#endif
  }

  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;
  Impl(Impl&&) = delete;
  Impl& operator=(Impl&&) = delete;

 private:
#if defined(S1_BREAKPAD_WINDOWS)
  google_breakpad::ExceptionHandler exception_handler_;

  static bool MinidumpCallback(const wchar_t* dump_path,
                               const wchar_t* minidump_id, void* context,
                               EXCEPTION_POINTERS* exinfo,
                               MDRawAssertionInfo* assertion, bool succeeded) {
    if (succeeded) {
      printf("Created minidump at %S\\%S.dmp\n", dump_path, minidump_id);
    } else {
      fprintf(stderr, "Failed to create minidump.\n");
    }

    return succeeded;
  }

  // dimhotepus: Convert straight into the result (no temporary heap buffer
  // and extra copy), take string_view (no std::string temporary), static as
  // it is called from the member initializer list before *this is built.
  [[nodiscard]] static std::wstring UTF8ToWide(std::string_view utf8) {
    if (utf8.empty() || utf8.size() > static_cast<size_t>(INT_MAX)) {
      return std::wstring();
    }

    const int size = static_cast<int>(utf8.size());
    const int charcount =
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), size, nullptr, 0);
    if (charcount <= 0) {
      return std::wstring();
    }

    std::wstring wide(static_cast<size_t>(charcount), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), size, wide.data(), charcount);
    return wide;
  }
#elif defined(S1_BREAKPAD_LINUX)
  google_breakpad::MinidumpDescriptor minidump_descriptor_;
  google_breakpad::ExceptionHandler exception_handler_;

  static bool MinidumpCallback(
      const google_breakpad::MinidumpDescriptor& descriptor, void* context,
      bool succeeded) {
    if (succeeded) {
      printf("Created minidump at %s.\n", descriptor.path());
    } else {
      fprintf(stderr, "Failed to create minidump.\n");
    }

    return succeeded;
  }
#elif defined(S1_BREAKPAD_MAC)
  google_breakpad::ExceptionHandler exception_handler_;

  static bool MinidumpCallback(const char* dump_dir, const char* minidump_id,
                               void* context, bool succeeded) {
    if (succeeded) {
      printf("Created minidump at %s/%s.dmp\n", dump_dir, minidump_id);
    } else {
      fprintf(stderr, "Failed to create minidump.\n");
    }

    return succeeded;
  }
#else
  [[maybe_unused]] std::string dump_path_;
#endif
};

ScopedBreakpadHandler::~ScopedBreakpadHandler() = default;

[[nodiscard]] ScopedBreakpadHandler& ScopedBreakpadHandler::Instance() {
  static ScopedBreakpadHandler instance;
  return instance;
}

[[nodiscard]] bool ScopedBreakpadHandler::WriteMinidump() {
  return impl_->WriteMinidump();
}

ScopedBreakpadHandler::ScopedBreakpadHandler(std::string_view dump_path)
    : impl_{std::make_unique<Impl>(dump_path)} {}

}  // namespace s1::breakpad