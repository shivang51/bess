#pragma once

#include "bess_core/project_session/project_session.h"
#include "bess_core/scene_v2/scene_base.h"
#include "bess_core/sub_systems/input_sub_system_types.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/sub_system.h"

#include <cstdint>
#include <functional>
#include <string>

namespace Bess::Core::ActionSystem {

    // Decides on which scope the trigger will be considered.
    enum class ActionScope : uint8_t {
        none = 0,
        app = 1 << 0,
        project = 1 << 1,
        scene = 1 << 2,
    };

    enum class MetaKey : uint8_t {
        none = 0,
        ctrl = 1 << 0,
        shift = 1 << 1,
        alt = 1 << 2,
    };

    inline constexpr MetaKey operator|(MetaKey a, MetaKey b) {
        return static_cast<MetaKey>(static_cast<uint8_t>(a) |
                                    static_cast<uint8_t>(b));
    }

    inline constexpr MetaKey &operator|=(MetaKey &a, MetaKey b) {
        a = a | b;
        return a;
    }

    struct ActionKey {
        bool useKeyCode = false;
        KeyCode keyCode = KeyCode::unknown;
        KeyAction keyAction = KeyAction::unknown;
    };

    struct ActionMouse {
        bool useMouseButton = false;
        MouseButton mouseButton = MouseButton::unknown;
        MouseButtonAction mouseAction = MouseButtonAction::unknown;
    };

    struct BESS_API ActionTrigger {
        MetaKey metaKey = MetaKey::none;
        ActionKey key = {};
        ActionMouse mouse = {};
        ActionScope scope = ActionScope::none;
        bool manualTrigger =
            false; // If true, this action can only be triggered manually and
                   // not via input events. Though scope is still considered.

        static ActionTrigger newTrigger() {
            return {};
        }

        static ActionTrigger manual() {
            ActionTrigger trigger{};
            trigger.manualTrigger = true;
            return trigger;
        }

        ActionTrigger &withMetaKey(MetaKey meta) {
            metaKey = meta;
            return *this;
        }

        ActionTrigger &withKey(KeyCode code) {
            key.useKeyCode = true;
            key.keyCode = code;
            key.keyAction =
                KeyAction::press; // Default to press if not specified
            return *this;
        }

        ActionTrigger &withKeyAction(KeyAction action) {
            key.keyAction = action;
            return *this;
        }

        ActionTrigger &withMouse(MouseButton button, MouseButtonAction action) {
            mouse.useMouseButton = true;
            mouse.mouseButton = button;
            mouse.mouseAction = action;
            return *this;
        }

        ActionTrigger &withScope(ActionScope scope) {
            this->scope = scope;
            return *this;
        }

        uint64_t toUint64() const {
            // 3 bits Action Scope
            // 4 bits MouseButtonAction
            // 8 bits MouseButton
            // 1 bit use MouseButton
            // 4 bits KeyAction
            // 16 bits KeyCode
            // 1 bit use KeyCode
            // 3 bits metakey
            // =  40 bits total
            uint64_t value = 0;

            value |= static_cast<uint64_t>(metaKey) & 0x7;
            value |= (static_cast<uint64_t>((int)key.useKeyCode) & 0x1) << 3;
            value |= (static_cast<uint64_t>(key.keyCode) & 0xFFFF) << 4;
            value |= (static_cast<uint64_t>(key.keyAction) & 0xF) << 20;
            value |= (static_cast<uint64_t>((int)mouse.useMouseButton) & 0x1)
                     << 24;
            value |= (static_cast<uint64_t>(mouse.mouseButton) & 0xFF) << 25;
            value |= (static_cast<uint64_t>(mouse.mouseAction) & 0xF) << 33;
            value |= (static_cast<uint64_t>(scope) & 0x7) << 37;

            return value;
        }

        static ActionTrigger fromUint64(uint64_t value) {
            ActionTrigger trigger;

            trigger.metaKey = static_cast<MetaKey>(value & 0x7);
            trigger.key.useKeyCode = (value >> 3) & 0x1;
            trigger.key.keyCode = static_cast<KeyCode>((value >> 4) & 0xFFFF);
            trigger.key.keyAction = static_cast<KeyAction>((value >> 20) & 0xF);
            trigger.mouse.useMouseButton = (value >> 24) & 0x1;
            trigger.mouse.mouseButton =
                static_cast<MouseButton>((value >> 25) & 0xFF);
            trigger.mouse.mouseAction =
                static_cast<MouseButtonAction>((value >> 33) & 0xF);
            trigger.scope = static_cast<ActionScope>((value >> 37) & 0x7);

            return trigger;
        }
    };

    struct BESS_API ActionExecCtx {
        struct AppCtx {
        } appCtx;

        struct ProjectCtx {
            std::shared_ptr<ProjectSession> projSession;
        } projCtx;

        struct SceneCtx {
            Canvas::ISceneState *state;
            UUID sceneId;
        } sceneCtx;

        void *userData = nullptr;
    };

    struct BESS_API ActionDesc {
        std::string name;
        std::string description;
        ActionTrigger trigger;
        std::function<void(ActionExecCtx ctx)> executeCB;
    };

    class BESS_API ActionSubSystem : public ISubSystem {
      public:
        ActionSubSystem() = default;
        ~ActionSubSystem() override = default;

        void onInit() override;

        void onDestroy() override;

        bool registerAction(const ActionDesc &action);

        bool unregisterAction(const std::string &actionName);

        bool executeAction(const std::string &actionName, ActionExecCtx ctx);

        bool executeAction(uint64_t triggerHash, ActionExecCtx ctx);

        bool hasAction(const uint64_t &triggerHash) const;

        bool hasAction(const std::string &actionName) const;

        const ActionDesc *getAction(const std::string &actionName) const;

        const HashMap<std::string, ActionDesc> &getActions() const;

        bool hasScope(uint64_t triggerHash, ActionScope scope) const;
        ActionScope getScope(uint64_t triggerHash) const;

      private:
        void clear();

      private:
        HashMap<uint64_t, std::function<void(ActionExecCtx)>> m_actionMap;
        HashMap<std::string, ActionDesc> m_actions;
        HashMap<uint64_t, std::string> m_triggerToActionNameMap;
    };

} // namespace Bess::Core::ActionSystem
