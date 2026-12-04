// Crash diagnostics tests: crash report formatting, minidump validation, session log,
// lifecycle classification, log retention, and privacy scrubbing.
// Run: iron_man_2_crash_diagnostics_tests

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "crash_report.h"
#include "crash_dump.h"
#include "lifecycle.h"
#include "log_retention.h"
#include "log_scrubber.h"

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

bool Has(const std::string& text, const char* needle) {
  return text.find(needle) != std::string::npos;
}

std::string Format(const iron_man_2::CrashReport& report) {
  char buffer[16384];
  const size_t length = iron_man_2::FormatCrashReport(report, buffer, sizeof(buffer));
  return std::string(buffer, length);
}

iron_man_2::CrashReport BaseReport() {
  iron_man_2::CrashReport report;
  report.time = {2026, 10, 18, 23, 31, 2, 123};
  report.code = 0xC0000374u;
  report.address = 0x00007FF6A1B2C3D4ull;
  report.thread_id = 12345;
  report.process_id = 4321;
  report.product = "Iron Man 2";
  report.architecture = "x86-64";
  report.game_version = "0.1.0";
  report.build_config = "RelWithDebInfo";
  report.uptime_ms = 3723000;
  report.faulting_module = {"ntdll.dll", 0x00007FF6A1B00000ull, true};
  report.has_context = true;
  report.instruction_pointer = 0x00007FF6A1B2C3D4ull;
  report.stack_pointer = 0x000000A1B2C3D4E0ull;
  report.frame_pointer = 0x000000A1B2C3D500ull;
  return report;
}

void TestCrashReportFormatting() {
  std::printf("crash report formatting\n");
  const std::string text = Format(BaseReport());
  CHECK(Has(text, "============================================================\n"));
  CHECK(Has(text, "CRASH REPORT\n"));
  CHECK(Has(text, "[2026-10-18 23:31:02.123] [error] [core] [t12345] "));
  CHECK(Has(text, "Exception code: 0xC0000374 (STATUS_HEAP_CORRUPTION)"));
  CHECK(Has(text, "Exception address: 0x00007FF6A1B2C3D4"));
  CHECK(Has(text, "Exception flags: 0x00000000"));
  CHECK(Has(text, "Exception parameters: 0"));
  CHECK(Has(text, "Faulting module: ntdll.dll (base 0x00007FF6A1B00000, offset 0x000000000002C3D4)"));
  CHECK(Has(text, "Product: Iron Man 2"));
  CHECK(Has(text, "Version: 0.1.0"));
  CHECK(Has(text, "Build: RelWithDebInfo x86-64"));
  CHECK(Has(text, "Uptime: 01:02:03"));
  CHECK(Has(text, "Thread ID: 12345"));
  CHECK(Has(text, "Process ID: 4321"));
  CHECK(Has(text, "Instruction pointer: 0x00007FF6A1B2C3D4"));
  CHECK(Has(text, "Stack pointer: 0x000000A1B2C3D4E0"));
  CHECK(Has(text, "Frame pointer: 0x000000A1B2C3D500"));
  CHECK(Has(text, "Stack trace: unavailable"));
}

void TestExceptionCodeNames() {
  std::printf("exception code names\n");
  CHECK(std::strcmp(iron_man_2::ExceptionCodeName(0xC0000374u), "STATUS_HEAP_CORRUPTION") == 0);
  CHECK(std::strcmp(iron_man_2::ExceptionCodeName(0xC0000005u), "ACCESS_VIOLATION") == 0);
  CHECK(std::strcmp(iron_man_2::ExceptionCodeName(0xC0000409u), "STATUS_STACK_BUFFER_OVERRUN") == 0);
  CHECK(iron_man_2::ExceptionCodeName(0xDEADBEEFu) == nullptr);
}

void TestAccessViolationParameters() {
  std::printf("access violation parameter formatting\n");
  iron_man_2::CrashReport report = BaseReport();
  report.code = 0xC0000005u;
  report.parameter_count = 2;
  report.parameters[0] = 0;
  report.parameters[1] = 0x1234;
  const std::string text = Format(report);
  CHECK(Has(text, "Exception code: 0xC0000005 (ACCESS_VIOLATION)"));
  CHECK(Has(text, "Memory access: read"));
  CHECK(Has(text, "Referenced address: 0x0000000000001234"));

  report.parameters[0] = 1;
  CHECK(Has(Format(report), "Memory access: write"));

  report.parameters[0] = 8;
  CHECK(Has(Format(report), "Memory access: execute"));
}

void TestModuleOffsetCalculation() {
  std::printf("module-relative offset calculation\n");
  iron_man_2::CrashReport report = BaseReport();
  report.address = 0x00007FF6A1B00000ull + 0x1234u;
  CHECK(Has(Format(report), "offset 0x0000000000001234"));
}

void TestUnknownModuleFallback() {
  std::printf("unknown module fallback\n");
  iron_man_2::CrashReport report = BaseReport();
  report.faulting_module = {};
  report.frames[0] = {0x00007FF6A1B2C3D4ull, {}};
  report.frame_count = 1;
  const std::string text = Format(report);
  CHECK(Has(text, "Faulting module: unknown"));
  CHECK(Has(text, "#00 0x00007FF6A1B2C3D4 [unknown module]"));
}

void TestStackFramesWithOffsets() {
  std::printf("native frames with module-relative offsets\n");
  iron_man_2::CrashReport report = BaseReport();
  report.frames[0] = {0x00007FF6A1B01234ull, {"iron_man_2.exe", 0x00007FF6A1B00000ull, true}};
  report.frames[1] = {0x00007FFB12345678ull, {"ntdll.dll", 0x00007FFB12340000ull, true}};
  report.frame_count = 2;
  const std::string text = Format(report);
  CHECK(Has(text, "Stack trace: 2 frames"));
  CHECK(Has(text, "#00 0x00007FF6A1B01234 iron_man_2.exe + 0x0000000000001234"));
  CHECK(Has(text, "#01 0x00007FFB12345678 ntdll.dll + 0x0000000000005678"));
}

void TestParametersBounded() {
  std::printf("exception parameters are bounded\n");
  iron_man_2::CrashReport report = BaseReport();
  report.parameter_count = 99;
  for (size_t i = 0; i < iron_man_2::kCrashReportMaxParameters; ++i) {
    report.parameters[i] = i + 1;
  }
  const std::string text = Format(report);
  CHECK(Has(text, "Exception parameters: 15"));
  CHECK(Has(text, "parameter[14]: 0x000000000000000F"));
  CHECK(!Has(text, "parameter[15]"));
}

void TestGuestFunctionAndRuntimeState() {
  std::printf("guest function mapping and last runtime state\n");
  iron_man_2::CrashReport report = BaseReport();
  report.guest_function = {0x825520F8u, "sub_825520F8", true};
  std::snprintf(report.runtime_gpu, sizeof(report.runtime_gpu), "%s", "NVIDIA GeForce RTX 4070");
  std::snprintf(report.runtime_display, sizeof(report.runtime_display), "%s", "2560x1440 | window=1280x720");
  std::snprintf(report.runtime_timing, sizeof(report.runtime_timing), "%s",
                "guest 60Hz | host VBlank (VSync On)");
  std::snprintf(report.runtime_renderer, sizeof(report.runtime_renderer), "%s", "render=100% 1280x720 | msaa=2x native");
  const std::string text = Format(report);
  CHECK(Has(text, "Guest function: sub_825520F8"));
  CHECK(Has(text, "Guest address: 0x825520F8"));
  CHECK(Has(text, "Last runtime state:"));
  CHECK(Has(text, "gpu=NVIDIA GeForce RTX 4070"));
  CHECK(Has(text, "display=2560x1440 | window=1280x720"));
  CHECK(Has(text, "timing=guest 60Hz | host VBlank (VSync On)"));
  CHECK(Has(text, "renderer=render=100% 1280x720 | msaa=2x native"));
}

void TestRecursionGuard() {
  std::printf("crash writer recursion guard\n");
  iron_man_2::crash_detail::ResetCrashWrite();
  CHECK(iron_man_2::crash_detail::EnterCrashWrite());
  CHECK(iron_man_2::crash_detail::CrashWriteActive());
  CHECK(!iron_man_2::crash_detail::EnterCrashWrite());
  iron_man_2::crash_detail::ResetCrashWrite();
  CHECK(!iron_man_2::crash_detail::CrashWriteActive());
  CHECK(iron_man_2::crash_detail::EnterCrashWrite());
  iron_man_2::crash_detail::ResetCrashWrite();
}

void TestMinidumpPathGeneration() {
  std::printf("minidump path generation\n");
  char out[1024];
  CHECK(iron_man_2::CrashDumpPath("logs/iron_man_2_001.log", 1, out, sizeof(out)));
  CHECK(std::strcmp(out, "logs/iron_man_2_001.dmp") == 0);
  CHECK(iron_man_2::CrashDumpPath("logs/iron_man_2_001.log", 2, out, sizeof(out)));
  CHECK(std::strcmp(out, "logs/iron_man_2_001_2.dmp") == 0);
  CHECK(iron_man_2::CrashDumpPath("logs/iron_man_2_001.log", 10, out, sizeof(out)));
  CHECK(std::strcmp(out, "logs/iron_man_2_001_10.dmp") == 0);
}

void TestLifecycleClassification() {
  std::printf("lifecycle exit classification\n");
  using EC = iron_man_2::ExitClassification;
  CHECK(iron_man_2::IsNormalExit(EC::kLauncherQuit));
  CHECK(iron_man_2::IsNormalExit(EC::kInGameQuit));
  CHECK(iron_man_2::IsNormalExit(EC::kWindowClose));
  CHECK(iron_man_2::IsNormalExit(EC::kNormalGuestExit));
  CHECK(iron_man_2::IsNormalExit(EC::kSettingsRelaunch));
  CHECK(iron_man_2::IsNormalExit(EC::kGuestBuildSwitch));
  CHECK(iron_man_2::IsNormalExit(EC::kUpdaterRestart));
  CHECK(!iron_man_2::IsNormalExit(EC::kHandledStartupFailure));
  CHECK(!iron_man_2::IsNormalExit(EC::kTerminalRuntimeFailure));
  CHECK(!iron_man_2::IsNormalExit(EC::kTerminalGpuFailure));
  CHECK(!iron_man_2::IsNormalExit(EC::kUnhandledNativeException));
  CHECK(!iron_man_2::IsNormalExit(EC::kUnexpectedTermination));
  CHECK(!iron_man_2::IsNormalExit(EC::kUnknown));

  CHECK(!iron_man_2::IsFailureExit(EC::kLauncherQuit));
  CHECK(!iron_man_2::IsFailureExit(EC::kInGameQuit));
  CHECK(!iron_man_2::IsFailureExit(EC::kWindowClose));
  CHECK(!iron_man_2::IsFailureExit(EC::kNormalGuestExit));
  CHECK(!iron_man_2::IsFailureExit(EC::kSettingsRelaunch));
  CHECK(!iron_man_2::IsFailureExit(EC::kGuestBuildSwitch));
  CHECK(!iron_man_2::IsFailureExit(EC::kUpdaterRestart));
  CHECK(iron_man_2::IsFailureExit(EC::kHandledStartupFailure));
  CHECK(iron_man_2::IsFailureExit(EC::kTerminalRuntimeFailure));
  CHECK(iron_man_2::IsFailureExit(EC::kTerminalGpuFailure));
  CHECK(iron_man_2::IsFailureExit(EC::kUnhandledNativeException));
  CHECK(iron_man_2::IsFailureExit(EC::kUnexpectedTermination));
  CHECK(!iron_man_2::IsFailureExit(EC::kUnknown));
}

void TestShouldPreserveSessionLog() {
  std::printf("session log preservation policy\n");
  using EC = iron_man_2::ExitClassification;
  CHECK(iron_man_2::ShouldPreserveSessionLog(EC::kLauncherQuit, true, false, false));
  CHECK(iron_man_2::ShouldPreserveSessionLog(EC::kLauncherQuit, false, true, false));
  CHECK(iron_man_2::ShouldPreserveSessionLog(EC::kLauncherQuit, false, false, true));
  CHECK(iron_man_2::ShouldPreserveSessionLog(EC::kTerminalRuntimeFailure, false, false, false));
  CHECK(iron_man_2::ShouldPreserveSessionLog(EC::kUnknown, false, false, false));
  CHECK(!iron_man_2::ShouldPreserveSessionLog(EC::kLauncherQuit, false, false, false));
}

void TestShouldWriteMinidump() {
  std::printf("minidump write policy\n");
  using EC = iron_man_2::ExitClassification;
  CHECK(iron_man_2::ShouldWriteMinidump(EC::kUnhandledNativeException));
  CHECK(!iron_man_2::ShouldWriteMinidump(EC::kLauncherQuit));
  CHECK(!iron_man_2::ShouldWriteMinidump(EC::kTerminalRuntimeFailure));
  CHECK(!iron_man_2::ShouldWriteMinidump(EC::kTerminalGpuFailure));
  CHECK(!iron_man_2::ShouldWriteMinidump(EC::kUnknown));
}

void TestLifecycleTracker() {
  std::printf("lifecycle tracker\n");
  iron_man_2::LifecycleTracker tracker;
  tracker.Reset();
  CHECK(tracker.startup_phase() == iron_man_2::StartupPhase::kProcessInit);
  CHECK(tracker.exit_classification() == iron_man_2::ExitClassification::kUnknown);
  CHECK(tracker.last_transition() == nullptr);
  CHECK(tracker.failure_summary() == nullptr);

  tracker.SetStartupPhase(iron_man_2::StartupPhase::kGraphicsInit);
  CHECK(tracker.startup_phase() == iron_man_2::StartupPhase::kGraphicsInit);

  tracker.RecordSubsystemTransition("Graphics initialized");
  CHECK(std::strcmp(tracker.last_transition(), "Graphics initialized") == 0);

  CHECK(tracker.RecordExit(iron_man_2::ExitClassification::kNormalGuestExit));
  CHECK(tracker.exit_classification() == iron_man_2::ExitClassification::kNormalGuestExit);
  CHECK(!tracker.RecordExit(iron_man_2::ExitClassification::kLauncherQuit));
  CHECK(tracker.exit_classification() == iron_man_2::ExitClassification::kNormalGuestExit);

  CHECK(tracker.RecordExit(iron_man_2::ExitClassification::kTerminalRuntimeFailure));
  CHECK(tracker.exit_classification() == iron_man_2::ExitClassification::kTerminalRuntimeFailure);

  tracker.RecordStartupFailure(iron_man_2::StartupPhase::kGameDataValidation, "XEX hash mismatch");
  CHECK(tracker.exit_classification() == iron_man_2::ExitClassification::kTerminalRuntimeFailure);
  CHECK(tracker.startup_phase() == iron_man_2::StartupPhase::kGameDataValidation);
  CHECK(Has(tracker.failure_summary(), "GameDataValidation"));
  CHECK(Has(tracker.failure_summary(), "XEX hash mismatch"));
}

void TestExitSeverity() {
  std::printf("requested exits never hide a later failure\n");
  using EC = iron_man_2::ExitClassification;
  iron_man_2::LifecycleTracker tracker;
  CHECK(!tracker.RecordExit(EC::kUnknown));
  CHECK(tracker.RecordExit(EC::kWindowClose));
  CHECK(!tracker.RecordExit(EC::kNormalGuestExit));
  tracker.RecordStartupFailure(iron_man_2::StartupPhase::kRuntimeSetup, "setup");
  CHECK(tracker.exit_classification() == EC::kHandledStartupFailure);
  CHECK(tracker.RecordExit(EC::kTerminalGpuFailure));
  CHECK(tracker.RecordExit(EC::kUnhandledNativeException));
  CHECK(!tracker.RecordExit(EC::kTerminalRuntimeFailure));
  CHECK(!tracker.RecordExit(EC::kLauncherQuit));
  CHECK(tracker.exit_classification() == EC::kUnhandledNativeException);
}

void TestLogRetentionNameValidation() {
  std::printf("log retention name validation\n");
  CHECK(iron_man_2::IsOwnedSessionLogName("iron_man_2_001.log"));
  CHECK(iron_man_2::IsOwnedSessionLogName("iron_man_2_001.log.1"));
  CHECK(!iron_man_2::IsOwnedSessionLogName("other_001.log"));
  CHECK(!iron_man_2::IsOwnedSessionLogName("iron_man_2_note.log"));
  CHECK(iron_man_2::IsOwnedSessionDumpName("iron_man_2_001.dmp"));
  CHECK(iron_man_2::IsOwnedSessionDumpName("iron_man_2_001_2.dmp"));
  CHECK(iron_man_2::IsOwnedDiscardMarkerName("iron_man_2_001.log.discard"));
  CHECK(!iron_man_2::IsOwnedDiscardMarkerName("other_001.log.discard"));

  CHECK(iron_man_2::SessionStemFromArtifact("iron_man_2_001.log") == "iron_man_2_001");
  CHECK(iron_man_2::SessionStemFromArtifact("iron_man_2_001.log.1") == "iron_man_2_001");
  CHECK(iron_man_2::SessionStemFromArtifact("iron_man_2_001.dmp") == "iron_man_2_001");
  CHECK(iron_man_2::SessionStemFromArtifact("iron_man_2_001_2.dmp") == "iron_man_2_001");
  CHECK(iron_man_2::SessionStemFromArtifact("iron_man_2_001.log.discard") == "iron_man_2_001");
}

void TestPrivacyScrubbing() {
  std::printf("privacy scrubbing\n");
  iron_man_2::PrivateFacts facts;
  facts.user_names = {"ExampleUser", "Administrator"};
  facts.machine_names = {"DESKTOP-ABC123"};
  facts.profile_folders = {"C:\\Users\\ExampleUser"};
  facts.install_folders = {"D:\\Games\\IronMan2"};
  facts.secrets = {"token_xyz123", "friend_code_456"};

  std::string input = "User ExampleUser on DESKTOP-ABC123 at C:\\Users\\ExampleUser\\AppData with token_xyz123";
  std::string scrubbed = iron_man_2::ScrubText(input, facts);
  CHECK(scrubbed.find("ExampleUser") == std::string::npos);
  CHECK(scrubbed.find("DESKTOP-ABC123") == std::string::npos);
  CHECK(scrubbed.find("ExampleUser") == std::string::npos);
  CHECK(scrubbed.find("token_xyz123") == std::string::npos);
  CHECK(scrubbed.find("friend_code_456") == std::string::npos);

  std::string input2 = "Frame 1234 at 0x825520F8, game hash abcdef123456, driver 31.0.15.1234";
  std::string scrubbed2 = iron_man_2::ScrubText(input2, facts);
  CHECK(Has(scrubbed2, "Frame 1234"));
  CHECK(Has(scrubbed2, "0x825520F8"));
  CHECK(Has(scrubbed2, "abcdef123456"));
  CHECK(Has(scrubbed2, "31.0.15.1234"));
}

void TestCrashReportWithPPCState() {
  std::printf("crash report with PowerPC guest state\n");
  iron_man_2::CrashReport report = BaseReport();
  report.ppc.valid = true;
  report.ppc.gpr[1] = 0x80001000;
  report.ppc.lr = 0x825520F8;
  report.ppc.ctr = 0x82553000;
  report.ppc.cr = 0x12345678;
  report.ppc.xer = 0x20000000;
  report.ppc.f31 = 0x3FF0000000000000ull;
  report.ppc.target_previous = {0x82551000u, "sub_82551000", true};
  report.ppc.target_next = {0x82553000u, "sub_82553000", true};
  report.has_context = true;

  const std::string text = Format(report);
  CHECK(Has(text, "PPC GPR[1]: 0x80001000"));
  CHECK(Has(text, "LR: 0x825520F8"));
  CHECK(Has(text, "CTR: 0x82553000"));
  CHECK(Has(text, "CR: 0x12345678"));
  CHECK(Has(text, "XER: 0x20000000"));
  CHECK(Has(text, "F31: 0x3FF0000000000000"));
  CHECK(Has(text, "Guest function (prev): sub_82551000"));
  CHECK(Has(text, "Guest function (next): sub_82553000"));
  CHECK(Has(text, "FPSCR: 0x00000000"));
  CHECK(Has(text, "Last indirect target: 0x00000000"));
  CHECK(!Has(text, "NOT REGISTERED"));
}

void TestCrashReportIndirectTarget() {
  std::printf("crash report keeps FPSCR and the unregistered indirect target\n");
  iron_man_2::CrashReport report = BaseReport();
  report.ppc.valid = true;
  report.ppc.fpscr = 0x82004000;
  report.ppc.last_indirect_target = 0x82552000;
  report.ppc.target_previous = {0x82551000u, "sub_82551000", true};
  std::string text = Format(report);
  CHECK(Has(text, "FPSCR: 0x82004000"));
  CHECK(Has(text, "Last indirect target: 0x82552000"));
  CHECK(Has(text, "Indirect target NOT REGISTERED, registered neighbours: sub_82551000 .. none"));
  report.ppc.target_previous = {};
  report.ppc.target_next = {0x82553000u, "sub_82553000", true};
  CHECK(Has(Format(report), "registered neighbours: none .. sub_82553000"));
  report.ppc.last_indirect_registered = true;
  CHECK(!Has(Format(report), "NOT REGISTERED"));
}

void TestCrashReportSessionContext() {
  std::printf("crash report names the session and lifecycle phase\n");
  iron_man_2::CrashReport report = BaseReport();
  CHECK(!Has(Format(report), "Session ID:"));
  std::snprintf(report.session_id, sizeof(report.session_id), "%s", "20261204-120000-p42-beef");
  report.lifecycle_phase = "Shutdown";
  const std::string text = Format(report);
  CHECK(Has(text, "Session ID: 20261204-120000-p42-beef"));
  CHECK(Has(text, "Lifecycle phase: Shutdown"));
}

}  // namespace

int main() {
  TestCrashReportFormatting();
  TestExceptionCodeNames();
  TestAccessViolationParameters();
  TestModuleOffsetCalculation();
  TestUnknownModuleFallback();
  TestStackFramesWithOffsets();
  TestParametersBounded();
  TestGuestFunctionAndRuntimeState();
  TestRecursionGuard();
  TestMinidumpPathGeneration();
  TestLifecycleClassification();
  TestShouldPreserveSessionLog();
  TestShouldWriteMinidump();
  TestLifecycleTracker();
  TestExitSeverity();
  TestLogRetentionNameValidation();
  TestPrivacyScrubbing();
  TestCrashReportWithPPCState();
  TestCrashReportIndirectTarget();
  TestCrashReportSessionContext();

  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
