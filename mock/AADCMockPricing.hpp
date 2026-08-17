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

    // Diagnostics
    size_t num_active_to_passive = 0;
    std::string active_to_passive_locs;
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
    std::vector<double> runForward() {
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

            trades_[tradeId] = trade;
            tradeOrder_.push_back(tradeId);
        }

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

    //! Get a discount factor idouble for the given curve and Excel date
    idouble& discount(const std::string& curve, int32_t date) {
        std::string name = curve + "/" + std::to_string(date);

        auto it = inputIndex_.find(name);
        if (it != inputIndex_.end())
            return *inputIdoubles_[it->second];

        double rate = 0.03;  // default
        auto rateIt = curveRates_.find(curve);
        if (rateIt != curveRates_.end()) rate = rateIt->second;

        double yearFrac = excelDateToYearFrac(date, asOfDate_);
        double dfValue = std::exp(-rate * yearFrac);
        size_t idx = inputIdoubles_.size();

        inputIdoubles_.push_back(std::make_unique<idouble>(dfValue));
        // NG port: markAsInput() takes no name — the name lives in inputs_.
        auto arg = inputIdoubles_.back()->markAsInput();
        inputs_.push_back({name, arg});
        inputValues_.push_back(dfValue);
        inputTimes_.push_back(yearFrac);
        inputTypes_.push_back(MarketInputType::DiscountFactor);
        inputIndex_[name] = idx;

        return *inputIdoubles_[idx];
    }

    //! Get an FX spot idouble for the given pair
    idouble& fxSpot(const std::string& pair) {
        std::string name = "FX/" + pair;

        auto it = inputIndex_.find(name);
        if (it != inputIndex_.end())
            return *inputIdoubles_[it->second];

        double spot = 1.0;  // default
        auto fxIt = fxRates_.find(pair);
        if (fxIt != fxRates_.end()) spot = fxIt->second;

        size_t idx = inputIdoubles_.size();

        inputIdoubles_.push_back(std::make_unique<idouble>(spot));
        auto arg = inputIdoubles_.back()->markAsInput();
        inputs_.push_back({name, arg});
        inputValues_.push_back(spot);
        inputTimes_.push_back(0.0);
        inputTypes_.push_back(MarketInputType::Quote);
        inputIndex_[name] = idx;

        return *inputIdoubles_[idx];
    }

    int32_t asOfDate() const { return asOfDate_; }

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
        size_t maxNumVariables = 100 * 1024 * 1024;
        std::string context = "AADCMockKernelRecorder::record";
        bool verbose = false;
        bool printWarnings = false;
    };

    explicit AADCMockKernelRecorder(const std::shared_ptr<MockConfig>& config)
        : config_(config) {}

    AADCMockKernelRecorder(const std::shared_ptr<MockConfig>& config, const Options& options)
        : config_(config), options_(options) {}

    //! Record an AADC kernel from parsed trades
    std::shared_ptr<AADCMockKernel> record(const AADCMockPortfolioParser& parser) {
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
