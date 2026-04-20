/*
 * Mock Portfolio Parser for AADC Live Risk Testing
 *
 * Provides a simple portfolio parsing interface for testing without ORE dependencies.
 * Matches the interface expected by AADCPricingWorker template parameters.
 */

#pragma once

#include "MockConfig.hpp"

#include <map>
#include <memory>
#include <string>
#include <vector>
#include <sstream>

namespace aadc_liverisk {
namespace mock {

//! Mock trade structure
struct MockTrade {
    std::string tradeId;
    std::string tradeType;
    double notional = 1000000.0;
    double npv = 0.0;  // Pre-computed NPV for testing
};

//! Mock portfolio parser for testing
/*!
 * MockPortfolioParser provides a minimal portfolio parsing interface for testing
 * the AADC pricing infrastructure without full ORE dependencies.
 *
 * Instead of parsing real XML, it creates mock trades from a simple format.
 *
 * Usage:
 * \code
 * auto config = std::make_shared<MockConfig>();
 * config->build();
 *
 * MockPortfolioParser parser(config);
 * parser.parse("Trade1:Swap:1000000:50000;Trade2:FxFwd:500000:2500");
 * parser.build();
 *
 * for (const auto& [id, trade] : parser.trades()) {
 *     std::cout << id << ": NPV=" << trade->npv << std::endl;
 * }
 * \endcode
 */
class MockPortfolioParser {
public:
    using TradePtr = std::shared_ptr<MockTrade>;
    using TradeMap = std::map<std::string, TradePtr>;

    // ═══════════════════════════════════════════════════════════════════
    // Constructor
    // ═══════════════════════════════════════════════════════════════════

    explicit MockPortfolioParser(const std::shared_ptr<MockConfig>& config)
        : config_(config) {}

    // ═══════════════════════════════════════════════════════════════════
    // Parsing
    // ═══════════════════════════════════════════════════════════════════

    //! Parse mock portfolio from simple format
    /*!
     * Format: "TradeId:Type:Notional:NPV;TradeId2:Type2:Notional2:NPV2;..."
     * Example: "Trade1:Swap:1000000:50000;Trade2:FxFwd:500000:2500"
     */
    void parse(const std::string& data) {
        trades_.clear();
        built_ = false;

        std::istringstream stream(data);
        std::string tradeStr;

        while (std::getline(stream, tradeStr, ';')) {
            if (tradeStr.empty()) continue;

            auto trade = std::make_shared<MockTrade>();

            // Parse "TradeId:Type:Notional:NPV"
            std::istringstream tradeStream(tradeStr);
            std::string field;

            if (std::getline(tradeStream, field, ':')) trade->tradeId = field;
            if (std::getline(tradeStream, field, ':')) trade->tradeType = field;
            if (std::getline(tradeStream, field, ':')) trade->notional = std::stod(field);
            if (std::getline(tradeStream, field, ':')) trade->npv = std::stod(field);

            if (!trade->tradeId.empty()) {
                trades_[trade->tradeId] = trade;
            }
        }
    }

    //! Parse from file (mock implementation - treats file content as parse format)
    void parseFromFile(const std::string& /*filePath*/) {
        // For mock, just create some default trades
        parse("MockTrade1:Swap:1000000:10000;MockTrade2:FxFwd:500000:5000");
    }

    //! Clear the portfolio
    void clear() {
        trades_.clear();
        built_ = false;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Building
    // ═══════════════════════════════════════════════════════════════════

    //! Build the portfolio (no-op for mock - trades are pre-built)
    void build(const std::string& /*context*/ = "MockPortfolioParser::build") {
        built_ = true;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Trade Access
    // ═══════════════════════════════════════════════════════════════════

    //! Get all trades
    const TradeMap& trades() const { return trades_; }

    //! Get a specific trade
    TradePtr getTrade(const std::string& tradeId) const {
        auto it = trades_.find(tradeId);
        return (it != trades_.end()) ? it->second : nullptr;
    }

    //! Get all trade IDs
    std::vector<std::string> getTradeIds() const {
        std::vector<std::string> ids;
        ids.reserve(trades_.size());
        for (const auto& [id, trade] : trades_) {
            ids.push_back(id);
        }
        return ids;
    }

    // ═══════════════════════════════════════════════════════════════════
    // Portfolio Info
    // ═══════════════════════════════════════════════════════════════════

    //! Check if portfolio has been parsed
    bool hasParsedPortfolio() const { return !trades_.empty(); }

    //! Check if portfolio is built
    bool isBuilt() const { return built_; }

    //! Check if empty
    bool empty() const { return trades_.empty(); }

    //! Get number of trades
    size_t size() const { return trades_.size(); }

private:
    std::shared_ptr<MockConfig> config_;
    TradeMap trades_;
    bool built_ = false;
};

} // namespace mock
} // namespace aadc_liverisk
