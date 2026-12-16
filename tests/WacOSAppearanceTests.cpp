#include "WacOSAppearance.h"

#include <iostream>
#include <string_view>

namespace
{
    bool Require(bool condition, const char* message)
    {
        if (condition)
            return true;
        std::cerr << "FAILED: " << message << '\n';
        return false;
    }
}

int main()
{
    using focusglass::wacos::ParseThemeSettings;
    using focusglass::wacos::Theme;

    bool success = true;
    success &= Require(ParseThemeSettings("") == Theme::Sequoia,
        "empty settings should resolve to the default Sequoia appearance");
    success &= Require(ParseThemeSettings("liquid_glass=1\n") == Theme::Tahoe,
        "Liquid Glass without Golden Gate should resolve to Tahoe");
    success &= Require(ParseThemeSettings("liquid_glass=1\ngolden_gate=1\n") == Theme::GoldenGate,
        "Liquid Glass plus Golden Gate should resolve to Golden Gate");
    success &= Require(ParseThemeSettings("leopard=1\n") == Theme::Leopard,
        "Leopard should resolve when Liquid Glass is disabled");
    success &= Require(ParseThemeSettings("leopard=1\nliquid_glass=1\n") == Theme::Tahoe,
        "Liquid Glass should take precedence over Leopard");
    success &= Require(ParseThemeSettings("liquid_glass=1\ngolden_gate=1\nleopard=1\n") == Theme::GoldenGate,
        "Golden Gate should take precedence when both Liquid Glass flags are enabled");
    success &= Require(ParseThemeSettings("\xEF\xBB\xBF# WacOS settings\r\n liquid_glass = 1 \r\n golden_gate = 1\r\n") == Theme::GoldenGate,
        "UTF-8 BOM, comments, CRLF and surrounding whitespace should parse");
    success &= Require(ParseThemeSettings("liquid_glass=0\ngolden_gate=1\nleopard=0\n") == Theme::Sequoia,
        "disabled flags should preserve Sequoia");

    if (!success)
        return 1;

    std::cout << "All FocusGlass WacOS appearance tests passed.\n";
    return 0;
}
