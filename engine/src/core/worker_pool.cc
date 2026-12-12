// mare::core::WorkerPool implementation (see worker_pool.hh for the API and
// game/docs/DESIGN_JOBS.md for the why). Behavior is the old jobs.cpp's, verbatim:
// the same queues, the same back-pressure, the same deterministic parallel_for.
//
// No exceptions are thrown, and no STL type crosses the C ABI (jobs.h) at the bottom.

#include "worker_pool.hh"
#include "services.hh"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>

namespace mare::core {
namespace {

using pool_clock = std::chrono::steady_clock;

unsigned next_counter_generation(unsigned generation) {
    const unsigned mask = ~0u >> WorkerPool::IDX_BITS;
    const unsigned next = (generation + 1u) & mask;
    return next ? next : 1u;
}

inline double ms_since(const pool_clock::time_point &t0) {
    return std::chrono::duration<double, std::milli>(pool_clock::now() - t0).count();
}

// Only pool-owned threads cache slots; external threads use the current overflow slot.
thread_local int tls_slot = -1;
thread_local WorkerPool *tls_pool = nullptr;

} // namespace

static WorkerPool *g_current = nullptr;

void WorkerPool::set_current(WorkerPool *p) { g_current = p; }

WorkerPool &WorkerPool::instance() {
    if (g_current) return *g_current;
    mare::core::services_note_fallback("the job system");
    static WorkerPool implicit;                  // tools and headless tests that build no context
    return implicit;
}

// ---------------------------------------------------------------------------
// counters

WorkerPool::CounterSlot *WorkerPool::slot_of(job_counter_t c) const {
    if (!c) return nullptr;
    unsigned idx = c & ((1u << IDX_BITS) - 1u), gen = c >> IDX_BITS;
    if (idx >= (unsigned)MAX_COUNTERS) return nullptr;
    const CounterSlot *s = &counters_[idx];
    return (s->in_use.load(std::memory_order_acquire) && s->gen.load(std::memory_order_relaxed) == gen) ? const_cast<CounterSlot *>(s) : nullptr;   // stale handle: ignore
}

void WorkerPool::counters_init() {
    std::lock_guard<std::mutex> lk(counter_mutex_);
    counter_nfree_ = 0;
    for (int i = MAX_COUNTERS - 1; i >= 0; --i) {
        counters_[i].pending.store(0, std::memory_order_relaxed);
        if (counters_[i].in_use.load(std::memory_order_relaxed))
            counters_[i].gen.store(next_counter_generation(counters_[i].gen.load(std::memory_order_relaxed)), std::memory_order_relaxed);
        counters_[i].in_use.store(false, std::memory_order_relaxed);
        counter_free_[counter_nfree_++] = i;
    }
}

void WorkerPool::complete(job_counter_t c) {
    if (!c) return;
    std::lock_guard<std::mutex> counter_lock(counter_mutex_);
    CounterSlot *s = slot_of(c);
    if (!s) return;
    if (s->pending.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::lock_guard<std::mutex> lk(done_mutex_);
        done_cv_.notify_all();
    }
}

job_counter_t WorkerPool::make_counter() {
    std::lock_guard<std::mutex> lk(counter_mutex_);
    if (!counter_nfree_) return JOB_NO_COUNTER;      // caller falls back to a blocking submit
    int idx = counter_free_[--counter_nfree_];
    CounterSlot *s = &counters_[idx];
    s->pending.store(0, std::memory_order_relaxed);
    s->in_use.store(true, std::memory_order_release);
    return (job_counter_t)((s->gen.load(std::memory_order_relaxed) << IDX_BITS) | (unsigned)idx);
}

void WorkerPool::release(job_counter_t c) {
    std::lock_guard<std::mutex> lk(counter_mutex_);
    CounterSlot *s = slot_of(c);
    if (!s) return;
    s->in_use.store(false, std::memory_order_release);
    s->gen.store(next_counter_generation(s->gen.load(std::memory_order_relaxed)), std::memory_order_relaxed);
    counter_free_[counter_nfree_++] = (int)(s - counters_);
}

bool WorkerPool::done(job_counter_t c) const {
    std::lock_guard<std::mutex> lock(counter_mutex_);
    CounterSlot *s = slot_of(c);
    return !s || s->pending.load(std::memory_order_acquire) <= 0;
}

// ---------------------------------------------------------------------------
// running

void WorkerPool::run_job(const Job &j) {
    pool_clock::time_point t0 = pool_clock::now();
    j.fn(j.arg);
    busy_us_[j.lane].fetch_add((long long)(ms_since(t0) * 1000.0), std::memory_order_relaxed);
    executed_[j.lane].fetch_add(1, std::memory_order_relaxed);
    complete(j.counter);
    outstanding_.fetch_sub(1, std::memory_order_acq_rel);
}

// WORKER before DECODE: a frame-critical parallel_for must never queue behind a texture decode.
bool WorkerPool::pop_pool(Job &j) {
    std::lock_guard<std::mutex> lk(pool_mutex_);
    return q_worker_.pop(j) || q_decode_.pop(j);
}
bool WorkerPool::pop_counter(job_counter_t c, Job &j) {
    {
        std::lock_guard<std::mutex> lk(pool_mutex_);
        if (q_worker_.pop_counter(c, j) || q_decode_.pop_counter(c, j)) return true;
    }
    std::lock_guard<std::mutex> lk(io_mutex_);
    return q_io_.pop_counter(c, j);
}
bool WorkerPool::pop_main(Job &j) {
    std::lock_guard<std::mutex> lk(main_mutex_);
    return q_main_.pop(j);
}

// One unit of helping for a thread that is waiting. The main thread also takes MAIN jobs (it is
// the only thread allowed to), which is what keeps a wait on a chain ending in a GPU upload from
// deadlocking; workers never touch that lane.
bool WorkerPool::help_once(bool on_main) {
    Job j;
    if (pop_pool(j)) { run_job(j); return true; }
    if (on_main && pop_main(j)) { run_job(j); return true; }
    return false;
}

void WorkerPool::worker_main(int slot) {
    tls_slot = slot;
    tls_pool = this;
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> lk(pool_mutex_);
            while (!q_worker_.pop(j) && !q_decode_.pop(j)) {
                if (quit_.load(std::memory_order_acquire)) return;   // queues empty and shutting down
                pool_cv_.wait(lk);
            }
        }
        run_job(j);
    }
}

void WorkerPool::io_main(int slot) {
    tls_slot = slot;
    tls_pool = this;
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> lk(io_mutex_);
            while (!q_io_.pop(j)) {
                if (quit_.load(std::memory_order_acquire)) return;
                io_cv_.wait(lk);
            }
        }
        run_job(j);
    }
}

// ---------------------------------------------------------------------------
// lifecycle

int WorkerPool::start(int nworkers) {
    if (started_.load()) stop();

    if (nworkers < 0) {
        const char *env = getenv("MARE_JOBS");
        if (env && *env) nworkers = atoi(env);
        else {
            unsigned hw = std::thread::hardware_concurrency();
            nworkers = hw > 1 ? (int)hw - 1 : 0;     // leave a core for the render thread
        }
    }
    if (nworkers < 0) nworkers = 0;
    if (nworkers > MAX_WORKERS) nworkers = MAX_WORKERS;

    counters_init();
    for (int l = 0; l < JOB_LANE_COUNT; ++l) {
        submitted_[l].store(0); executed_[l].store(0); busy_us_[l].store(0);
    }
    inline_runs_.store(0); wait_us_.store(0);
    main_thread_ = std::this_thread::get_id();
    started_.store(true, std::memory_order_release);
    quit_.store(false);
    nworkers_ = nworkers;
    nio_ = nworkers ? IO_THREADS : 0;
    slots_ = 1 + nworkers_ + nio_ + 1;               // main + pool + io + one shared overflow
    if (!nworkers) { threaded_.store(false); return 0; }   // synchronous mode

    threaded_.store(true);
    int workers_started = 0, io_started = 0;
    try {
        for (; workers_started < nworkers_; ++workers_started) {
#ifdef MARE_TEST_WORKER_POOL_START_FAILURE
            worker_pool_test_before_thread_start();
#endif
            workers_[workers_started] =
                std::thread(&WorkerPool::worker_main, this, 1 + workers_started);
        }
        for (; io_started < nio_; ++io_started) {
#ifdef MARE_TEST_WORKER_POOL_START_FAILURE
            worker_pool_test_before_thread_start();
#endif
            io_[io_started] =
                std::thread(&WorkerPool::io_main, this, 1 + nworkers_ + io_started);
        }
    } catch (const std::exception &error) {
        quit_.store(true, std::memory_order_release);
        { std::lock_guard<std::mutex> lk(pool_mutex_); pool_cv_.notify_all(); }
        { std::lock_guard<std::mutex> lk(io_mutex_); io_cv_.notify_all(); }
        for (int i = 0; i < workers_started; ++i) workers_[i].join();
        for (int i = 0; i < io_started; ++i) io_[i].join();
        nworkers_ = nio_ = 0;
        slots_ = 2;
        threaded_.store(false, std::memory_order_release);
        std::fprintf(stderr, "jobs: worker-pool startup failed (%s); continuing synchronously\n",
                     error.what());
        return 0;
    }
    return nworkers_;
}

void WorkerPool::stop() {
    if (!started_.load(std::memory_order_acquire)) return;
    if (!on_main_thread()) {
        std::fprintf(stderr, "jobs: shutdown must run on the main thread\n");
        std::abort();
    }
    wait_idle();
    quit_.store(true, std::memory_order_release);
    { std::lock_guard<std::mutex> lk(pool_mutex_); pool_cv_.notify_all(); }
    { std::lock_guard<std::mutex> lk(io_mutex_);   io_cv_.notify_all(); }
    for (int i = 0; i < nworkers_; ++i) if (workers_[i].joinable()) workers_[i].join();
    for (int i = 0; i < nio_; ++i)      if (io_[i].joinable())      io_[i].join();
    nworkers_ = nio_ = 0;
    threaded_.store(false, std::memory_order_release);
    started_.store(false, std::memory_order_release);
    { std::lock_guard<std::mutex> lk(done_mutex_); done_cv_.notify_all(); }
}

int WorkerPool::slot() {
    if (on_main_thread()) return 0;
    if (tls_pool == this && tls_slot >= 0) return tls_slot;
    return slots_ - 1;
}

// ---------------------------------------------------------------------------
// waiting and helping

void WorkerPool::wait(job_counter_t c) {
    wait_impl(c, false);
}

void WorkerPool::wait_impl(job_counter_t c, bool independent) {
    const bool main = on_main_thread();
    double idle_ms = 0;
    while (!done(c)) {
        if (independent) {
            Job j;
            if (pop_counter(c, j)) {
                run_job(j);
                continue;
            }
        }
        if (!independent && help_once(main)) continue;
        // Nothing to help with: block until something completes. The short timeout covers the
        // window between the check above and the wait, and wake-ups from the I/O threads.
        pool_clock::time_point t0 = pool_clock::now();
        {
            std::unique_lock<std::mutex> lk(done_mutex_);
            done_cv_.wait_for(lk, std::chrono::microseconds(200));
        }
        idle_ms += ms_since(t0);
    }
    if (idle_ms > 0) wait_us_.fetch_add((long long)(idle_ms * 1000.0), std::memory_order_relaxed);
    release(c);
}

bool WorkerPool::help() {
    if (!started_.load(std::memory_order_acquire)) return false;
    if (help_once(on_main_thread())) return true;
    std::this_thread::sleep_for(std::chrono::microseconds(200));
    return false;
}

// ---------------------------------------------------------------------------
// submission

void WorkerPool::submit(job_lane_t lane, job_fn fn, void *arg, job_counter_t counter) {
    if (!fn) return;
    outstanding_.fetch_add(1, std::memory_order_relaxed);
    if ((unsigned)lane >= JOB_LANE_COUNT) lane = JOB_LANE_WORKER;
    if (counter) {
        std::lock_guard<std::mutex> lock(counter_mutex_);
        CounterSlot *s = slot_of(counter);
        if (s) s->pending.fetch_add(1, std::memory_order_relaxed);
        else counter = JOB_NO_COUNTER;
    }
    submitted_[lane].fetch_add(1, std::memory_order_relaxed);

    Job j; j.fn = fn; j.arg = arg; j.counter = counter; j.lane = lane;
    if (!threaded_.load(std::memory_order_acquire) &&
        !(lane == JOB_LANE_MAIN && started_.load(std::memory_order_acquire) && !on_main_thread())) {
        inline_runs_.fetch_add(1, std::memory_order_relaxed);
        run_job(j);
        return;
    }
    switch (lane) {
    case JOB_LANE_MAIN:
        // Only the render thread may run these, so a full queue cannot be resolved by running
        // the job here - wait for the next drain instead. (Unless we *are* the render thread,
        // in which case running it now is both legal and the only way to make progress.)
        for (;;) {
            { std::lock_guard<std::mutex> lk(main_mutex_); if (q_main_.push(j)) return; }
            if (on_main_thread()) { inline_runs_.fetch_add(1, std::memory_order_relaxed); run_job(j); return; }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    case JOB_LANE_IO:
        { std::lock_guard<std::mutex> lk(io_mutex_); if (q_io_.push(j)) { io_cv_.notify_one(); return; } }
        break;
    default:
        { std::lock_guard<std::mutex> lk(pool_mutex_);
          Queue &q = (lane == JOB_LANE_DECODE) ? q_decode_ : q_worker_;
          if (q.push(j)) { pool_cv_.notify_one(); return; } }
        break;
    }
    inline_runs_.fetch_add(1, std::memory_order_relaxed);  // lane full: back-pressure
    run_job(j);
}

namespace {
struct pf_state_t { WorkerPool *pool; job_range_fn fn; void *arg; std::atomic<int64_t> next; int count, grain; };
} // namespace

void WorkerPool::parallel_entry(void *p) {
    pf_state_t *s = (pf_state_t *)p;
    const int slot = s->pool->slot();
    for (;;) {
        int64_t begin = s->next.fetch_add(s->grain, std::memory_order_relaxed);
        if (begin >= s->count) return;
        int64_t end = begin + s->grain;
        if (end > s->count) end = s->count;
        s->fn(s->arg, static_cast<int>(begin), static_cast<int>(end), slot);
    }
}

void WorkerPool::parallel_for(job_lane_t lane, job_range_fn fn, void *arg, int count, int grain) {
    parallel_for_impl(lane, fn, arg, count, grain, false);
}

void WorkerPool::parallel_for_independent(job_lane_t lane, job_range_fn fn, void *arg, int count, int grain) {
    parallel_for_impl(lane, fn, arg, count, grain, true);
}

void WorkerPool::parallel_for_impl(job_lane_t lane, job_range_fn fn, void *arg, int count, int grain, bool independent) {
    if (!fn || count <= 0) return;
    if (grain < 1) grain = 1;
    if (lane == JOB_LANE_MAIN && started_.load(std::memory_order_acquire) && !on_main_thread()) {
        struct MainRange {
            job_range_fn fn;
            void *arg;
            int count, grain;
            std::atomic<bool> done{false};
        } range{fn, arg, count, grain};
        submit(JOB_LANE_MAIN, [](void *p) {
            auto &r = *static_cast<MainRange *>(p);
            for (int64_t b = 0; b < r.count; b += r.grain) {
                const int64_t end = b + r.grain;
                r.fn(r.arg, static_cast<int>(b), static_cast<int>(end > r.count ? r.count : end), 0);
            }
            r.done.store(true, std::memory_order_release);
        }, &range);
        while (!range.done.load(std::memory_order_acquire))
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        return;
    }
    // Chunk boundaries are a function of (count, grain) only - never of the worker count - so a
    // reduction into per-chunk partials is bit-identical however the chunks got scheduled.
    if (!threaded_.load(std::memory_order_acquire) || lane == JOB_LANE_MAIN) {
        const int s = slot();
        for (int64_t b = 0; b < count; b += grain) {
            const int64_t end = b + grain;
            fn(arg, static_cast<int>(b), static_cast<int>(end > count ? count : end), s);
        }
        return;
    }
    pf_state_t st;
    st.pool = this; st.fn = fn; st.arg = arg; st.count = count; st.grain = grain;
    st.next.store(0, std::memory_order_relaxed);

    int chunks = 1 + (count - 1) / grain;
    int helpers = chunks - 1;                        // the calling thread takes a share too
    if (helpers > nworkers_) helpers = nworkers_;
    job_counter_t c = helpers > 0 ? make_counter() : JOB_NO_COUNTER;
    if (!c) { parallel_entry(&st); return; }         // no counters left: run it all here
    for (int i = 0; i < helpers; ++i) submit(lane, parallel_entry, &st, c);
    parallel_entry(&st);
    wait_impl(c, independent);                       // st is on this stack: must not return early
}

int WorkerPool::drain_main(double budget_ms) {
    if (!started_.load(std::memory_order_acquire)) return 0;
    if (!on_main_thread()) {
        std::fprintf(stderr, "jobs: main drain must run on the main thread\n");
        return -1;
    }
    pool_clock::time_point t0 = pool_clock::now();
    int n = 0;
    for (;;) {
        Job j;
        if (!pop_main(j)) break;
        run_job(j);
        ++n;
        if (budget_ms > 0 && ms_since(t0) >= budget_ms) break;
    }

    return n;
}

void WorkerPool::wait_idle() {
    if (!on_main_thread()) {
        std::fprintf(stderr, "jobs: wait_idle must run on the main thread\n");
        std::abort();
    }
    while (outstanding_.load(std::memory_order_acquire) != 0) {
        if (!drain_main(2.0)) std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
}

// ---------------------------------------------------------------------------
// statistics

void WorkerPool::stats(job_stats_t *out) const {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->workers = nworkers_;
    out->slots = slots_;
    out->io_threads = nio_;
    out->inline_runs = inline_runs_.load(std::memory_order_relaxed);
    out->wait_ms = wait_us_.load(std::memory_order_relaxed) / 1000.0;
    for (int l = 0; l < JOB_LANE_COUNT; ++l) {
        out->lane[l].submitted = submitted_[l].load(std::memory_order_relaxed);
        out->lane[l].executed  = executed_[l].load(std::memory_order_relaxed);
        out->lane[l].busy_ms   = busy_us_[l].load(std::memory_order_relaxed) / 1000.0;
    }
    { std::lock_guard<std::mutex> lk(pool_mutex_);
      out->lane[JOB_LANE_WORKER].queued = q_worker_.size();
      out->lane[JOB_LANE_DECODE].queued = q_decode_.size(); }
    { std::lock_guard<std::mutex> lk(io_mutex_);   out->lane[JOB_LANE_IO].queued   = q_io_.size(); }
    { std::lock_guard<std::mutex> lk(main_mutex_); out->lane[JOB_LANE_MAIN].queued = q_main_.size(); }
}

} // namespace mare::core

// ---------------------------------------------------------------------------
// C ABI (jobs.h): thin shims over the WorkerPool singleton for unported C modules

using mare::core::WorkerPool;

extern "C" {

int  jobs_init(int nworkers) { return WorkerPool::instance().start(nworkers); }
void jobs_shutdown(void) { WorkerPool::instance().stop(); }
int  jobs_worker_count(void) { return WorkerPool::instance().worker_count(); }
int  jobs_slot_count(void) { return WorkerPool::instance().slot_count(); }
int  jobs_slot(void) { return WorkerPool::instance().slot(); }

const char *jobs_lane_name(job_lane_t lane) {
    static const char *names[JOB_LANE_COUNT] = { "worker", "decode", "io", "main" };
    return (unsigned)lane < JOB_LANE_COUNT ? names[lane] : "?";
}

job_counter_t jobs_counter(void) { return WorkerPool::instance().make_counter(); }
void jobs_release(job_counter_t c) { WorkerPool::instance().release(c); }
int  jobs_done(job_counter_t c) { return WorkerPool::instance().done(c); }
void jobs_wait(job_counter_t c) { WorkerPool::instance().wait(c); }
int  jobs_help(void) { return WorkerPool::instance().help(); }

void jobs_submit(job_lane_t lane, job_fn fn, void *arg, job_counter_t counter) {
    WorkerPool::instance().submit(lane, fn, arg, counter);
}
void jobs_parallel_for(job_lane_t lane, job_range_fn fn, void *arg, int count, int grain) {
    WorkerPool::instance().parallel_for(lane, fn, arg, count, grain);
}
void jobs_parallel_for_independent(job_lane_t lane, job_range_fn fn, void *arg, int count, int grain) {
    WorkerPool::instance().parallel_for_independent(lane, fn, arg, count, grain);
}
int jobs_main_drain(double budget_ms) { return WorkerPool::instance().drain_main(budget_ms); }
void jobs_wait_idle(void) { WorkerPool::instance().wait_idle(); }
void jobs_stats(job_stats_t *out) { WorkerPool::instance().stats(out); }

} // extern "C"
