#include "dig_sim_driver.h"
#include "../../safe_py_callable.h"
#include "common/bess_assert.h"
#include "common/logger.h"
#include "common/types.h"
#include "expression_evalutator/expr_evaluator.h"
#include "sim_driver/event_based_sim_driver.h"
#include "sim_driver/sim_driver.h"

#include <exception>
#include <pybind11/functional.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <utility>

namespace py = pybind11;

class PyDigCompDef : public Bess::SimEngine::Drivers::Digital::DigCompDef,
                     public py::trampoline_self_life_support {
  public:
    using Bess::SimEngine::Drivers::Digital::DigCompDef::DigCompDef;
    std::shared_ptr<CompDef> clone() const override {
        PYBIND11_OVERRIDE_NAME(
            std::shared_ptr<DigCompDef>, DigCompDef, "clone", clone);
    }

    std::string getTypeName() const override {
        PYBIND11_OVERRIDE_NAME(
            std::string, DigCompDef, "get_type_name", getTypeName);
    }

    Bess::TimeNs getSelfSimDelay() override {
        PYBIND11_OVERRIDE_NAME(
            Bess::TimeNs, DigCompDef, "get_self_sim_delay", getSelfSimDelay);
    }

    Bess::TimeNs getInitialSimDelay() override {
        PYBIND11_OVERRIDE_NAME(Bess::TimeNs,
                               DigCompDef,
                               "get_initial_sim_delay",
                               getInitialSimDelay);
    }

    Bess::TimeNs
    getSelfSimDelayAfter(uint64_t completedSelfSimulations) override {
        PYBIND11_OVERRIDE_NAME(Bess::TimeNs,
                               DigCompDef,
                               "get_self_sim_delay_after",
                               getSelfSimDelayAfter,
                               completedSelfSimulations);
    }

    Json::Value toJson() const override {
        PYBIND11_OVERRIDE_NAME(Json::Value, DigCompDef, "to_json", toJson);
    }

    void loadJson(const Json::Value &json) override {
        PYBIND11_OVERRIDE_NAME(void, DigCompDef, "load_json", loadJson, json);
    }
};

typedef std::shared_ptr<Bess::SimEngine::Drivers::Digital::DigCompSimData>
    TSimFnDataPtr;

TSimFnDataPtr exprEvalSimFunc(const TSimFnDataPtr &simData) {
    bool changed = false;
    const auto *expressions = simData->expressions;

    BESS_ASSERT(expressions, "Expressions cannot be null in exprEvalSimFunc");

    const auto &inputs = simData->inputStates;
    const auto &prevState = simData->prevState;

    auto &newOuts = simData->outputStates;

    BESS_ASSERT(newOuts.size() == expressions->size(),
                "[ExprEval] Output states size must match expressions size");

    for (int i = 0; i < (int)expressions->size(); i++) {
        std::vector<bool> states;
        states.reserve(inputs.size());
        for (auto &state : inputs)
            states.emplace_back(state.isHigh());
        bool newStateBool = Bess::SimEngine::ExprEval::evaluateExpression(
            expressions->at(i), states);
        changed = changed || prevState.outputStates[i].isHigh() != newStateBool;
        newOuts[i] = {newStateBool ? Bess::SimEngine::LogicState::high
                                   : Bess::SimEngine::LogicState::low,
                      simData->simTime};
    }

    simData->simDependants = changed;

    return simData;
}
namespace {
    Bess::SimEngine::Drivers::Digital::DigCompDef::TDigSimFn
    wrapPyDigSimFn(py::object fn) {
        if (fn.is_none()) {
            return nullptr;
        }
        Bess::PyBindings::SafePyCallable safeFn(std::move(fn));
        return [safeFn](const TSimFnDataPtr &simData) -> TSimFnDataPtr {
            if (!safeFn || !Bess::PyBindings::isPythonRuntimeAlive()) {
                if (simData) {
                    simData->simDependants = false;
                }
                return simData;
            }
            py::gil_scoped_acquire gil;
            try {
                py::object res = (*safeFn.fn)(simData);
                if (res.is_none()) {
                    return simData;
                }
                return res.cast<TSimFnDataPtr>();
            } catch (const py::error_already_set &e) {
                BESS_ERROR("Python dig sim_fn failed: {}", e.what());
            } catch (const std::exception &e) {
                BESS_ERROR("Python dig sim_fn failed: {}", e.what());
            }
            if (simData) {
                simData->simDependants = false;
            }
            return simData;
        };
    }
} // namespace

void bind_dig_sim_driver(py::module_ &m) {
    using namespace Bess::SimEngine::Drivers;
    using namespace Bess::SimEngine;

    py::class_<Digital::DigCompState>(m, "DigCompState")
        .def(py::init<>())
        .def_readwrite("input_states", &Digital::DigCompState::inputStates)
        .def_readwrite("output_states", &Digital::DigCompState::outputStates);

    py::class_<Digital::DigCompSimData,
               SimFnDataBase,
               std::shared_ptr<Digital::DigCompSimData>>(m, "DigCompSimData")
        .def(py::init<>())
        .def_readwrite("input_states", &Digital::DigCompSimData::inputStates)
        .def_readwrite("output_states", &Digital::DigCompSimData::outputStates)
        .def_readwrite("prev_state", &Digital::DigCompSimData::prevState)
        .def_readwrite("sim_time", &Digital::DigCompSimData::simTime)
        .def_readwrite("expressions", &Digital::DigCompSimData::expressions);

    auto from_operator_info =
        [](const std::string &name,
           const std::string &group_name,
           const SlotsGroupInfo &inputs,
           const SlotsGroupInfo &outputs,
           Bess::TimeNs prop_delay,
           OperatorInfo info) -> std::shared_ptr<Digital::DigCompDef> {
        py::gil_scoped_acquire gil;
        auto comp_def = std::make_shared<Digital::DigCompDef>();
        comp_def->setName(name);
        comp_def->setGroupName(group_name);
        comp_def->setInputSlotsInfo(inputs);
        comp_def->setOutputSlotsInfo(outputs);
        comp_def->setPropDelay(prop_delay);
        comp_def->setOpInfo(info);
        comp_def->setSimFn(exprEvalSimFunc);
        return comp_def;
    };

    auto from_output_expressions =
        [](const std::string &name,
           const std::string &group_name,
           const SlotsGroupInfo &inputs,
           const SlotsGroupInfo &outputs,
           Bess::TimeNs prop_delay,
           const std::vector<std::string> &output_expressions)
        -> std::shared_ptr<Digital::DigCompDef> {
        py::gil_scoped_acquire gil;
        auto comp_def = std::make_shared<Digital::DigCompDef>();
        comp_def->setName(name);
        comp_def->setGroupName(group_name);
        comp_def->setInputSlotsInfo(inputs);
        comp_def->setOutputSlotsInfo(outputs);
        comp_def->setPropDelay(prop_delay);
        comp_def->setOutputExpressions(output_expressions);
        comp_def->setSimFn(exprEvalSimFunc);
        return comp_def;
    };

    auto from_sim_fn = [](const std::string &name,
                          const std::string &group_name,
                          const SlotsGroupInfo &inputs,
                          const SlotsGroupInfo &outputs,
                          Bess::TimeNs prop_delay,
                          const py::function &sim_function)
        -> std::shared_ptr<Digital::DigCompDef> {
        py::gil_scoped_acquire gil;
        auto comp_def = std::make_shared<Digital::DigCompDef>();
        comp_def->setName(name);
        comp_def->setGroupName(group_name);
        comp_def->setInputSlotsInfo(inputs);
        comp_def->setOutputSlotsInfo(outputs);
        comp_def->setPropDelay(prop_delay);
        comp_def->setSimFn(wrapPyDigSimFn(sim_function));
        return comp_def;
    };

    py::class_<Digital::DigCompDef,
               PyDigCompDef,
               EvtBasedCompDef,
               py::smart_holder>(m, "DigCompDef")
        .def(py::init<>())
        .def_static("from_operator",
                    from_operator_info,
                    py::arg("name"),
                    py::arg("group_name"),
                    py::arg("inputs"),
                    py::arg("outputs"),
                    py::arg("prop_delay"),
                    py::arg("op_info"),
                    "Create a ComponentDefinition from operator info.")
        .def_static("from_output_expressions",
                    from_output_expressions,
                    py::arg("name"),
                    py::arg("group_name"),
                    py::arg("inputs"),
                    py::arg("outputs"),
                    py::arg("prop_delay"),
                    py::arg("output_expressions"),
                    "Create a ComponentDefinition from output expressions.")
        .def_static(
            "from_sim_fn",
            from_sim_fn,
            py::arg("name"),
            py::arg("group_name"),
            py::arg("inputs"),
            py::arg("outputs"),
            py::arg("prop_delay"),
            py::arg("sim_function"),
            "Create a ComponentDefinition from a custom simulation function.")
        .def_property(
            "input_slots_info",
            py::overload_cast<>(&Digital::DigCompDef::getInputSlotsInfo),
            py::overload_cast<const SlotsGroupInfo &>(
                &Digital::DigCompDef::setInputSlotsInfo))
        .def_property(
            "output_slots_info",
            py::overload_cast<>(&Digital::DigCompDef::getOutputSlotsInfo),
            py::overload_cast<const SlotsGroupInfo &>(
                &Digital::DigCompDef::setOutputSlotsInfo))
        .def_property("op_info",
                      py::overload_cast<>(&Digital::DigCompDef::getOpInfo),
                      py::overload_cast<const OperatorInfo &>(
                          &Digital::DigCompDef::setOpInfo))
        .def_property(
            "behavior_type",
            py::overload_cast<>(&Digital::DigCompDef::getBehaviorType),
            py::overload_cast<const ComponentBehaviorType &>(
                &Digital::DigCompDef::setBehaviorType))
        .def_property(
            "output_expressions",
            py::overload_cast<>(&Digital::DigCompDef::getOutputExpressions),
            py::overload_cast<const std::vector<std::string> &>(
                &Digital::DigCompDef::setOutputExpressions))
        .def_property(
            "auto_reschedule",
            py::overload_cast<>(&Digital::DigCompDef::getAutoReschedule),
            py::overload_cast<const bool &>(
                &Digital::DigCompDef::setAutoReschedule))
        .def_property("sim_fn",
                      py::overload_cast<>(&Digital::DigCompDef::getSimFn),
                      [](Digital::DigCompDef &self, py::object fn) {
                          self.setSimFn(wrapPyDigSimFn(std::move(fn)));
                      })
        .def_property(
            "keep_io_count_eq",
            py::overload_cast<>(&Digital::DigCompDef::getKeepIOCountEq),
            py::overload_cast<const bool &>(
                &Digital::DigCompDef::setKeepIOCountEq))
        .def("compute_expressions_if_needed",
             &Digital::DigCompDef::computeExpressionsIfNeeded)
        .def("clone", &Digital::DigCompDef::clone)
        .def("load_json", &Digital::DigCompDef::loadJson, py::arg("json"))
        .def("get_type_name", &Digital::DigCompDef::getTypeName);

    py::class_<Digital::DigSimComp,
               EvtBasedSimComp,
               std::shared_ptr<Digital::DigSimComp>>(m, "DigSimComp")
        .def(py::init<>())
        .def_static("from_def",
                    &Digital::DigSimComp::template fromDef<Digital::DigSimComp>,
                    py::arg("comp_def"),
                    py::arg("clone_def") = true)
        .def_property("input_states",
                      py::overload_cast<>(&Digital::DigSimComp::getInputStates),
                      py::overload_cast<const std::vector<PortState> &>(
                          &Digital::DigSimComp::setInputStates))
        .def_property(
            "output_states",
            py::overload_cast<>(&Digital::DigSimComp::getOutputStates),
            py::overload_cast<const std::vector<PortState> &>(
                &Digital::DigSimComp::setOutputStates))
        .def_property(
            "input_connections",
            py::overload_cast<>(&Digital::DigSimComp::getInputConnections),
            py::overload_cast<const Connections &>(
                &Digital::DigSimComp::setInputConnections))
        .def_property(
            "output_connections",
            py::overload_cast<>(&Digital::DigSimComp::getOutputConnections),
            py::overload_cast<const Connections &>(
                &Digital::DigSimComp::setOutputConnections))
        .def_property(
            "input_connected",
            py::overload_cast<>(&Digital::DigSimComp::getIsInputConnected),
            py::overload_cast<const std::vector<bool> &>(
                &Digital::DigSimComp::setIsInputConnected))
        .def_property(
            "output_connected",
            py::overload_cast<>(&Digital::DigSimComp::getIsOutputConnected),
            py::overload_cast<const std::vector<bool> &>(
                &Digital::DigSimComp::setIsOutputConnected))
        .def_property("net_uuid",
                      py::overload_cast<>(&Digital::DigSimComp::getNetUuid),
                      py::overload_cast<const Bess::UUID &>(
                          &Digital::DigSimComp::setNetUuid));

    py::class_<Digital::DigitalSimDriver,
               EvtBasedSimDriver,
               std::shared_ptr<Digital::DigitalSimDriver>>(m,
                                                           "DigitalSimDriver")
        .def(py::init<>())
        .def("supports_def", &Digital::DigitalSimDriver::supportsDef)
        .def("create_component", &Digital::DigitalSimDriver::createComp)
        .def("simulate", &Digital::DigitalSimDriver::simulate)
        .def("add_component",
             &Digital::DigitalSimDriver::addComponent,
             py::arg("component"),
             py::arg("schedule_sim") = true)
        .def("can_connect_ports",
             &Digital::DigitalSimDriver::canConnectPorts,
             py::arg("src"),
             py::arg("dst"))
        .def("connect_ports",
             &Digital::DigitalSimDriver::connectPorts,
             py::arg("src"),
             py::arg("dst"),
             py::arg("override_conn") = false)
        .def("delete_connection",
             &Digital::DigitalSimDriver::deleteConnection,
             py::arg("port_a"),
             py::arg("port_b"))
        .def("add_port",
             &Digital::DigitalSimDriver::addPort,
             py::arg("port"),
             py::arg("force") = false)
        .def("remove_port",
             &Digital::DigitalSimDriver::removePort,
             py::arg("port"),
             py::arg("force") = false);
}
