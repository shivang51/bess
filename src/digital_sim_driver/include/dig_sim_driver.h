#pragma once

#include "common/bess_api.h"

#include "common/bess_uuid.h"
#include "common/logger.h"
#include "common/types.h"
#include "sim_driver/event_based_sim_driver.h"
#include "sim_driver/sim_driver.h"
#include "json/value.h"
#include "json/writer.h"
#include <memory>

namespace Bess::SimEngine::Drivers::Digital {

    struct BESS_API DigCompState {
        std::vector<PortState> inputStates;
        std::vector<PortState> outputStates;
    };

    struct BESS_API DigCompSimData : SimFnDataBase {
        std::vector<PortState> inputStates;
        std::vector<PortState> outputStates;
        std::vector<std::string> *expressions = nullptr;
        TimeNs simTime;
        DigCompState prevState;
    };

    class BESS_API DigCompDef : public EvtBasedCompDef {
      public:
        static constexpr const char *TypeName = "digital_compdef";

        DigCompDef() = default;

        typedef std::function<std::shared_ptr<DigCompSimData>(
            const std::shared_ptr<DigCompSimData> &)>
            TDigSimFn;

        DigCompDef(const DigCompDef &other) = default;
        DigCompDef(DigCompDef &&) = default;

        ~DigCompDef() override = default;

        MAKE_GETTER_SETTER(SlotsGroupInfo, InputSlotsInfo, m_inputSlotsInfo)
        MAKE_GETTER_SETTER(SlotsGroupInfo, OutputSlotsInfo, m_outputSlotsInfo)
        MAKE_GETTER_SETTER(OperatorInfo, OpInfo, m_opInfo)
        MAKE_GETTER_SETTER_WC(std::vector<std::string>,
                              OutputExpressions,
                              m_outputExpressions,
                              onExpressionsChange)
        MAKE_GETTER_SETTER(bool, KeepIOCountEq, m_keepIOCountEq)

        void setSimFn(const TDigSimFn &simFn);

        Json::Value toJson() const override;
        void loadJson(const Json::Value &json) override;

        virtual bool computeExpressionsIfNeeded();

        std::string getTypeName() const override;

        std::shared_ptr<CompDef> clone() const override;

        PortDescriptor getInputPortDescriptor() const override;

        PortDescriptor getOutputPortDescriptor() const override;

        bool keepsIOCountEqual() const override {
            return m_keepIOCountEq;
        }

      public:
        /**
         * This function will be called when resize of the slots group is
         * requested; groupType: SlotsGroupType, type of slots group, e.g. input
         * or output; newSize: size_t, new size of the group; Should return true
         * if newSize is acceptable otherwise false; returning false will reject
         * the resize request and it will not change; Note: if not overrriden
         * and implemented, by default it will return value of
         * group.isResizeable
         **/
        virtual bool onSlotsResizeReq(SlotsGroupType groupType, size_t newSize);

        /**
         * This function will be called when the component state changes;
         * oldState: previous state of the component;
         * newState: new state of the component;
         **/
        virtual void onStateChange(const ComponentState &oldState,
                                   const ComponentState &newState);

        virtual void onExpressionsChange();

        // friend bool operator==(DigCompDef &a, ComponentDefinition &b)
        // noexcept {
        //     return a.getHash() == b.getHash();
        // }
        //
        // friend bool operator==(const std::shared_ptr<ComponentDefinition> &a,
        //                        const std::shared_ptr<ComponentDefinition> &b)
        //                        noexcept {
        //     return a->getHash() == b->getHash();
        // }

      protected:
        SlotsGroupInfo m_inputSlotsInfo{}, m_outputSlotsInfo{};
        OperatorInfo m_opInfo{};
        std::vector<std::string> m_outputExpressions; // A+B or A.B etc.
        bool m_keepIOCountEq = false;
    };

    class BESS_API DigSimComp : public EvtBasedSimComp {
      public:
        DigSimComp() = default;
        ~DigSimComp() override = default;

        template <typename TComp>
        static std::shared_ptr<TComp>
        fromDef(const std::shared_ptr<CompDef> &compDef, bool cloneDef = true)
            requires(std::is_base_of_v<DigSimComp, TComp>)
        {
            if (!compDef) {
                BESS_WARN("(DigitalSimDriver.fromDef) compDef is nullptr");
                return nullptr;
            }

            const auto clone = cloneDef ? compDef->clone() : compDef;

            const auto comp = std::make_shared<TComp>();
            comp->setName(clone->getName());
            comp->setDefinition(clone);

            auto digDef = std::dynamic_pointer_cast<DigCompDef>(clone);
            const auto inputDescriptor = digDef->getInputPortDescriptor();
            const auto outputDescriptor = digDef->getOutputPortDescriptor();
            const auto inpCount = inputDescriptor.portCount();
            const auto outCount = outputDescriptor.portCount();

            comp->m_inputStates = inputDescriptor.makeInitialStates();
            comp->m_outputStates = outputDescriptor.makeInitialStates();
            comp->m_initialInputStates = comp->m_inputStates;
            comp->m_initialOutputStates = comp->m_outputStates;

            comp->m_isInputConnected.resize(inpCount, false);
            comp->m_isOutputConnected.resize(outCount, false);

            comp->m_inputConnections.resize(inpCount);
            comp->m_outputConnections.resize(outCount);

            return comp;
        }

        static std::shared_ptr<DigSimComp>
        fromDef(const std::shared_ptr<CompDef> &compDef, bool cloneDef = true);

        MAKE_GETTER_SETTER(std::vector<PortState>, InputStates, m_inputStates)
        MAKE_GETTER_SETTER(std::vector<PortState>, OutputStates, m_outputStates)
        MAKE_GETTER(std::vector<PortState>,
                    InitialInputStates,
                    m_initialInputStates)
        MAKE_GETTER(std::vector<PortState>,
                    InitialOutputStates,
                    m_initialOutputStates)
        MAKE_GETTER_SETTER(Connections, InputConnections, m_inputConnections)
        MAKE_GETTER_SETTER(Connections, OutputConnections, m_outputConnections)
        MAKE_GETTER_SETTER(std::vector<bool>,
                           IsInputConnected,
                           m_isInputConnected)
        MAKE_GETTER_SETTER(std::vector<bool>,
                           IsOutputConnected,
                           m_isOutputConnected)
        MAKE_GETTER_SETTER(UUID, NetUuid, m_netUuid)

        Json::Value toJson() const override;
        void loadJson(const Json::Value &json) override;
        void resetRuntimeState(TimeNs startTime) override;

        static void fromJson(const std::shared_ptr<DigSimComp> &comp,
                             const Json::Value &json);

      private:
        std::vector<PortState> m_inputStates;
        std::vector<PortState> m_outputStates;
        std::vector<PortState> m_initialInputStates;
        std::vector<PortState> m_initialOutputStates;
        Connections m_inputConnections;
        Connections m_outputConnections;
        std::vector<bool> m_isInputConnected;
        std::vector<bool> m_isOutputConnected;
        UUID m_netUuid = UUID::null;
    };

    class BESS_API DigModuleSimComp : public DigSimComp {
      public:
        DigModuleSimComp() = default;
        ~DigModuleSimComp() override = default;

        void onPostSimulate() override;
    };

    class BESS_API DigitalSimDriver final : public EvtBasedSimDriver {
      public:
        DigitalSimDriver() = default;
        ~DigitalSimDriver() override = default;

        static constexpr const char *NAME = "digitalsimdriver";

        // This function does not add component to the driver,
        // it only creates the component and returns it
        std::shared_ptr<SimComponent>
        createComp(const std::shared_ptr<CompDef> &def,
                   bool cloneDef = true) override;

        void
        onComponentAdded(const std::shared_ptr<SimComponent> &comp) override;

        void deleteComponent(const UUID &uuid) override;

        void clearComponents() override;

        bool supportsDef(const std::shared_ptr<CompDef> &def) const override {
            return std::dynamic_pointer_cast<DigCompDef>(def) != nullptr;
        }

        std::string getName() const override;

        bool simulate(const SimEvt &evt,
                      const std::vector<PortState> &inputs) override;

        UUID addComponent(const std::shared_ptr<SimComponent> &comp,
                          bool scheduleSim = true) override;

        void onBeforeRun() override;

        std::pair<bool, std::string>
        canConnectPorts(const PortRef &src, const PortRef &dst) const override;

        bool connectPorts(const PortRef &src,
                          const PortRef &dst,
                          bool overrideConn) override;

        void deleteConnection(const PortRef &portA,
                              const PortRef &portB) override;

        PortCountChangeRes addPort(const PortRef &port,
                                   bool force = false) override;
        PortCountChangeRes removePort(const PortRef &port,
                                      bool force = false) override;

        ConnectionBundle getConnections(const UUID &uuid) const override;
        std::vector<UUID> getDependants(const UUID &id) override;
        std::vector<PortState> collapseInputs(const UUID &id) override;
        std::vector<PortState> getInputPortStates(const UUID &compId) override;
        PortState getPortState(const PortRef &port) const override;
        bool setInputPortState(const UUID &uuid,
                               int pinIdx,
                               const PortState &state) override;
        bool setOutputPortState(const UUID &uuid,
                                int pinIdx,
                                const PortState &state) override;
        ComponentState getComponentState(const UUID &uuid) const override;

        const std::unordered_map<UUID, Net> &getNetsMap() const override;
        bool isNetUpdated() const override;
        void clearNetUpdated() override;

        Json::Value toJson() const override;
        void loadJson(const Json::Value &json) override;

        void onInit() override;

      private:
        void rebuildNets();

        std::unordered_map<UUID, Net> m_nets;
        bool m_isNetUpdated{false};
    };

} // namespace Bess::SimEngine::Drivers::Digital

namespace Bess::JsonConvert {

    BESS_API void
    toJsonValue(Json::Value &json,
                const Bess::SimEngine::Drivers::Digital::DigSimComp &data);
} // namespace Bess::JsonConvert
