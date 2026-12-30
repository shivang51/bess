#pragma once

#include "common/bess_api.h"

#include "common/types.h"
#include "pages/main_page/main_page_state.h"
#include "pages/page.h"
#include "window.h"

#include <memory>

namespace Bess::Pages {

    class BESS_API MainPage : public Page {
      public:
        MainPage(const std::shared_ptr<Window> &parentWindow);
        ~MainPage() override;

        static bool s_headless;
        static void setHeadless(bool headless);

        static std::shared_ptr<MainPage> &
        getInstance(const std::shared_ptr<Window> &parentWindow = nullptr);

        void draw() override;

        void update(TimeMs ts) override;

        std::shared_ptr<Window> getParentWindow();

        void destory();

        MainPageState &getState();

      private:
        std::shared_ptr<Window> m_parentWindow;

        void handleKeyboardShortcuts();

      private:
        MainPageState m_state;

        bool m_isDestroyed = false;
    };
} // namespace Bess::Pages
