/*
 * AADC Live Risk — Cashflow backend contract
 *
 * THE PLUGIN SEAM. A pricing backend (ORE, rateslib, the mock, anything else)
 * plugs cashflows in by satisfying ONE small contract; everything above it --
 * grouping, sign splitting, trade weights, accumulator layout, aggregation --
 * lives here, once, and no backend reimplements it.
 *
 * WHY THIS EXISTS. The first cut had every backend supply its own
 * `accumulateFlowValues`: 30-odd lines of grouping loop, gross/net split and
 * slot arithmetic, copied per backend. That is the code most likely to be got
 * wrong, and it failed silently -- when the accumulator went from 3 to 4 slots
 * per group, a backend still writing 3 compiled cleanly and wrote past its
 * buffer. No error, no test failure, corrupted memory. A plugin seam has to
 * make that class of mistake impossible rather than merely discouraged.
 *
 * So the backend supplies only what it alone can know:
 *
 *     cashflow_meta        static per-row metadata, captured at record time
 *     readFlowValue(i, f)  the value of row i, field f, from CURRENT state
 *     cashflowCapabilities() what it can and cannot do
 *
 * and the worker owns the rest. `readFlowValue` is called through a template,
 * not a virtual, so it inlines and the hot loop stays as tight as the
 * hand-written version it replaces.
 */

#pragma once
#ifndef AADC_LIVERISK_CASHFLOW_BACKEND_HPP
#define AADC_LIVERISK_CASHFLOW_BACKEND_HPP

#include "CommonTypes.hpp"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace aadc_liverisk {

// ═══════════════════════════════════════════════════════════════════════════
// Accumulator layout — owned HERE, so a backend can never disagree with it
// ═══════════════════════════════════════════════════════════════════════════

//! Doubles per group: [0]=gross inflow cash, [1]=gross outflow cash,
//! [2]=net PV (flow ccy), [3]=net PV (base ccy).
inline constexpr size_t kCashflowAccSlots   = 4;
//! Counters per group: [0]=inflow rows, [1]=outflow rows.
inline constexpr size_t kCashflowCountSlots = 2;

//! Bump when the layout above changes. A backend that pins a different value
//! fails to compile instead of silently writing the wrong slots.
inline constexpr int kCashflowContractVersion = 2;

// ═══════════════════════════════════════════════════════════════════════════
// The contract
// ═══════════════════════════════════════════════════════════════════════════

//! What a kernel must provide to support cashflows.
/*! Deliberately tiny. Anything a backend does NOT have -- differentiable
 *  flows, fixing dates, extras -- is expressed through capabilities and the
 *  per-row presence mask, not by omitting members. */
template <typename K>
concept CashflowBackend = requires(const K& k, size_t row, FlowAmountField f) {
    //! Static per-row metadata, one entry per report row.
    { k.cashflow_meta } -> std::convertible_to<
        const std::vector<typename K::RecordedCashflow>&>;

    //! Value of one row's one field, from the CURRENT state.
    //! For a tape backend this reads the replayed workspace -- no re-pricing.
    //! For a backend without AD it returns the last recomputed value.
    { k.readFlowValue(row, f) } -> std::convertible_to<double>;

    //! What this backend can do. Discovered, never inferred.
    { k.cashflowCapabilities() } -> std::convertible_to<CashflowCapabilities>;

    //! How many active->passive conversions this recording produced.
    //!
    //! Required of every backend because it is the ONLY cheap way to check the
    //! invariant the whole report rests on: a flow amount must be a live
    //! function of the market, and a branch taken on an active value must not
    //! be frozen at record time.
    //!
    //! Both failure modes are silent. A frozen AMOUNT still reconciles to NPV
    //! at t0 and only drifts on later ticks. A frozen BRANCH replays the
    //! recorded path even when a bumped market should have taken the other one,
    //! so the adjoint flows the wrong way and sensitivities are wrong while
    //! every value still looks plausible. Neither shows up as an exception.
    //!
    //! A backend with no tape returns 0 -- for it the question is meaningless,
    //! not answered in the negative.
    { k.passiveConversionCount() } -> std::convertible_to<size_t>;

    //! WHERE those conversions happened: file:line:col, kind and count, one
    //! line each, empty when there are none.
    //!
    //! Required next to the count because the count alone is unactionable. A
    //! book reporting "1 conversion" over 400 trades gives you nothing to fix;
    //! the site does. aadc-ng already records this
    //! (printPassiveExtractLocations), so not surfacing it just means reaching
    //! for a debugger to recover something the library already knew.
    { k.passiveConversionLocations() } -> std::convertible_to<std::string>;

    //! True when this report's flow set is GUARANTEED to correspond to what the
    //! NPV contains, i.e. when `sum(flow PV base) == NPV` must hold.
    //!
    //! CONSERVATIVE, and deliberately so. It is derived from the recording
    //! CONFIGURATION, not from comparing the two numbers, so a false return
    //! means "may not reconcile", never "does not". Including past flows on a
    //! book that happens to hold no matured trade still reconciles, and this
    //! will still say false -- a needless warning, which is the safe direction.
    //! The alternative, deciding a flag by float-comparing a sum against an NPV
    //! at record time, trades a harmless false positive for a silent false
    //! negative whenever a tolerance is picked slightly wrong.
    //!
    //! It is deliberately NOT "did we list every flow". Those are different
    //! questions and they point in OPPOSITE directions, which is easy to get
    //! backwards -- measured on ORE's `fx` fixture:
    //!
    //!     includePastCashflows=false -> 2 rows, sum == NPV to 4e-11
    //!     includePastCashflows=true  -> 4 rows, sum off by 2.9e+04
    //!
    //! Including past flows makes the report MORE complete as a cashflow report
    //! and LESS reconcilable, because a flow that has already paid is in the
    //! report and not in the price.
    //!
    //! Which side that lands on is BACKEND-SPECIFIC, which is why this is asked
    //! of the backend rather than computed by the worker:
    //!   ORE  -- NPV excludes past flows, so reconciliation needs them excluded.
    //!   mock -- mockPriceSwap sums every coupon from startDate, so its NPV
    //!           INCLUDES past flows and reconciliation needs them included.
    //! A per-trade cap or a failed extraction breaks it for either backend.
    { k.cashflowsReconcileToNpv() } -> std::convertible_to<bool>;
};

// ═══════════════════════════════════════════════════════════════════════════
// The shared accumulation — the part every backend used to copy
// ═══════════════════════════════════════════════════════════════════════════

//! Fused read-and-accumulate over one kernel's flows. THE FAST PATH.
/*!
 *  No per-flow vector is allocated or retained. Group keys and per-entry trade
 *  weights are precomputed by the worker at registration, so this loop does no
 *  string work, no hashing and no allocation -- it walks int32 and doubles.
 *
 *  \param k         backend kernel satisfying CashflowBackend
 *  \param groupKey  flat group index per (row, scope) entry, or -1 to skip
 *  \param groupRow  which cashflow_meta row each entry refers to
 *  \param weight    per-entry trade weight (honours cancelTrades)
 *  \param nEntries  length of the three arrays above
 *  \param acc       nGroups * kCashflowAccSlots doubles, caller-zeroed
 *  \param count     nGroups * kCashflowCountSlots counters, caller-zeroed
 *  \param nGroups   number of groups the caller sized acc/count for
 *
 *  SIGN CONVENTION: receive positive, pay negative, portfolio perspective.
 *  Direction is decided ONCE per row, from the undiscounted amount, so a row's
 *  cash and value columns can never land on opposite sides of the split.
 *
 *  GROSS on cash, NET on value: gross is the funding number and must survive
 *  re-bucketing, which it does because the split happens here, at the row --
 *  not after summing per date, where +100M in and -100M out would already have
 *  collapsed to the zero that hides the settlement requirement.
 */
template <CashflowBackend K>
inline void accumulateCashflows(const K& k,
                                const int32_t* groupKey,
                                const int32_t* groupRow,
                                const double*  weight,
                                size_t         nEntries,
                                double*        acc,
                                int64_t*       count,
                                size_t         nGroups) {
    const size_t nRows = k.cashflow_meta.size();
    for (size_t e = 0; e < nEntries; ++e) {
        const int32_t g = groupKey[e];
        // Bound BOTH indices. The row index was already checked; the group index
        // was trusted, which contradicted this header's own thesis -- the seam
        // exists so a caller cannot silently write outside the accumulator, and
        // an out-of-range `g` did exactly that. The caller CAN produce one: group
        // definitions grow in registerCashflowsFromKernel() while acc/count are
        // sized in calculate(), so an addTrades() after a calculate() leaves this
        // loop addressing a stale, shorter buffer. One compare, off the critical
        // dependency chain.
        if (g < 0 || static_cast<size_t>(g) >= nGroups) continue;
        const int32_t r = groupRow[e];
        if (r < 0 || static_cast<size_t>(r) >= nRows) continue;

        const size_t row = static_cast<size_t>(r);
        const double w   = weight[e];
        // A cancelled trade carries weight 0. Skipping it here rather than
        // accumulating a zero matters for the COUNTS: `in = (cash >= 0.0)` is
        // true for cash == 0.0, so a cancelled flow used to increment
        // inflowCount and overstate flowCount() while contributing no amount.
        // Also saves two readFlowValue() calls per cancelled entry.
        if (w == 0.0) continue;

        const double cash = w * k.readFlowValue(row, FlowAmountField::Amount);
        const bool   in   = (cash >= 0.0);

        double* dst = acc + static_cast<size_t>(g) * kCashflowAccSlots;
        dst[in ? 0 : 1] += cash;                                        // GROSS
        dst[2] += w * k.readFlowValue(row, FlowAmountField::PresentValue);      // net
        dst[3] += w * k.readFlowValue(row, FlowAmountField::PresentValueBase);  // net

        if (count) count[static_cast<size_t>(g) * kCashflowCountSlots + (in ? 0 : 1)] += 1;
    }
}

//! Materialise every flow value for one field. THE SLOW PATH (drill-down).
/*! Reads the same state the fast path does; it costs an allocation and a copy,
 *  never another revaluation. */
template <CashflowBackend K>
inline std::vector<double> readCashflowColumn(const K& k, FlowAmountField f) {
    std::vector<double> out;
    out.reserve(k.cashflow_meta.size());
    for (size_t i = 0; i < k.cashflow_meta.size(); ++i) out.push_back(k.readFlowValue(i, f));
    return out;
}

} // namespace aadc_liverisk

#endif // AADC_LIVERISK_CASHFLOW_BACKEND_HPP
