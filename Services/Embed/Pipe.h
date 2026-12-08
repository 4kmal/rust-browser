/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/AtomicRefCounted.h>
#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/Noncopyable.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/RefPtr.h>
#include <AK/StringView.h>
#include <LibThreading/Forward.h>

namespace Embed {

// The pipe to the host. Its messages are lines. A thread of its own reads the host's and hands them to the main thread,
// which also writes ours.
class Pipe {
    AK_MAKE_NONCOPYABLE(Pipe);
    AK_MAKE_NONMOVABLE(Pipe);

public:
    AK_ALLOC_WITH_KMALLOC;

    static constexpr size_t longest_line = 1024 * 1024;

    enum class End : u8 {
        // The host closed the pipe, or the pipe broke.
        Closed,
        // The host sent a line longer than a line may be.
        LineTooLong,
    };

    // Opens the pipe the host made. A host that is still making it is waited for, for up to 10 seconds.
    static ErrorOr<NonnullOwnPtr<Pipe>> open(StringView name);
    ~Pipe();

    // Both run on the main thread: for each line of the host's, without its newline, and once when there are no more.
    Function<void(ByteString)> on_line;
    Function<void(End)> on_end;

    void start_reading();

    // Writes the line and its newline. False once the pipe is gone.
    bool write_line(StringView);

private:
    // What the reading thread reaches the pipe through, which may be gone by the time the main thread hears of a line.
    struct Mailbox : public AtomicRefCounted<Mailbox> {
        AK_ALLOC_WITH_KMALLOC;

        // NB: Only the main thread reads or writes this.
        Pipe* pipe { nullptr };
    };

    explicit Pipe(void* handle);

    void* m_handle { nullptr };
    void* m_write_event { nullptr };
    NonnullRefPtr<Mailbox> m_mailbox;
    RefPtr<Threading::Thread> m_reader;
};

}
