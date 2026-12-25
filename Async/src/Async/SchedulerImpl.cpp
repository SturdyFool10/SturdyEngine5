#include <Foundation/Foundation.hpp>
#include <Foundation/Cpu/CoreMap.hpp>
#include <Foundation/Cpu/IsaScope.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <iterator>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include <Async/Scheduler.hpp>
#include <Async/Mutex.hpp>
#include <Async/Topology.hpp>

#include <tracy/Tracy.hpp>


using std::condition_variable;
using std::deque;
using std::make_unique;
using std::thread;
using std::unique_lock;
using std::unique_ptr;
using std::vector;

namespace SFT::Async {

    namespace {

        /// Returns a human-readable name for the supplied core type value.
        ///
        /// @param type Type value to inspect, select, or convert.
        ///
        /// @return Returns a pointer to a static null-terminated label; the returned pointer is not owned by the caller.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const char *core_type_name(Foundation::Cpu::CoreType type) noexcept {
            switch (type) {
                case Foundation::Cpu::CoreType::Performance: return "Performance";
                case Foundation::Cpu::CoreType::Efficiency: return "Efficiency";
                case Foundation::Cpu::CoreType::Unknown: return "Unknown";
            }
            return "?";
        }


        class WorkerDeque {
          public:


            /// Constructs a `WorkerDeque` from the supplied initialization values.
            ///
            /// @param debug_name Name used to identify or label the target.
            ///
            /// @note This function does not throw exceptions.
            explicit WorkerDeque(const char *debug_name = nullptr) noexcept { tasks_.set_debug_name(debug_name); }

            /// Adds the supplied value to the end or work queue.
            ///
            /// @param task Task used or affected by the operation.
            ///
            /// @note This function does not throw exceptions.
            void push_back(unique_ptr<Detail::TaskBase> task) noexcept {
                auto guard = tasks_.lock();
                guard->push_back(std::move(task));
            }

            /// Removes and returns or discards the next value from the container or queue.
            ///
            /// @return Returns the current pop back value.
            /// @note This function does not throw exceptions.
            [[nodiscard]] unique_ptr<Detail::TaskBase> pop_back_eligible() noexcept {
                auto guard = tasks_.lock();
                for (auto it = guard->rbegin(); it != guard->rend(); ++it) {
                    if ((*it)->can_run_here()) {
                        auto erase_it = std::prev(it.base());
                        unique_ptr<Detail::TaskBase> task = std::move(*erase_it);
                        guard->erase(erase_it);
                        return task;
                    }
                }
                return nullptr;
            }

            /// Returns the current or globally available steal value.
            ///
            /// @return Returns the current steal value.
            /// @note This function does not throw exceptions.
            [[nodiscard]] unique_ptr<Detail::TaskBase> steal_eligible() noexcept {
                auto guard = tasks_.lock();
                for (auto it = guard->begin(); it != guard->end(); ++it) {
                    if ((*it)->can_run_here()) {
                        unique_ptr<Detail::TaskBase> task = std::move(*it);
                        guard->erase(it);
                        return task;
                    }
                }
                return nullptr;
            }

            /// Clears the stored state or contents.
            ///
            /// @note This function does not throw exceptions.
            void clear() noexcept {
                auto guard = tasks_.lock();
                guard->clear();
            }

          private:
            Mutex<deque<unique_ptr<Detail::TaskBase>>> tasks_;
        };

        struct Pool {
            ~Pool() {
                running.store(false, std::memory_order_release);
                wake_cv.notify_all();
                for (thread &worker : threads) {
                    if (worker.joinable()) {
                        worker.join();
                    }
                }
            }

            /// Serialises initialize() and shutdown(): foreign threads (Rust timers, audio reactors) can call enqueue() -- and so
            /// initialize() -- while the owner is inside shutdown().
            std::mutex lifecycle_mutex;
            vector<thread> threads;
            vector<unique_ptr<WorkerDeque>> deques;
            WorkerDeque injector{"Scheduler Injector"};
            std::atomic<bool> running{false};


            std::atomic<u32> queued_count{0};
            std::atomic<u32> waiting_worker_count{0};
            /// Workers in the long idle wait. Enqueue takes `wake_mutex` before notifying only when this is non-zero,
            /// which is what makes the long wait safe: a parked worker checks the queue under the mutex, so the notify
            /// cannot slip in between its check and its sleep.
            std::atomic<u32> parked_worker_count{0};
            std::mutex wake_mutex;
            condition_variable wake_cv;
            SchedulerConfig config{};


            usize heavy_worker_count = 1;
            std::atomic<u32> heavy_round_robin{0};
        };

        /// Returns the current or globally available pool value.
        ///
        /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note This function does not throw exceptions.
        Pool &pool() noexcept {
            static Pool instance;
            return instance;
        }


        thread_local i32 t_worker_index = -1;
        thread_local u32 t_steal_cursor = 0;

        /// Attempts to take task without requiring normal failure to be exceptional.
        ///
        /// @param p `p` value used by the operation.
        /// @param index Zero-based index of the target element or entry.
        ///
        /// @return Returns exclusive ownership of the created object; destroying or resetting the returned pointer releases it.
        /// @note This function does not throw exceptions.
        [[nodiscard]] unique_ptr<Detail::TaskBase> try_take_task(Pool &p, u32 index) noexcept {
            unique_ptr<Detail::TaskBase> task = p.deques[index]->pop_back_eligible();
            if (!task) {
                task = p.injector.steal_eligible();
            }
            if (!task && p.deques.size() > 1) {
                const auto worker_total = static_cast<u32>(p.deques.size());
                const u32 first_victim = t_steal_cursor;
                if (++t_steal_cursor == worker_total) {
                    t_steal_cursor = 0;
                }

                u32 victim = first_victim;
                for (u32 offset = 0; offset < worker_total && !task; ++offset) {
                    if (victim != index) {
                        task = p.deques[victim]->steal_eligible();
                    }
                    if (++victim == worker_total) {
                        victim = 0;
                    }
                }
            }
            return task;
        }

        /// Executes one task.
        ///
        /// @param p `p` value used by the operation.
        /// @param index Zero-based index of the target element or entry.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool execute_one_task(Pool &p, u32 index) noexcept {


            if (p.queued_count.load(std::memory_order_acquire) == 0) {
                return false;
            }

            unique_ptr<Detail::TaskBase> task = try_take_task(p, index);
            if (!task) {
                return false;
            }

            p.queued_count.fetch_sub(1, std::memory_order_acq_rel);
            task->execute();
            return true;
        }

        /// Performs the worker loop operation for `Async` using the supplied arguments.
        ///
        /// @param index Zero-based index of the target element or entry.
        ///
        /// @note This function does not throw exceptions.
        void worker_loop(u32 index) noexcept {
            t_worker_index = static_cast<i32>(index);


            char tracy_thread_name[32];
            std::snprintf(tracy_thread_name, sizeof(tracy_thread_name), "Async Worker %u", index);
            tracy::SetThreadName(tracy_thread_name);
            Foundation::Memory::track_current_thread_stack(tracy_thread_name);
            Pool &p = pool();
            u32 idle_spins = 0;
            u32 idle_yields = 0;
            // Short timed sleeps keep latency low while work is flowing. After this many in a row with nothing to do
            // (a few milliseconds), the worker parks until an enqueue wakes it, so an idle process does not wake every
            // worker tens of thousands of times a second.
            constexpr u32 short_sleeps_before_parking = 64;
            u32 idle_short_sleeps = 0;

            while (p.running.load(std::memory_order_acquire)) {
                if (execute_one_task(p, index)) {
                    idle_spins = 0;
                    idle_yields = 0;
                    idle_short_sleeps = 0;
                    continue;
                }

                const SchedulerConfig config = p.config;
                if (idle_spins < config.idle_spin_iterations) {
                    ++idle_spins;
                    std::atomic_signal_fence(std::memory_order_seq_cst);
                    continue;
                }
                if (idle_yields < config.idle_yield_iterations) {
                    ++idle_yields;
                    std::this_thread::yield();
                    continue;
                }


                unique_lock<std::mutex> idle_lock(p.wake_mutex);
                const auto has_work = [&p]() {
                    return !p.running.load(std::memory_order_seq_cst) || p.queued_count.load(std::memory_order_seq_cst) > 0;
                };
                if (idle_short_sleeps < short_sleeps_before_parking) {
                    ++idle_short_sleeps;
                    p.wake_cv.wait_for(idle_lock, std::chrono::microseconds(config.idle_sleep_microseconds), has_work);
                } else {
                    // Parked. The timeout is only a backstop; an enqueue normally wakes the worker at once.
                    p.parked_worker_count.fetch_add(1, std::memory_order_seq_cst);
                    p.wake_cv.wait_for(idle_lock, std::chrono::milliseconds(250), has_work);
                    p.parked_worker_count.fetch_sub(1, std::memory_order_seq_cst);
                }
                idle_spins = 0;
                idle_yields = 0;
            }
        }

    } // namespace

    /// Notifies scheduler task completion.
    ///
    /// @return Returns the current notify scheduler task completion value.
    /// @note This function does not throw exceptions.
    void Detail::notify_scheduler_task_completion() noexcept {
        Pool &p = pool();
        if (p.waiting_worker_count.load(std::memory_order_acquire) > 0) {
            p.wake_cv.notify_all();
        }
    }

    /// Waits for for task to complete.
    ///
    /// @param done `done` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Detail::wait_for_task(std::atomic<bool> &done) noexcept {
        if (done.load(std::memory_order_acquire)) {
            return;
        }
        Foundation::Cpu::IsaScopeSuspension isa_suspension;
        if (t_worker_index < 0) {
            if (Detail::t_pool != nullptr) { // a user-pool thread: keep the pool busy while this task finishes
                unsigned idle = 0;
                while (!done.load(std::memory_order_acquire)) {
                    if (Detail::t_pool->try_run_one()) {
                        idle = 0;
                    } else if (++idle < 64) {
                        std::this_thread::yield();
                    } else {
                        std::this_thread::sleep_for(std::chrono::microseconds(50)); // nothing to help with: do not burn the core
                    }
                }
                return;
            }
            done.wait(false, std::memory_order_acquire);
            return;
        }

        Pool &p = pool();
        const u32 worker_index = static_cast<u32>(t_worker_index);
        p.waiting_worker_count.fetch_add(1, std::memory_order_acq_rel);
        while (!done.load(std::memory_order_acquire)) {
            if (execute_one_task(p, worker_index)) {
                continue;
            }


            unique_lock<std::mutex> idle_lock(p.wake_mutex);
            p.wake_cv.wait_for(
                idle_lock,
                std::chrono::microseconds(p.config.idle_sleep_microseconds),
                [&done, &p]() {
                    return done.load(std::memory_order_acquire) ||
                           p.queued_count.load(std::memory_order_acquire) > 0;
                });
        }
        p.waiting_worker_count.fetch_sub(1, std::memory_order_acq_rel);
    }

    /// Initializes the `Async` for use.
    ///
    /// @param worker_count Number of elements or operations to process.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Scheduler::initialize(u32 worker_count) noexcept {
        SchedulerConfig config{};
        config.worker_count = worker_count;
        initialize(config);
    }

    /// Initializes low latency for use.
    ///
    /// @param worker_count Number of elements or operations to process.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Scheduler::initialize_low_latency(u32 worker_count) noexcept {
        SchedulerConfig config{};
        config.worker_count = worker_count;
        config.idle_spin_iterations = 1024;
        config.idle_yield_iterations = 128;
        config.idle_sleep_microseconds = 50;
        config.notify_all_on_enqueue = false;
        initialize(config);
    }

    /// Initializes the `Async` for use.
    ///
    /// @param config Configuration values controlling the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Scheduler::initialize(const SchedulerConfig &config) noexcept {
        Pool &p = pool();
        std::lock_guard<std::mutex> lifecycle_lock(p.lifecycle_mutex);
        if (p.running.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        // A restart after shutdown(): shutdown leaves the containers alive for late enqueue() calls, so drop them here.
        p.threads.clear();
        p.deques.clear();
        p.injector.clear();
        Foundation::Cpu::IsaScopeSuspension isa_suspension;

        SchedulerConfig active_config = config;


        if (active_config.worker_count == 0) {
            active_config.worker_count = std::max<u32>(1, thread::hardware_concurrency());
        }
        if (active_config.idle_sleep_microseconds == 0) {
            active_config.idle_sleep_microseconds = 1;
        }
        p.config = active_config;

#if defined(STURDY_PLATFORM_WEB)
        // Emscripten's std::thread construction throws/aborts unless the whole module is built
        // with -pthread and the page is served with cross-origin-isolation headers (COOP/COEP) for
        // SharedArrayBuffer -- a hard browser security requirement with no flag-level workaround.
        // Rather than require that hosting setup just to run at all, Scheduler mirrors the same
        // "no real thread, run inline" fallback Async::DedicatedThread already uses on Web (see
        // AffinityImpl.cpp): p.running stays true and enqueue() executes tasks synchronously the
        // moment they're pushed, so no deque/worker-thread state is ever needed here.
        Foundation::log_info("Async::Scheduler running inline on Web (no real threads; browser "
                             "pthreads need -pthread plus COOP/COEP hosting headers).");
        return;
#endif

        const u32 worker_count = active_config.worker_count;
        p.deques.reserve(worker_count);
        for (u32 i = 0; i < worker_count; ++i) {
            char deque_name[32];
            std::snprintf(deque_name, sizeof(deque_name), "Scheduler Worker %u Deque", i);
            p.deques.push_back(make_unique<WorkerDeque>(deque_name));
        }

        p.threads.reserve(worker_count);
        for (u32 i = 0; i < worker_count; ++i) {
            p.threads.emplace_back(worker_loop, i);
        }



        p.heavy_worker_count = std::max<usize>(1, worker_count / 4);

        const auto &core_map = Foundation::Cpu::CoreMap::instance();
        Foundation::log_info(
            "Async::Scheduler started {} worker thread(s) [spin={}, yield={}, sleep={}us], "
            "ISA-compatible affinity is scoped per task; {} heavy-preferred; topology: {} logical core(s), {} physical core(s), "
            "{} distinct type(s), hybrid={}.",
            worker_count,
            active_config.idle_spin_iterations,
            active_config.idle_yield_iterations,
            active_config.idle_sleep_microseconds,
            p.heavy_worker_count,
            core_map.core_count(),
            core_map.physical_core_count(),
            core_map.distinct_type_count(),
            core_map.is_hybrid());


        for (usize type_index = 0; type_index < core_map.distinct_type_count(); ++type_index) {
            const vector<usize> &members = core_map.core_indices_of_type(type_index);
            const Foundation::Cpu::CoreCapabilities &rep = core_map.core(members.front());

            const usize extension_count = rep.extensions.count();

            Foundation::log_info(
                "  topology type[{}]: {} core(s), core_type={}, {} extension(s), "
                "l1d={}B l1i={}B l2={}B l3={}B",
                type_index,
                members.size(),
                core_type_name(rep.type),
                extension_count,
                rep.l1d_bytes,
                rep.l1i_bytes,
                rep.l2_bytes,
                rep.l3_bytes);
        }
    }

    /// Shuts down the `Async` and releases associated runtime state.
    ///
    /// @return Returns the current shutdown value.
    /// @note This function does not throw exceptions.
    void Scheduler::shutdown() noexcept {
        Pool &p = pool();
        std::lock_guard<std::mutex> lifecycle_lock(p.lifecycle_mutex);
        if (!p.running.exchange(false, std::memory_order_acq_rel)) {
            return;
        }

        p.wake_cv.notify_all();
        for (thread &worker : p.threads) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        p.threads.clear();
        // The deques and injector stay allocated: a foreign thread that passed enqueue()'s running check just before the flag
        // flipped still indexes them. A later initialize() clears them.
        p.queued_count.store(0, std::memory_order_release);
    }

    /// Reports whether running holds for this `Async`.
    ///
    /// @return Returns the current is running value.
    /// @note This function does not throw exceptions.
    bool Scheduler::is_running() noexcept {
        return pool().running.load(std::memory_order_acquire);
    }

    /// Reports whether worker thread holds for this `Async`.
    ///
    /// @return Returns the current is worker thread value.
    /// @note This function does not throw exceptions.
    bool Scheduler::is_worker_thread() noexcept {
        return t_worker_index >= 0;
    }

    /// Returns the worker count for this `Async`.
    ///
    /// @return Returns the current worker count value.
    /// @note This function does not throw exceptions.
    u32 Scheduler::worker_count() noexcept {
        return static_cast<u32>(pool().deques.size());
    }

    /// Performs the enqueue operation for `Async` using the supplied arguments.
    ///
    /// @param task Task used or affected by the operation.
    /// @param weight `weight` value used by the operation.
    ///
    /// @return Returns exclusive ownership of the created object; destroying or resetting the returned pointer releases it.
    /// @note This function does not throw exceptions.
    void Scheduler::enqueue(unique_ptr<Detail::TaskBase> task, TaskWeight weight) noexcept {
        Pool &p = pool();
        if (!p.running.load(std::memory_order_acquire)) {
            initialize();
        }

#if defined(STURDY_PLATFORM_WEB)
        // No worker threads/deques exist on Web (see initialize() above) -- run the task inline,
        // on the calling thread, right now. Every caller downstream already tolerates this: a
        // TaskHandle::wait() checks TaskState::done first and returns immediately once it's already
        // true (see wait_for_task below), which it always is by the time this function returns.
        (void)weight;
        task->execute();
        return;
#endif

        const bool isa_constrained = task->has_isa_requirements();
        p.queued_count.fetch_add(1, std::memory_order_seq_cst);


        if (weight == TaskWeight::Heavy && p.heavy_worker_count > 0) {
            const u32 index = p.heavy_round_robin.fetch_add(1, std::memory_order_relaxed) %
                               static_cast<u32>(p.heavy_worker_count);
            p.deques[index]->push_back(std::move(task));
        } else if (t_worker_index >= 0) {
            p.deques[static_cast<usize>(t_worker_index)]->push_back(std::move(task));
        } else {
            p.injector.push_back(std::move(task));
        }

        if (p.parked_worker_count.load(std::memory_order_seq_cst) > 0) {
            // A parked worker checked the queue under the mutex; taking it here orders this notify after that check.
            { std::lock_guard<std::mutex> wake_lock(p.wake_mutex); }
        }
        if (p.config.notify_all_on_enqueue || isa_constrained) {
            p.wake_cv.notify_all();
        } else {
            p.wake_cv.notify_one();
        }
    }

    void parallel_for_erased(usize count, usize chunk, ParallelForFn fn, void *user_data) {
        if (fn == nullptr || count == 0) {
            return;
        }
        const usize workers = std::max<usize>(1, Scheduler::worker_count());
        if (chunk == 0) {
            chunk = std::max<usize>(1, (count + workers * 4 - 1) / (workers * 4));
        }
        if (count <= chunk || Scheduler::is_worker_thread()) {
            Foundation::Cpu::IsaScope isa_scope(Foundation::Cpu::IsaSet{});
            fn(0, count, user_data);
            return;
        }
        if (!Scheduler::is_running()) {
            Scheduler::initialize();
        }

        std::vector<TaskHandle<void>> tasks;
        tasks.reserve((count + chunk - 1) / chunk);
        for (usize begin = 0; begin < count; begin += chunk) {
            const usize end = std::min(count, begin + chunk);
            tasks.push_back(Scheduler::spawn([fn, user_data, begin, end]() noexcept { fn(begin, end, user_data); }));
        }
        for (TaskHandle<void> &task : tasks) {
            task.wait();
        }
    }

} // namespace SFT::Async
