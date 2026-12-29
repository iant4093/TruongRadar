#pragma once

#include "model.h"
#include <memory>

namespace radar {

// All calls are made on the UI thread. Each view owns its presentation resources.
class Visual {
public:
    Visual();
    ~Visual();
    Visual(const Visual&) = delete;
    Visual& operator=(const Visual&) = delete;

    void show(HWND owner, RECT screenBounds, bool companion, const Options& opts);
    void update(const Frame&, const Options&);
    void hide();
    bool visible() const;
    HWND handle() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The caller provides the caption and labels. No audio access is involved.
void drawPreview(HDC dc, RECT bounds, const Frame&, const Options&);

} // namespace radar
