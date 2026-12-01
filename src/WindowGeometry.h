#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace focusglass::geometry
{
    struct Rect
    {
        std::int32_t left{};
        std::int32_t top{};
        std::int32_t right{};
        std::int32_t bottom{};
    };

    struct SubtractionResult
    {
        std::array<Rect, 4> regions{};
        std::size_t count{};
    };

    constexpr bool IsValid(const Rect& rect) noexcept
    {
        return rect.left < rect.right && rect.top < rect.bottom;
    }

    constexpr bool Intersects(const Rect& first, const Rect& second) noexcept
    {
        return first.left < second.right && first.right > second.left &&
            first.top < second.bottom && first.bottom > second.top;
    }

    constexpr SubtractionResult Subtract(const Rect& source, const Rect& occluder) noexcept
    {
        SubtractionResult result{};
        if (!IsValid(source))
            return result;
        if (!Intersects(source, occluder))
        {
            result.regions[0] = source;
            result.count = 1;
            return result;
        }

        const Rect intersection{
            source.left > occluder.left ? source.left : occluder.left,
            source.top > occluder.top ? source.top : occluder.top,
            source.right < occluder.right ? source.right : occluder.right,
            source.bottom < occluder.bottom ? source.bottom : occluder.bottom
        };

        const auto add = [&result](const Rect& region)
        {
            if (IsValid(region))
                result.regions[result.count++] = region;
        };

        add({ source.left, source.top, source.right, intersection.top });
        add({ source.left, intersection.bottom, source.right, source.bottom });
        add({ source.left, intersection.top, intersection.left, intersection.bottom });
        add({ intersection.right, intersection.top, source.right, intersection.bottom });
        return result;
    }

    constexpr std::uint64_t Area(const Rect& rect) noexcept
    {
        if (!IsValid(rect))
            return 0;
        return static_cast<std::uint64_t>(
            rect.right - static_cast<std::int64_t>(rect.left)) *
            static_cast<std::uint64_t>(
                rect.bottom - static_cast<std::int64_t>(rect.top));
    }

    constexpr bool CenterCutoutPreservesArea() noexcept
    {
        const auto result = Subtract({ 0, 0, 100, 100 }, { 25, 25, 75, 75 });
        if (result.count != 4)
            return false;
        std::uint64_t remainingArea = 0;
        for (std::size_t i = 0; i < result.count; ++i)
        {
            if (!IsValid(result.regions[i]))
                return false;
            remainingArea += Area(result.regions[i]);
            for (std::size_t j = i + 1; j < result.count; ++j)
                if (Intersects(result.regions[i], result.regions[j]))
                    return false;
        }
        return remainingArea == 7500;
    }

    static_assert(CenterCutoutPreservesArea(),
        "Subtract must return disjoint regions whose area excludes the cutout.");
    static_assert(Subtract({ 0, 0, 100, 100 }, { 20, 20, 80, 80 }).count == 4,
        "A centered occluder must leave four visible regions.");
    static_assert(Subtract({ 0, 0, 100, 100 }, { 0, 0, 100, 100 }).count == 0,
        "A full-cover occluder must leave no visible region.");
    static_assert(Subtract({ 0, 0, 100, 100 }, { 100, 0, 150, 100 }).count == 1,
        "Touching edges must not count as overlap.");
    static_assert(Area(Subtract({ 0, 0, 100, 100 }, { 50, 0, 150, 100 }).regions[0]) == 5000,
        "A half-width occluder must leave exactly half the source visible.");
}
