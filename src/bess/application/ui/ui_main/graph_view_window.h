#pragma once

#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "sim_driver/sim_driver.h"
#include "ui/ui_panel.h"

#include <string>
#include <utility>
#include <vector>

namespace Bess::UI {
    struct BESS_API LabeledSignal {
        std::string name;
        SimEngine::SignalKind kind = SimEngine::SignalKind::digital;
        std::vector<std::pair<double, double>> samples;
        std::string liveValueText;
    };

    struct BESS_API GraphViewWindowData {
        int nextTraceId = 0;
        std::vector<std::pair<int, UUID>> traces;
        bool autoFollow = true;
        double xMin = 0.0;
        double xMax = 10.0;
        double windowSpan = 10.0;
    };

    class BESS_API GraphViewWindow : public Panel {
      public:
        GraphViewWindow();

        GraphViewWindowData &getDataRef();

        void onDraw() override;
        void destroy() override;

      private:
        void
        plotSignals(const std::vector<std::pair<int, LabeledSignal>> &signals,
                    double nowSec,
                    bool requestFitAll,
                    float plotHeight = 140.0f);

      private:
        static GraphViewWindowData s_data;
    };
} // namespace Bess::UI
