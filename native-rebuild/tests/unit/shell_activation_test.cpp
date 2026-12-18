#include "platform/windows/shell_activation.h"
#include "platform/windows/application_tray.h"
#include <iostream>
#include <string>

namespace {
bool passed = true;
void Check(bool value, const char* name) {
    if (!value) { passed = false; std::cerr << "FAIL: " << name << '\n'; }
}
}

int main() {
    using namespace lume::platform::windows;
    Check(MapTrayCommand(1).value_or(TrayAction::Exit) == TrayAction::Open,
        "tray open command");
    Check(MapTrayCommand(2).value_or(TrayAction::Open) == TrayAction::Exit,
        "tray exit command");
    Check(MapTrayCommand(3).value_or(TrayAction::Open) == TrayAction::ExportDiagnostics,
        "tray export diagnostics command");
    Check(!MapTrayCommand(4).has_value(), "unknown tray commands are ignored");
    Check(ParseShellLaunch({}).kind == ShellLaunchKind::Interactive, "empty launch opens manager");
    Check(ParseShellLaunch({L"--tray-only"}).kind == ShellLaunchKind::TrayOnly, "native startup remains hidden");
    Check(ParseShellLaunch({L"-tray-only"}).kind == ShellLaunchKind::TrayOnly, "legacy startup spelling");
    // The account login protocol is gone with the account service: no other
    // launch spelling may be accepted as an activation.
    Check(ParseShellLaunch({L"--login-callback", L"lume://login?code=test-code"}).kind == ShellLaunchKind::Invalid,
        "removed login activation is rejected");
    Check(ParseShellLaunch({L"--tray-only", L"--login-callback"}).kind == ShellLaunchKind::Invalid,
        "ambiguous startup modes rejected");
    Check(ParseShellLaunch({L"--unknown"}).kind == ShellLaunchKind::Invalid, "unknown switches rejected");
    ApplicationTray tray;
    Check(tray.Create(GetModuleHandleW(nullptr), [](TrayAction) {}), "create isolated tray");
    return passed ? 0 : 1;
}
