/*
 * AADC Live Risk Common Types
 *
 * Shared data structures used across the live risk system.
 * This header is independent of AADC and ORE - pure C++ standard library.
 */

#pragma once
#ifndef AADC_LIVERISK_COMMON_TYPES_HPP
#define AADC_LIVERISK_COMMON_TYPES_HPP

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace aadc_liverisk {

// ═══════════════════════════════════════════════════════════════════════════
// Strong ID Types
// ═══════════════════════════════════════════════════════════════════════════

struct TradeId {
    int64_t value = -1;
    explicit TradeId(int64_t v) : value(v) {}
    TradeId() = default;
    bool operator==(const TradeId& o) const { return value == o.value; }
    bool operator!=(const TradeId& o) const { return value != o.value; }
    bool operator<(const TradeId& o) const { return value < o.value; }
};

struct ScopeId {
    int64_t value = -1;
    explicit ScopeId(int64_t v) : value(v) {}
    ScopeId() = default;
    bool operator==(const ScopeId& o) const { return value == o.value; }
    bool operator!=(const ScopeId& o) const { return value != o.value; }
    bool operator<(const ScopeId& o) const { return value < o.value; }
};

struct MarketInputId {
    int64_t value = -1;
    explicit MarketInputId(int64_t v) : value(v) {}
    MarketInputId() = default;
    bool operator==(const MarketInputId& o) const { return value == o.value; }
    bool operator!=(const MarketInputId& o) const { return value != o.value; }
    bool operator<(const MarketInputId& o) const { return value < o.value; }
};

struct SensitivityId {
    int64_t value = -1;
    explicit SensitivityId(int64_t v) : value(v) {}
    SensitivityId() = default;
    bool operator==(const SensitivityId& o) const { return value == o.value; }
    bool operator!=(const SensitivityId& o) const { return value != o.value; }
    bool operator<(const SensitivityId& o) const { return value < o.value; }
};

struct BucketId {
    int64_t value = -1;
    explicit BucketId(int64_t v) : value(v) {}
    BucketId() = default;
    bool operator==(const BucketId& o) const { return value == o.value; }
    bool operator!=(const BucketId& o) const { return value != o.value; }
    bool operator<(const BucketId& o) const { return value < o.value; }
};

//! Identifies one cashflow row.
struct FlowId {
    int64_t value = -1;
    explicit FlowId(int64_t v) : value(v) {}
    FlowId() = default;
    bool operator==(const FlowId& o) const { return value == o.value; }
    bool operator!=(const FlowId& o) const { return value != o.value; }
    bool operator<(const FlowId& o)  const { return value <  o.value; }
};

} // namespace aadc_liverisk

// Hash specializations (must be in namespace std)
namespace std {

template<> struct hash<aadc_liverisk::TradeId> {
    size_t operator()(const aadc_liverisk::TradeId& id) const noexcept {
        return hash<int64_t>{}(id.value);
    }
};

template<> struct hash<aadc_liverisk::ScopeId> {
    size_t operator()(const aadc_liverisk::ScopeId& id) const noexcept {
        return hash<int64_t>{}(id.value);
    }
};

template<> struct hash<aadc_liverisk::MarketInputId> {
    size_t operator()(const aadc_liverisk::MarketInputId& id) const noexcept {
        return hash<int64_t>{}(id.value);
    }
};

template<> struct hash<aadc_liverisk::SensitivityId> {
    size_t operator()(const aadc_liverisk::SensitivityId& id) const noexcept {
        return hash<int64_t>{}(id.value);
    }
};

template<> struct hash<aadc_liverisk::BucketId> {
    size_t operator()(const aadc_liverisk::BucketId& id) const noexcept {
        return hash<int64_t>{}(id.value);
    }
};

template<> struct hash<aadc_liverisk::FlowId> {
    size_t operator()(const aadc_liverisk::FlowId& id) const noexcept {
        return hash<int64_t>{}(id.value);
    }
};

} // namespace std

namespace aadc_liverisk {

// ═══════════════════════════════════════════════════════════════════════════
// Market Input Types
// ═══════════════════════════════════════════════════════════════════════════

//! Type of market input for type-aware handling during calculation
enum class MarketInputType {
    DiscountFactor = 0,  //!< DF - accepts zero rate, converts with exp(-r*t)
    Quote = 1,           //!< FX, vol, etc. - accepts raw value
    Fixing = 2           //!< Index fixing - accepts raw value
};

//! Helper to check if a market input is a discount factor
inline bool isDiscountFactorType(MarketInputType type) {
    return type == MarketInputType::DiscountFactor;
}

// ═══════════════════════════════════════════════════════════════════════════
// Trade Information
// ═══════════════════════════════════════════════════════════════════════════

//! Trade information for the consolidated registry
struct TradeInfo {
    TradeId tradeId;                    //!< Numeric trade ID
    std::string stringId;               //!< String trade ID (for external interface)
    size_t kernelIndex;                 //!< Index of kernel containing this trade
    size_t outputIndex;                 //!< Index within kernel's trade outputs
    double weight = 1.0;               //!< Weight for portfolio aggregation
    bool cancelled = false;            //!< Whether trade is cancelled
    std::vector<ScopeId> scopeIds;     //!< Scopes this trade belongs to (frozen at add time)

    //! Dense 0-based index, assigned in registration order.
    /*! TradeId is NOT dense -- addTradesWithIds() takes caller-chosen values --
        so anything wanting an array slot per trade needs this instead. Trades
        are never erased (cancelling sets weight 0), so a slot is stable for the
        life of the worker. */
    size_t denseSlot = 0;
};

// ═══════════════════════════════════════════════════════════════════════════
// Scope Information
// ═══════════════════════════════════════════════════════════════════════════

//! Scope information for aggregation
struct ScopeInfo {
    ScopeId scopeId;                    //!< Numeric scope ID
    std::string stringId;               //!< String scope ID (for external interface)
    std::vector<TradeId> tradeIds;      //!< Trades in this scope
};

// ═══════════════════════════════════════════════════════════════════════════
// Consolidated Market Input
// ═══════════════════════════════════════════════════════════════════════════

//! Consolidated market input with metadata for external interface
struct ConsolidatedMarketInput {
    std::string name;                   //!< e.g., "EUR-ESTR/43567" (for external interface)
    MarketInputId inputId;              //!< Numeric ID (used in kernels)
    double recordingValue;              //!< Value used during kernel recording
    double timeToMaturity;              //!< For DF conversion: time in years
    MarketInputType type;               //!< Input type (DF, Quote, Fixing)
};

// ═══════════════════════════════════════════════════════════════════════════
// Sensitivity Information
// ═══════════════════════════════════════════════════════════════════════════

//! Fine-grained sensitivity information
struct SensitivityInfo {
    SensitivityId sensiId;              //!< Numeric sensitivity ID
    std::string name;                   //!< String name (e.g., "USD-SOFR/45671")
    MarketInputId marketInputId;        //!< Linked market input ID (default if none)
    std::vector<BucketId> bucketIds;    //!< Linked bucket IDs (many-to-many)
};

//! Bucket information for aggregated sensitivities
struct BucketInfo {
    BucketId bucketId;                  //!< Numeric bucket ID
    std::string name;                   //!< String name (e.g., "DiscountCurve/USD/1Y")
    std::vector<SensitivityId> sensiIds; //!< Fine-grained sensitivities mapped to this bucket
};

// ═══════════════════════════════════════════════════════════════════════════
// Calculate Options
// ═══════════════════════════════════════════════════════════════════════════

//! Options for calculate() controlling pricing vs risk, scope filtering, and trade-level caching
// ═══════════════════════════════════════════════════════════════════════════
// Cashflows
//
// FLOW AMOUNTS ARE MARKED AS AADC OUTPUTS -- but they are NOT differentiated.
// Those are different things and the distinction is the whole design:
//   * markAsOutput() puts the amount in the workspace, so a tick re-reads it
//     from the REPLAY instead of re-pricing the trade. That is why flows are
//     nearly free once recorded.
//   * The reverse pass never SEEDS a flow output (runReverse seeds trade NPVs
//     only), so reverse cost is unchanged and no per-flow sensitivities exist.
//     Per-flow risk would be O(flows) reverse sweeps and is not offered.
// Never markAsInput() a flow amount: it is a FUNCTION of market inputs, and
// marking it as an input would disconnect it from its producers.
//
// A backend with no AD (rateslib flattens its cashflow frame to float64) leaves
// outputIndex[f] = -1 and fills recordingValue[f] -- the same path a passive
// amount already takes. No separate mechanism.
//
// FLOW TYPES ARE BACKEND-BOUND. The worker interns them and groups by them;
// it never interprets them. Backends legitimately differ in granularity (ORE
// distinguishes Interest / Inflation / Index / BMAaverage; rateslib emits
// FixedPeriod / FloatPeriod / Cashflow / MtmCashflow) and flattening the finer
// one onto a common enum would destroy information. Mapping to a house
// taxonomy is a CONSUMER concern, done once with full knowledge of the backend.
//
// SIGN CONVENTION, mandated: every amount is signed from the PORTFOLIO's
// perspective -- receive positive, pay negative. A scope total is then a plain
// sum, and `sum(flow PV base) == trade NPV` holds by construction. The adapter
// normalises; consumers must not second-guess signs per backend.
// ═══════════════════════════════════════════════════════════════════════════

//! Which differentiable amount of a cashflow. Indexes FlowMeta::outputIndex.
enum class FlowAmountField : uint8_t {
    Amount           = 0,   //!< undiscounted, flow currency
    PresentValue     = 1,   //!< discounted, flow currency
    PresentValueBase = 2    //!< base currency - the only field summable across currencies
};
inline constexpr size_t kNumFlowAmountFields = 3;

//! Bitmask selecting which amounts a backend marks as outputs.
inline constexpr uint8_t FlowFieldAmount           = 1u << 0;
inline constexpr uint8_t FlowFieldPresentValue     = 1u << 1;
inline constexpr uint8_t FlowFieldPresentValueBase = 1u << 2;
inline constexpr uint8_t FlowFieldsDefault =
    FlowFieldAmount | FlowFieldPresentValue | FlowFieldPresentValueBase;

//! Which optional fields a row actually carries.
/*! A presence bit, not a sentinel: rateslib has no fixing date at all, and NaN
 *  collides with a genuine NaN. Absent means absent. */
enum FlowFieldPresence : uint32_t {
    HasAmount         = 1u << 0,
    HasPresentValue   = 1u << 1,
    HasPvBase         = 1u << 2,
    HasDiscountFactor = 1u << 3,
    HasFxRate         = 1u << 4,
    HasNotional       = 1u << 5,
    HasCoupon         = 1u << 6,
    HasAccrual        = 1u << 7,
    HasAccrualDates   = 1u << 8,
    HasFixingDate     = 1u << 9
};

//! How much cashflow detail each calculate() produces.
/*! ScopeOnly is the FAST PATH: values are read and accumulated in one fused
 *  pass with no per-flow vector allocated. PerFlow materialises per-flow
 *  vectors for drill-down -- slower by an allocation and a copy, never by
 *  another revaluation. */
enum class CashflowDetail : uint8_t {
    None      = 0,
    ScopeOnly = 1,
    PerFlow   = 2
};

//! Outcome of sealing a kernel with compiled code.
/*! A backend that cannot compile returns compiled=false and zero counts; that
    is a capability answer, not an error -- the tape then replays interpreted. */
struct CompileStats {
    bool     compiled = false;
    uint64_t forward_kernels = 0;
    uint64_t reverse_kernels = 0;
};

//! What a backend supplies, so a consumer discovers rather than infers.
struct CashflowCapabilities {
    //! Can flow amounts be marked as AADC outputs (read from replay)?
    //! False => every outputIndex is -1 and values come from recordingValue,
    //! i.e. the report is only as fresh as the last backend recompute.
    bool markableFlows       = false;
    uint32_t alwaysPresent   = 0;     //!< FlowFieldPresence bits guaranteed on every row
    std::string backendId;            //!< "ore" / "rateslib" / "mock"
    std::string backendVersion;       //!< the flow-type vocabulary is NOT a stability contract
};

//! One cashflow row. Dates are serial numbers so this header stays free of any
//! pricing library's date type.
struct FlowMeta {
    FlowId  flowId;
    TradeId tradeId;

    //! Stable 0-based leg index assigned by the adapter -- the sort key.
    int32_t legOrdinal = 0;
    //! Interned backend leg label ("leg1" in rateslib, the leg number in ORE).
    int32_t legLabelIdx = -1;
    //! Backend's own within-leg sequence, preserved so a row can be matched
    //! against the backend's native report.
    int32_t sequenceNo = 0;

    int32_t payDateSerial      = 0;
    int32_t accrualStartSerial = 0;
    int32_t accrualEndSerial   = 0;
    int32_t fixingDateSerial   = 0;

    int32_t flowTypeIdx = -1;   //!< index into CashflowRegistry::flowTypes() - BACKEND's string
    int32_t currencyIdx = -1;
    int32_t tradeTypeIdx = -1;

    uint32_t present = 0;       //!< FlowFieldPresence bits

    double recordingDiscountFactor  = 0.0;
    double recordingFxRateLocalBase = 1.0;
    double recordingNotional        = 0.0;
    double recordingCoupon          = 0.0;
    double recordingAccrual         = 0.0;

    size_t kernelIndex = 0;
    //! Row index within that kernel's cashflow_meta -- the key the backend
    //! seam (readFlowValue) is addressed by.
    size_t rowInKernel = 0;
    //! Index into kernel->cashflow_outputs per field, or -1 when the amount was
    //! not marked -- passive at record time, or a backend that cannot mark at
    //! all. Then recordingValue[f] is the answer.
    std::array<int32_t, kNumFlowAmountFields> outputIndex{{-1, -1, -1}};
    std::array<double,  kNumFlowAmountFields> recordingValue{{0.0, 0.0, 0.0}};

    //! Backend-specific columns the common core does not model (rateslib's
    //! Collateral/Spread/Convention, ORE's cap/floor strikes and vols).
    //! Interned, so the hot path stays int32.
    std::vector<int32_t> extraKeyIdx;
    std::vector<int32_t> extraValueIdx;
};

//! One aggregated group. flowType is the BACKEND's string, verbatim.
struct CashflowAggregate {
    ScopeId     scopeId;
    std::string flowType;
    std::string currency;
    //! The flow's own pay date (serial), or 0 when byPayDate was off.
    //! This is the flow's DATA, not a bucket: consumers sum adjacent dates into
    //! whatever pillar ladder they use. Keeping it here is what lets the FAST
    //! path feed a ladder at all -- without it, a ladder would require PerFlow.
    int32_t     payDateSerial = 0;
    // GROSS on the CASH column only; NET on the value columns.
    //
    // Gross is split by sign AT THE FLOW, never after netting: +100M in and
    // -100M out on the same day net to zero, and that zero is precisely the
    // settlement requirement a liquidity ladder exists to show. Split first and
    // gross stays associative under any later re-bucketing.
    //
    // Gross earns its place only on the undiscounted amount, because that is
    // the funding number. There is no comparable use for a gross PRESENT VALUE
    // -- a valuation is netted by definition -- so the value columns are stored
    // net. A consumer who genuinely needs gross PV must use CashflowDetail
    // PerFlow; that is a deliberate trade, not an oversight.
    double  inflowAmount  = 0.0, outflowAmount = 0.0;  //!< undiscounted, GROSS
    double  presentValue     = 0.0;                    //!< flow ccy, NET
    double  presentValueBase = 0.0;                    //!< base ccy, NET
    int64_t inflowCount   = 0,   outflowCount  = 0;

    //! Net cash. Sign convention: receive positive, pay negative.
    double  amount()    const { return inflowAmount + outflowAmount; }
    int64_t flowCount() const { return inflowCount + outflowCount; }
    bool        mixedCurrency    = false; //!< amount/PV are NaN: not summable across ccy
    bool        partialCoverage  = false; //!< some rows lacked a summed field
};

//! Grouping dimensions. Scope is the dimension the worker ADDS.
/*! Grouping is by the flow's OWN pay date, never by configured buckets: pillar
 *  edges and cumulative forms are a reporting convention and stay downstream.
 *  Native-date granularity is the finest thing the worker can offer without
 *  adopting someone's ladder, and it is enough for any downstream bucketing. */
struct CashflowAggregationSpec {
    bool byScope    = true;
    bool byFlowType = true;   //!< backend's raw string, opaque to the worker
    bool byCurrency = true;
    //! Group by the flow's own pay date. ON by default: an undiscounted Amount
    //! summed across all time is not a meaningful number, and a time-collapsed
    //! cashflow report cannot be turned into a ladder downstream. Turn OFF for
    //! a pure by-type PV summary, where collapsing time IS legitimate.
    bool byPayDate  = true;
    std::vector<ScopeId> scopeIds;   //!< empty = all scopes
    bool applyTradeWeights = true;
};

//! Which reference mark a P&L difference is taken against.
enum class PnlBaselineKind { StartOfDay, MonthEnd, YearEnd };

//! Per-scope P&L roll-up. Arithmetic over per-trade base-ccy NPVs the forward
//! pass already produced -- NO pricing, no extra forward or reverse.
struct PnlAggregate {
    double current     = 0.0;   //!< Current PV of LIVE trades -- the position value
    double dailyPnl    = 0.0;   //!< Market P&L since each trade's reference mark
    double mtdPnl      = 0.0;   //!< vs MonthEnd  (falls back to StartOfDay -- see below)
    double ytdPnl      = 0.0;   //!< vs YearEnd   (falls back to StartOfDay)
    double newTradePnl = 0.0;   //!< Part of dailyPnl earned by trades booked TODAY
    double inceptionPnl = 0.0;  //!< Day-1 mark of trades booked today (see below)
    int    tradesMissingBaseline = 0;

    /*! EVERY TRADE HAS A REFERENCE MARK, and P&L is measured from it:
          - present at start of day  -> the StartOfDay baseline
          - booked intraday          -> its INCEPTION MARK, the NPV at the moment
                                        it was recorded

        That second case is why a new deal does not dump its whole MTM into the
        day's P&L. A trade booked at off-market terms is worth something the
        instant it is written; that is day-1 markup, not market P&L, and a desk
        that mixes the two cannot tell a good trade from a lucky afternoon. So
        the two are reported separately:

            inceptionPnl  = NPV at booking          (day-1, earned by dealing)
            newTradePnl   = current - NPV at booking (market move since booking)

        and the trade's total contribution today is the sum, which is just its
        current MTM. `dailyPnl` includes `newTradePnl` and excludes
        `inceptionPnl`, so dailyPnl stays a pure market-move number.

        CANCELLATION ERASES. A cancelled trade is an ERRONEOUS BOOKING -- it
        should never have been in the book -- so it leaves the report entirely:
        0 to `current`, 0 to `dailyPnl`, no trace. Its P&L does not become
        realised, because there was no position to realise.

        This is deliberately NOT close-out accounting. Closing a position out is
        a different operation: you book an offsetting trade, both legs stay in
        the book, and their P&L flows through normally. Cancellation is the
        booking-error path, and the two must not be conflated -- treating an
        erroneous booking as realised P&L puts money on the desk's day that was
        never made. */

    /*! PERIOD FALLBACK, a real reporting decision: a trade with a
        StartOfDay baseline but no MonthEnd/YearEnd one contributes to mtd/ytd
        against its SOD mark. That is exactly right on the first day of a period
        and understates mid-period. The alternative -- counting only trades that
        carry the period baseline -- silently drops trades from the total, which
        is worse in a report that is supposed to foot. Feed month-end and
        year-end marks to make it exact. */
};

struct CalculateOptions {
    bool computeRisk = false;              //!< Run reverse pass for scope-level sensitivities
    bool tradeLevelRisk = false;           //!< Run reverse pass for per-trade sensitivities
    bool tradeLevel = true;                //!< Cache per-trade results
    bool storeSensitivities = false;       //!< Store per-input sensitivities to ResultStorage (not just bucketed)
    bool computePnl = false;               //!< Roll up a PnlAggregate per scope after pricing
    bool storePnl = false;                 //!< Push the PnlAggregates to ResultStorage
    int64_t calculationId = 0;             //!< User-provided calculation update ID, passed to ResultStorage
    std::vector<ScopeId> scopeIds;         //!< Empty = all scopes

    //! How much cashflow detail to compute. ScopeOnly is the tick-loop setting.
    CashflowDetail cashflowDetail = CashflowDetail::None;
    //! Push the computed cashflow detail to ResultStorage.
    bool storeCashflows = false;
};

} // namespace aadc_liverisk

#endif // AADC_LIVERISK_COMMON_TYPES_HPP
