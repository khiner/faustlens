#pragma once

#include <functional>
#include <memory>
#include <pthread.h>
#include <system_error>
#include <utility>

namespace faustlens {

// A thread, joined on destruction, with enough stack to compile any program.
// Parsing and evaluation recurse to fixed depth limits that overflow a secondary thread's default stack.
struct CompileThread {
    CompileThread() = default;
    explicit CompileThread(std::function<void()> work) : Work(std::make_unique<std::function<void()>>(std::move(work))) {
        pthread_attr_t attributes;
        pthread_attr_init(&attributes);
        pthread_attr_setstacksize(&attributes, StackBytes);
        const int error = pthread_create(
            &Id, &attributes,
            [](void *work) -> void * {
                (*static_cast<const std::function<void()> *>(work))();
                return nullptr;
            },
            Work.get()
        );
        pthread_attr_destroy(&attributes);
        if (error) {
            Work.reset();
            throw std::system_error(error, std::generic_category(), "cannot start a compile thread");
        }
    }
    CompileThread(CompileThread &&other) noexcept : Work(std::move(other.Work)), Id(other.Id) {}
    CompileThread &operator=(CompileThread &&other) noexcept {
        Join();
        Work = std::move(other.Work);
        Id = other.Id;
        return *this;
    }
    ~CompileThread() { Join(); }

    bool Joinable() const { return bool(Work); }
    void Join() {
        if (!Work) return;
        pthread_join(Id, nullptr);
        Work.reset();
    }

private:
    static constexpr size_t StackBytes = size_t{64} << 20;

    std::unique_ptr<std::function<void()>> Work; // null when there is nothing to join
    pthread_t Id{};
};

} // namespace faustlens
