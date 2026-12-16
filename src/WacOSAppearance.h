#pragma once

#include <cstddef>
#include <string_view>

namespace focusglass::wacos
{
    // Public WacOS appearance flags are read from %APPDATA%\\Shell\\ajustes.txt.
    // This parser intentionally depends only on the documented key/value format.
    enum class Theme
    {
        Sequoia,
        Tahoe,
        GoldenGate,
        Leopard
    };

    inline Theme ParseThemeSettings(std::string_view contents) noexcept
    {
        bool liquidGlass = false;
        bool goldenGate = false;
        bool leopard = false;
        bool firstLine = true;

        while (!contents.empty())
        {
            const std::size_t newline = contents.find('\n');
            std::string_view line = contents.substr(0, newline);
            if (newline == std::string_view::npos)
                contents = {};
            else
                contents.remove_prefix(newline + 1);

            if (firstLine && line.size() >= 3 &&
                static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF)
                line.remove_prefix(3);
            firstLine = false;

            if (!line.empty() && line.back() == '\r')
                line.remove_suffix(1);

            const std::size_t first = line.find_first_not_of(" \t");
            if (first == std::string_view::npos)
                continue;
            line.remove_prefix(first);
            const std::size_t separator = line.find('=');
            if (separator == std::string_view::npos)
                continue;

            std::string_view key = line.substr(0, separator);
            std::string_view value = line.substr(separator + 1);
            const auto trim = [](std::string_view& text)
            {
                const std::size_t begin = text.find_first_not_of(" \t");
                if (begin == std::string_view::npos)
                {
                    text = {};
                    return;
                }
                text.remove_prefix(begin);
                const std::size_t end = text.find_last_not_of(" \t");
                text = text.substr(0, end + 1);
            };
            trim(key);
            trim(value);
            const bool enabled = !value.empty() && value.front() == '1';

            if (key == "liquid_glass")
                liquidGlass = enabled;
            else if (key == "golden_gate")
                goldenGate = enabled;
            else if (key == "leopard")
                leopard = enabled;
        }

        // Match WacOS theme precedence: Leopard only when Liquid Glass is off;
        // Golden Gate requires both the Liquid Glass and Golden Gate flags.
        if (leopard && !liquidGlass)
            return Theme::Leopard;
        if (liquidGlass && goldenGate)
            return Theme::GoldenGate;
        if (liquidGlass)
            return Theme::Tahoe;
        return Theme::Sequoia;
    }
}
