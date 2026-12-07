#pragma once

#include <algorithm>
#include <charconv>
#include <cctype>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace iron_man_2 {

inline constexpr std::string_view kCanonicalSkipLauncherArg = "--iron_man_2.skip_launcher=true";
inline constexpr std::string_view kCanonicalLauncherArg = "--iron_man_2.launcher=true";
inline constexpr std::string_view kCanonicalRelaunchAttemptPrefix = "--iron_man_2.relaunch_attempt=";
inline constexpr int kMaxRelaunchAttempts = 2;

struct RelaunchCommand {
  std::string executable;
  std::vector<std::string> argv;
};

struct LauncherCliOverrides {
  std::optional<bool> skip_launcher;
  std::optional<bool> launcher;
  int relaunch_attempt = 0;
  std::string skip_source;
};

// Bounded relaunch attempt tracker to prevent infinite relaunch loops (reused from Crackdown).
class RelaunchLoopGuard {
 public:
  explicit RelaunchLoopGuard(int current_attempt = 0) : attempt_(current_attempt < 0 ? 0 : current_attempt) {}

  bool CanRelaunch() const { return !in_flight_ && attempt_ < kMaxRelaunchAttempts; }

  bool TryReserveRelaunch() {
    if (!CanRelaunch()) {
      return false;
    }
    in_flight_ = true;
    ++attempt_;
    return true;
  }

  void CancelFailedRelaunch() { in_flight_ = false; }

  void MarkSessionSucceeded() {
    in_flight_ = false;
    attempt_ = 0;
  }

  int attempt() const { return attempt_; }
  bool in_flight() const { return in_flight_; }

 private:
  int attempt_ = 0;
  bool in_flight_ = false;
};

namespace relaunch_detail {

inline std::optional<bool> ParseCliBool(std::string_view text) {
  std::string lower;
  lower.reserve(text.size());
  for (const char c : text) {
    lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") {
    return true;
  }
  if (lower == "false" || lower == "0" || lower == "no" || lower == "off") {
    return false;
  }
  return std::nullopt;
}

inline std::optional<int> ParseNonNegativeInt(std::string_view text) {
  int value = 0;
  const char* begin = text.data();
  const char* end = text.data() + text.size();
  const auto [stop, ec] = std::from_chars(begin, end, value);
  if (ec == std::errc() && stop == end && value >= 0) {
    return value;
  }
  return std::nullopt;
}

inline bool IsTransientLauncherOptionName(std::string_view name) {
  return name == "iron_man_2.skip_launcher" || name == "iron_man_2_skip_launcher" ||
         name == "no-iron_man_2.skip_launcher" || name == "no-iron_man_2_skip_launcher" ||
         name == "iron_man_2.launcher" || name == "iron_man_2_launcher" ||
         name == "no-iron_man_2.launcher" || name == "no-iron_man_2_launcher" ||
         name == "iron_man_2.relaunch_attempt" || name == "iron_man_2_relaunch_attempt";
}

inline bool OptionTakesValue(std::string_view name) {
  return !name.starts_with("no-");
}

inline std::vector<std::string> SplitWhitespaceTokens(std::string_view text) {
  std::vector<std::string> out;
  size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) {
      ++i;
    }
    const size_t start = i;
    while (i < text.size() && text[i] != ' ' && text[i] != '\t') {
      ++i;
    }
    if (i > start) {
      out.emplace_back(text.substr(start, i - start));
    }
  }
  return out;
}

}  // namespace relaunch_detail

inline bool IsTransientLauncherArgument(std::string_view argument) {
  if (!argument.starts_with("--")) {
    return false;
  }
  const std::string_view body = argument.substr(2);
  const size_t eq = body.find('=');
  const std::string_view name = eq == std::string_view::npos ? body : body.substr(0, eq);
  return relaunch_detail::IsTransientLauncherOptionName(name);
}

// Removes all transient launcher-visibility and relaunch-attempt options (canonical, legacy, negated, and two-token).
inline std::vector<std::string> StripTransientLauncherArguments(std::span<const std::string> args) {
  std::vector<std::string> out;
  out.reserve(args.size());
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string_view arg = args[i];
    if (arg.starts_with("--")) {
      const std::string_view body = arg.substr(2);
      const size_t eq = body.find('=');
      const std::string_view name = eq == std::string_view::npos ? body : body.substr(0, eq);
      if (relaunch_detail::IsTransientLauncherOptionName(name)) {
        if (eq == std::string_view::npos && relaunch_detail::OptionTakesValue(name) &&
            i + 1 < args.size() && !args[i + 1].starts_with("--")) {
          ++i;
        }
        continue;
      }
    }
    out.push_back(args[i]);
  }
  return out;
}

// Evaluates launcher CLI overrides in argument order (last occurrence wins), matching ReXGlue's CLI parser.
inline LauncherCliOverrides ResolveLauncherCliOverrides(std::span<const std::string> args) {
  LauncherCliOverrides overrides;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string_view arg = args[i];
    if (!arg.starts_with("--")) {
      continue;
    }
    const std::string_view body = arg.substr(2);
    const size_t eq = body.find('=');
    std::string_view name = eq == std::string_view::npos ? body : body.substr(0, eq);
    std::optional<std::string_view> value;
    if (eq != std::string_view::npos) {
      value = body.substr(eq + 1);
    } else if (!name.starts_with("no-") && i + 1 < args.size() && !args[i + 1].starts_with("--")) {
      value = args[++i];
    }

    const bool negated = name.starts_with("no-");
    if (negated) {
      name.remove_prefix(3);
    }
    if (name == "iron_man_2.skip_launcher" || name == "iron_man_2_skip_launcher") {
      if (negated) {
        overrides.skip_launcher = false;
        overrides.skip_source = std::string("cli:no-") + std::string(name);
      } else if (!value) {
        overrides.skip_launcher = true;
        overrides.skip_source = std::string("cli:") + std::string(name);
      } else if (const auto parsed = relaunch_detail::ParseCliBool(*value)) {
        overrides.skip_launcher = *parsed;
        overrides.skip_source = std::string("cli:") + std::string(name);
      }
    } else if (name == "iron_man_2.launcher" || name == "iron_man_2_launcher") {
      if (negated) {
        overrides.launcher = false;
      } else if (!value) {
        overrides.launcher = true;
      } else if (const auto parsed = relaunch_detail::ParseCliBool(*value)) {
        overrides.launcher = *parsed;
      }
    } else if (!negated && (name == "iron_man_2.relaunch_attempt" || name == "iron_man_2_relaunch_attempt")) {
      if (value) {
        if (const auto parsed = relaunch_detail::ParseNonNegativeInt(*value)) {
          overrides.relaunch_attempt = *parsed;
        }
      }
    }
  }
  return overrides;
}

inline std::vector<std::string> BuildRelaunchArguments(std::span<const std::string> inherited_args,
                                                       std::span<const std::string> extra_args) {
  std::vector<std::string> out = StripTransientLauncherArguments(inherited_args);
  for (const std::string& extra : extra_args) {
    if (!extra.empty()) {
      out.push_back(extra);
    }
  }
  return out;
}

inline std::string FormatRelaunchAttemptArg(int attempt) {
  return std::string(kCanonicalRelaunchAttemptPrefix) + std::to_string(attempt < 0 ? 0 : attempt);
}

inline std::wstring FormatRelaunchExtraWideArgs(int attempt) {
  const std::string narrow = std::string(kCanonicalSkipLauncherArg) + " " + FormatRelaunchAttemptArg(attempt);
  return std::wstring(narrow.begin(), narrow.end());
}

// Inside an AppImage the AppImage file is started again: this process runs from a mount that closes when it exits.
// `args` is this process's own command line (argv[0] plus arguments).
inline std::optional<RelaunchCommand> MakeRelaunchCommand(std::vector<std::string> args, const char* appimage,
                                                          std::string_view self_executable,
                                                          std::string_view extra_arg) {
  const std::string executable = appimage && *appimage ? std::string(appimage) : std::string(self_executable);
  if (executable.empty() || args.empty()) {
    return std::nullopt;
  }
  const std::vector<std::string> inherited(args.begin() + 1, args.end());
  const std::vector<std::string> extras = relaunch_detail::SplitWhitespaceTokens(extra_arg);
  std::vector<std::string> argv;
  argv.push_back(executable);
  const std::vector<std::string> cleaned = BuildRelaunchArguments(inherited, extras);
  argv.insert(argv.end(), cleaned.begin(), cleaned.end());
  return RelaunchCommand{executable, std::move(argv)};
}

// Parses a Windows command line using the MSVC/CommandLineToArgvW quoting rules.
inline std::vector<std::wstring> SplitWindowsCommandLine(std::wstring_view command_line) {
  std::vector<std::wstring> argv;
  size_t i = 0;
  const size_t n = command_line.size();
  while (i < n) {
    while (i < n && (command_line[i] == L' ' || command_line[i] == L'\t')) {
      ++i;
    }
    if (i >= n) {
      break;
    }
    std::wstring arg;
    bool in_quotes = false;
    while (i < n) {
      if (command_line[i] == L'\\') {
        size_t slashes = 0;
        while (i < n && command_line[i] == L'\\') {
          ++slashes;
          ++i;
        }
        if (i < n && command_line[i] == L'"') {
          arg.append(slashes / 2, L'\\');
          if (slashes % 2 == 1) {
            arg.push_back(L'"');
            ++i;
          }
        } else {
          arg.append(slashes, L'\\');
        }
      } else if (command_line[i] == L'"') {
        if (in_quotes && i + 1 < n && command_line[i + 1] == L'"') {
          arg.push_back(L'"');
          i += 2;
        } else {
          in_quotes = !in_quotes;
          ++i;
        }
      } else if (!in_quotes && (command_line[i] == L' ' || command_line[i] == L'\t')) {
        break;
      } else {
        arg.push_back(command_line[i]);
        ++i;
      }
    }
    argv.push_back(std::move(arg));
  }
  return argv;
}

inline std::wstring QuoteWindowsArgument(std::wstring_view arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
    return std::wstring(arg);
  }
  std::wstring out;
  out.push_back(L'"');
  for (size_t i = 0; i < arg.size();) {
    size_t slashes = 0;
    while (i < arg.size() && arg[i] == L'\\') {
      ++slashes;
      ++i;
    }
    if (i == arg.size()) {
      out.append(slashes * 2, L'\\');
      break;
    }
    if (arg[i] == L'"') {
      out.append(slashes * 2 + 1, L'\\');
      out.push_back(L'"');
      ++i;
    } else {
      out.append(slashes, L'\\');
      out.push_back(arg[i]);
      ++i;
    }
  }
  out.push_back(L'"');
  return out;
}

// Rebuilds the Windows relaunch command line with transient launcher/relaunch flags stripped and extra_args appended once.
inline std::wstring BuildWindowsRelaunchCommandLine(std::wstring_view current_command_line,
                                                    std::wstring_view extra_args) {
  const std::vector<std::wstring> tokens = SplitWindowsCommandLine(current_command_line);
  std::wstring out;
  if (!tokens.empty()) {
    out = QuoteWindowsArgument(tokens.front());
  }
  auto is_ascii_transient = [](std::wstring_view token, bool& takes_value) {
    if (!token.starts_with(L"--")) {
      return false;
    }
    std::string narrow;
    narrow.reserve(token.size());
    for (const wchar_t c : token) {
      if (c > 0x7f) {
        return false;
      }
      narrow.push_back(static_cast<char>(c));
    }
    const std::string_view body = std::string_view(narrow).substr(2);
    const size_t eq = body.find('=');
    const std::string_view name = eq == std::string_view::npos ? body : body.substr(0, eq);
    if (!relaunch_detail::IsTransientLauncherOptionName(name)) {
      return false;
    }
    takes_value = (eq == std::string_view::npos) && relaunch_detail::OptionTakesValue(name);
    return true;
  };
  for (size_t i = 1; i < tokens.size(); ++i) {
    bool takes_value = false;
    if (is_ascii_transient(tokens[i], takes_value)) {
      if (takes_value && i + 1 < tokens.size() && !tokens[i + 1].starts_with(L"--")) {
        ++i;
      }
      continue;
    }
    if (!out.empty()) {
      out.push_back(L' ');
    }
    out += QuoteWindowsArgument(tokens[i]);
  }
  for (const std::wstring& extra : SplitWindowsCommandLine(extra_args)) {
    if (!out.empty()) {
      out.push_back(L' ');
    }
    out += QuoteWindowsArgument(extra);
  }
  return out;
}

}  // namespace iron_man_2
