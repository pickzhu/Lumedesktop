#include "platform/windows/shell_activation.h"
#include <windows.h>
#include <shellapi.h>

namespace lume::platform::windows {
ShellLaunch ParseShellLaunch(const std::vector<std::wstring>& arguments) {
    if (arguments.empty()) return {ShellLaunchKind::Interactive};
    if (arguments.size() == 1 && (arguments[0] == L"--tray-only" || arguments[0] == L"-tray-only"))
        return {ShellLaunchKind::TrayOnly};
    return {};
}

ShellLaunch CurrentShellLaunch() {
    int count = 0;
    const auto argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!argv) return {};
    std::vector<std::wstring> arguments;
    for (int i = 1; i < count; ++i) arguments.emplace_back(argv[i]);
    LocalFree(argv);
    return ParseShellLaunch(arguments);
}
}
