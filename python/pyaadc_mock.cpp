/*
 * Python bindings for AADCMockPricingWorker
 *
 * Wraps the AADC Mock Pricing Worker using pybind11, exposing the full
 * public API with snake_case naming convention.
 *
 * Returns numpy arrays for all bulk vector interfaces:
 * - double vectors → np.ndarray[float64]
 * - ID vectors → typed numpy subclasses (TradeIdArray, ScopeIdArray, etc.)
 *   that carry type info while supporting all numpy operations.
 */

// NG port: skip icomplexNG.h. Its inline operator== composes two iboolNG with
// `&&`, which needs iboolNG::operator bool — deliberately deleted unless
// AADCNG_ALLOW_TO_PASSIVE_BOOL is set. The bindings do not use complex<idouble>,
// so suppress the header by pre-defining its include guard. The ORE bindings
// carry the identical workaround.
#define AADCNG_ICOMPLEX_NG_H

#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <pybind11/numpy.h>
#include <pybind11/eval.h>

#include "AADCMockPricingWorker.hpp"
#include "MockConfig.hpp"
#include "../core/ResultStorage.hpp"

#ifdef BUILD_HAZELCAST
#include "../core/HazelcastResultStorage.hpp"
#endif

namespace py = pybind11;
using namespace aadc_liverisk;
using namespace aadc_liverisk::mock;

// ═══════════════════════════════════════════════════════════════════════════
// Numpy conversion helpers
// ═══════════════════════════════════════════════════════════════════════════

static py::array_t<double> to_numpy(const std::vector<double>& v) {
    py::array_t<double> arr(static_cast<py::ssize_t>(v.size()));
    std::memcpy(arr.mutable_data(), v.data(), v.size() * sizeof(double));
    return arr;
}

static std::vector<double> from_numpy_double(py::array_t<double> arr) {
    auto buf = arr.request();
    auto* ptr = static_cast<double*>(buf.ptr);
    return std::vector<double>(ptr, ptr + buf.size);
}

// Build a raw int64 numpy array from a vector of strong ID types
template<typename IdT>
static py::array_t<int64_t> ids_to_raw_numpy(const std::vector<IdT>& v) {
    py::array_t<int64_t> arr(static_cast<py::ssize_t>(v.size()));
    auto* ptr = arr.mutable_data();
    for (size_t i = 0; i < v.size(); ++i)
        ptr[i] = v[i].value;
    return arr;
}

// Build a typed numpy array (subclass via .view()) from a vector of strong ID types
template<typename IdT>
static py::object ids_to_numpy(const std::vector<IdT>& v, const py::object& array_cls) {
    return py::object(ids_to_raw_numpy(v)).attr("view")(array_cls);
}

template<typename IdT>
static std::vector<IdT> ids_from_numpy(py::array_t<int64_t> arr) {
    auto buf = arr.request();
    auto* ptr = static_cast<int64_t*>(buf.ptr);
    std::vector<IdT> result;
    result.reserve(static_cast<size_t>(buf.size));
    for (py::ssize_t i = 0; i < buf.size; ++i)
        result.emplace_back(IdT(ptr[i]));
    return result;
}

// Helper to create a numpy ndarray subclass via Python exec
static py::object make_id_array_class(py::module_& m, const char* name, const char* doc) {
    py::dict ns;
    std::string code = std::string(
        "import numpy as np\n"
        "class ") + name + "(np.ndarray):\n"
        "    \"\"\"" + doc + "\"\"\"\n"
        "    def __new__(cls, data=None):\n"
        "        if data is None:\n"
        "            return np.array([], dtype=np.int64).view(cls)\n"
        "        return np.asarray(data, dtype=np.int64).view(cls)\n"
        "    def __array_finalize__(self, obj): pass\n"
        "    def __repr__(self):\n"
        "        return '" + name + "(' + np.array(self).__repr__() + ')'\n";
    py::exec(code.c_str(), ns);
    auto cls = ns[name];
    m.attr(name) = cls;
    return cls;
}

PYBIND11_MODULE(aadc_valuation_worker, m) {
    m.doc() = "AADC Mock Pricing Worker Python bindings";

    // ═══════════════════════════════════════════════════════════════════
    // Strong ID types (scalar)
    // ═══════════════════════════════════════════════════════════════════

    py::class_<TradeId>(m, "TradeId", py::module_local())
        .def(py::init<int64_t>())
        .def(py::init<>())
        .def_readwrite("value", &TradeId::value)
        .def("__repr__", [](const TradeId& id) {
            return "TradeId(" + std::to_string(id.value) + ")";
        })
        .def("__eq__", &TradeId::operator==)
        .def("__ne__", &TradeId::operator!=)
        .def("__lt__", &TradeId::operator<)
        .def("__hash__", [](const TradeId& id) { return std::hash<int64_t>{}(id.value); });

    py::class_<ScopeId>(m, "ScopeId", py::module_local())
        .def(py::init<int64_t>())
        .def(py::init<>())
        .def_readwrite("value", &ScopeId::value)
        .def("__repr__", [](const ScopeId& id) {
            return "ScopeId(" + std::to_string(id.value) + ")";
        })
        .def("__eq__", &ScopeId::operator==)
        .def("__ne__", &ScopeId::operator!=)
        .def("__lt__", &ScopeId::operator<)
        .def("__hash__", [](const ScopeId& id) { return std::hash<int64_t>{}(id.value); });

    py::class_<MarketInputId>(m, "MarketInputId", py::module_local())
        .def(py::init<int64_t>())
        .def(py::init<>())
        .def_readwrite("value", &MarketInputId::value)
        .def("__repr__", [](const MarketInputId& id) {
            return "MarketInputId(" + std::to_string(id.value) + ")";
        })
        .def("__eq__", &MarketInputId::operator==)
        .def("__ne__", &MarketInputId::operator!=)
        .def("__lt__", &MarketInputId::operator<)
        .def("__hash__", [](const MarketInputId& id) { return std::hash<int64_t>{}(id.value); });

    py::class_<SensitivityId>(m, "SensitivityId", py::module_local())
        .def(py::init<int64_t>())
        .def(py::init<>())
        .def_readwrite("value", &SensitivityId::value)
        .def("__repr__", [](const SensitivityId& id) {
            return "SensitivityId(" + std::to_string(id.value) + ")";
        })
        .def("__eq__", &SensitivityId::operator==)
        .def("__ne__", &SensitivityId::operator!=)
        .def("__lt__", &SensitivityId::operator<)
        .def("__hash__", [](const SensitivityId& id) { return std::hash<int64_t>{}(id.value); });

    py::class_<BucketId>(m, "BucketId", py::module_local())
        .def(py::init<int64_t>())
        .def(py::init<>())
        .def_readwrite("value", &BucketId::value)
        .def("__repr__", [](const BucketId& id) {
            return "BucketId(" + std::to_string(id.value) + ")";
        })
        .def("__eq__", &BucketId::operator==)
        .def("__ne__", &BucketId::operator!=)
        .def("__lt__", &BucketId::operator<)
        .def("__hash__", [](const BucketId& id) { return std::hash<int64_t>{}(id.value); });

    // ═══════════════════════════════════════════════════════════════════
    // Typed ID array classes (numpy ndarray subclasses)
    // ═══════════════════════════════════════════════════════════════════

    auto FlowIdArray = make_id_array_class(m, "FlowIdArray",
        "Numpy array of FlowId values (int64).");
    auto TradeIdArray = make_id_array_class(m, "TradeIdArray",
        "Numpy array of TradeId values (int64).");
    auto ScopeIdArray = make_id_array_class(m, "ScopeIdArray",
        "Numpy array of ScopeId values (int64).");
    auto MarketInputIdArray = make_id_array_class(m, "MarketInputIdArray",
        "Numpy array of MarketInputId values (int64).");
    auto SensitivityIdArray = make_id_array_class(m, "SensitivityIdArray",
        "Numpy array of SensitivityId values (int64).");
    auto BucketIdArray = make_id_array_class(m, "BucketIdArray",
        "Numpy array of BucketId values (int64).");

    // ═══════════════════════════════════════════════════════════════════
    // Enums
    // ═══════════════════════════════════════════════════════════════════

    py::enum_<PnlBaselineKind>(m, "PnlBaselineKind", py::module_local())
        .value("START_OF_DAY", PnlBaselineKind::StartOfDay)
        .value("MONTH_END",    PnlBaselineKind::MonthEnd)
        .value("YEAR_END",     PnlBaselineKind::YearEnd);

    py::class_<PnlAggregate>(m, "PnlAggregate", py::module_local())
        .def_readonly("current",       &PnlAggregate::current)
        .def_readonly("daily_pnl",     &PnlAggregate::dailyPnl)
        .def_readonly("mtd_pnl",       &PnlAggregate::mtdPnl)
        .def_readonly("ytd_pnl",       &PnlAggregate::ytdPnl)
        .def_readonly("new_trade_pnl", &PnlAggregate::newTradePnl)
        .def_readonly("inception_pnl", &PnlAggregate::inceptionPnl)
        .def_readonly("trades_missing_baseline", &PnlAggregate::tradesMissingBaseline)
        .def("__repr__", [](const PnlAggregate& a) {
            return "<PnlAggregate current=" + std::to_string(a.current) +
                   " daily=" + std::to_string(a.dailyPnl) +
                   " new=" + std::to_string(a.newTradePnl) +
                   " missing=" + std::to_string(a.tradesMissingBaseline) + ">";
        });

    py::enum_<MarketInputType>(m, "MarketInputType", py::module_local())
        .value("DiscountFactor", MarketInputType::DiscountFactor)
        .value("Quote", MarketInputType::Quote)
        .value("Fixing", MarketInputType::Fixing);

    // ═══════════════════════════════════════════════════════════════════
    // CalculateOptions
    // ═══════════════════════════════════════════════════════════════════

    py::enum_<FlowAmountField>(m, "FlowAmountField", py::module_local())
        .value("AMOUNT",             FlowAmountField::Amount)
        .value("PRESENT_VALUE",      FlowAmountField::PresentValue)
        .value("PRESENT_VALUE_BASE", FlowAmountField::PresentValueBase);

    //! Scope level is the fast path; PER_FLOW is on-demand drill-down.
    py::enum_<CashflowDetail>(m, "CashflowDetail", py::module_local())
        .value("NONE",       CashflowDetail::None)
        .value("SCOPE_ONLY", CashflowDetail::ScopeOnly)
        .value("PER_FLOW",   CashflowDetail::PerFlow);

    // The set_cashflow_fields() mask. Exported because it was int-only before,
    // so callers had to hardcode 1/2/4 against a C++ header they do not have.
    // Masking off PRESENT_VALUE_BASE stops the report reconciling to the NPV --
    // get_cashflow_aggregates()["PartialCoverage"] reports that.
    m.attr("FLOW_FIELD_AMOUNT")             = int(FlowFieldAmount);
    m.attr("FLOW_FIELD_PRESENT_VALUE")      = int(FlowFieldPresentValue);
    m.attr("FLOW_FIELD_PRESENT_VALUE_BASE") = int(FlowFieldPresentValueBase);
    m.attr("FLOW_FIELDS_DEFAULT")           = int(FlowFieldsDefault);

    py::class_<CalculateOptions>(m, "CalculateOptions", py::module_local())
        .def(py::init<>())
        .def_readwrite("compute_risk", &CalculateOptions::computeRisk)
        .def_readwrite("trade_level_risk", &CalculateOptions::tradeLevelRisk)
        .def_readwrite("trade_level", &CalculateOptions::tradeLevel)
        .def_readwrite("store_sensitivities", &CalculateOptions::storeSensitivities)
        .def_readwrite("compute_pnl", &CalculateOptions::computePnl)
        .def_readwrite("store_pnl", &CalculateOptions::storePnl)
        .def_readwrite("calculation_id", &CalculateOptions::calculationId)
        .def_readwrite("cashflow_detail", &CalculateOptions::cashflowDetail)
        .def_readwrite("store_cashflows", &CalculateOptions::storeCashflows)
        .def_property("scope_ids",
            [ScopeIdArray](const CalculateOptions& o) {
                return ids_to_numpy<ScopeId>(o.scopeIds, ScopeIdArray);
            },
            [](CalculateOptions& o, py::object val) {
                if (py::isinstance<py::array>(val)) {
                    o.scopeIds = ids_from_numpy<ScopeId>(val.cast<py::array_t<int64_t>>());
                } else {
                    o.scopeIds = val.cast<std::vector<ScopeId>>();
                }
            });

    // ═══════════════════════════════════════════════════════════════════
    // MockConfig
    // ═══════════════════════════════════════════════════════════════════

    py::class_<MockConfig, std::shared_ptr<MockConfig>>(m, "MockConfig")
        .def(py::init<>())
        .def("build", &MockConfig::build)
        .def("is_built", &MockConfig::isBuilt);

    // ═══════════════════════════════════════════════════════════════════
    // AADCMockPricingWorker
    // ═══════════════════════════════════════════════════════════════════

    using Worker = AADCMockPricingWorker;

    py::class_<Worker>(m, "AADCMockValuationWorker")
        .def(py::init<const std::shared_ptr<MockConfig>&>())

        // Scope management
        .def("register_aggregation_scope", &Worker::registerAggregationScope)
        .def("get_scope_id", &Worker::getScopeId)
        .def("get_all_scope_ids", [ScopeIdArray](const Worker& w) {
            return ids_to_numpy<ScopeId>(w.getAllScopeIds(), ScopeIdArray);
        })
        .def("get_default_scope_id", &Worker::getDefaultScopeId)

        // Trade management
        .def("add_trades", [TradeIdArray](Worker& w, const std::string& data, py::object scope_ids) {
            std::vector<ScopeId> sids;
            if (!scope_ids.is_none()) {
                if (py::isinstance<py::array>(scope_ids))
                    sids = ids_from_numpy<ScopeId>(scope_ids.cast<py::array_t<int64_t>>());
                else
                    sids = scope_ids.cast<std::vector<ScopeId>>();
            }
            return ids_to_numpy<TradeId>(w.addTrades(data, sids), TradeIdArray);
        }, py::arg("trades_data"), py::arg("scope_ids") = py::none())

        .def("add_trades_with_ids", [TradeIdArray](Worker& w, const std::string& data,
                                        py::array_t<int64_t> trade_ids,
                                        py::object scope_ids) {
            auto tids = ids_from_numpy<TradeId>(trade_ids);
            std::vector<ScopeId> sids;
            if (!scope_ids.is_none()) {
                if (py::isinstance<py::array>(scope_ids))
                    sids = ids_from_numpy<ScopeId>(scope_ids.cast<py::array_t<int64_t>>());
                else
                    sids = scope_ids.cast<std::vector<ScopeId>>();
            }
            return ids_to_numpy<TradeId>(w.addTradesWithIds(data, tids, sids), TradeIdArray);
        }, py::arg("trades_data"), py::arg("trade_ids"), py::arg("scope_ids") = py::none())

        .def("cancel_trades", [](Worker& w, py::array_t<int64_t> ids) {
            w.cancelTrades(ids_from_numpy<TradeId>(ids));
        })
        .def("restore_trades", [](Worker& w, py::array_t<int64_t> ids) {
            w.restoreTrades(ids_from_numpy<TradeId>(ids));
        })
        .def("set_trade_weight", &Worker::setTradeWeight)
        .def("get_active_trade_ids", [TradeIdArray](const Worker& w) {
            return ids_to_numpy<TradeId>(w.getActiveTradeIds(), TradeIdArray);
        })
        .def("get_all_trade_ids", [TradeIdArray](const Worker& w) {
            return ids_to_numpy<TradeId>(w.getAllTradeIds(), TradeIdArray);
        })
        .def("get_trade_string_id", &Worker::getTradeStringId)
        .def("get_trade_id", &Worker::getTradeId)
        .def("is_trade_cancelled", &Worker::isTradeCancelled)

        // Trade-Scope
        .def("get_trades_in_scope", [TradeIdArray](const Worker& w, ScopeId sid) {
            return ids_to_numpy<TradeId>(w.getTradesInScope(sid), TradeIdArray);
        })
        .def("get_scopes_for_trade", [ScopeIdArray](const Worker& w, TradeId tid) {
            return ids_to_numpy<ScopeId>(w.getScopesForTrade(tid), ScopeIdArray);
        })

        // Market data
        .def("set_market_data", [](Worker& w, py::array_t<double> vals) {
            w.setMarketData(from_numpy_double(vals));
        })
        .def("update_market_data", [](Worker& w, py::array_t<int64_t> ids, py::array_t<double> vals) {
            w.updateMarketData(ids_from_numpy<MarketInputId>(ids), from_numpy_double(vals));
        })
        .def("get_market_data", [](const Worker& w) {
            return to_numpy(w.getMarketData());
        })
        .def("get_market_input_count", &Worker::getMarketInputCount)
        .def("get_market_input_ids", [MarketInputIdArray](const Worker& w) {
            return ids_to_numpy<MarketInputId>(w.getMarketInputIds(), MarketInputIdArray);
        })
        .def("get_market_input_name", &Worker::getMarketInputName)
        .def("get_market_input_id", &Worker::getMarketInputId)

        // Sensitivity registration
        .def("register_sensitivity", &Worker::registerSensitivity)
        .def("register_sensitivity_with_id", &Worker::registerSensitivityWithId)
        .def("set_allow_unregistered_sensitivities", &Worker::setAllowUnregisteredSensitivities)
        .def("register_bucket", &Worker::registerBucket)
        .def("register_bucket_with_id", &Worker::registerBucketWithId)
        .def("map_sensitivity_to_bucket",
             static_cast<void (Worker::*)(SensitivityId, BucketId)>(&Worker::mapSensitivityToBucket))
        .def("map_sensitivity_to_bucket_by_name",
             static_cast<void (Worker::*)(const std::string&, const std::string&)>(&Worker::mapSensitivityToBucket))

        // Sensitivity queries
        .def("get_sensitivity_id", &Worker::getSensitivityId)
        .def("get_sensitivity_name", &Worker::getSensitivityName)
        .def("get_bucket_name", &Worker::getBucketName)
        .def("sensitivity_count", &Worker::sensitivityCount)
        .def("bucket_count", &Worker::bucketCount)
        .def("get_all_sensitivity_ids", [SensitivityIdArray](const Worker& w) {
            return ids_to_numpy<SensitivityId>(w.getAllSensitivityIds(), SensitivityIdArray);
        })
        .def("get_all_bucket_ids", [BucketIdArray](const Worker& w) {
            return ids_to_numpy<BucketId>(w.getAllBucketIds(), BucketIdArray);
        })
        .def("get_sensitivity_market_input_id", &Worker::getSensitivityMarketInputId)
        .def("get_buckets_for_sensitivity", [BucketIdArray](const Worker& w, SensitivityId sid) {
            return ids_to_numpy<BucketId>(w.getBucketsForSensitivity(sid), BucketIdArray);
        })
        .def("get_sensitivities_in_bucket", [SensitivityIdArray](const Worker& w, BucketId bid) {
            return ids_to_numpy<SensitivityId>(w.getSensitivitiesInBucket(bid), SensitivityIdArray);
        })

        // Calculate
        .def("calculate", &Worker::calculate,
             py::arg("options") = CalculateOptions{})
        // Threads for the reverse passes. 1 (serial) unless set; 0 = hardware.
        .def("set_risk_thread_count", &Worker::setRiskThreadCount, py::arg("n"))
        .def("get_risk_thread_count", &Worker::riskThreadCount)

        // Incremental recording: trades per kernel. 1 (record every call) unless
        // set. Above 1, add_trades returns ids only on the call that closes a
        // batch; calculate() flushes, so no trade is ever priced-around.
        // Seal-and-compile: a FULL batch gets compiled kernels installed; a
        // partial tail stays interpreted.
        .def("set_compile_sealed_kernels", &Worker::setCompileSealedKernels, py::arg("enable"))
        .def("compile_sealed_kernels", &Worker::compileSealedKernels)
        .def("set_pnl_baselines",
             [](Worker& w, PnlBaselineKind kind, py::array_t<int64_t> ids,
                py::array_t<double> pv) {
                 auto i = ids.template unchecked<1>();
                 auto v = pv.template unchecked<1>();
                 std::vector<TradeId> t; t.reserve(i.shape(0));
                 for (py::ssize_t k = 0; k < i.shape(0); ++k) t.emplace_back(i(k));
                 std::vector<double> b(v.data(0), v.data(0) + v.shape(0));
                 w.setPnlBaselines(kind, t, b);
             }, py::arg("kind"), py::arg("trade_ids"), py::arg("pv_base"),
             "Supply reference marks (base ccy). Never re-priced.")
        .def("set_capture_pnl_inception", &Worker::setCapturePnlInception, py::arg("enable"),
             "Capture each new trade's NPV at add time as its reference mark. On by default.")
        .def("capture_pnl_inception", &Worker::capturePnlInception)
        .def("get_pnl_reference_mark", &Worker::getPnlReferenceMark, py::arg("trade_id"),
             "The mark a trade's P&L is measured from: SOD baseline, else inception.")
        .def("clear_pnl_baselines", &Worker::clearPnlBaselines, py::arg("kind"))
        .def("pnl_baseline_count", &Worker::pnlBaselineCount, py::arg("kind"))
        .def("get_pnl_aggregate", &Worker::getPnlAggregate, py::arg("scope_id"),
             py::return_value_policy::copy)
        .def("get_pnl_aggregates", [](const Worker& w) {
                 py::list out;
                 const auto& ids = w.getPnlScopeIds();
                 auto aggs = w.getPnlAggregates();
                 for (size_t i = 0; i < ids.size() && i < aggs.size(); ++i) {
                     py::dict d;
                     d["scope_id"]  = ids[i].value;
                     d["current"]   = aggs[i].current;
                     d["daily_pnl"] = aggs[i].dailyPnl;
                     d["mtd_pnl"]   = aggs[i].mtdPnl;
                     d["ytd_pnl"]   = aggs[i].ytdPnl;
                     d["new_trade_pnl"] = aggs[i].newTradePnl;
                     d["inception_pnl"] = aggs[i].inceptionPnl;
                     d["trades_missing_baseline"] = aggs[i].tradesMissingBaseline;
                     out.append(d);
                 }
                 return out;
             }, "One dict per scope -- feed straight to pandas.DataFrame.")
        .def("set_compile_backend", &Worker::setCompileBackend, py::arg("backend"))
        .def("compile_backend", &Worker::compileBackend)
        .def("compiled_kernel_count", &Worker::compiledKernelCount)
        .def("compiled_forward_segments", &Worker::compiledForwardSegments)
        .def("compiled_reverse_segments", &Worker::compiledReverseSegments)
        .def("set_verbose", &Worker::setVerbose, py::arg("enable"))

        .def("set_trade_batch_size", &Worker::setTradeBatchSize, py::arg("n"))
        .def("get_trade_batch_size", &Worker::tradeBatchSize)
        .def("pending_trade_count", &Worker::pendingTradeCount)
        // THE ESCAPE HATCH for commit-on-success: an unrecordable batch is
        // retained and retried by every flush, and calculate() flushes -- so
        // without this a Python caller that hits one has no way out short of
        // rebuilding the worker.
        .def("discard_pending_trades", &Worker::discardPendingTrades)
        .def("flush_pending_trades", [TradeIdArray](Worker& w) {
            return ids_to_numpy<TradeId>(w.flushPendingTrades(), TradeIdArray);
        })
        .def("kernel_count", [](const Worker& w) { return w.getKernels().size(); })

        // Price results
        .def("get_price", &Worker::getPrice)
        .def("get_prices", [](const Worker& w) {
            return to_numpy(w.getPrices());
        })
        .def("get_prices_for", [](const Worker& w, py::array_t<int64_t> ids) {
            return to_numpy(w.getPrices(ids_from_numpy<TradeId>(ids)));
        })
        .def("get_price_by_scope", &Worker::getPriceByScope)
        .def("get_prices_by_scope", [](const Worker& w) {
            return to_numpy(w.getPricesByScope());
        })

        // ═══════════════════════════════════════════════════════════════
        // Cashflows
        // Scope level is the FAST PATH; per-flow accessors need PER_FLOW
        // and raise otherwise, rather than hand back stale data.
        // ═══════════════════════════════════════════════════════════════
        //! RECORD-TIME switch: flow outputs are baked into the tape at
        //! stopRecording(), so this must be set BEFORE add_trades().
        .def("set_record_cashflows", [](Worker& w, bool on) {
            auto o = w.kernelRecorder().options();
            o.recordCashflows = on;
            w.kernelRecorder().setOptions(o);
        }, py::arg("enable"))
        .def("set_include_past_cashflows", [](Worker& w, bool on) {
            auto o = w.kernelRecorder().options();
            o.includePastCashflows = on;
            w.kernelRecorder().setOptions(o);
        }, py::arg("enable"))
        .def("set_cashflow_fields", [](Worker& w, int mask) {
            auto o = w.kernelRecorder().options();
            o.cashflowFields = static_cast<uint8_t>(mask);
            w.kernelRecorder().setOptions(o);
        }, py::arg("field_mask"))
        .def("cashflow_count", &Worker::cashflowCount)
        .def("get_all_flow_ids", [FlowIdArray](const Worker& w) {
            return ids_to_numpy<FlowId>(w.getAllFlowIds(), FlowIdArray);
        })
        .def("get_flows_for_trade", [FlowIdArray](const Worker& w, TradeId t) {
            return ids_to_numpy<FlowId>(w.getFlowsForTrade(t), FlowIdArray);
        }, py::arg("trade_id"))
        .def("get_flows_for_scope", [FlowIdArray](const Worker& w, ScopeId s) {
            return ids_to_numpy<FlowId>(w.getFlowsForScope(s), FlowIdArray);
        }, py::arg("scope_id"))
        .def("get_flow_values", [](const Worker& w, FlowAmountField f) {
            return to_numpy(w.getFlowValues(f));
        }, py::arg("field") = FlowAmountField::PresentValueBase)
        .def("get_cashflow_pv_base_by_scope", &Worker::getCashflowPvBaseByScope,
             py::arg("scope_id"))
        .def("get_flow_values_for", [](const Worker& w, py::array_t<int64_t> ids,
                                       FlowAmountField f) {
            return to_numpy(w.getFlowValues(ids_from_numpy<FlowId>(ids), f));
        }, py::arg("flow_ids"), py::arg("field") = FlowAmountField::PresentValueBase)
        //! DIAGNOSTIC ONLY. Rebuilds Python strings for every row on every call,
        //! for bytes that never change between ticks. In a loop use
        //! get_cashflow_schema() once + get_cashflow_values() per tick.
        .def("get_cashflow_table", [FlowIdArray](const Worker& w) {
            const auto& reg = w.cashflowRegistry();
            auto ids = w.getAllFlowIds();
            const size_t n = ids.size();
            std::vector<int64_t> leg(n), seq(n), payd(n);
            std::vector<double> amt(n), pv(n), pvb(n);
            py::list trade, ftype, ccy;
            for (size_t i = 0; i < n; ++i) {
                const auto& mt = reg.getFlowMeta(ids[i]);
                leg[i]=mt.legOrdinal; seq[i]=mt.sequenceNo; payd[i]=mt.payDateSerial;
                amt[i]=w.getFlowValue(ids[i], FlowAmountField::Amount);
                pv[i] =w.getFlowValue(ids[i], FlowAmountField::PresentValue);
                pvb[i]=w.getFlowValue(ids[i], FlowAmountField::PresentValueBase);
                trade.append(w.getTradeStringId(mt.tradeId));
                ftype.append(reg.flowTypeName(mt.flowTypeIdx));
                ccy.append(reg.currencyName(mt.currencyIdx));
            }
            py::dict d;
            d["FlowId"]=ids_to_numpy<FlowId>(ids, FlowIdArray);
            d["TradeId"]=trade; d["FlowType"]=ftype; d["Currency"]=ccy;
            d["LegOrdinal"]=py::array_t<int64_t>(leg.size(), leg.data());
            d["SequenceNo"]=py::array_t<int64_t>(seq.size(), seq.data());
            d["PayDateSerial"]=py::array_t<int64_t>(payd.size(), payd.data());
            d["Amount"]=to_numpy(amt);
            d["PresentValue"]=to_numpy(pv);
            d["PresentValueBase"]=to_numpy(pvb);
            return d;
        })
        .def("get_cashflow_backend_id", [](const Worker& w) {
            return w.cashflowCapabilities().backendId;
        })
        //! Active->passive conversions across every recorded kernel.
        //!
        //! Exposed because the two things it detects are SILENT. A frozen flow
        //! amount still reconciles to NPV at t0 and only drifts on later ticks;
        //! a frozen branch replays the recorded path even when a bumped market
        //! should take the other one, so sensitivities are wrong while every
        //! value still looks plausible. Neither raises.
        //!
        //! RECORD-TIME property: read once after add_trades(), not per tick.
        .def("passive_conversion_count", [](const Worker& w) {
            return w.passiveConversionCount();
        })
        //! WHERE they are: file:line:col, kind, count. Empty when clean.
        //! The count says something is wrong; this says what to fix.
        .def("passive_conversion_locations", [](const Worker& w) {
            return w.passiveConversionLocations();
        })
        //! Static per-flow metadata. Call ONCE - it never changes between ticks,
        //! which is exactly why it is split from get_cashflow_values().
        .def("get_cashflow_schema", [FlowIdArray](const Worker& w) {
            const auto& reg = w.cashflowRegistry();
            auto ids = w.getAllFlowIds();
            const size_t n = ids.size();
            std::vector<int64_t> leg(n), seq(n), payd(n);
            py::list trade, ftype, ccy;
            for (size_t i = 0; i < n; ++i) {
                const auto& mt = reg.getFlowMeta(ids[i]);
                leg[i] = mt.legOrdinal; seq[i] = mt.sequenceNo; payd[i] = mt.payDateSerial;
                trade.append(w.getTradeStringId(mt.tradeId));
                ftype.append(reg.flowTypeName(mt.flowTypeIdx));
                ccy.append(reg.currencyName(mt.currencyIdx));
            }
            py::dict d;
            d["FlowId"]     = ids_to_numpy<FlowId>(ids, FlowIdArray);
            d["TradeId"]    = trade;
            d["LegOrdinal"] = py::array_t<int64_t>(leg.size(), leg.data());
            d["SequenceNo"] = py::array_t<int64_t>(seq.size(), seq.data());
            d["PayDateSerial"] = py::array_t<int64_t>(payd.size(), payd.data());
            d["FlowType"]   = ftype;
            d["Currency"]   = ccy;
            return d;
        })
        //! Per-tick numeric read: float64 only, no Python string allocation.
        .def("get_cashflow_values", [](const Worker& w) {
            py::dict d;
            d["Amount"]           = to_numpy(w.getFlowValues(FlowAmountField::Amount));
            d["PresentValue"]     = to_numpy(w.getFlowValues(FlowAmountField::PresentValue));
            d["PresentValueBase"] = to_numpy(w.getFlowValues(FlowAmountField::PresentValueBase));
            return d;
        })
        .def("get_cashflow_aggregates", [](const Worker& w, bool by_scope,
                                           bool by_flow_type, bool by_currency,
                                           bool by_pay_date) {
            CashflowAggregationSpec spec;
            spec.byScope = by_scope; spec.byFlowType = by_flow_type;
            spec.byCurrency = by_currency; spec.byPayDate = by_pay_date;
            auto a = w.getCashflowAggregates(spec);
            const size_t n = a.size();
            std::vector<int64_t> sid(n), payd(n), cin(n), cout_(n); std::vector<int64_t> partial(n);
            std::vector<double> ain(n), aout(n), pv(n), pvb(n);
            py::list scope, ftype, ccy;
            for (size_t i = 0; i < n; ++i) {
                sid[i]=a[i].scopeId.value; payd[i]=a[i].payDateSerial;
                ain[i]=a[i].inflowAmount;  aout[i]=a[i].outflowAmount;
                pv[i]=a[i].presentValue;   pvb[i]=a[i].presentValueBase;
                cin[i]=a[i].inflowCount;   cout_[i]=a[i].outflowCount;
                partial[i]=a[i].partialCoverage ? 1 : 0;
                scope.append(a[i].scopeId.value >= 0
                                 ? w.getScopeStringId(a[i].scopeId) : std::string());
                ftype.append(a[i].flowType); ccy.append(a[i].currency);
            }
            py::dict d;
            d["ScopeId"]=py::array_t<int64_t>(sid.size(), sid.data());
            d["Scope"]=scope; d["FlowType"]=ftype; d["Currency"]=ccy;
            d["PayDateSerial"]=py::array_t<int64_t>(payd.size(), payd.data());
            // GROSS on cash (split at the flow), NET on value.
            d["InflowAmount"]=to_numpy(ain);   d["OutflowAmount"]=to_numpy(aout);
            d["PresentValue"]=to_numpy(pv);    d["PresentValueBase"]=to_numpy(pvb);
            d["InflowCount"]=py::array_t<int64_t>(cin.size(), cin.data());
            d["OutflowCount"]=py::array_t<int64_t>(cout_.size(), cout_.data());
            // TRUE when this report's flow set is not GUARANTEED to match what
            // the NPV contains, so sum(PresentValueBase) need not equal the NPV.
            // Conservative: derived from configuration, so it means "may not
            // reconcile", never "does not". Without it, an expected mismatch is
            // indistinguishable from a bug -- on a mock swap that started in the
            // past, the default options give flows 89,415 against an NPV of
            // 289,415 and said nothing.
            d["PartialCoverage"]=py::array_t<int64_t>(partial.size(), partial.data());
            return d;
        }, py::arg("by_scope")=true, py::arg("by_flow_type")=true,
           py::arg("by_currency")=true, py::arg("by_pay_date")=true)

        // Scope-level risk
        .def("get_sensitivity_ids_for_scope", [SensitivityIdArray](const Worker& w, ScopeId sid) {
            return ids_to_numpy<SensitivityId>(w.getSensitivityIdsForScope(sid), SensitivityIdArray);
        })
        .def("get_scope_sensitivity_values", [](const Worker& w, ScopeId sid) {
            return to_numpy(w.getScopeSensitivityValues(sid));
        })
        .def("get_scope_bucket_ids", [BucketIdArray](const Worker& w, ScopeId sid) {
            return ids_to_numpy<BucketId>(w.getScopeBucketIds(sid), BucketIdArray);
        })
        .def("get_scope_bucket_values", [](const Worker& w, ScopeId sid) {
            return to_numpy(w.getScopeBucketValues(sid));
        })

        // Trade-level risk
        .def("get_sensitivity_ids_for_trade", [SensitivityIdArray](const Worker& w, TradeId tid) {
            return ids_to_numpy<SensitivityId>(w.getSensitivityIdsForTrade(tid), SensitivityIdArray);
        })
        .def("get_trade_sensitivity_values", [](const Worker& w, TradeId tid) {
            return to_numpy(w.getTradeSensitivityValues(tid));
        })
        .def("get_trade_bucket_ids", [BucketIdArray](const Worker& w, TradeId tid) {
            return ids_to_numpy<BucketId>(w.getTradeBucketIds(tid), BucketIdArray);
        })
        .def("get_trade_bucket_values", [](const Worker& w, TradeId tid) {
            return to_numpy(w.getTradeBucketValues(tid));
        })

        // Result storage
        .def("set_result_storage", &Worker::setResultStorage)
        .def("get_result_storage", &Worker::getResultStorage)
        .def("store_results", &Worker::storeResults)

        // Stats
        .def("total_trade_count", &Worker::totalTradeCount)
        .def("active_trade_count", &Worker::activeTradeCount)
        .def("num_kernels", &Worker::numKernels)
        .def("scope_count", &Worker::scopeCount);

    // ═══════════════════════════════════════════════════════════════════
    // ResultStorage (abstract base)
    // ═══════════════════════════════════════════════════════════════════

    py::class_<ResultStorage, std::shared_ptr<ResultStorage>>(m, "ResultStorage", py::module_local())
        .def("begin_store", &ResultStorage::beginStore)
        .def("end_store", &ResultStorage::endStore);

    // ═══════════════════════════════════════════════════════════════════
    // InMemoryResultStorage
    // ═══════════════════════════════════════════════════════════════════

    py::class_<InMemoryResultStorage, ResultStorage, std::shared_ptr<InMemoryResultStorage>>(m, "InMemoryResultStorage", py::module_local())
        //! Push counters. The schema must be pushed ONCE per pack and never per
        //! tick -- that is the regression the static/numeric split prevents.
        .def("schema_push_count",    &InMemoryResultStorage::schemaPushCount)
        .def("value_push_count",     &InMemoryResultStorage::valuePushCount)
        .def("aggregate_push_count", &InMemoryResultStorage::aggregatePushCount)
        .def(py::init<>())

        .def("get_calculation_id", &InMemoryResultStorage::getCalculationId)

        // Per-scope read-back
        .def("get_scope_npv", &InMemoryResultStorage::getScopeNpv)
        .def("get_scope_bucket_ids", [BucketIdArray](const InMemoryResultStorage& s, ScopeId sid) {
            return ids_to_numpy<BucketId>(s.getScopeBucketIds(sid), BucketIdArray);
        })
        .def("get_scope_bucket_values", [](const InMemoryResultStorage& s, ScopeId sid) {
            return to_numpy(s.getScopeBucketValues(sid));
        })
        .def("has_scope_sensitivities", &InMemoryResultStorage::hasScopeSensitivities)
        .def("get_scope_sensitivity_ids", [SensitivityIdArray](const InMemoryResultStorage& s, ScopeId sid) {
            return ids_to_numpy<SensitivityId>(s.getScopeSensitivityIds(sid), SensitivityIdArray);
        })
        .def("get_scope_sensitivity_values", [](const InMemoryResultStorage& s, ScopeId sid) {
            return to_numpy(s.getScopeSensitivityValues(sid));
        })

        // Per-pack trade group read-back
        .def("get_trade_pack_ids", [](const InMemoryResultStorage& s) {
            return py::array_t<int64_t>(py::cast(s.getTradePackIds()));
        })
        .def("get_trade_ids", [TradeIdArray](const InMemoryResultStorage& s, int64_t packId) {
            return ids_to_numpy<TradeId>(s.getTradeIds(packId), TradeIdArray);
        })
        .def("get_trade_npvs", [](const InMemoryResultStorage& s, int64_t packId) {
            return to_numpy(s.getTradeNpvs(packId));
        })
        .def("get_trade_bucket_ids", [BucketIdArray](const InMemoryResultStorage& s, int64_t packId) {
            return ids_to_numpy<BucketId>(s.getTradeBucketIds(packId), BucketIdArray);
        })
        .def("get_trade_bucketed_sensitivities", [](const InMemoryResultStorage& s, int64_t packId) {
            return to_numpy(s.getTradeBucketedSensitivities(packId));
        })
        .def("get_trade_bucketed_sensitivity_cols", &InMemoryResultStorage::getTradeBucketedSensitivityCols)
        .def("has_trade_sensitivities", &InMemoryResultStorage::hasTradeSensitivities)
        .def("get_trade_sensitivity_ids", [SensitivityIdArray](const InMemoryResultStorage& s, int64_t packId) {
            return ids_to_numpy<SensitivityId>(s.getTradeSensitivityIds(packId), SensitivityIdArray);
        })
        .def("get_trade_sensitivities", [](const InMemoryResultStorage& s, int64_t packId) {
            return to_numpy(s.getTradeSensitivities(packId));
        })

        // Trade pack registration mapping read-back
        .def("get_registered_pack_ids", [](const InMemoryResultStorage& s) {
            return py::array_t<int64_t>(py::cast(s.getRegisteredPackIds()));
        })
        .def("get_registered_pack_trade_ids", [TradeIdArray](const InMemoryResultStorage& s, int64_t packId) {
            return ids_to_numpy<TradeId>(s.getRegisteredPackTradeIds(packId), TradeIdArray);
        })
        .def("get_trade_pack_id", &InMemoryResultStorage::getTradePackId)
        .def("get_trade_index_in_pack", &InMemoryResultStorage::getTradeIndexInPack)

        // Query
        .def("get_stored_scope_ids", [ScopeIdArray](const InMemoryResultStorage& s) {
            return ids_to_numpy<ScopeId>(s.getStoredScopeIds(), ScopeIdArray);
        });

#ifdef BUILD_HAZELCAST
    // ═══════════════════════════════════════════════════════════════════
    // HazelcastResultStorage
    // ═══════════════════════════════════════════════════════════════════

    py::class_<HazelcastResultStorage::Config>(m, "HazelcastConfig", py::module_local())
        .def(py::init<>())
        .def_readwrite("cluster_name", &HazelcastResultStorage::Config::clusterName)
        .def_readwrite("address", &HazelcastResultStorage::Config::address)
        .def_readwrite("port", &HazelcastResultStorage::Config::port)
        .def_readwrite("map_name", &HazelcastResultStorage::Config::mapName);

    py::class_<HazelcastResultStorage, ResultStorage, std::shared_ptr<HazelcastResultStorage>>(m, "HazelcastResultStorage", py::module_local())
        .def(py::init<const HazelcastResultStorage::Config&>());
#endif
}
