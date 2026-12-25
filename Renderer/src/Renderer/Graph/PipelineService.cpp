#include <Renderer/Graph/PipelineService.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <queue>
#include <thread>

namespace SFT::Renderer::Graph {

    namespace {

        [[nodiscard]] bool terminal(TicketState s) noexcept { return s == TicketState::Ready || s == TicketState::Failed || s == TicketState::Cancelled; }

        [[nodiscard]] u64 checksum(std::span<const std::byte> bytes) noexcept {
            u64 h = 1469598103934665603ull;
            for (const std::byte b : bytes) h = (h ^ static_cast<u8>(b)) * 1099511628211ull;
            return h;
        }

        constexpr u32 cache_magic = 0x48435053; // "SPCH"

        struct CacheHeader {
            u32 magic = cache_magic;
            u32 version = 0;
            u64 size = 0;
            u64 sum = 0;
        };

        [[nodiscard]] std::string hex(u64 v) {
            static constexpr char digits[] = "0123456789abcdef";
            std::string s(16, '0');
            for (int i = 15; i >= 0; --i, v >>= 4) s[static_cast<usize>(i)] = digits[v & 15];
            return s;
        }

    } // namespace

    // ---- persistent cache ------------------------------------------------------------------------------------------------------------

    DirectoryPersistentCache::DirectoryPersistentCache(std::filesystem::path directory, u32 format_version) : directory_(std::move(directory)), format_version_(format_version) {
        std::error_code ec;
        std::filesystem::create_directories(directory_, ec);
    }

    std::filesystem::path DirectoryPersistentCache::file_for(u64 key) const { return directory_ / (hex(key) + ".spc"); }

    std::optional<std::vector<std::byte>> DirectoryPersistentCache::lookup(u64 key) {
        std::ifstream in(file_for(key), std::ios::binary);
        if (!in) return std::nullopt;
        CacheHeader header;
        in.read(reinterpret_cast<char *>(&header), sizeof(header));
        if (!in || header.magic != cache_magic || header.version != format_version_ || header.size > (1ull << 32)) return std::nullopt;
        std::vector<std::byte> bytes(header.size);
        in.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!in || checksum(bytes) != header.sum) return std::nullopt; // truncated or corrupt: treat as a miss
        return bytes;
    }

    void DirectoryPersistentCache::store(u64 key, std::span<const std::byte> bytes) {
        const std::filesystem::path final_path = file_for(key);
        const std::filesystem::path temp = final_path.string() + ".tmp" + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id()));
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            if (!out) return;
            CacheHeader header;
            header.version = format_version_;
            header.size = bytes.size();
            header.sum = checksum(bytes);
            out.write(reinterpret_cast<const char *>(&header), sizeof(header));
            out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (!out) {
                std::error_code ec;
                std::filesystem::remove(temp, ec);
                return;
            }
        }
        std::error_code ec;
        std::filesystem::rename(temp, final_path, ec);
        if (ec) std::filesystem::remove(temp, ec);
    }

    // ---- service ---------------------------------------------------------------------------------------------------------------------

    struct PipelineService::Entry {
        PipelineRequest request;
        PipelineKey key;
        std::atomic<TicketState> state{TicketState::Pending};
        Async::CancellationSource cancel;
        Async::Promise<void> done;
        struct Result {
            UString error;
            std::shared_ptr<const void> pipeline;
            std::vector<std::shared_ptr<PipelineBatch::State>> batches;
        };
        Async::Mutex<Result> result;
    };

    struct PipelineService::State {
        struct QueueItem {
            u8 priority = 0;
            u64 sequence = 0;
            std::shared_ptr<Entry> entry;
            [[nodiscard]] bool operator<(const QueueItem &o) const noexcept {
                // priority_queue pops the largest: higher priority first, then older first.
                return priority != o.priority ? priority < o.priority : sequence > o.sequence;
            }
        };
        struct Inner {
            std::unordered_map<u64, std::shared_ptr<Entry>> entries;
            std::priority_queue<QueueItem> queue;
            std::unordered_map<UString, PipelineKey> previous;
            PipelineServiceStats stats;
            u64 sequence = 0;
        };
        Async::Mutex<Inner> inner;
        std::atomic<u32> running{0};
        std::atomic<bool> stopping{false};
        u32 limit = 1;
    };

    PipelineService::PipelineService(PipelineServiceConfig config) : config_(std::move(config)), state_(std::make_unique<State>()) {
        u32 limit = config_.max_concurrent_jobs;
        if (limit == 0) limit = Async::Scheduler::is_running() ? std::max(1u, Async::Scheduler::worker_count()) : std::max(1u, std::thread::hardware_concurrency() / 2);
        state_->limit = limit;
        if (!config_.post) {
            config_.post = [](std::function<void()> job) {
                if (Async::Scheduler::is_running()) {
                    (void)Async::Scheduler::spawn([job = std::move(job)]() { job(); }, Async::TaskWeight::Heavy);
                } else {
                    std::thread([job = std::move(job)]() mutable {
                        ::SFT::Foundation::Memory::track_current_thread_stack("Pipeline Job");
                        job();
                    }).detach();
                }
            };
        }
    }

    PipelineService::~PipelineService() {
        state_->stopping = true;
        std::vector<std::shared_ptr<Entry>> all;
        {
            auto guard = state_->inner.lock();
            for (auto &[hash, entry] : guard->entries) all.push_back(entry);
        }
        for (const auto &entry : all) {
            if (!terminal(entry->state.load())) (void)entry->cancel.cancel();
        }
        wait_idle();
    }

    void PipelineService::wait_idle() const {
        for (;;) {
            {
                auto guard = state_->inner.lock();
                // Pending entries are never started while stopping; count only live work.
                bool pending = false;
                if (!state_->stopping.load()) pending = !guard->queue.empty();
                if (state_->running.load() == 0 && !pending) return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    PipelineTicket PipelineService::request(const PipelineRequest &request) {
        PipelineBatch batch_none;
        const PipelineKey key = request.identity.key();
        std::shared_ptr<Entry> entry;
        bool created = false;
        {
            auto guard = state_->inner.lock();
            auto &inner = *guard;
            ++inner.stats.requested;
            auto it = inner.entries.find(key.hash);
            if (it != inner.entries.end()) {
                const TicketState current = it->second->state.load();
                const bool restart = current == TicketState::Cancelled || (current == TicketState::Failed && request.retry_failed);
                if (!restart) {
                    ++inner.stats.deduplicated;
                    entry = it->second;
                    if (!terminal(current) && request.priority > entry->request.priority) {
                        entry->request.priority = request.priority;
                        inner.queue.push(State::QueueItem{static_cast<u8>(request.priority), inner.sequence++, entry});
                    }
                }
            }
            if (!entry) {
                entry = std::make_shared<Entry>();
                entry->request = request;
                entry->key = key;
                inner.entries[key.hash] = entry;
                inner.queue.push(State::QueueItem{static_cast<u8>(request.priority), inner.sequence++, entry});
                created = true;
            }
        }
        (void)created;
        pump();
        return PipelineTicket{key, entry->done.handle()};
    }

    PipelineBatch PipelineService::precompile(std::span<const PipelineRequest> requests) {
        PipelineBatch batch;
        batch.state_ = std::make_shared<PipelineBatch::State>();
        batch.state_->total = requests.size();
        if (requests.empty()) {
            (void)batch.state_->completion.set_value();
            return batch;
        }
        for (const PipelineRequest &req : requests) {
            const PipelineTicket ticket = request(req);
            std::shared_ptr<Entry> entry;
            {
                auto guard = state_->inner.lock();
                entry = guard->entries[ticket.key.hash];
            }
            bool already_done = false;
            TicketState final_state = TicketState::Unknown;
            {
                auto result = entry->result.lock();
                const TicketState s = entry->state.load();
                if (terminal(s)) {
                    already_done = true;
                    final_state = s;
                } else {
                    result->batches.push_back(batch.state_);
                }
            }
            if (already_done) {
                const usize finished = ++batch.state_->finished;
                if (final_state != TicketState::Ready) ++batch.state_->failed;
                if (finished == batch.state_->total) (void)batch.state_->completion.set_value();
            }
        }
        return batch;
    }

    TicketState PipelineService::state(const PipelineKey &key) const {
        auto guard = state_->inner.lock();
        const auto it = guard->entries.find(key.hash);
        return it == guard->entries.end() ? TicketState::Unknown : it->second->state.load();
    }

    std::optional<PipelineKey> PipelineService::previous(const ustr &logical_name) const {
        auto guard = state_->inner.lock();
        const auto it = guard->previous.find(UString{logical_name});
        if (it == guard->previous.end()) return std::nullopt;
        return it->second;
    }

    std::shared_ptr<const void> PipelineService::get(const PipelineKey &key) const {
        std::shared_ptr<Entry> entry;
        {
            auto guard = state_->inner.lock();
            const auto it = guard->entries.find(key.hash);
            if (it == guard->entries.end()) return nullptr;
            entry = it->second;
        }
        if (entry->state.load() != TicketState::Ready) return nullptr;
        auto result = entry->result.lock();
        return result->pipeline;
    }

    UString PipelineService::error(const PipelineKey &key) const {
        std::shared_ptr<Entry> entry;
        {
            auto guard = state_->inner.lock();
            const auto it = guard->entries.find(key.hash);
            if (it == guard->entries.end()) return {};
            entry = it->second;
        }
        auto result = entry->result.lock();
        return result->error;
    }

    bool PipelineService::cancel(const PipelineKey &key) {
        std::shared_ptr<Entry> entry;
        {
            auto guard = state_->inner.lock();
            const auto it = guard->entries.find(key.hash);
            if (it == guard->entries.end()) return false;
            entry = it->second;
        }
        TicketState expected = TicketState::Pending;
        if (entry->state.compare_exchange_strong(expected, TicketState::Cancelled)) {
            finish(entry, TicketState::Cancelled, "cancelled before it started", nullptr);
            return true;
        }
        if (expected == TicketState::Compiling || expected == TicketState::Creating) {
            entry->cancel.cancel(); // the running job notices and discards its result
            return true;
        }
        return false;
    }

    usize PipelineService::cancel_owner(const ustr &owner) {
        std::vector<PipelineKey> keys;
        {
            auto guard = state_->inner.lock();
            for (const auto &[hash, entry] : guard->entries) {
                if (entry->request.owner == owner && !terminal(entry->state.load())) keys.push_back(entry->key);
            }
        }
        usize count = 0;
        for (const PipelineKey &key : keys) count += cancel(key) ? 1 : 0;
        return count;
    }

    void PipelineService::forget_logical(const ustr &logical_name) {
        auto guard = state_->inner.lock();
        guard->previous.erase(UString{logical_name});
    }

    PipelineServiceStats PipelineService::stats() const {
        auto guard = state_->inner.lock();
        PipelineServiceStats s = guard->stats;
        s.running = state_->running.load();
        s.queued = static_cast<u32>(guard->queue.size());
        return s;
    }

    void PipelineService::pump() {
        for (;;) {
            std::shared_ptr<Entry> next;
            {
                auto guard = state_->inner.lock();
                if (state_->stopping.load() || state_->running.load() >= state_->limit) return;
                while (!guard->queue.empty()) {
                    State::QueueItem item = guard->queue.top();
                    guard->queue.pop();
                    TicketState expected = TicketState::Pending;
                    if (item.entry->state.compare_exchange_strong(expected, TicketState::Compiling)) {
                        next = std::move(item.entry);
                        break;
                    }
                    // A stale item: a duplicate priority bump, or the request was cancelled while queued.
                }
                if (!next) return;
                state_->running.fetch_add(1);
            }
            config_.post([this, entry = std::move(next)]() { run_job(entry); });
        }
    }

    void PipelineService::run_job(const std::shared_ptr<Entry> &entry) {
        const Async::CancellationToken token = entry->cancel.token();
        const auto fail = [&](UString message) { finish(entry, TicketState::Failed, std::move(message), nullptr); };
        if (token.is_cancelled()) {
            finish(entry, TicketState::Cancelled, "cancelled", nullptr);
            return;
        }
        try {
            CompiledShader compiled;
            bool from_cache = false;
            if (config_.cache) {
                if (auto bytes = config_.cache->lookup(entry->key.hash)) {
                    compiled.bytes = std::move(*bytes);
                    from_cache = true;
                }
            }
            if (!from_cache) {
                if (!config_.compile) return fail("no shader compiler is configured");
                auto result = config_.compile(entry->request, token);
                if (!result) return fail(result.error());
                compiled = std::move(*result);
                if (config_.cache && !compiled.bytes.empty()) config_.cache->store(entry->key.hash, compiled.bytes);
            }
            {
                auto guard = state_->inner.lock();
                if (from_cache) ++guard->stats.cache_hits;
                else ++guard->stats.compiled;
            }
            if (token.is_cancelled()) {
                finish(entry, TicketState::Cancelled, "cancelled", nullptr);
                return;
            }
            entry->state.store(TicketState::Creating);
            if (!config_.create) return fail("no pipeline creator is configured");
            auto created = config_.create(entry->request, compiled, token);
            if (!created) return fail(created.error());
            if (token.is_cancelled()) {
                finish(entry, TicketState::Cancelled, "cancelled (result discarded)", nullptr);
                return;
            }
            finish(entry, TicketState::Ready, {}, std::move(*created));
        } catch (const std::exception &e) {
            fail(UString{"exception: "} + e.what());
        } catch (...) {
            fail("unknown exception");
        }
    }

    void PipelineService::finish(const std::shared_ptr<Entry> &entry, TicketState result, UString error, std::shared_ptr<const void> pipeline) {
        const bool was_running = entry->state.load() == TicketState::Compiling || entry->state.load() == TicketState::Creating;
        std::vector<std::shared_ptr<PipelineBatch::State>> batches;
        {
            auto guard = entry->result.lock();
            guard->error = std::move(error);
            guard->pipeline = std::move(pipeline);
            batches = std::move(guard->batches);
            guard->batches.clear();
            entry->state.store(result);
        }
        {
            auto guard = state_->inner.lock();
            if (result == TicketState::Ready) {
                ++guard->stats.created;
                guard->previous[entry->request.identity.logical_name] = entry->key;
            } else if (result == TicketState::Failed) {
                ++guard->stats.failed;
            } else if (result == TicketState::Cancelled) {
                ++guard->stats.cancelled;
            }
        }
        (void)entry->done.set_value();
        for (const auto &batch : batches) {
            const usize finished = ++batch->finished;
            if (result != TicketState::Ready) ++batch->failed;
            if (finished == batch->total) (void)batch->completion.set_value();
        }
        if (was_running) state_->running.fetch_sub(1);
        pump();
    }

} // namespace SFT::Renderer::Graph
