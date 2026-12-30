#pragma once

#include "common/logger.h"

#include <exception>
#include <memory>
#include <pybind11/pybind11.h>
#include <utility>

namespace Bess::PyBindings {
    namespace py = pybind11;

    inline bool isPythonRuntimeAlive() noexcept {
        if (!Py_IsInitialized()) {
            return false;
        }
#if PY_VERSION_HEX >= 0x030D0000
        if (Py_IsFinalizing()) {
            return false;
        }
#elif PY_VERSION_HEX >= 0x03070000
        if (_Py_IsFinalizing()) {
            return false;
        }
#endif
        return true;
    }

    // Safely owns a Python callable across C++ callbacks so destruction always
    // acquires the GIL and never touches CPython after interpreter shutdown.
    struct SafePyCallable {
        std::shared_ptr<py::object> fn;

        SafePyCallable() = default;

        explicit SafePyCallable(py::object obj) {
            if (!obj.is_none()) {
                fn = std::shared_ptr<py::object>(
                    new py::object(std::move(obj)), [](py::object *ptr) {
                        if (!ptr) {
                            return;
                        }
                        if (isPythonRuntimeAlive()) {
                            py::gil_scoped_acquire gil;
                            delete ptr;
                        } else {
                            ptr->release();
                            delete ptr;
                        }
                    });
            }
        }

        explicit operator bool() const noexcept {
            return fn && !fn->is_none();
        }
    };

    template <typename... Args>
    void invokeSafeVoid(const SafePyCallable &cb,
                        const char *context,
                        Args &&...args) {
        if (!cb || !isPythonRuntimeAlive()) {
            return;
        }
        py::gil_scoped_acquire gil;
        try {
            (*cb.fn)(std::forward<Args>(args)...);
        } catch (const py::error_already_set &e) {
            BESS_ERROR("Python callback '{}' failed: {}", context, e.what());
        } catch (const std::exception &e) {
            BESS_ERROR("Python callback '{}' failed: {}", context, e.what());
        }
    }
} // namespace Bess::PyBindings
