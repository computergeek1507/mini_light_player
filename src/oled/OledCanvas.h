#ifndef OLEDCANVAS_H
#define OLEDCANVAS_H

#include <cstdint>
#include <string>
#include <vector>

// What the little screen shows. Kept apart from the driver so it can be drawn
// and checked without one.
struct OledContent
{
    bool Playing{ false };
    std::string Address;
    std::string Clock;
    std::string Title;  // the sequence, or what is up next
    std::string Detail; // the playlist, or when it starts
    uint64_t ElapsedMS{ 0 };
    uint64_t DurationMS{ 0 };
};

// One bit per pixel, arranged the way SSD1306 and SH1106 memory is: a byte is
// eight pixels down, lowest bit on top, in rows of Width bytes called pages.
class OledCanvas
{
public:
    static constexpr int Width = 128;

    explicit OledCanvas(int height) : m_height(height), m_bits(static_cast<size_t>(Width) * height / 8, 0) {}

    // tick counts redraws and moves names too long to fit.
    void Draw(OledContent const& content, unsigned tick);

    [[nodiscard]] int Height() const { return m_height; }
    [[nodiscard]] int Pages() const { return m_height / 8; }
    [[nodiscard]] uint8_t const* Page(int page) const { return &m_bits[static_cast<size_t>(page) * Width]; }
    [[nodiscard]] bool Pixel(int x, int y) const { return (m_bits[static_cast<size_t>(y / 8) * Width + x] >> (y % 8)) & 1; }

private:
    void Set(int x, int y);
    void Text(int x, int y, std::string const& text, int scale = 1);
    void Scrolling(int y, std::string const& text, int scale, unsigned tick);
    void Bar(int y, int height, double part);

    int m_height;
    std::vector<uint8_t> m_bits;
};

#endif
