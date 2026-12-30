#pragma once

#include "model.h"
#include <memory>

namespace radar {

// All calls are made on the UI thread. Each view owns its presentation resources.
class Visual {
public:
    static constexpr UINT modalMessage=WM_APP+8;
    Visual();
    ~Visual();
    Visual(const Visual&) = delete;
    Visual& operator=(const Visual&) = delete;

    void show(HWND owner, RECT screenBounds, bool companion, const Options& opts);
    // An opaque control-panel child with the same rendering path as the
    // companion. Child coordinates are relative to the parent client area.
    void showPreview(HWND owner, RECT bounds, const Options& opts);
    // coverage follows the active profile: left/right, speaker map, activity only.
    // Pass the overlay only after submitting the same frame to it. A panel
    // can then display the very same layered surface through Windows.
    void update(const Frame&, const Options&, int coverage = 0, const Visual* overlay = nullptr);
    // End capture and show a brief loss message only on an existing overlay.
    // hide() cancels that message too, including during app shutdown.
    void captureLost();
    void hide();
    bool visible() const;
#ifdef TRUONGRADAR_BENCHMARK
    bool usesBitmapPanel() const;
    bool composed() const;
#endif
    HWND handle() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The caller provides the caption and labels. No audio access is involved.
void drawPreview(HDC dc, RECT bounds, const Frame&, const Options&, UINT dpi=96);

} // namespace radar
