#pragma once
#include "safe_py_callable.h"
#include <pybind11/pybind11.h>
#include <utility>

namespace Bess::Py {
    struct OwnedPyObject {
        Bess::PyBindings::SafePyCallable value;

        OwnedPyObject() = default;

        explicit OwnedPyObject(pybind11::object obj)
            : value(std::move(obj)) {
        }

        pybind11::object get() const {
            return value ? *value.fn : pybind11::none();
        }
    };
} // namespace Bess::Py
