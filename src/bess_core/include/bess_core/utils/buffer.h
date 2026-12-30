#pragma once
#include "bess_core/utils/iteration_macros.h"
#include "common/bess_assert.h"
#include "common/types.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace Bess::Core::Utils {
    struct Buffer {
      private:
        std::vector<char> data;
        size_t readHead = 0;

      public:
        void write(const void *ptr, const size_t n) {
            if (n == 0) {
                return;
            }
            auto *val = static_cast<const char *>(ptr);
            data.insert(data.end(), val, val + n);
        }

        bool tryRead(void *ptr, const size_t n) noexcept {
            if (n > remaining()) {
                return false;
            }
            if (n > 0) {
                std::memcpy(ptr, data.data() + readHead, n);
                readHead += n;
            }
            return true;
        }

        void read(void *ptr, const size_t n) {
            if (!tryRead(ptr, n)) {
                throw std::out_of_range("Buffer underflow while reading bytes");
            }
        }

        void skip(const size_t n) {
            if (n > remaining()) {
                throw std::out_of_range(
                    "Buffer underflow while skipping bytes");
            }
            readHead += n;
        }

        void assign(const void *ptr, const size_t n) {
            data.clear();
            readHead = 0;
            if (n > 0 && ptr != nullptr) {
                const auto *src = static_cast<const char *>(ptr);
                data.assign(src, src + n);
            }
        }

        const char *bytes() const noexcept {
            return data.data();
        }

        char *bytes() noexcept {
            return data.data();
        }

        size_t size() const noexcept {
            return data.size();
        }

        size_t readPos() const noexcept {
            return readHead;
        }

        size_t remaining() const noexcept {
            return readHead <= data.size() ? data.size() - readHead : 0;
        }

        bool canRead(const size_t n) const noexcept {
            return n <= remaining();
        }

        void reserve(size_t capacity) {
            data.reserve(capacity);
        }

        // FIXME: This is a temp
        void setSize(size_t newSize) {
            data.resize(newSize);
        }

        void clear() {
            data.clear();
            readHead = 0;
        }

        void resetReadHead() noexcept {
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
        const uint64_t len = static_cast<uint64_t>(str.size());
        writeBytes(buf, len);
        buf.write(str.data(), str.size());
    }

    inline void readBytes(Buffer &buf, std::string &str) {
        uint64_t len = 0;
        readBytes(buf, len);
        if (len > buf.remaining()) {
            throw std::out_of_range(
                "Corrupt string length exceeds remaining buffer bytes");
        }
        str.resize(static_cast<size_t>(len));
        buf.read(str.data(), str.size());
    }

    template <typename T>
    inline void writeBytes(Buffer &buf, const std::vector<T> &vec) {
        const uint64_t len = static_cast<uint64_t>(vec.size());
        writeBytes(buf, len);
        for (const auto &item : vec) {
            writeBytes(buf, item);
        }
    }

    template <typename T>
    inline void readBytes(Buffer &buf, std::vector<T> &vec) {
        uint64_t len = 0;
        readBytes(buf, len);
        // Guard against bogus lengths before resizing (each element is >= 1
        // byte).
        if (len > buf.remaining()) {
            throw std::out_of_range(
                "Corrupt vector length exceeds remaining buffer bytes");
        }
        vec.resize(static_cast<size_t>(len));
        for (auto &item : vec) {
            readBytes(buf, item);
        }
    }

    inline void writeBytes(Buffer &buf, const std::vector<uint8_t> &vec) {
        const uint64_t len = static_cast<uint64_t>(vec.size());
        writeBytes(buf, len);
        if (!vec.empty()) {
            buf.write(vec.data(), vec.size());
        }
    }

    inline void readBytes(Buffer &buf, std::vector<uint8_t> &vec) {
        uint64_t len = 0;
        readBytes(buf, len);
        if (len > buf.remaining()) {
            throw std::out_of_range(
                "Corrupt byte vector length exceeds remaining buffer bytes");
        }
        vec.resize(static_cast<size_t>(len));
        if (!vec.empty()) {
            buf.read(vec.data(), vec.size());
        }
    }

    template <typename T>
    inline void writeBytes(Buffer &buf, const OrderedSet<T> &set) {
        const uint64_t len = static_cast<uint64_t>(set.size());
        writeBytes(buf, len);
        for (const auto &item : set) {
            writeBytes(buf, item);
        }
    }

    template <typename T>
    inline void readBytes(Buffer &buf, OrderedSet<T> &set) {
        uint64_t len = 0;
        readBytes(buf, len);
        if (len > buf.remaining()) {
            throw std::out_of_range(
                "Corrupt set length exceeds remaining buffer bytes");
        }
        set.clear();
        for (uint64_t i = 0; i < len; ++i) {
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
