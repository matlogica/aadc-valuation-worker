/*
 * Mock Kernel Recorder for AADC Live Risk Testing
 *
 * Provides a simple kernel recording interface for testing without AADC/ORE dependencies.
 * Matches the interface expected by AADCPricingWorker template parameters.
 */

#pragma once

#include "MockConfig.hpp"
#include "MockPortfolioParser.hpp"
#include "../core/AADCPricingWorkerT.hpp"

#include <cmath>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace aadc_liverisk {
namespace mock {

//! Mock AADC kernel for testing
/*!
 * Simulates an AADC kernel without actual AADC recording.
 * Contains pre-defined inputs, outputs, and a simple pricing function.
 */
struct MockKernel {
    //! Market input names and values
    std::vector<std::pair<std::string, double>> market_inputs;

    //! Market input values used during recording (same as market_inputs[i].second)
    std::vector<double> recording_market_input_values;

    //! Market input times (for DF conversion)
    std::vector<double> recording_market_input_times;

    //! Market input types
    std::vector<MarketInputType> recording_market_input_types;

    //! Trade outputs (trade ID, pre-recorded NPV)
    std::vector<std::pair<std::string, double>> trade_outputs;

    //! Trade weights (for cancel/restore)
    std::vector<double> trade_weights;

    //! Current market input values
    std::vector<double> current_values;

    //! Statistics
    size_t num_active_to_passive = 0;
    std::string active_to_passive_locs;
    std::string ops_stats;
    std::string rec_stats;

    //! Set market input value by index (for template compatibility)
    void setInputValue(size_t index, double value) {
        if (index < current_values.size()) {
            current_values[index] = value;
        }
    }

    //! Run reverse pass with explicit output seeds (no-op in mock)
    void runReverse(const std::vector<double>& /*outputSeeds*/) {
        // No AD in mock — no-op
    }

    //! Get sensitivity of outputs w.r.t. a market input (always 0 in mock)
    double getSensitivity(size_t /*inputIndex*/) const { return 0.0; }

    //! Run forward pass (mock implementation)
    /*!
     * Simple mock: returns recorded NPVs scaled by a factor based on market data changes.
     * Real implementation would use AADC kernel execution.
     */
    std::vector<double> runForward() const {
        std::vector<double> results;
        results.reserve(trade_outputs.size());

        for (size_t i = 0; i < trade_outputs.size(); ++i) {
            double baseNpv = trade_outputs[i].second;
            double weight = (i < trade_weights.size()) ? trade_weights[i] : 1.0;
            results.push_back(baseNpv * weight);
        }

        return results;
    }
};

//! Mock kernel recorder for testing
/*!
 * MockKernelRecorder provides a minimal kernel recording interface for testing
 * the AADC pricing infrastructure without full AADC/ORE dependencies.
 *
 * Instead of real AADC recording, it creates mock kernels with pre-defined
 * inputs and outputs based on the parsed trades.
 *
 * Usage:
 * \code
 * auto config = std::make_shared<MockConfig>();
 * config->build();
 *
 * MockKernelRecorder recorder(config);
 *
 * MockPortfolioParser parser(config);
 * parser.parse("Trade1:Swap:1000000:50000");
 * parser.build();
 *
 * auto kernel = recorder.record(parser);
 * \endcode
 */
class MockKernelRecorder {
public:
    // ═══════════════════════════════════════════════════════════════════
    // Configuration Options
    // ═══════════════════════════════════════════════════════════════════

    struct Options {
        size_t maxNumVariables = 100 * 1024 * 1024;
        std::string context = "MockKernelRecorder::record";
        bool verbose = false;
        bool printWarnings = false;
    };

    // ═══════════════════════════════════════════════════════════════════
    // Constructor
    // ═══════════════════════════════════════════════════════════════════

    explicit MockKernelRecorder(const std::shared_ptr<MockConfig>& config)
        : config_(config) {}

    MockKernelRecorder(const std::shared_ptr<MockConfig>& config, const Options& options)
        : config_(config), options_(options) {}

    // ═══════════════════════════════════════════════════════════════════
    // Recording
    // ═══════════════════════════════════════════════════════════════════

    //! Record kernel from a MockPortfolioParser
    std::shared_ptr<MockKernel> record(const MockPortfolioParser& parser) {
        auto kernel = std::make_shared<MockKernel>();

        // Create mock market inputs based on config
        // In a real scenario, these would come from AADC recording
        createMockMarketInputs(kernel);

        // Create trade outputs from the parsed trades
        for (const auto& [tradeId, trade] : parser.trades()) {
            kernel->trade_outputs.push_back({tradeId, trade->npv});
            kernel->trade_weights.push_back(1.0);
        }

        // Set statistics
        kernel->num_active_to_passive = 0;
        kernel->active_to_passive_locs = "";
        kernel->ops_stats = "Mock kernel - no real operations";
        kernel->rec_stats = "Mock kernel - no real recording";

        if (options_.verbose) {
            std::cout << options_.context << ": " << kernel->market_inputs.size()
                      << " market inputs" << std::endl;
            std::cout << options_.context << ": " << kernel->trade_outputs.size()
                      << " trade outputs" << std::endl;
        }

        return kernel;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Options
    // ═══════════════════════════════════════════════════════════════════

    const Options& options() const { return options_; }
    void setOptions(const Options& options) { options_ = options; }
    void setVerbose(bool verbose) { options_.verbose = verbose; }
    void setContext(const std::string& context) { options_.context = context; }

private:
    //! Create mock market inputs
    void createMockMarketInputs(std::shared_ptr<MockKernel>& kernel) {
        // Create some representative market inputs for testing
        std::vector<std::string> curves = {"USD-SOFR", "EUR-ESTR"};
        std::vector<double> tenors = {0.25, 0.5, 1.0, 2.0, 5.0, 10.0};

        for (const auto& curve : curves) {
            for (double tenor : tenors) {
                std::string name = curve + "/" + std::to_string(static_cast<int>(tenor * 365));
                double value = 0.98 * std::exp(-0.02 * tenor);  // Mock DF

                kernel->market_inputs.push_back({name, value});
                kernel->recording_market_input_values.push_back(value);
                kernel->recording_market_input_times.push_back(tenor);
                kernel->recording_market_input_types.push_back(MarketInputType::DiscountFactor);
                kernel->current_values.push_back(value);
            }
        }

        // Add some FX quotes
        kernel->market_inputs.push_back({"FX/EURUSD", 1.10});
        kernel->recording_market_input_values.push_back(1.10);
        kernel->recording_market_input_times.push_back(0.0);
        kernel->recording_market_input_types.push_back(MarketInputType::Quote);
        kernel->current_values.push_back(1.10);

        kernel->market_inputs.push_back({"FX/GBPUSD", 1.25});
        kernel->recording_market_input_values.push_back(1.25);
        kernel->recording_market_input_times.push_back(0.0);
        kernel->recording_market_input_types.push_back(MarketInputType::Quote);
        kernel->current_values.push_back(1.25);
    }

    std::shared_ptr<MockConfig> config_;
    Options options_;
};

} // namespace mock
} // namespace aadc_liverisk
