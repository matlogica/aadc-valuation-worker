/*
 * KernelThreadPool - persistent workers for the per-kernel replay phases.
 *
 * WHY THIS EXISTS
 * ---------------
 * calculate() fans out over KERNELS three times per tick: the forward pricing
 * pass, the scope-risk reverses, and the per-trade-risk reverses. Spawning a
 * fresh set of std::threads for each of those, and joining them at the end,
 * costs tens of microseconds per thread per phase -- which is fine when a
 * kernel carries a Bermudan and ruinous when it carries ten FX forwards.
 *
 * Measured before this existed, forward pass only, 2000 trades in 200 kernels
 * (~2.7us of work per kernel):
 *
 *     threads |   ms   | speedup
 *           1 |   0.55 |  1.00x
 *           4 |   0.43 |  1.27x
 *           8 |   0.57 |  0.96x
 *          16 |   0.86 |  0.63x   <- slower than serial
 *
 * The spawn tax exceeded the work. Creating the workers ONCE and parking them
 * on a condition variable removes it from the tick entirely.
 *
 * WHAT IT DOES NOT CHANGE
 * -----------------------
 * The scheduling contract is identical to the old inline fan-out, because the
 * numbers depend on it:
 *   - Work is handed out DYNAMICALLY through one atomic counter, not split into
 *     contiguous blocks. Kernels are not equal-cost, and a static split leaves
 *     the thread that drew the fat ones running alone at the end.
 *   - Each worker therefore processes a SUBSET of kernels, chosen at runtime.
 *     Which thread draws which kernel does not affect results: every output
 *     slot is written by exactly one work item, and the genuinely shared
 *     accumulators (scope sensitivities, cashflows, scope price totals) are
 *     folded afterwards, serially, in ascending kernel order.
 *   - The CALLING thread runs as worker 0 rather than blocking on a join, so a
 *     pool of size 1 does no signalling at all.
 *   - Exceptions are captured per worker and rethrown on the caller after the
 *     phase completes; letting one escape a std::thread would call
 *     std::terminate.
 */

#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace aadc_liverisk {

class KernelThreadPool {
public:
    //! `nThreads` counts the CALLER as worker 0, so nThreads==1 starts nothing.
    explicit KernelThreadPool(size_t nThreads) : nThreads_(nThreads ? nThreads : 1) {
        if (nThreads_ <= 1) return;
        workers_.reserve(nThreads_ - 1);
        try {
            for (size_t t = 1; t < nThreads_; ++t)
                workers_.emplace_back([this] { workerLoop(); });
        } catch (...) {
            // std::thread construction throws system_error under resource
            // exhaustion. Without this the ctor body exits, ~KernelThreadPool
            // does NOT run, and destroying a vector of joinable threads calls
            // std::terminate -- a process abort instead of an exception. The
            // already-spawned workers also hold `this` into a dead object.
            { std::lock_guard<std::mutex> lk(m_); stop_ = true; ++generation_; }
            cvStart_.notify_all();
            for (auto& w : workers_) if (w.joinable()) w.join();
            throw;
        }
    }

    ~KernelThreadPool() {
        {
            std::lock_guard<std::mutex> lk(m_);
            stop_ = true;
            ++generation_;          // wake every parked worker
        }
        cvStart_.notify_all();
        for (auto& w : workers_) if (w.joinable()) w.join();
    }

    KernelThreadPool(const KernelThreadPool&) = delete;
    KernelThreadPool& operator=(const KernelThreadPool&) = delete;

    size_t size() const { return nThreads_; }

    //! (item index, exception) for each item that threw.
    using FailureList = std::vector<std::pair<size_t, std::exception_ptr>>;

    //! Rethrow what the items threw, losing none of it.
    /*! One failure rethrows the ORIGINAL exception, so a caller's typed catch
        still fires. Several cannot all be rethrown, so they aggregate into one
        runtime_error -- sorted by ITEM INDEX and naming each item, because the
        question a caller has is "which kernels are bad", and a slot-ordered
        list of bare messages answered neither half of it.

        PUBLIC AND STATIC on purpose. The engine does not construct a pool at
        all when the width is 1, so a `reportErrors()` private to this class
        made the failure semantics width-dependent for every real caller while
        the pool's own tests -- which drive it directly -- passed. Callers that
        run their items themselves collect into a FailureList and finish here,
        so there is exactly one implementation of "what a failed phase looks
        like" no matter how many threads ran it. */
    static void reportFailures(FailureList& failures, size_t nItems) {
        if (failures.empty()) return;
        if (failures.size() == 1) std::rethrow_exception(failures.front().second);

        std::sort(failures.begin(), failures.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        std::string msg = "KernelThreadPool: " + std::to_string(failures.size()) +
                          " of " + std::to_string(nItems) + " work items threw:";
        for (const auto& [item, e] : failures) {
            msg += "\n  item " + std::to_string(item) + ": ";
            try { std::rethrow_exception(e); }
            catch (const std::exception& ex) { msg += ex.what(); }
            catch (...)                      { msg += "(non-std exception)"; }
        }
        throw std::runtime_error(msg);
    }

    //! Run body(0..nItems-1) on the CALLING thread, with pool failure semantics.
    /*! Every item runs even if an earlier one threw, and the report is the same
        one a wide pool produces. A bare `for (i) body(i)` is NOT equivalent:
        the first throw abandons the loop, so the later kernels are silently not
        priced and only one of several failures is ever seen. */
    template<typename F>
    static void runSerial(size_t nItems, F&& body) {
        FailureList failures;
        for (size_t i = 0; i < nItems; ++i) {
            try {
                body(i);
            } catch (...) {
                failures.emplace_back(i, std::current_exception());
            }
        }
        reportFailures(failures, nItems);
    }

    //! Run body(0..nItems-1) across the pool; returns once every item is done.
    /*! Re-entrancy is NOT supported: one phase at a time, driven by the thread
        that owns the worker. That matches calculate(), which runs its three
        fan-outs strictly in sequence. */
    void run(size_t nItems, const std::function<void(size_t)>& body) {
        if (nItems == 0) return;

        // Serial fast path. Also covers "fewer items than workers would be
        // worth waking" -- signalling a worker to do nothing is pure cost.
        //
        // It goes through drain() rather than calling body() directly so the
        // FAILURE semantics are identical at every width. Calling body()
        // straight through would propagate the first exception and skip the
        // rest, so a caller's catch would see a different type, and a different
        // number of failures, purely because someone changed the thread count.
        // This engine promises results independent of thread count; the error
        // channel should not be the exception.
        if (nThreads_ <= 1 || nItems == 1) {
            body_ = &body;
            nItems_ = nItems;
            next_.store(0, std::memory_order_relaxed);
            failures_.clear();
            drain();
            body_ = nullptr;
            reportErrors();
            return;
        }

        {
            std::lock_guard<std::mutex> lk(m_);
            body_ = &body;
            nItems_ = nItems;
            next_.store(0, std::memory_order_relaxed);
            failures_.clear();
            // Only the workers are counted here; the caller is worker 0 and is
            // accounted for by the fact that it does not return until this
            // reaches zero.
            remaining_ = workers_.size();
            ++generation_;
        }
        cvStart_.notify_all();

        // The caller works too. Its drain() catches per ITEM, so only an
        // allocation failure recording a failure can escape -- but if one did,
        // unwinding straight out of run() would abandon the rendezvous: the
        // workers keep dereferencing body_, which points at a std::function
        // the caller is destroying as it unwinds, and remaining_ never reaches
        // zero, so the NEXT run() waits forever. Always complete the handshake.
        try {
            drain();
        } catch (...) {
            {
                std::unique_lock<std::mutex> lk(m_);
                cvDone_.wait(lk, [this] { return remaining_ == 0; });
                body_ = nullptr;
            }
            throw;
        }

        {
            std::unique_lock<std::mutex> lk(m_);
            cvDone_.wait(lk, [this] { return remaining_ == 0; });
            body_ = nullptr;
        }

        reportErrors();
    }

private:
    void reportErrors() { reportFailures(failures_, nItems_); }

    //! Pull work items until the counter is exhausted.
    /*! The try/catch is INSIDE the loop, per item. With it outside, one throw
        abandoned the whole loop: that worker stopped drawing items, so with
        enough failures the remaining items were NEVER EXECUTED -- kernels
        silently not priced -- and at most one exception per worker survived,
        capping the reported failure count at the thread count. Measured before
        this: 3 failing kernels out of 200 on a 2-worker pool executed 91 items
        and reported "2 work items threw".

        Recording per ITEM rather than per worker slot is what makes the report
        both complete and deterministic: the slot is a scheduling artefact, so
        a slot-indexed list came out in a different order every run. */
    void drain() {
        for (size_t i = next_.fetch_add(1, std::memory_order_relaxed);
             i < nItems_;
             i = next_.fetch_add(1, std::memory_order_relaxed)) {
            try {
                (*body_)(i);
            } catch (...) {
                std::lock_guard<std::mutex> lk(failMutex_);
                failures_.emplace_back(i, std::current_exception());
            }
        }
    }

    void workerLoop() {
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lk(m_);
                cvStart_.wait(lk, [this, &seen] { return stop_ || generation_ != seen; });
                if (stop_) return;
                seen = generation_;
            }

            drain();

            {
                std::lock_guard<std::mutex> lk(m_);
                if (--remaining_ == 0) cvDone_.notify_one();
            }
        }
    }

    const size_t nThreads_;
    std::vector<std::thread> workers_;

    std::mutex m_;
    std::condition_variable cvStart_, cvDone_;
    uint64_t generation_ = 0;
    size_t remaining_ = 0;
    bool stop_ = false;

    // Valid only between the generation bump and remaining_ hitting zero.
    const std::function<void(size_t)>* body_ = nullptr;
    size_t nItems_ = 0;
    std::atomic<size_t> next_{0};
    //! (item index, exception) for every item that threw, in completion
    //! order; sorted by item before reporting so the message is stable.
    std::mutex failMutex_;
    FailureList failures_;
};

}  // namespace aadc_liverisk
