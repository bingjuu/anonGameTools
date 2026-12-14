// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QString>
#include <QtGlobal>

#include <cstddef>

namespace agt::inject {

// Injects dllPath into target pid:
// - x64 (!isX86): VirtualAllocEx + WriteProcessMemory + CreateRemoteThread(LoadLibraryW).
// - WOW64 x86 (isX86): runs hidden speedhack_inject_x86.exe via ProcessSupervisor.
bool injectDll(qint64 pid,
               bool isX86,
               const QString &dllPath,
               QString *errorOut = nullptr,
               const QString &x86HelperOverride = {});

namespace detail {
bool createNamedMappingRaw(const QString &name,
                           size_t sizeBytes,
                           void **handleOut,
                           void **viewOut,
                           bool *alreadyExistsOut,
                           QString *errorOut);
void closeNamedMappingRaw(void *handle, void *view) noexcept;
} // namespace detail

// Move-only RAII wrapper for named Win32 shared memory sections (CreateFileMappingW + MapViewOfFile).
template <typename T>
class SharedMapping {
public:
    SharedMapping() = default;
    ~SharedMapping() { close(); }

    SharedMapping(const SharedMapping &) = delete;
    SharedMapping &operator=(const SharedMapping &) = delete;

    SharedMapping(SharedMapping &&other) noexcept
        : m_handle(other.m_handle), m_view(other.m_view)
    {
        other.m_handle = nullptr;
        other.m_view = nullptr;
    }

    SharedMapping &operator=(SharedMapping &&other) noexcept
    {
        if (this != &other) {
            close();
            m_handle = other.m_handle;
            m_view = other.m_view;
            other.m_handle = nullptr;
            other.m_view = nullptr;
        }
        return *this;
    }

    bool createNamed(const QString &name, bool *alreadyExistsOut = nullptr, QString *errorOut = nullptr)
    {
        close();
        void *h = nullptr;
        void *v = nullptr;
        if (!detail::createNamedMappingRaw(name, sizeof(T), &h, &v, alreadyExistsOut, errorOut))
            return false;
        m_handle = h;
        m_view = static_cast<T *>(v);
        return true;
    }

    void close() noexcept
    {
        detail::closeNamedMappingRaw(m_handle, m_view);
        m_handle = nullptr;
        m_view = nullptr;
    }

    bool isValid() const noexcept { return m_handle != nullptr && m_view != nullptr; }
    T *view() const noexcept { return m_view; }
    void *nativeHandle() const noexcept { return m_handle; }

    void detachRaw(void **handleOut, T **viewOut) noexcept
    {
        if (handleOut) *handleOut = m_handle;
        if (viewOut) *viewOut = m_view;
        m_handle = nullptr;
        m_view = nullptr;
    }

private:
    void *m_handle = nullptr;
    T *m_view = nullptr;
};

} // namespace agt::inject
