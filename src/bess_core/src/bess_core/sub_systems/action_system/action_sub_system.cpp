#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "common/logger.h"

namespace Bess::Core::ActionSystem {
    void ActionSubSystem::onInit() {
        clear();

        ActionDesc action1{
            .name = "test_action_1",
            .description = "This is a test action 1",
            .trigger = ActionTrigger::newTrigger()
                           .withMetaKey(MetaKey::ctrl)
                           .withKey(KeyCode::a),
            .executeCB =
                []() {
                    BESS_INFO("Executing test action 1"); //
                },
        };

        registerAction(action1);

        ActionDesc action2{
            .name = "test_action_2",
            .description = "This is a test action 2",
            .trigger =
                ActionTrigger::newTrigger()
                    .withMetaKey(MetaKey::shift)
                    .withMouse(MouseButton::left, MouseButtonAction::press),
            .executeCB =
                []() {
                    BESS_INFO("Executing test action 2"); //
                },
        };

        registerAction(action2);
    }

    void ActionSubSystem::onDestroy() {
        clear();
    }

    bool ActionSubSystem::registerAction(const ActionDesc &action) {
        if (action.name.empty()) {
            BESS_ERROR("Action name cannot be empty");
            return false;
        }

        if (action.executeCB == nullptr) {
            BESS_ERROR("Action {} execute callback cannot be null",
                       action.name);
            return false;
        }

        if (m_actions.contains(action.name)) {
            BESS_ERROR("Action with name '{}' already exists", action.name);
            return false;
        }

        const uint64_t triggerHash = action.trigger.toUint64();

        if (m_actionMap.contains(triggerHash)) {
            BESS_ERROR("Action with trigger '{}' already exists", triggerHash);
            return false;
        }

        m_actions[action.name] = action;
        m_actionMap[triggerHash] = action.executeCB;
        m_triggerToActionNameMap[triggerHash] = action.name;

        return true;
    }

    bool ActionSubSystem::unregisterAction(const std::string &actionName) {
        auto it = m_actions.find(actionName);
        if (it == m_actions.end()) {
            BESS_ERROR("Action with name '{}' does not exist", actionName);
            return false;
        }

        const uint64_t triggerHash = it->second.trigger.toUint64();
        m_actionMap.erase(triggerHash);
        m_actions.erase(it);
        m_triggerToActionNameMap.erase(triggerHash);

        return true;
    }

    bool ActionSubSystem::executeAction(const std::string &actionName) {
        auto it = m_actions.find(actionName);
        if (it == m_actions.end()) {
            BESS_ERROR("Action with name '{}' does not exist", actionName);
            return false;
        }

        const uint64_t triggerHash = it->second.trigger.toUint64();
        auto cbIt = m_actionMap.find(triggerHash);
        if (cbIt == m_actionMap.end()) {
            BESS_ERROR("No callback found for action '{}'", actionName);
            return false;
        }

        cbIt->second(); // Execute the callback
        return true;
    }

    bool ActionSubSystem::executeAction(uint64_t triggerHash) {
        auto cbIt = m_actionMap.find(triggerHash);
        if (cbIt == m_actionMap.end()) {
            return false;
        }

        cbIt->second(); // Execute the callback
        return true;
    }

    bool ActionSubSystem::hasAction(const uint64_t &triggerHash) const {
        return m_actionMap.contains(triggerHash);
    }

    const ActionDesc *
    ActionSubSystem::getAction(const std::string &actionName) const {
        auto it = m_actions.find(actionName);
        if (it != m_actions.end()) {
            return &it->second;
        }
        return nullptr;
    }

    void ActionSubSystem::clear() {
        m_actionMap.clear();
        m_actions.clear();
        m_triggerToActionNameMap.clear();
    }

} // namespace Bess::Core::ActionSystem
