/*
 * Cashflow wire encoding — COLUMNAR.
 *
 * Separated from HazelcastResultStorage on purpose. The risky part of a sink is
 * the byte layout, not the client call, and this header has no Hazelcast
 * dependency so the layout can be unit-tested on a machine with no client
 * library installed (which is the usual case: BUILD_HAZELCAST defaults OFF and
 * hazelcast-cpp-client is not vendored).
 *
 * WHY COLUMNAR, one entry per column rather than a single blob per push: the
 * consumer is an Arrow-IPC columnar pipeline feeding an in-memory grid, so
 * per-column entries map 1:1 onto what it already expects. A monolithic
 * row-oriented blob would have to be parsed and transposed on arrival.
 *
 * Layout of every column payload:
 *
 *     int32   count
 *     T[]     count elements, native endianness, tightly packed
 *
 * The count prefix is redundant with the entry size for fixed-width T, and is
 * kept anyway so a reader can validate rather than infer, and so the string
 * columns (which are JSON) share one envelope shape with the numeric ones.
 */

#pragma once
#ifndef AADC_LIVERISK_CASHFLOW_WIRE_HPP
#define AADC_LIVERISK_CASHFLOW_WIRE_HPP

#include "CommonTypes.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace aadc_liverisk {
namespace wire {

//! Encode one fixed-width column: int32 count, then the elements.
template <typename T>
inline std::vector<char> encodeColumn(const std::vector<T>& v) {
    const int32_t n = static_cast<int32_t>(v.size());
    std::vector<char> buf(sizeof(int32_t) + v.size() * sizeof(T));
    std::memcpy(buf.data(), &n, sizeof(int32_t));
    if (!v.empty()) {
        std::memcpy(buf.data() + sizeof(int32_t), v.data(), v.size() * sizeof(T));
    }
    return buf;
}

//! Strong ids travel as their underlying int64, not as structs.
template <typename IdT>
inline std::vector<char> encodeIdColumn(const std::vector<IdT>& ids) {
    std::vector<int64_t> raw;
    raw.reserve(ids.size());
    for (const auto& id : ids) raw.push_back(id.value);
    return encodeColumn(raw);
}

//! A string column travels as a JSON array -- the dictionary tables are small
//! and interned, so this is a one-off cost at schema push, never per tick.
inline std::vector<char> encodeStringColumn(const std::vector<std::string>& v) {
    auto esc = [](const std::string& s) {
        std::string o;
        o.reserve(s.size() + 2);
        for (char ch : s) {
            switch (ch) {
            case '"':  o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n";  break;
            case '\r': o += "\\r";  break;
            case '\t': o += "\\t";  break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    static const char* hex = "0123456789abcdef";
                    o += "\\u00";
                    o += hex[(ch >> 4) & 0xF];
                    o += hex[ch & 0xF];
                } else {
                    o += ch;
                }
            }
        }
        return o;
    };
    std::string json = "[";
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) json += ",";
        json += "\"" + esc(v[i]) + "\"";
    }
    json += "]";
    return std::vector<char>(json.begin(), json.end());
}

//! Read back a fixed-width column. For tests and for any consumer written in C++.
template <typename T>
inline std::vector<T> decodeColumn(const std::vector<char>& buf) {
    if (buf.size() < sizeof(int32_t)) return {};
    int32_t n = 0;
    std::memcpy(&n, buf.data(), sizeof(int32_t));
    if (n < 0) return {};
    const size_t want = sizeof(int32_t) + static_cast<size_t>(n) * sizeof(T);
    if (buf.size() < want) return {};              // truncated: refuse rather than guess
    std::vector<T> out(static_cast<size_t>(n));
    if (n) std::memcpy(out.data(), buf.data() + sizeof(int32_t), static_cast<size_t>(n) * sizeof(T));
    return out;
}

// ── Key scheme ─────────────────────────────────────────────────────────────
// Mirrors the existing "Scope:<id>:risk" / "Trade:<pack>:pricing" convention.
//
//   Cashflow:<pack>:schema:<column>     written ONCE per pack at registration
//   Cashflow:<pack>:values:<column>     written per tick, PerFlow only
//   Scope:<scope>:cashflowagg:<column>  written per tick
//
// Splitting schema from values is the whole point: per-flow metadata never
// changes between ticks, so re-sending it would push identical bytes forever.

inline std::string schemaKey(int64_t packId, const char* column) {
    return "Cashflow:" + std::to_string(packId) + ":schema:" + column;
}
inline std::string valuesKey(int64_t packId, const char* column) {
    return "Cashflow:" + std::to_string(packId) + ":values:" + column;
}
inline std::string aggregateKey(int64_t scopeId, const char* column) {
    return "Scope:" + std::to_string(scopeId) + ":cashflowagg:" + column;
}

//! Column names, in one place so a producer and a consumer cannot disagree by
//! a typo that only shows up as a missing column at runtime.
namespace col {
inline constexpr const char* kFlowId        = "flowId";
inline constexpr const char* kTradeId       = "tradeId";
inline constexpr const char* kLegOrdinal    = "legOrdinal";
inline constexpr const char* kSequenceNo    = "sequenceNo";
inline constexpr const char* kPayDate       = "payDateSerial";
inline constexpr const char* kFlowTypeIdx   = "flowTypeIdx";
inline constexpr const char* kCurrencyIdx   = "currencyIdx";
inline constexpr const char* kFlowTypeDict  = "flowTypeDict";
inline constexpr const char* kCurrencyDict  = "currencyDict";
inline constexpr const char* kBackend       = "backend";

inline constexpr const char* kAmount        = "amount";
inline constexpr const char* kPresentValue  = "presentValue";
inline constexpr const char* kPvBase        = "presentValueBase";

inline constexpr const char* kAggFlowType   = "flowType";
inline constexpr const char* kAggCurrency   = "currency";
inline constexpr const char* kInflowAmount  = "inflowAmount";
inline constexpr const char* kOutflowAmount = "outflowAmount";
inline constexpr const char* kInflowCount   = "inflowCount";
inline constexpr const char* kOutflowCount  = "outflowCount";
} // namespace col

//! Aggregates, encoded column-wise. Returns (key-suffix, payload) pairs so the
//! caller only has to prefix them; keeps this header free of any client type.
inline std::vector<std::pair<const char*, std::vector<char>>>
encodeAggregates(const std::vector<CashflowAggregate>& aggs) {
    const size_t n = aggs.size();
    std::vector<int32_t> payDate(n);
    std::vector<int64_t> inCount(n), outCount(n);
    std::vector<double>  inAmt(n), outAmt(n), pv(n), pvb(n);
    std::vector<std::string> flowType(n), currency(n);
    for (size_t i = 0; i < n; ++i) {
        payDate[i]  = aggs[i].payDateSerial;
        inAmt[i]    = aggs[i].inflowAmount;
        outAmt[i]   = aggs[i].outflowAmount;
        pv[i]       = aggs[i].presentValue;
        pvb[i]      = aggs[i].presentValueBase;
        inCount[i]  = aggs[i].inflowCount;
        outCount[i] = aggs[i].outflowCount;
        flowType[i] = aggs[i].flowType;
        currency[i] = aggs[i].currency;
    }
    return {
        {col::kPayDate,       encodeColumn(payDate)},
        {col::kInflowAmount,  encodeColumn(inAmt)},
        {col::kOutflowAmount, encodeColumn(outAmt)},
        {col::kPresentValue,  encodeColumn(pv)},
        {col::kPvBase,        encodeColumn(pvb)},
        {col::kInflowCount,   encodeColumn(inCount)},
        {col::kOutflowCount,  encodeColumn(outCount)},
        {col::kAggFlowType,   encodeStringColumn(flowType)},
        {col::kAggCurrency,   encodeStringColumn(currency)},
    };
}

} // namespace wire
} // namespace aadc_liverisk

#endif // AADC_LIVERISK_CASHFLOW_WIRE_HPP
