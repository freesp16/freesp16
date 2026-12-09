// A screen for the application's GUI in the tests (app/GuiHost): what the unit's frame buffer is to it — a
// persistent Xrgb8888 buffer to draw into, shown by present(), which keeps what it was asked to show. With more than
// one page the buffer changes at every present, as the KMS surface's does, or as `order` says when the buffer is
// asked for, as the Wayland one's free buffers do; each page then keeps what it was shown last.
#pragma once

#include "deck/hal/Display.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace app_test
{
struct Surface final : hal::RenderSurface
{
    hal::Size size_;
    std::vector<std::vector<std::uint32_t>> pages; // the back buffers (one: the unit's frame buffer)
    std::vector<std::size_t> order;                // the page of each asked-for buffer in turn (none: the next one)
    std::size_t orderAt = 0;
    std::size_t current = 0, shownPage = 0;        // the page drawn into now, the one the last present showed
    hal::FrameBuffer fb;
    long presents = 0, fulls = 0;  // the presents, and those of a whole frame (an empty rect list)
    long shown = 0;                // the pixels a partial present asked for, over the test
    std::vector<hal::Rect> damage; // the last present's rects

    explicit Surface(int w, int h, int pageCount = 1)
        : size_ {w, h},
          pages(static_cast<std::size_t>(pageCount),
                std::vector<std::uint32_t>(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0u))
    {
        select();
    }
    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Soft; }
    hal::Size size() const noexcept override { return size_; }
    hal::FrameBuffer* backBuffer() noexcept override
    {
        if (! order.empty())
        {
            current = order[orderAt % order.size()];
            ++orderAt;
            select();
        }
        return &fb;
    }
    void present(std::span<const hal::Rect> rects) override
    {
        ++presents;
        fulls += rects.empty();
        damage.assign(rects.begin(), rects.end());
        for (const auto& r : rects)
            shown += static_cast<long>(r.width) * static_cast<long>(r.height);
        shownPage = current;
        if (pages.size() > 1 && order.empty())
        {
            current = (current + 1) % pages.size();
            select();
        }
    }
    const std::uint32_t* pixels(std::size_t page = 0) const noexcept { return pages[page].data(); }

private:
    void select() noexcept
    {
        fb.pixels = pages[current].data();
        fb.strideBytes = size_.width * 4;
        fb.size = size_;
        fb.format = hal::PixelFormat::Xrgb8888;
    }
};
} // namespace app_test
