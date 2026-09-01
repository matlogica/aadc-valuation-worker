/*
 * AADC Mock Pricing Components
 *
 * Provides mock pricing using real AADC recording with simple analytical
 * pricing functions. This bridges mock testing and full ORE integration,
 * validating the AADC infrastructure end-to-end.
 *
 * Pricing functions:
 *   Swap:  Fixed leg (annual coupons) minus float leg (telescoping: N*(1-DF_end))
 *   FxFwd: NPV = Notional * (FX_spot - Strike) * DF(curve, endDate)
 *   Bond:  NPV = Notional * (1 + Coupon) * DF(curve, endDate)
 */

#pragma once

#include "MockConfig.hpp"
#include "../core/AADCPricingWorkerT.hpp"

#include <aadcNG/aadcNG.h>

#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace aadc_liverisk {

// NG port: the 1.x SDK exposed the active double as `idouble`; in aadc-ng the
// type is `idoubleNG`. Alias once here so the mock pricing math below reads
// unchanged. This is a rename, not a compatibility shim.
using idouble = idoubleNG;
namespace mock {

// ═══════════════════════════════════════════════════════════════════════════
// Excel date utilities
// ═══════════════════════════════════════════════════════════════════════════

//! Convert Excel serial date to "dd-Mon-yyyy" string
/*!
 * Excel epoch: 1 = Jan 1, 1900 (with the well-known Lotus 1-2-3 leap year bug
 * that treats 1900 as a leap year for serials > 60).
 * Uses Howard Hinnant's civil_from_days algorithm.
 */
inline std::string excelDateToString(int32_t serial) {
    // Excel serial -> days since Unix epoch (1970-01-01)
    // Excel day 1 = 1900-01-01, but Excel has a bug: it thinks 1900 is a leap year.
    // Day 60 = Feb 29, 1900 (doesn't exist). Day 61 = Mar 1, 1900.
    // Offset: Excel day 1 = 1900-01-01 = Unix day -25567
    // But due to the bug, for serial > 60: unix_days = serial - 25569
    // For serial <= 60: unix_days = serial - 25568
    int32_t unix_days;
    if (serial > 60)
        unix_days = serial - 25569;
    else
        unix_days = serial - 25568;

    // Howard Hinnant's civil_from_days: days since epoch -> (y, m, d)
    int32_t z = unix_days + 719468;
    int32_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = static_cast<unsigned>(z - era * 146097);
    unsigned yoe = (doe - doe/1461 + doe/36524 - doe/146096) / 365;
    int y = static_cast<int>(yoe) + era * 400;
    unsigned doy = doe - (365*yoe + yoe/4 - yoe/100);
    unsigned mp = (5*doy + 2)/153;
    unsigned d = doy - (153*mp + 2)/5 + 1;
    unsigned m = mp + (mp < 10 ? 3 : -9);
    y += (m <= 2);

    static const char* months[] = {
        "", "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };

    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02u-%s-%04d", d, months[m], y);
    return std::string(buf);
}

//! Convert "dd-Mon-yyyy" string to Excel serial date
inline int32_t stringToExcelDate(const std::string& s) {
    auto dash1 = s.find('-');
    auto dash2 = s.find('-', dash1 + 1);

    unsigned d = static_cast<unsigned>(std::stoi(s.substr(0, dash1)));
    std::string monStr = s.substr(dash1 + 1, dash2 - dash1 - 1);
    int y = std::stoi(s.substr(dash2 + 1));

    static const std::map<std::string, unsigned> monthMap = {
        {"Jan", 1}, {"Feb", 2}, {"Mar", 3}, {"Apr", 4},
        {"May", 5}, {"Jun", 6}, {"Jul", 7}, {"Aug", 8},
        {"Sep", 9}, {"Oct", 10}, {"Nov", 11}, {"Dec", 12}
    };
    unsigned m = monthMap.at(monStr);

    // Howard Hinnant's days_from_civil: (y, m, d) -> days since epoch
    y -= (m <= 2);
    int32_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = static_cast<unsigned>(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe/4 - yoe/100 + doy;
    int32_t unix_days = era * 146097 + static_cast<int32_t>(doe) - 719468;

    // Unix days -> Excel serial (for dates after 1900-02-28)
    return unix_days + 25569;
}

//! Convert Excel serial date to year fraction from asOf
inline double excelDateToYearFrac(int32_t date, int32_t asOf) {
    return static_cast<double>(date - asOf) / 365.0;
}

// ═══════════════════════════════════════════════════════════════════════════
// AADCMockTrade - Trade with pricing parameters
// ═══════════════════════════════════════════════════════════════════════════

struct AADCMockTrade {
    std::string tradeId;
    std::string tradeType;   // "Swap", "FxFwd", "Bond"
    double notional = 0.0;
    double param = 0.0;      // Swap: fixed rate, FxFwd: strike, Bond: coupon
    std::string curve;       // e.g., "USD-SOFR", "EUR-ESTR"
    std::string fxPair;      // e.g., "EURUSD" (FxFwd only)
    int32_t startDate = 0;   // Excel serial date
    int32_t endDate = 0;     // Excel serial date
};

// ═══════════════════════════════════════════════════════════════════════════
// AADCMockKernel - Kernel backed by real AADC computation graph
// ═══════════════════════════════════════════════════════════════════════════

struct AADCMockKernel {
    // Real AADC objects.
    // NG port: AADCFunctions is no longer templated on an mm element type, and
    // issue #332 removed KernelRunner — AADCFunctions is itself the replay
    // drive and the per-block state it used to hold now lives on the workspace.
    std::shared_ptr<aadcNG::AADCFunctions> aadcFunc;
    std::shared_ptr<aadcNG::AADCWorkSpace<aadcNG::AADCScalarF64>> workspace;

    // AADC references for inputs/outputs
    std::vector<aadcNG::AADCArgument> inputArgs;
    std::vector<aadcNG::AADCResult> outputResults;

    // Template-compatible interface fields (same as MockKernel)
    std::vector<std::pair<std::string, double>> market_inputs;
    std::vector<double> recording_market_input_values;
    std::vector<double> recording_market_input_times;
    std::vector<MarketInputType> recording_market_input_types;

    std::vector<std::pair<std::string, double>> trade_outputs;
    std::vector<double> trade_weights;
    bool compiled_ = false;
    bool replayFault_ = false;   //!< see setReplayFault
    bool reverseFault_ = false;  //!< see setReverseFault

    // ── Cashflow report ──────────────────────────────────────────────────
    // Flow amounts are marked as AADC OUTPUTS, so every market tick refreshes
    // them from the REPLAY rather than re-pricing the trade. They are never
    // SEEDED in the reverse pass, so reverse cost is unchanged and there are no
    // per-flow sensitivities. Never markAsInput a flow amount.

    //! Static per-row metadata, captured once at recording time.
    struct RecordedCashflow {
        std::string tradeId, tradeType, flowType, currency, baseCurrency, legLabel;
        int32_t legOrdinal = 0, sequenceNo = 0;
        int32_t payDateSerial = 0, accrualStartSerial = 0,
                accrualEndSerial = 0, fixingDateSerial = 0;
        uint32_t present = 0;
        double recordingDiscountFactor = 0.0, recordingFxRateLocalBase = 1.0;
        double recordingNotional = 0.0, recordingCoupon = 0.0, recordingAccrual = 0.0;
        std::vector<std::pair<std::string, std::string>> extras;
        //! -1 when the amount was passive at record time; then recordingValue holds it.
        std::array<int32_t, 3> outputIndex{{-1, -1, -1}};
        std::array<double,  3> recordingValue{{0.0, 0.0, 0.0}};
    };

    std::vector<std::pair<std::string, aadcNG::AADCResult>> cashflow_outputs;
    std::vector<RecordedCashflow> cashflow_meta;

    CashflowCapabilities cashflowCapabilities() const {
        CashflowCapabilities c;
        c.markableFlows = true;      // real AADC recording: flows live on the tape
        c.alwaysPresent = HasAmount | HasPresentValue | HasPvBase |
                          HasDiscountFactor | HasFxRate | HasNotional;
        c.backendId = "mock";
        c.backendVersion = "1";
        return c;
    }

    //! THE PLUGIN SEAM (see core/CashflowBackend.hpp).
    //! The backend supplies only this: the value of one row's one field, from
    //! the CURRENT workspace. Grouping, sign splitting, weights, accumulator
    //! layout and aggregation all live in the core and are not reimplemented
    //! here -- which is what stops a backend from disagreeing with the layout.
    //!
    //! Flow amounts are marked OUTPUTS, so this reads the replay: no re-pricing
    //! on a market tick. A row whose amount was passive at record time has
    //! outputIndex -1 and answers from its recorded constant.
    //!
    //! No bank guard on the value read: a fully-passive output is a bank-0
    //! c-ref whose value val() resolves from the constants pool. bankHasDiff
    //! guards ADJOINTS, never values.
    double readFlowValue(size_t row, FlowAmountField f) const {
        const auto& m = cashflow_meta[row];
        const int32_t oi = m.outputIndex[static_cast<size_t>(f)];
        if (oi < 0) return m.recordingValue[static_cast<size_t>(f)];
        return workspace->val(cashflow_outputs[static_cast<size_t>(oi)].second);
    }

    // Diagnostics
    size_t num_active_to_passive = 0;
    std::string active_to_passive_locs;

    //! CashflowBackend requirement. See the note on the concept in
    //! CashflowBackend.hpp: this is how a caller checks that flow amounts are
    //! live and no branch on an active value got frozen. Both failures are
    //! silent at t0, so the number has to be reachable from the API rather
    //! than only from a log line.
    size_t passiveConversionCount() const { return num_active_to_passive; }

    const std::string& passiveConversionLocations() const { return active_to_passive_locs; }

    //! See CashflowBackend.hpp. mockPriceSwap sums every coupon from startDate,
    //! so this backend's NPV INCLUDES past flows -- reconciliation therefore
    //! needs them INCLUDED in the report, the opposite of ORE.
    bool cashflows_reconcile = true;
    bool cashflowsReconcileToNpv() const { return cashflows_reconcile; }
    std::string ops_stats;
    std::string rec_stats;

    //! Find input index by string name
    size_t getInputIndex(const std::string& name) const {
        for (size_t i = 0; i < market_inputs.size(); ++i) {
            if (market_inputs[i].first == name) return i;
        }
        throw std::runtime_error("AADCMockKernel::getInputIndex: unknown input '" + name + "'");
    }

    //! Set all inputs to their recording values
    void setRecordingValues() {
        for (size_t i = 0; i < inputArgs.size(); ++i) {
            workspace->setVal(inputArgs[i], recording_market_input_values[i]);
        }
    }

    //! Set a market input value in the AADC workspace
    void setInputValue(size_t index, double value) {
        if (index < inputArgs.size()) {
            // NG port: valp() is a dirty-ledger-UNTRACKED write and returns a
            // view at the workspace's natural width. setVal() is the write route.
            workspace->setVal(inputArgs[index], value);
        }
    }

    //! Run AADC forward pass and return weighted NPVs
    //! Install compiled kernels on this (stopped) tape. Idempotent.
    /*! SEALING. A kernel is immutable once recorded, so a FULL batch is the
        natural point to compile: it will never grow. A partial batch flushed
        early is left interpreted -- the tail of a live feed is re-recorded far
        more often than it is replayed, and compilation is not free.

        BACKEND CHOICE MATTERS ENORMOUSLY. compile()'s own default is
        CAADNG_Backend_CScalarF64, which emits C and shells out to cc/as +
        dlopen per segment -- measured ~14 trades/s, i.e. ~30 hours for a 1.5M
        book, against ~0.5 ms/kernel for the JIT.

        But DO NOT hardcode a JIT id (aadc-ng #659): the scalar JIT ids are
        arch-paired, and the wrong one is not symmetric -- 16 on aarch64
        installs ZERO segments and says nothing. hostScalarJitBackend() returns
        the id native to the RUNNING host (x86-64+AVX2 -> BinX64ScalarF64,
        aarch64 -> BinArm64ScalarF64, anything else INCLUDING pre-AVX2 x86-64
        -> CScalarF64), and every value it can return dispatches on the
        ScalarF64 workspace this worker already uses.

        A negative `backend` means "ask the host"; that is the default. */
    CompileStats compileKernel(int backend = -1) {
        CompileStats s;
        if (!aadcFunc) return s;
#ifdef AADCNG_HAS_HOST_JIT_BACKEND
        const CAADNG_CompileBackend host = aadcNG::hostScalarJitBackend();
#else
        // SDK predates aadc-ng#659. Fall back to the portable C backend: always
        // present, always correct, merely slower to install. NOT to a hardcoded
        // JIT id -- those are arch-paired and the wrong one installs zero
        // segments silently.
        const CAADNG_CompileBackend host = CAADNG_Backend_CScalarF64;
#endif
        const CAADNG_CompileBackend be =
            backend < 0 ? host : static_cast<CAADNG_CompileBackend>(backend);
        auto r = aadcFunc->compile(be);
        s.forward_kernels = r.forward_kernels;
        s.reverse_kernels = r.reverse_kernels;
        // CONTRACT (CommonTypes.hpp): compiled=false when nothing was
        // installed. compile() returns {0,0} without throwing for a tape that
        // is not stopped, an unsupported backend id, or a wrong-arch JIT --
        // reporting success there would show N kernels "compiled" with zero
        // segments behind them.
        s.compiled = (r.forward_kernels + r.reverse_kernels) > 0;
        compiled_ = s.compiled;
        return s;
    }

    bool isCompiled() const { return compiled_; }

    //! TEST HOOK: make this kernel's replay throw.
    /*! There is no other way to reach the engine's failure paths. Recording can
        be failed through Options::failRecording, but every guarantee about what
        calculate() does when a KERNEL goes bad -- items after it still running,
        every failure reported, validity flags not set for results that were
        never produced -- was only ever testable by driving KernelThreadPool
        directly, which is precisely the call path the engine does NOT take at
        width 1. Off by default; nothing in production sets it. */
    void setReplayFault(bool fail) { replayFault_ = fail; }

    //! Fail the REVERSE pass only, leaving the forward pass working.
    /*! Separate from setReplayFault because a kernel that cannot even price
        throws in the forward phase, long before calculate() reaches the risk
        phases -- so the forward hook alone cannot reach the code that decides
        whether sensitivities are publishable. */
    void setReverseFault(bool fail) { reverseFault_ = fail; }

    std::vector<double> runForward() {
        if (replayFault_) throw std::runtime_error("mock replay fault");
        aadcFunc->forward(*workspace);

        std::vector<double> results;
        results.reserve(outputResults.size());

        for (size_t i = 0; i < outputResults.size(); ++i) {
            double weight = (i < trade_weights.size()) ? trade_weights[i] : 1.0;
            results.push_back(readOutput(i) * weight);
        }

        return results;
    }

    //! Read one marked output out of the current workspace.
    /*! NG port: val(), not valp(). val() resolves frozen cells, constants-pool
     *  c-refs and ordinary slots in one place (workspace.h:1138-1143); valp()
     *  throws on a frozen handle and is the dirty-ledger-untracked write route.
     *
     *  No bank guard: a fully-passive output interns as a bank-0 c-ref whose
     *  value is still readable. bankHasDiff() is false there, so guarding on it
     *  would silently replace the constant with 0.0. */
    double readOutput(size_t i) const {
        if (i >= outputResults.size()) return 0.0;
        return workspace->val(outputResults[i]);
    }

    //! Run AADC reverse pass with explicit output seeds (for scope-level sensitivities)
    void runReverse(const std::vector<double>& outputSeeds) {
        if (replayFault_ || reverseFault_) throw std::runtime_error("mock reverse fault");
        // NG port, two changes here:
        //  1. Seeding an output whose bank has no adjoint plane (a passive
        //     c-ref) means writing through a nullptr from diffp(). Skip it —
        //     nothing is downstream of a constant anyway.
        //  2. The reverse walk is FLAG-GATED: a raw `diffp(out)[0] = seed`
        //     writes the plane but leaves the live bit clear, so the walker
        //     treats the slot as unseeded. setDiff() writes value AND bit.
        aadcFunc->forward(*workspace);
        workspace->resetDiff();
        for (size_t i = 0; i < outputResults.size(); ++i) {
            double seed = (i < outputSeeds.size()) ? outputSeeds[i] : 0.0;
            const auto& h = outputResults[i];
            if (!aadcNG::detail::bankHasDiff(static_cast<uint8_t>(h.varIdx() & 0xFu))) continue;
            workspace->setDiff(h, seed);
        }
        aadcFunc->reverse(*workspace);
    }

    //! Run AADC reverse pass (for sensitivity computation)
    void runReverse() {
        aadcFunc->forward(*workspace);
        workspace->resetDiff();

        // Seed output adjoints with trade weights (same bank guard as above).
        for (size_t i = 0; i < outputResults.size(); ++i) {
            double weight = (i < trade_weights.size()) ? trade_weights[i] : 1.0;
            const auto& h = outputResults[i];
            if (!aadcNG::detail::bankHasDiff(static_cast<uint8_t>(h.varIdx() & 0xFu))) continue;
            workspace->setDiff(h, weight);
        }

        aadcFunc->reverse(*workspace);
    }

    //! Get sensitivity of outputs w.r.t. a market input (after runReverse)
    double getSensitivity(size_t inputIndex) const {
        if (inputIndex >= inputArgs.size()) return 0.0;
        // Same per-bank contract as the seeding loops: an input with no adjoint
        // plane has no sensitivity to report, which is 0.0, not a crash.
        const auto& h = inputArgs[inputIndex];
        if (!aadcNG::detail::bankHasDiff(static_cast<uint8_t>(h.varIdx() & 0xFu))) return 0.0;
        if (const double* dp = workspace->diffp(h)) return dp[0];
        return 0.0;
    }
};

// ═══════════════════════════════════════════════════════════════════════════
// AADCMockPortfolioParser - Parses trade strings with pricing parameters
// ═══════════════════════════════════════════════════════════════════════════

//! Parser for "TradeId:Type:Notional:Param:Curve:FxPair:StartDate:EndDate;..." format
/*!
 * Param meaning depends on Type:
 *   - Swap:  fixed rate (e.g. 0.05)
 *   - FxFwd: FX strike  (e.g. 1.08)
 *   - Bond:  coupon     (e.g. 0.04)
 *
 * Curve defaults to "USD-SOFR" if not provided.
 * FxPair is optional (empty for non-FX trades).
 * StartDate/EndDate are dd-Mon-yyyy strings (e.g. "15-Jan-2024").
 */
class AADCMockPortfolioParser {
public:
    explicit AADCMockPortfolioParser(const std::shared_ptr<MockConfig>& /*config*/) {}

    void parse(const std::string& data) {
        trades_.clear();
        tradeOrder_.clear();
        appendParse(data);
    }

    //! Parse and ADD to the trades already held, instead of replacing them.
    /*! The batching path in AADCPricingWorkerT accumulates several add_trades
        calls into one kernel, and it cannot concatenate the raw payloads itself
        -- the format is the backend's (';'-separated here, XML for ORE). So the
        parser owns the merge. Required of any PortfolioParserT used with a
        trade batch size above 1. */
    void appendParse(const std::string& data) {
        // Parse into a SCRATCH parser and merge only if the whole payload
        // parsed. Mutating in place left the trades before a malformed field
        // sitting in the pending batch after addTrades had told the caller the
        // call failed -- and calculate() then flushed and priced them. The
        // immediate path never had this window: it parses into a local.
        AADCMockPortfolioParser scratch(nullptr);
        scratch.appendParseInPlace(data);
        for (const std::string& id : scratch.tradeOrder_) {
            if (trades_.find(id) == trades_.end()) tradeOrder_.push_back(id);
            trades_[id] = scratch.trades_[id];
        }
        hasParsed_ = !trades_.empty();
    }

    //! Parse and add IN PLACE, no rollback. Only appendParse() (which drives a
    //! scratch instance) and parse() (which starts from empty) may call this.
    void appendParseInPlace(const std::string& data) {
        std::istringstream ss(data);
        std::string token;

        while (std::getline(ss, token, ';')) {
            if (token.empty()) continue;

            std::istringstream ts(token);
            std::string tradeId, tradeType, notionalStr, paramStr, curve, fxPair,
                        startDateStr, endDateStr;

            std::getline(ts, tradeId, ':');
            std::getline(ts, tradeType, ':');
            std::getline(ts, notionalStr, ':');
            std::getline(ts, paramStr, ':');
            std::getline(ts, curve, ':');
            std::getline(ts, fxPair, ':');
            std::getline(ts, startDateStr, ':');
            std::getline(ts, endDateStr, ':');

            auto trade = std::make_shared<AADCMockTrade>();
            trade->tradeId = tradeId;
            trade->tradeType = tradeType;
            trade->notional = notionalStr.empty() ? 0.0 : std::stod(notionalStr);
            trade->param = paramStr.empty() ? 0.0 : std::stod(paramStr);
            trade->curve = curve.empty() ? "USD-SOFR" : curve;
            trade->fxPair = fxPair;
            trade->startDate = startDateStr.empty() ? 0 : stringToExcelDate(startDateStr);
            trade->endDate = endDateStr.empty() ? 0 : stringToExcelDate(endDateStr);

            // Duplicate id: overwrite in place and do NOT re-queue the order
            // entry. Letting tradeOrder_ grow past trades_ makes size() (map,
            // deduped) and takeFirst() (walks tradeOrder_) disagree, and a
            // later chunk can then come back empty.
            if (trades_.find(tradeId) == trades_.end()) tradeOrder_.push_back(tradeId);
            trades_[tradeId] = trade;
        }

        hasParsed_ = !trades_.empty();
    }

    //! Copy the first `n` trades into a new parser, in arrival order.
    /*! NON-DESTRUCTIVE on purpose. The batching drain records the chunk first
        and only calls dropFirst() once recording SUCCEEDED, so a throw leaves
        the pending batch exactly as it was. Removing first and rolling back on
        failure would need a merge-back that must itself never fail; not
        removing at all until success needs nothing.

        Trades are shared, not deep-copied: the chunk and the pending parser
        briefly hold the same Trade objects, which is safe because the caller
        drops them from pending immediately on success and nothing else touches
        pending in between. */
    std::unique_ptr<AADCMockPortfolioParser> copyFirst(size_t n) const {
        auto out = std::make_unique<AADCMockPortfolioParser>(nullptr);
        if (n > tradeOrder_.size()) n = tradeOrder_.size();
        for (size_t i = 0; i < n; ++i) {
            auto it = trades_.find(tradeOrder_[i]);
            if (it == trades_.end()) continue;
            out->trades_[it->first] = it->second;
            out->tradeOrder_.push_back(it->first);
        }
        out->hasParsed_ = !out->trades_.empty();
        return out;
    }

    //! Drop the first `n` trades, in arrival order. The commit half of the pair.
    void dropFirst(size_t n) {
        if (n > tradeOrder_.size()) n = tradeOrder_.size();
        for (size_t i = 0; i < n; ++i) trades_.erase(tradeOrder_[i]);
        tradeOrder_.erase(tradeOrder_.begin(),
                          tradeOrder_.begin() + static_cast<std::ptrdiff_t>(n));
        hasParsed_ = !trades_.empty();
    }

    void build(const std::string& /*context*/ = "") { isBuilt_ = true; }

    bool empty() const { return trades_.empty(); }
    size_t size() const { return trades_.size(); }
    bool hasParsedPortfolio() const { return hasParsed_; }
    bool isBuilt() const { return isBuilt_; }

    const std::map<std::string, std::shared_ptr<AADCMockTrade>>& trades() const { return trades_; }
    const std::vector<std::string>& tradeOrder() const { return tradeOrder_; }

private:
    std::map<std::string, std::shared_ptr<AADCMockTrade>> trades_;
    std::vector<std::string> tradeOrder_;
    bool hasParsed_ = false;
    bool isBuilt_ = false;
};

// ═══════════════════════════════════════════════════════════════════════════
// AADCMockMarket - Market data wrapper for AADC recording
// ═══════════════════════════════════════════════════════════════════════════
//
// Replaces AADCMockInputRegistry. Provides discount(curve, date) and fxSpot(pair)
// which internally create and deduplicate idoubles for AADC recording.
// Market input names use Excel serial ints, e.g. "USD-SOFR/45671", "FX/EURUSD".

class AADCMockMarket {
public:
    explicit AADCMockMarket(int32_t asOfDate) : asOfDate_(asOfDate) {}

    void setCurveRate(const std::string& curve, double rate) { curveRates_[curve] = rate; }
    void setFxRate(const std::string& pair, double spot) { fxRates_[pair] = spot; }

    // ── Discovery / pre-marking ─────────────────────────────────────────
    // Marking on FIRST TOUCH is the default and it is what couples trades
    // together: a variable is born in whichever segment is open when
    // markAsInput() runs, so the first trade to ask for USD-SOFR/45000 owns
    // that input, and every later trade reading it becomes a cross-block
    // consumer of THAT TRADE. Bumping the curve then dirties the owning
    // trade's segment and drags its dependents in with it.
    //
    // Discovery mode records WHICH inputs a pricing pass wants without marking
    // anything, so the caller can reset(), open a block per curve, and mark
    // them in a layout it controls. Run it OUTSIDE the recording session.

    //! Mark every discovered input now, before any trade is priced.

    //! Get a discount factor idouble for the given curve and Excel date
    idouble& discount(const std::string& curve, int32_t date) {
        return obtain(curve + "/" + std::to_string(date));
    }

    //! Get an FX spot idouble for the given pair
    idouble& fxSpot(const std::string& pair) { return obtain("FX/" + pair); }

    int32_t asOfDate() const { return asOfDate_; }

    //! Drop the marked inputs.
    void reset() {
        inputIdoubles_.clear();
        inputs_.clear();
        inputValues_.clear();
        inputTimes_.clear();
        inputTypes_.clear();
        inputIndex_.clear();
    }

    size_t inputCount() const { return inputs_.size(); }
    const std::vector<std::pair<std::string, aadcNG::AADCArgument>>& inputs() const { return inputs_; }
    const std::vector<double>& inputValues() const { return inputValues_; }
    const std::vector<double>& inputTimes() const { return inputTimes_; }
    const std::vector<MarketInputType>& inputTypes() const { return inputTypes_; }

private:
    //! Memoised lookup. In discovery mode the name is RECORDED and the value
    //! created unmarked, so a pricing pass runs normally without putting any
    //! input on the tape.
    idouble& obtain(const std::string& name) {
        auto it = inputIndex_.find(name);
        if (it != inputIndex_.end()) return *inputIdoubles_[it->second];
        return materialize(name);
    }

    //! Create the input for `name`, marking it unless we are only discovering.
    //! The name is the single source of truth for value/time/type:
    //!   "FX/EURUSD"      -> spot quote
    //!   "USD-SOFR/45000" -> discount factor on that curve at that Excel date
    idouble& materialize(const std::string& name) {
        auto it = inputIndex_.find(name);
        if (it != inputIndex_.end()) return *inputIdoubles_[it->second];

        double value = 0.0, time = 0.0;
        MarketInputType type = MarketInputType::Quote;

        if (name.rfind("FX/", 0) == 0) {
            const std::string pair = name.substr(3);
            auto fxIt = fxRates_.find(pair);
            value = fxIt != fxRates_.end() ? fxIt->second : 1.0;
            type = MarketInputType::Quote;
        } else {
            const auto slash = name.find_last_of('/');
            const std::string curve = name.substr(0, slash);
            const int32_t date = std::stoi(name.substr(slash + 1));
            auto rateIt = curveRates_.find(curve);
            const double rate = rateIt != curveRates_.end() ? rateIt->second : 0.03;
            time = excelDateToYearFrac(date, asOfDate_);
            value = std::exp(-rate * time);
            type = MarketInputType::DiscountFactor;
        }

        const size_t idx = inputIdoubles_.size();
        inputIdoubles_.push_back(std::make_unique<idouble>(value));
        // NG port: markAsInput() takes no name — the name lives in inputs_.
        auto arg = inputIdoubles_.back()->markAsInput();
        inputs_.push_back({name, arg});
        inputValues_.push_back(value);
        inputTimes_.push_back(time);
        inputTypes_.push_back(type);
        inputIndex_[name] = idx;
        return *inputIdoubles_[idx];
    }

    int32_t asOfDate_;
    std::map<std::string, double> curveRates_;
    std::map<std::string, double> fxRates_;

    std::vector<std::unique_ptr<idouble>> inputIdoubles_;
    std::vector<std::pair<std::string, aadcNG::AADCArgument>> inputs_;
    std::vector<double> inputValues_;
    std::vector<double> inputTimes_;
    std::vector<MarketInputType> inputTypes_;
    std::map<std::string, size_t> inputIndex_;
};

// ═══════════════════════════════════════════════════════════════════════════
// Mock pricing functions - each trade type registers its market inputs
// ═══════════════════════════════════════════════════════════════════════════
//
// Mirrors how ORE's instrument->NPV() internally calls discount()/fxRate()
// which register inputs with the AADCKernelInputOutputRegistry.

//! Swap: fixed leg (annual coupons) minus float leg (telescoping)
inline idouble mockPriceSwap(const AADCMockTrade& trade, AADCMockMarket& market) {
    // Fixed leg: annual coupons from start+1Y to end
    idouble fixedLeg = 0.0;
    for (int32_t d = trade.startDate + 365; d <= trade.endDate; d += 365) {
        fixedLeg = fixedLeg + trade.notional * trade.param * market.discount(trade.curve, d);
    }
    // Float leg: telescoping sum = Notional * (1 - DF_end)
    idouble floatLeg = trade.notional * (1.0 - market.discount(trade.curve, trade.endDate));
    return fixedLeg - floatLeg;
}

//! FxFwd: NPV = Notional * (FX_spot - Strike) * DF(curve, endDate)
inline idouble mockPriceFxFwd(const AADCMockTrade& trade, AADCMockMarket& market) {
    idouble& df = market.discount(trade.curve, trade.endDate);
    idouble& fx = market.fxSpot(trade.fxPair);
    return trade.notional * (fx - trade.param) * df;
}

//! Bond: NPV = Notional * (1 + Coupon) * DF(curve, endDate)
inline idouble mockPriceBond(const AADCMockTrade& trade, AADCMockMarket& market) {
    idouble& df = market.discount(trade.curve, trade.endDate);
    return trade.notional * (1.0 + trade.param) * df;
}

// ── Cashflow synthesis ──────────────────────────────────────────────────────
// Each decomposition mirrors the corresponding pricer EXACTLY, so
// `sum(flow PV) == trade NPV` holds by construction. That identity is the
// backend conformance test, and it is what makes the mock a real vehicle for
// the marked-output path.
//
// The flow-type vocabulary here is the MOCK's own and deliberately shares no
// strings with ORE ("Interest"/"Notional") or rateslib ("FixedPeriod"/
// "FloatPeriod") -- flow types are backend-bound, and the worker must group
// them without interpreting them.

//! Options threaded from the recorder, so the mock and ORE backends are
//! configured identically rather than merely similarly.
/*! DEFINED here, not forward-declared. The mockCashflows* functions below take
    it by const reference with a `= {}` default argument, and forming `{}`
    requires a COMPLETE type at the point of declaration. GCC accepted the
    forward declaration; clang rejects it outright --
    "initialization of incomplete type 'const MockCashflowOptions'" -- so the
    whole mock failed to compile on macOS. */
struct MockCashflowOptions {
    uint8_t fieldMask = aadc_liverisk::FlowFieldsDefault;
    int32_t asOfDate = 0;
    bool includePast = true;
    size_t maxRowsPerTrade = 0;
};

template <typename KernelT>
inline void mockAppendFlow(KernelT& kernel, const AADCMockTrade& trade,
                           const std::string& flowType, int32_t legOrdinal,
                           int32_t seq, int32_t payDate, idouble amount,
                           idouble pv, double df, double notional, double rate,
                           uint8_t fieldMask = aadc_liverisk::FlowFieldsDefault,
                           int32_t asOfDate = 0, bool includePast = true,
                           size_t maxRows = 0) {
    // Past-flow filter and per-trade cap, mirroring the ORE recorder so both
    // backends are configured the same way.
    if (!includePast && asOfDate != 0 && payDate < asOfDate) return;
    if (maxRows != 0 && kernel.cashflow_meta.size() >= maxRows) return;
    typename KernelT::RecordedCashflow m;
    m.tradeId = trade.tradeId;  m.tradeType = trade.tradeType;
    m.flowType = flowType;      m.currency = "USD";  m.baseCurrency = "USD";
    m.legLabel = "leg" + std::to_string(legOrdinal + 1);
    m.legOrdinal = legOrdinal;  m.sequenceNo = seq;
    m.payDateSerial = payDate;
    m.present = HasAmount | HasPresentValue | HasPvBase | HasDiscountFactor |
                HasFxRate | HasNotional | HasCoupon;
    m.recordingDiscountFactor = df;
    m.recordingNotional = notional;
    m.recordingCoupon = rate;
    m.extras.emplace_back("Curve", trade.curve);   // backend-specific extra

    // Mark the three amounts.
    //
    // THE isRandom() GATE IS AN OPTIMISATION, NOT A REQUIREMENT. aadc-ng will
    // happily markAsOutput() a value that depends on nothing: it allocates a
    // slot and every replay reads the constant straight back. Verified against
    // SDK 2.3.0 -- marking a bare `idoubleNG k = 7.25` yields 7.25 on every
    // forward, exactly like a live output.
    //
    // We skip the slot for constants for two reasons, both cheap to revisit:
    //   * a slot per constant is tape and workspace footprint bought for a
    //     number that provably cannot change, and a cashflow report is mostly
    //     constants (fixed coupons, notionals, redemptions);
    //   * the resulting count is a genuinely useful diagnostic -- "17 passive"
    //     on an ORE swap book is exactly the fixed-leg amount fields, and a
    //     number that moves when it should not is a fast way to spot an engine
    //     that has applied AAD_PASSIVE where it should not have.
    //
    // The gate is safe because isRandom() is queried DURING recording, where it
    // reflects real tape connectivity (measured: a constant reads 0, a value
    // derived from a marked input reads 1). Do not move this query after
    // stopRecording(), where it no longer discriminates.
    //
    // If the dual read path (outputIndex >= 0 vs recordingValue) ever becomes
    // the thing that bites, marking unconditionally is a one-line change here
    // and in the ORE recorder's markField().
    idouble vals[3] = {amount, pv, pv};   // mock: single base ccy, so PVBase == PV
    const uint8_t bits[3] = {aadc_liverisk::FlowFieldAmount,
                             aadc_liverisk::FlowFieldPresentValue,
                             aadc_liverisk::FlowFieldPresentValueBase};
    for (size_t f = 0; f < 3; ++f) {
        m.recordingValue[f] = vals[f].val;   // always keep the record-time value
        if ((fieldMask & bits[f]) == 0) continue;   // not requested -> no output slot
        if (vals[f].isRandom()) {
            m.outputIndex[f] = static_cast<int32_t>(kernel.cashflow_outputs.size());
            kernel.cashflow_outputs.push_back(
                {trade.tradeId + "|" + std::to_string(legOrdinal) + "|" +
                 std::to_string(seq) + "|" + std::to_string(f),
                 vals[f].markAsOutput()});
        }
    }
    kernel.cashflow_meta.push_back(std::move(m));
}

//! Swap: fixed coupons (leg 0) vs PROJECTED float coupons (leg 1).
//! sum(PV) = SUM N*r*DF(d) - N*(1 - DF_end) == fixedLeg - floatLeg.
//!
//! The two legs exist to show the two KINDS of flow amount, which is the whole
//! reason a cashflow report needs marked outputs at all:
//!
//!   leg 0, FixedCoupon  amount = N * r          -- both operands are static
//!                       trade data, so the product is a record-time CONSTANT.
//!                       It cannot change on a tick because there is nothing
//!                       for it to depend on. Its PV still moves: PV = amount
//!                       * DF. mockAppendFlow skips the output slot and stores
//!                       the value -- an OPTIMISATION, not a constraint: see
//!                       the note on the isRandom() gate there.
//!
//!   leg 1, FloatCoupon  amount = -N * (DF_prev/DF - 1), the projected forward
//!                       over the period. That is a live function of two
//!                       discount factors, so it IS marked as an output and is
//!                       re-read from the workspace on every replay.
//!
//! The float leg used to be modelled as a telescoped notional exchange (-N at
//! start, +N*DF_end at end). That has the right PV but the wrong ANATOMY: both
//! amounts are constants, so the mock could not exhibit a live amount on a
//! coupon and did not mirror what a real floating leg does. Projected coupons
//! telescope to exactly the same PV -- sum -N*(DF_prev - DF) = -N*(1 - DF_end)
//! -- so the reconciliation identity against mockPriceSwap is unchanged.
template <typename KernelT>
inline void mockCashflowsSwap(KernelT& k, const AADCMockTrade& t, AADCMockMarket& mkt,
                 const MockCashflowOptions& opt = {}, size_t cap = 0) {
    int32_t seq = 0;
    for (int32_t d = t.startDate + 365; d <= t.endDate; d += 365, ++seq) {
        idouble& df = mkt.discount(t.curve, d);
        idouble amt = t.notional * t.param;
        mockAppendFlow(k, t, "FixedCoupon", 0, seq, d, amt, amt * df,
                       df.val, t.notional, t.param,
                   opt.fieldMask, opt.asOfDate, opt.includePast, cap);
    }
    // DF at the start of the first period. The pricer's float leg is
    // N*(1 - DF_end), i.e. it measures from a start DF of exactly 1, so this
    // seed must be 1.0 for the telescoping identity to be exact rather than
    // approximate.
    idouble dfPrev = 1.0;
    int32_t lastPeriodEnd = t.startDate;
    seq = 0;
    for (int32_t d = t.startDate + 365; d <= t.endDate; d += 365, ++seq) {
        idouble& df = mkt.discount(t.curve, d);
        idouble amt = idouble(-t.notional) * (dfPrev / df - 1.0);
        mockAppendFlow(k, t, "FloatCoupon", 1, seq, d, amt, amt * df,
                       df.val, t.notional, 0.0,
                   opt.fieldMask, opt.asOfDate, opt.includePast, cap);
        dfPrev = df;
        lastPeriodEnd = d;
    }
    // FINAL STUB PERIOD. The two legs are asymmetric in the pricer and the
    // synthesis has to match that, not tidy it up:
    //
    //   fixed leg  walks the same `start + 365k <= end` grid in BOTH the pricer
    //              and the loop above, so it agrees by construction and needs no
    //              stub -- the pricer simply drops any tail past the last grid
    //              point, and so do we.
    //   float leg  is N*(1 - DF(endDate)) in the pricer -- measured to endDate,
    //              NOT to the last grid point.
    //
    // So whenever endDate is not exactly startDate + 365k the coupons above
    // telescope to -N*(1 - DF(lastPeriodEnd)) while the pricer wants
    // -N*(1 - DF(endDate)), and the report silently disagrees with the price.
    // Measured before this stub existed, on a 1M notional swap: +2 days out by
    // 1.6e-3 relative, +6 months out by 1.7e-1 -- and the flow total was
    // IDENTICAL in every case, because it never depended on endDate at all.
    //
    // It stayed hidden because the fixture book (15-Jan-2024 -> 13-Jan-2029) is
    // exactly 5 x 365, so every reconciliation test was passing on the one
    // maturity where the bug cannot show.
    //
    // Emitting the stub restores the telescoping to DF(endDate) exactly. It also
    // covers a swap shorter than one period: the loop never runs, dfPrev is 1.0,
    // and this single flow is the whole leg.
    if (lastPeriodEnd < t.endDate) {
        idouble& dfEnd = mkt.discount(t.curve, t.endDate);
        idouble amt = idouble(-t.notional) * (dfPrev / dfEnd - 1.0);
        mockAppendFlow(k, t, "FloatCoupon", 1, seq, t.endDate, amt, amt * dfEnd,
                       dfEnd.val, t.notional, 0.0,
                   opt.fieldMask, opt.asOfDate, opt.includePast, cap);
    }
}

//! FxFwd: receive N*fx (near), pay N*strike (far). sum(PV) = N*(fx-K)*DF.
template <typename KernelT>
inline void mockCashflowsFxFwd(KernelT& k, const AADCMockTrade& t, AADCMockMarket& mkt,
                 const MockCashflowOptions& opt = {}, size_t cap = 0) {
    idouble& df = mkt.discount(t.curve, t.endDate);
    idouble& fx = mkt.fxSpot(t.fxPair);
    idouble near_ = t.notional * fx;
    mockAppendFlow(k, t, "FxNearLeg", 0, 0, t.endDate, near_, near_ * df,
                   df.val, t.notional, 0.0,
                   opt.fieldMask, opt.asOfDate, opt.includePast, cap);
    idouble far_ = idouble(-t.notional * t.param);
    mockAppendFlow(k, t, "FxFarLeg", 1, 0, t.endDate, far_, far_ * df,
                   df.val, t.notional, t.param,
                   opt.fieldMask, opt.asOfDate, opt.includePast, cap);
}

//! Bond: coupon + redemption. sum(PV) = N*(1+c)*DF.
template <typename KernelT>
inline void mockCashflowsBond(KernelT& k, const AADCMockTrade& t, AADCMockMarket& mkt,
                 const MockCashflowOptions& opt = {}, size_t cap = 0) {
    idouble& df = mkt.discount(t.curve, t.endDate);
    idouble cpn = t.notional * t.param;
    mockAppendFlow(k, t, "Coupon", 0, 0, t.endDate, cpn, cpn * df,
                   df.val, t.notional, t.param,
                   opt.fieldMask, opt.asOfDate, opt.includePast, cap);
    idouble prn = idouble(t.notional);
    mockAppendFlow(k, t, "Redemption", 0, 1, t.endDate, prn, prn * df,
                   df.val, t.notional, 0.0,
                   opt.fieldMask, opt.asOfDate, opt.includePast, cap);
}

template <typename KernelT>
inline void mockCashflowsForTrade(KernelT& k, const AADCMockTrade& t, AADCMockMarket& mkt,
                                  const MockCashflowOptions& opt = {}) {
    const size_t before = k.cashflow_meta.size();
    const size_t cap = opt.maxRowsPerTrade ? before + opt.maxRowsPerTrade : 0;
    if (t.tradeType == "Swap")  { mockCashflowsSwap(k, t, mkt, opt, cap);  return; }
    if (t.tradeType == "FxFwd") { mockCashflowsFxFwd(k, t, mkt, opt, cap); return; }
    mockCashflowsBond(k, t, mkt, opt, cap);
}

inline idouble mockPriceTrade(const AADCMockTrade& trade, AADCMockMarket& market) {
    if (trade.tradeType == "Swap") return mockPriceSwap(trade, market);
    if (trade.tradeType == "FxFwd") return mockPriceFxFwd(trade, market);
    return mockPriceBond(trade, market);  // Bond default
}

// ═══════════════════════════════════════════════════════════════════════════
// AADCMockKernelRecorder - Records real AADC kernels with mock pricing
// ═══════════════════════════════════════════════════════════════════════════

class AADCMockKernelRecorder {
public:
    struct Options {
        //! Record cashflows and mark flow amounts as AADC outputs.
        //! RECORD-TIME decision: outputs are baked into the tape at
        //! stopRecording() and cannot be added to an existing kernel.
        bool recordCashflows = false;

        //! Include flows that have already paid. Same meaning as the ORE
        //! recorder's flag, so the two backends configure identically.
        bool includePastCashflows = false;

        //! Which amounts to mark as outputs (FlowFieldAmount | ...). Marking
        //! fewer costs fewer output slots per flow.
        uint8_t cashflowFields = aadc_liverisk::FlowFieldsDefault;

        //! Hard cap on rows per trade; 0 = unlimited.
        size_t maxCashflowsPerTrade = 0;

        size_t maxNumVariables = 100 * 1024 * 1024;
        std::string context = "AADCMockKernelRecorder::record";
        bool verbose = false;
        bool printWarnings = false;

        //! TEST HOOK: make record() return null, as a real backend does when
        //! every trade in a chunk fails to build. There is no other way to
        //! exercise the batching path's failure behaviour from a test, and
        //! "what happens to the pending batch when a record fails" is exactly
        //! the property worth pinning.
        bool failRecording = false;
    };

    explicit AADCMockKernelRecorder(const std::shared_ptr<MockConfig>& config)
        : config_(config) {}

    AADCMockKernelRecorder(const std::shared_ptr<MockConfig>& config, const Options& options)
        : config_(config), options_(options) {}

    //! Record an AADC kernel from parsed trades
    std::shared_ptr<AADCMockKernel> record(const AADCMockPortfolioParser& parser) {
        if (options_.failRecording) return nullptr;   // see Options::failRecording
        auto kernel = std::make_shared<AADCMockKernel>();

        // ── Phase 1: Set up market with recording-time data ─────────────
        AADCMockMarket market(config_->asOfExcelDate());
        market.setCurveRate("USD-SOFR", 0.03);
        market.setCurveRate("EUR-ESTR", 0.025);
        market.setCurveRate("GBP-SONIA", 0.04);
        market.setFxRate("EURUSD", 1.10);
        market.setFxRate("GBPUSD", 1.25);
        market.setFxRate("USDJPY", 150.0);

        // ── Phase 2: Start AADC recording ────────────────────────────
        auto aadcFunc = std::make_shared<aadcNG::AADCFunctions>();
        aadcFunc->startRecording();

        // ── Phase 3: Price each trade (registers inputs via market) ─
        for (const auto& [tradeId, trade] : parser.trades()) {
            idouble npv = mockPriceTrade(*trade, market);

            // NG port: markAsOutput() takes no name; the id is kept alongside.
            auto npvResult = npv.markAsOutput();
            double npvVal = npv.val;

            kernel->trade_outputs.push_back({tradeId, npvVal});
            kernel->outputResults.push_back(npvResult);
            kernel->trade_weights.push_back(1.0);

            // Cashflows MUST be marked inside the recording session -- outputs
            // are baked into the tape at stopRecording() and cannot be added later.
            if (options_.recordCashflows) {
                MockCashflowOptions cfo;
                cfo.fieldMask       = options_.cashflowFields;
                cfo.asOfDate        = config_->asOfExcelDate();
                cfo.includePast     = options_.includePastCashflows;
                cfo.maxRowsPerTrade = options_.maxCashflowsPerTrade;
                // The field mask belongs here too. A row whose PV-base field is
                // masked off gets no output slot, and readFlowValue() then falls
                // back to its RECORDING value -- so sum(PV base) freezes while the
                // NPV moves. Measured with cashflowFields=Amount only: the sum
                // stayed at 89,396.46 while the NPV went to 79,492.43 after a
                // tick, and the flag still said the report was guaranteed to
                // reconcile. That is the false negative this accessor promises
                // cannot happen.
                kernel->cashflows_reconcile =
                    options_.includePastCashflows && options_.maxCashflowsPerTrade == 0 &&
                    (options_.cashflowFields & FlowFieldsDefault) == FlowFieldsDefault;
                mockCashflowsForTrade(*kernel, *trade, market, cfo);
            }
        }

        // ── Phase 4: Stop recording, harvest from market ────────────
        aadcFunc->stopRecording();

        kernel->num_active_to_passive = aadcFunc->getPassiveWarnings().size();

        // Harvest inputs from market into kernel
        const auto& inputs = market.inputs();
        const auto& values = market.inputValues();
        const auto& times = market.inputTimes();
        const auto& types = market.inputTypes();

        for (size_t i = 0; i < inputs.size(); ++i) {
            kernel->inputArgs.push_back(inputs[i].second);
            kernel->market_inputs.push_back({inputs[i].first, values[i]});
            kernel->recording_market_input_values.push_back(values[i]);
            kernel->recording_market_input_times.push_back(times[i]);
            kernel->recording_market_input_types.push_back(types[i]);
        }

        auto workspace = aadcFunc->createWorkSpace();

        kernel->aadcFunc = aadcFunc;
        kernel->workspace = workspace;

        if (options_.verbose) {
            std::cout << options_.context << ": Recorded AADC kernel with "
                      << kernel->market_inputs.size() << " inputs, "
                      << kernel->trade_outputs.size() << " outputs" << std::endl;
        }

        return kernel;
    }

    const Options& options() const { return options_; }
    void setOptions(const Options& options) { options_ = options; }
    void setVerbose(bool verbose) { options_.verbose = verbose; }

private:
    std::shared_ptr<MockConfig> config_;
    Options options_;
};

} // namespace mock
} // namespace aadc_liverisk
