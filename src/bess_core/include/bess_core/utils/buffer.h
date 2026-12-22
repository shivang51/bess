#pragma once
#include "bess_core/utils/iteration_macros.h"
#include "common/bess_assert.h"
#include "common/types.h"
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace Bess::Core::Utils {
    struct Buffer {
      private:
        std::vector<char> data;
        size_t readHead = 0;

      public:
        void write(const void *ptr, const size_t n) {
            auto *val = static_cast<const char *>(ptr);
            data.insert(data.end(), val, val + n);
        }

        void read(void *ptr, const size_t n) {
            std::memcpy(ptr, data.data() + readHead, n);
            readHead += n;
        }

        size_t size() const {
            return data.size();
        }

        // FIXME: This is a temp
        void setSize(size_t newSize) {
            data.resize(newSize);
        }

        void clear() {
            data.clear();
            readHead = 0;
        }

        void resetReadHead() {
            readHead = 0;
        }
    };

    template <typename T>
        requires std::is_trivially_copyable_v<T>
    void writeBytes(Buffer &buf, const T &t) {
        buf.write(&t, sizeof t);
    }

    template <typename T>
        requires std::is_trivially_copyable_v<T>
    void readBytes(Buffer &buf, T &v) {
        buf.read(&v, sizeof v);
    }

    inline void writeBytes(Buffer &buf, const std::string &str) {
        // size, data
        writeBytes(buf, str.size());
        buf.write(str.data(), str.size());
    }

    inline void readBytes(Buffer &buf, std::string &str) {
        // size, data
        size_t n = 0;
        readBytes(buf, n);

        str.resize(n);
        buf.read(str.data(), n);
    }

    template <typename T>
    inline void writeBytes(Buffer &buf, const std::vector<T> &vec) {
        // size, data
        writeBytes(buf, vec.size());
        for (const auto &item : vec) {
            writeBytes(buf, item);
        }
    }

    template <typename T>
    inline void readBytes(Buffer &buf, std::vector<T> &vec) {
        // size, data
        size_t n = 0;
        readBytes(buf, n);

        vec.resize(n);
        for (auto &item : vec) {
            readBytes(buf, item);
        }
    }

    template <typename T>
    inline void writeBytes(Buffer &buf, const OrderedSet<T> &set) {
        // size, data
        writeBytes(buf, set.size());
        for (const auto &item : set) {
            writeBytes(buf, item);
        }
    }

    template <typename T>
    inline void readBytes(Buffer &buf, OrderedSet<T> &set) {
        // size, data
        size_t n = 0;
        readBytes(buf, n);

        set.clear();
        for (size_t i = 0; i < n; ++i) {
            T item;
            readBytes(buf, item);
            set.insert(item);
        }
    }

    template <typename T>
    void writeBytes(Buffer &buf, const std::shared_ptr<T> &v) {
        BESS_ASSERT(v == nullptr, "Cannot be a nullptr");
        const T *ptr = *v;
        buf.write(ptr, sizeof(T));
    }

    template <typename T>
    void readBytes(Buffer &buf, const std::shared_ptr<T> &v) {
        BESS_ASSERT(v == nullptr, "Cannot be a nullptr");
        T *ptr = *v;
        buf.read(ptr, sizeof(T));
    }

#define WRITE_FIELD(member) writeBytes(buf, obj.member);
#define READ_FIELD(member) readBytes(buf, obj.member);

#define REFLECT_BYTES(Type, ...)                                               \
    inline void writeBytes(::Bess::Core::Utils::Buffer &buf,                   \
                           const Type &obj) {                                  \
        EXPAND(FOR_EACH(WRITE_FIELD, __VA_ARGS__))                             \
    }                                                                          \
                                                                               \
    inline void readBytes(::Bess::Core::Utils::Buffer &buf, Type &obj) {       \
        EXPAND(FOR_EACH(READ_FIELD, __VA_ARGS__))                              \
    }

#define REFLECT_BYTES_EMPTY(Type)                                              \
    inline void writeBytes(::Bess::Core::Utils::Buffer &buf,                   \
                           const Type &obj) {                                  \
    }                                                                          \
                                                                               \
    inline void readBytes(::Bess::Core::Utils::Buffer &buf, Type &obj) {       \
    }
} // namespace Bess::Core::Utils
