// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The swapchain's format (polaris/backends/vulkan/presentation/surface_format.h): SDR picks what the
// backend always picked, also when the surface lists HDR colour spaces first; HDR picks the asked
// kind, else the other one, and SDR where the encode pass cannot write either (directly or through
// a blit). The formats are Vulkan's; the lists stand for what a desktop or Windows driver offers.
#include <vector>

#include "polaris/backends/vulkan/presentation/surface_format.h"
#include "tests/check.h"

namespace {

using openrac::hdr::Output;
using openrac::vk::choose_surface_format;
using openrac::vk::offers_hdr;

// The surface formats the lists below are made of, by their pixel format and colour space.
constexpr VkSurfaceFormatKHR kBgra{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
constexpr VkSurfaceFormatKHR kBgraSrgb{VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
constexpr VkSurfaceFormatKHR kRgb10Sdr{
    VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR
};
constexpr VkSurfaceFormatKHR kHdr10{
    VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT
};
constexpr VkSurfaceFormatKHR kHdr10Bgr{
    VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT
};
constexpr VkSurfaceFormatKHR kScRgb{
    VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT
};

// Returns whether `a` and `b` are the same pixel format in the same colour space.
bool same(const VkSurfaceFormatKHR& a, const VkSurfaceFormatKHR& b) {
    return a.format == b.format && a.colorSpace == b.colorSpace;
}

// A storage check that can write every format.
bool store_all(void*, VkFormat) {
    return true;
}

// A storage check that can write no format.
bool store_none(void*, VkFormat) {
    return false;
}

// A storage check that can write only the 16-bit float format.
bool store_floats_only(void*, VkFormat f) {
    return f == VK_FORMAT_R16G16B16A16_SFLOAT;
}

// The SDR choice before HDR existed: the first linear 8- or 10-bit format, else the first one.
void test_sdr_as_before() {
    const std::vector<VkSurfaceFormatKHR> desktop{kBgraSrgb, kBgra, kRgb10Sdr};
    auto c = choose_surface_format(desktop, Output::Sdr, store_all, nullptr);

    CHECK(same(c.format, kBgra) && c.output == Output::Sdr);
    const std::vector<VkSurfaceFormatKHR> only_srgb{kBgraSrgb};

    c = choose_surface_format(only_srgb, Output::Sdr, store_all, nullptr);
    CHECK(same(c.format, kBgraSrgb));
    // HDR colour spaces listed first never become the SDR choice.
    const std::vector<VkSurfaceFormatKHR> hdr_first{kHdr10, kScRgb, kBgraSrgb, kBgra};

    c = choose_surface_format(hdr_first, Output::Sdr, store_all, nullptr);
    CHECK(same(c.format, kBgra) && c.output == Output::Sdr);
}

// Checks that HDR picks the kind asked for, else the other kind, else SDR.
void test_hdr_kinds() {
    const std::vector<VkSurfaceFormatKHR> windows{kBgra, kRgb10Sdr, kHdr10, kScRgb};
    auto c = choose_surface_format(windows, Output::Hdr10, store_all, nullptr);

    CHECK(same(c.format, kHdr10) && c.output == Output::Hdr10);
    c = choose_surface_format(windows, Output::ScRgb, store_all, nullptr);
    CHECK(same(c.format, kScRgb) && c.output == Output::ScRgb);
    // The other kind when the asked one cannot be written.
    c = choose_surface_format(windows, Output::Hdr10, store_floats_only, nullptr);
    CHECK(same(c.format, kScRgb) && c.output == Output::ScRgb);
    // Neither: SDR, as before.
    c = choose_surface_format(windows, Output::Hdr10, store_none, nullptr);
    CHECK(same(c.format, kBgra) && c.output == Output::Sdr);
    c = choose_surface_format(windows, Output::Hdr10, nullptr, nullptr);
    CHECK(c.output == Output::Sdr);
    // A2R10G10B10 HDR10 is taken when the pass can write it (through a blit), else SDR.
    const std::vector<VkSurfaceFormatKHR> bgr_only{kBgra, kHdr10Bgr};

    c = choose_surface_format(bgr_only, Output::Hdr10, store_all, nullptr);
    CHECK(same(c.format, kHdr10Bgr) && c.output == Output::Hdr10);
    c = choose_surface_format(bgr_only, Output::Hdr10, store_none, nullptr);
    CHECK(same(c.format, kBgra) && c.output == Output::Sdr);
}

// Checks that a surface offers HDR when it lists an HDR10 or scRGB format.
void test_offers() {
    CHECK(offers_hdr(std::vector<VkSurfaceFormatKHR>{kBgra, kHdr10}));
    CHECK(offers_hdr(std::vector<VkSurfaceFormatKHR>{kScRgb}));
    CHECK(offers_hdr(std::vector<VkSurfaceFormatKHR>{kBgra, kHdr10Bgr}));
    CHECK(!offers_hdr(std::vector<VkSurfaceFormatKHR>{kBgra, kRgb10Sdr}));
}

}  // namespace

int main() {
    test_sdr_as_before();
    test_hdr_kinds();
    test_offers();
    return openrac::test::result();
}
