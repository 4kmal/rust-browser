/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Time.h>
#include <AK/Vector.h>
#include <Embed/Pipe.h>
#include <LibCore/EventLoop.h>
#include <LibThreading/Thread.h>

#include <AK/Windows.h>

namespace Embed {

static constexpr auto time_to_wait_for_the_host = AK::Duration::from_seconds(10);
static constexpr size_t bytes_to_read_at_once = 64 * 1024;

ErrorOr<NonnullOwnPtr<Pipe>> Pipe::open(StringView name)
{
    auto wide_name = TRY(to_wide_string(name));
    auto deadline = MonotonicTime::now() + time_to_wait_for_the_host;

    for (;;) {
        // NB: The host may learn who opened its pipe, and no more than that: it cannot act as us.
        auto* handle = CreateFileW(wide_name.data(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (handle != INVALID_HANDLE_VALUE)
            return adopt_nonnull_own_or_enomem(new (nothrow) Pipe(handle));

        auto error = GetLastError();
        if ((error != ERROR_PIPE_BUSY && error != ERROR_FILE_NOT_FOUND) || MonotonicTime::now() >= deadline)
            return Error::from_windows_error(error);
        if (error == ERROR_PIPE_BUSY)
            WaitNamedPipeW(wide_name.data(), 250);
        else
            Sleep(50);
    }
}

Pipe::Pipe(void* handle)
    : m_handle(handle)
    , m_write_event(CreateEventW(nullptr, TRUE, FALSE, nullptr))
    , m_mailbox(adopt_ref(*new Mailbox))
{
    m_mailbox->pipe = this;
}

Pipe::~Pipe()
{
    m_mailbox->pipe = nullptr;
    // NB: The reading thread has a handle of its own, and ends with the read that this cancels or with the process.
    CancelIoEx(m_handle, nullptr);
    CloseHandle(m_handle);
    if (m_write_event)
        CloseHandle(m_write_event);
}

void Pipe::start_reading()
{
    VERIFY(!m_reader);

    auto tell_of_the_end = [](NonnullRefPtr<Mailbox> const& mailbox, End end) {
        if (mailbox->pipe && mailbox->pipe->on_end)
            mailbox->pipe->on_end(end);
    };

    HANDLE reading_handle = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), m_handle, GetCurrentProcess(), &reading_handle, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        Core::deferred_invoke([mailbox = m_mailbox, tell_of_the_end] {
            tell_of_the_end(mailbox, End::Closed);
        });
        return;
    }

    m_reader = Threading::Thread::construct("Embed pipe"sv, [reading_handle, mailbox = m_mailbox, event_loop = Core::EventLoop::current_weak(), tell_of_the_end]() -> intptr_t {
        auto* read_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        Vector<u8> chunk;
        chunk.resize(bytes_to_read_at_once);
        Vector<u8> line;
        auto end = End::Closed;

        auto keeps_reading = read_event != nullptr;
        while (keeps_reading) {
            OVERLAPPED overlapped {};
            overlapped.hEvent = read_event;
            DWORD byte_count = 0;
            if (!ReadFile(reading_handle, chunk.data(), static_cast<DWORD>(chunk.size()), &byte_count, &overlapped)) {
                if (GetLastError() != ERROR_IO_PENDING || !GetOverlappedResult(reading_handle, &overlapped, &byte_count, TRUE))
                    break;
            }
            if (byte_count == 0)
                break;

            for (DWORD index = 0; index < byte_count; ++index) {
                auto byte = chunk[index];
                if (byte != '\n') {
                    if (line.size() >= longest_line) {
                        end = End::LineTooLong;
                        keeps_reading = false;
                        break;
                    }
                    line.append(byte);
                    continue;
                }

                ByteString text { ReadonlyBytes { line.data(), line.size() } };
                line.clear_with_capacity();
                event_loop->deferred_invoke([mailbox, text = move(text)] {
                    if (mailbox->pipe && mailbox->pipe->on_line)
                        mailbox->pipe->on_line(text);
                });
            }
        }

        if (read_event)
            CloseHandle(read_event);
        CloseHandle(reading_handle);
        event_loop->deferred_invoke([mailbox, end, tell_of_the_end] {
            tell_of_the_end(mailbox, end);
        });
        return 0;
    });
    m_reader->start();
    m_reader->detach();
}

bool Pipe::write_line(StringView line)
{
    if (!m_write_event)
        return false;

    Vector<u8> bytes;
    bytes.ensure_capacity(line.length() + 1);
    bytes.append(line.bytes().data(), line.length());
    bytes.append('\n');

    auto const* data = bytes.data();
    auto remaining = bytes.size();
    while (remaining > 0) {
        OVERLAPPED overlapped {};
        overlapped.hEvent = m_write_event;
        DWORD byte_count = 0;
        if (!WriteFile(m_handle, data, static_cast<DWORD>(remaining), &byte_count, &overlapped)) {
            if (GetLastError() != ERROR_IO_PENDING || !GetOverlappedResult(m_handle, &overlapped, &byte_count, TRUE))
                return false;
        }
        if (byte_count == 0)
            return false;
        data += byte_count;
        remaining -= byte_count;
    }
    return true;
}

}
