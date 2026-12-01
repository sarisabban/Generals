/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	pdebug.h: native message boxes, stack traces and symbol lookup.
*/
#pragma once
#ifndef PORT_PLATFORM_PDEBUG_H
#define PORT_PLATFORM_PDEBUG_H

#include <cstddef>
#include <string>

namespace Platform {

enum class MsgButtons { Ok, OkCancel, YesNo, YesNoCancel, AbortRetryIgnore, RetryCancel };
enum class MsgIcon { None, Info, Warning, Error, Question };
enum class MsgResult { Ok, Cancel, Yes, No, Abort, Retry, Ignore };

/// Blocking native message box (UTF-8 text). On Linux without a desktop
/// helper (zenity/kdialog) the text goes to stderr and the first button wins.
MsgResult ShowMessageBox(const std::string &title, const std::string &text, MsgButtons buttons, MsgIcon icon);
// replaces the OS message box (the terminal game: gives the terminal back and prints the message)
extern MsgResult (*MessageBoxOverride)(const std::string &title, const std::string &text, MsgButtons buttons, MsgIcon icon);

/// Fills `frames` with return addresses of the current call stack, skipping
/// `skip` innermost frames. Returns the number captured.
size_t CaptureStackTrace(void **frames, size_t maxFrames, size_t skip);

/// Best-effort symbol lookup: function name, module and offset.
std::string DescribeAddress(void *address);

void DebugBreakNow();

/// Installs a handler that prints a symbolized stack trace to stderr on a
/// fatal signal / unhandled exception, then terminates the process.
void InstallCrashHandler();

} // namespace Platform

#endif
