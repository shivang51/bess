#pragma once

#include "bess_core/scene/scene.h"
#include "common/bess_api.h"

#include "bess_core/scene_v2/scene_base.h"

namespace Bess::Canvas {
    class BESS_API ComponentsScene : public ISceneBase {
      public:
        void init() override;
        void destroy() override;
        void update(TimeMs ts) override;
        void draw(View2D &view) override;
    };
} // namespace Bess::Canvas
