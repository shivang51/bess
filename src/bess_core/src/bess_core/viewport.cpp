#include "bess_core/viewport.h"

namespace Bess::Core::Viewport {
    ViewportContext::ViewportContext() = default;

    ViewportContext::~ViewportContext() = default;

    ViewportContext::ViewportContext(ViewportContext &&) noexcept = default;

    ViewportContext &
    ViewportContext::operator=(ViewportContext &&) noexcept = default;

    void ViewportContext::reset() {
        isFocused = false;

        mode = ViewportMode::normal;
        drawMode = ViewportDrawMode::none;
        connDrawCtx.reset();
        inputCtx.reset();
        pickingReadbackRequest.reset();
        selBoxCtx.reset();
    }
} // namespace Bess::Core::Viewport
