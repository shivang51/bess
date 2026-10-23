#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/scene_v2/entt_components.h"
#include "common/logger.h"

namespace Bess::Core::ActionSystem {
    void ActionSubSystem::onInit() {
        clear();

        ActionDesc action1{
            .name = "scene.sel_all",
            .description = "Selects all the root entites in the active scene",
            .trigger = ActionTrigger::newTrigger()
                           .withMetaKey(MetaKey::ctrl)
                           .withKey(KeyCode::a),
            .executeCB =
                [](ActionExecCtx ctx) {
                    auto &reg = ctx.sceneCtx.state->getRegistry();
                    reg.view<Canvas::ECS::Comps::Id>(
                           entt::exclude<Canvas::ECS::Comps::Parent>)
                        .each([&reg](entt::entity entity,
                                     const Canvas::ECS::Comps::Id &id) {
                            reg.emplace_or_replace<
                                Canvas::ECS::Comps::Selected>(entity);
                        });
                },
        };

        action1.trigger.scope = ActionScope::scene;

        registerAction(action1);

        ActionDesc action2{
            .name = "test_action_2",
            .description = "This is a test action 2",
            .trigger =
                ActionTrigger::newTrigger()
                    .withMetaKey(MetaKey::shift)
                    .withMouse(MouseButton::left, MouseButtonAction::press),
            .executeCB =
                [](ActionExecCtx ctx) {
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

    bool ActionSubSystem::executeAction(const std::string &actionName,
                                        ActionExecCtx ctx) {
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

        cbIt->second(ctx); // Execute the callback
        return true;
    }

    bool ActionSubSystem::executeAction(uint64_t triggerHash,
                                        ActionExecCtx ctx) {
        auto cbIt = m_actionMap.find(triggerHash);
        if (cbIt == m_actionMap.end()) {
            return false;
        }

        cbIt->second(ctx); // Execute the callback
        return true;
    }

    bool ActionSubSystem::hasAction(const uint64_t &triggerHash) const {
        return m_actionMap.contains(triggerHash) &&
               m_triggerToActionNameMap.contains(triggerHash) &&
               m_actions.contains(m_triggerToActionNameMap.at(triggerHash));
    }

    const ActionDesc *
    ActionSubSystem::getAction(const std::string &actionName) const {
        auto it = m_actions.find(actionName);
        if (it != m_actions.end()) {
            return &it->second;
        }
        return nullptr;
    }

    bool ActionSubSystem::hasScope(uint64_t triggerHash,
                                   ActionScope scope) const {
        auto it = m_triggerToActionNameMap.find(triggerHash);
        if (it == m_triggerToActionNameMap.end()) {
            return false;
        }

        const std::string &actionName = it->second;
        auto actionIt = m_actions.find(actionName);
        if (actionIt == m_actions.end()) {
            return false;
        }

        return actionIt->second.trigger.scope == scope;
    }

    ActionScope ActionSubSystem::getScope(uint64_t triggerHash) const {
        if (!hasAction(triggerHash)) {
            throw std::runtime_error("Action with trigger hash does not exist");
        }

        auto it = m_triggerToActionNameMap.find(triggerHash);

        const std::string &actionName = it->second;
        auto actionIt = m_actions.find(actionName);

        return actionIt->second.trigger.scope;
    }

    void ActionSubSystem::clear() {
        m_actions.clear();
        m_actionMap.clear();
        m_triggerToActionNameMap.clear();
    }

} // namespace Bess::Core::ActionSystem
