"""
Tests for AADC Mock Pricing Worker Python bindings.

Mirrors the C++ test suite in mock/test_aadc_mock_pricing.cpp.
"""

import math
import numpy as np
import pytest
from aadc_valuation_worker import (
    AADCMockValuationWorker,
    MockConfig,
    CalculateOptions,
    TradeId,
    ScopeId,
    SensitivityId,
    BucketId,
    MarketInputId,
    TradeIdArray,
    ScopeIdArray,
    SensitivityIdArray,
    BucketIdArray,
    MarketInputIdArray,
)

# ═══════════════════════════════════════════════════════════════════════════
# Constants (matching C++ test)
# ═══════════════════════════════════════════════════════════════════════════

K_AS_OF = 45306        # 2024-01-15
K_1Y = K_AS_OF + 365   # 45671 = 14-Jan-2025
K_5Y = K_AS_OF + 5*365 # 47131 = 13-Jan-2029

K_RATE = 0.03
K_DF1Y = math.exp(-K_RATE * 1.0)
K_DF2Y = math.exp(-K_RATE * 2.0)
K_DF3Y = math.exp(-K_RATE * 3.0)
K_DF4Y = math.exp(-K_RATE * 4.0)
K_DF5Y = math.exp(-K_RATE * 5.0)
K_FX_EURUSD = 1.10


def swap_npv(notional, fixed_rate, df1, df2, df3, df4, df5):
    """Swap NPV: fixed leg - float leg."""
    fixed_leg = notional * fixed_rate * (df1 + df2 + df3 + df4 + df5)
    float_leg = notional * (1.0 - df5)
    return fixed_leg - float_leg


def make_worker():
    """Create a configured worker."""
    config = MockConfig()
    config.build()
    return AADCMockValuationWorker(config)


# ═══════════════════════════════════════════════════════════════════════════
# Array type tests
# ═══════════════════════════════════════════════════════════════════════════

def test_typed_arrays():
    """Verify that ID arrays carry correct type through operations."""
    worker = make_worker()
    desk_a = worker.register_aggregation_scope("DESK_A")

    trade_ids = worker.add_trades(
        "T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025",
        [desk_a],
    )
    assert isinstance(trade_ids, TradeIdArray)
    assert isinstance(trade_ids, np.ndarray)
    assert trade_ids.dtype == np.int64

    # Slicing preserves type
    assert isinstance(trade_ids[:1], TradeIdArray)

    # Other ID array types
    scope_ids = worker.get_all_scope_ids()
    assert isinstance(scope_ids, ScopeIdArray)

    sensi_ids = worker.get_all_sensitivity_ids()
    assert isinstance(sensi_ids, SensitivityIdArray)

    market_ids = worker.get_market_input_ids()
    assert isinstance(market_ids, MarketInputIdArray)

    worker.register_bucket_with_id("DiscountCurve/USD/1Y", BucketId(100))
    bucket_ids = worker.get_all_bucket_ids()
    assert isinstance(bucket_ids, BucketIdArray)


# ═══════════════════════════════════════════════════════════════════════════
# Worker-level tests
# ═══════════════════════════════════════════════════════════════════════════

def test_basic():
    worker = make_worker()
    assert worker.total_trade_count() == 0
    assert worker.num_kernels() == 0
    assert worker.scope_count() == 1  # DEFAULT scope


def test_add_trades_and_calculate():
    worker = make_worker()
    trade_ids = worker.add_trades(
        "T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025"
    )
    assert len(trade_ids) == 2
    assert worker.total_trade_count() == 2
    assert worker.num_kernels() == 1

    worker.calculate()
    trade_ids = worker.get_all_trade_ids()
    prices = worker.get_prices()
    assert len(trade_ids) == 2
    assert len(prices) == len(trade_ids)
    for price in prices:
        assert price != 0.0


def test_multiple_kernels():
    worker = make_worker()
    worker.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029")
    worker.add_trades("T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025")
    worker.add_trades("T3:Bond:750000:0.04:USD-SOFR::15-Jan-2024:13-Jan-2029")

    assert worker.num_kernels() == 3
    assert worker.total_trade_count() == 3

    worker.calculate()
    trade_ids = worker.get_all_trade_ids()
    prices = worker.get_prices()
    assert len(trade_ids) == 3
    assert len(prices) == len(trade_ids)


def test_scope_aggregation():
    worker = make_worker()
    desk_a = worker.register_aggregation_scope("DESK_A")
    desk_b = worker.register_aggregation_scope("DESK_B")

    worker.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", [desk_a])
    worker.add_trades("T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", [desk_b])

    worker.calculate()

    desk_a_price = worker.get_price_by_scope(desk_a)
    desk_b_price = worker.get_price_by_scope(desk_b)

    assert desk_a_price != 0.0
    assert desk_b_price != 0.0
    assert desk_a_price != desk_b_price

    scope_ids = worker.get_all_scope_ids()
    prices_by_scope = worker.get_prices_by_scope()
    assert len(scope_ids) == 3  # DEFAULT, DESK_A, DESK_B
    assert len(prices_by_scope) == len(scope_ids)


def test_cancel_restore():
    worker = make_worker()
    scope = worker.register_aggregation_scope("SCOPE")

    trade_ids = worker.add_trades(
        "T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025",
        [scope],
    )

    worker.calculate()
    full_price = worker.get_price_by_scope(scope)

    # Cancel first trade — slice preserves TradeIdArray type
    worker.cancel_trades(trade_ids[:1])
    worker.calculate()
    partial_price = worker.get_price_by_scope(scope)
    assert abs(partial_price) < abs(full_price)

    # Restore
    worker.restore_trades(trade_ids[:1])
    worker.calculate()
    restored_price = worker.get_price_by_scope(scope)
    assert restored_price == pytest.approx(full_price, abs=0.01)


def test_market_input_names():
    worker = make_worker()
    worker.add_trades(
        "T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025"
    )

    df1y_id = worker.get_market_input_id("USD-SOFR/45671")
    df5y_id = worker.get_market_input_id("USD-SOFR/47131")
    fx_id = worker.get_market_input_id("FX/EURUSD")

    assert df1y_id != MarketInputId()
    assert df5y_id != MarketInputId()
    assert fx_id != MarketInputId()

    assert worker.get_market_input_name(df1y_id) == "USD-SOFR/45671"
    assert worker.get_market_input_name(df5y_id) == "USD-SOFR/47131"
    assert worker.get_market_input_name(fx_id) == "FX/EURUSD"

    assert worker.get_market_input_count() == 6


def test_sensitivity_auto_registration():
    worker = make_worker()
    worker.add_trades(
        "T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025"
    )

    assert worker.sensitivity_count() == 6
    assert worker.bucket_count() == 0

    sensi_ids = worker.get_all_sensitivity_ids()
    assert len(sensi_ids) == 6
    assert isinstance(sensi_ids, SensitivityIdArray)

    for sid_val in sensi_ids:
        sid = SensitivityId(int(sid_val))
        name = worker.get_sensitivity_name(sid)
        mid = worker.get_sensitivity_market_input_id(sid)
        assert mid != MarketInputId()
        assert worker.get_market_input_name(mid) == name

    assert worker.get_sensitivity_id("USD-SOFR/45671") != SensitivityId()
    assert worker.get_sensitivity_id("USD-SOFR/47131") != SensitivityId()
    assert worker.get_sensitivity_id("FX/EURUSD") != SensitivityId()


def test_bucket_registration():
    worker = make_worker()
    worker.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029")

    assert worker.sensitivity_count() == 5  # 5 DFs

    worker.register_bucket_with_id("DiscountCurve/USD/1Y", BucketId(100))
    worker.register_bucket_with_id("DiscountCurve/USD/5Y", BucketId(105))
    assert worker.bucket_count() == 2

    worker.map_sensitivity_to_bucket_by_name("USD-SOFR/45671", "DiscountCurve/USD/1Y")
    worker.map_sensitivity_to_bucket_by_name("USD-SOFR/47131", "DiscountCurve/USD/5Y")

    sensi_1y = worker.get_sensitivity_id("USD-SOFR/45671")
    sensi_5y = worker.get_sensitivity_id("USD-SOFR/47131")

    buckets_1y = worker.get_buckets_for_sensitivity(sensi_1y)
    assert isinstance(buckets_1y, BucketIdArray)
    assert len(buckets_1y) == 1
    assert buckets_1y[0] == 100

    buckets_5y = worker.get_buckets_for_sensitivity(sensi_5y)
    assert len(buckets_5y) == 1
    assert buckets_5y[0] == 105

    sensis_in_1y = worker.get_sensitivities_in_bucket(BucketId(100))
    assert isinstance(sensis_in_1y, SensitivityIdArray)
    assert len(sensis_in_1y) == 1
    assert sensis_in_1y[0] == sensi_1y.value

    # Unmapped sensitivity
    sensi_2y = worker.get_sensitivity_id("USD-SOFR/46036")
    assert len(worker.get_buckets_for_sensitivity(sensi_2y)) == 0

    # Many-to-many
    worker.register_bucket_with_id("DiscountCurve/USD/ShortEnd", BucketId(200))
    worker.map_sensitivity_to_bucket(sensi_1y, BucketId(200))

    buckets_1y_updated = worker.get_buckets_for_sensitivity(sensi_1y)
    assert len(buckets_1y_updated) == 2

    sensis_in_short = worker.get_sensitivities_in_bucket(BucketId(200))
    assert len(sensis_in_short) == 1
    assert sensis_in_short[0] == sensi_1y.value

    worker.map_sensitivity_to_bucket(sensi_2y, BucketId(100))
    sensis_in_1y_updated = worker.get_sensitivities_in_bucket(BucketId(100))
    assert len(sensis_in_1y_updated) == 2


# ═══════════════════════════════════════════════════════════════════════════
# Scope-level sensitivity tests
# ═══════════════════════════════════════════════════════════════════════════

def test_calculate_with_risk():
    worker = make_worker()
    worker.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029")

    opts = CalculateOptions()
    opts.compute_risk = True
    worker.calculate(opts)

    default_scope = worker.get_default_scope_id()
    sensi_ids = worker.get_sensitivity_ids_for_scope(default_scope)
    assert isinstance(sensi_ids, SensitivityIdArray)
    assert len(sensi_ids) == 5

    sensi_values = worker.get_scope_sensitivity_values(default_scope)
    assert len(sensi_values) == 5

    for i, sid_val in enumerate(sensi_ids):
        name = worker.get_sensitivity_name(SensitivityId(int(sid_val)))
        if name == "USD-SOFR/47131":
            assert sensi_values[i] == pytest.approx(1050000.0, abs=0.01)
        else:
            assert sensi_values[i] == pytest.approx(50000.0, abs=0.01)


def test_scope_specific_sensitivities():
    worker = make_worker()
    desk_a = worker.register_aggregation_scope("DESK_A")
    desk_b = worker.register_aggregation_scope("DESK_B")

    worker.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", [desk_a])
    worker.add_trades("T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", [desk_b])

    opts = CalculateOptions()
    opts.compute_risk = True
    worker.calculate(opts)

    # DESK_A: 5 sensitivities (5 DFs)
    desk_a_sensi_ids = worker.get_sensitivity_ids_for_scope(desk_a)
    assert len(desk_a_sensi_ids) == 5

    desk_a_values = worker.get_scope_sensitivity_values(desk_a)
    assert len(desk_a_values) == 5
    for i, sid_val in enumerate(desk_a_sensi_ids):
        name = worker.get_sensitivity_name(SensitivityId(int(sid_val)))
        if name == "USD-SOFR/47131":
            assert desk_a_values[i] == pytest.approx(1050000.0, abs=0.01)
        else:
            assert desk_a_values[i] == pytest.approx(50000.0, abs=0.01)

    # DESK_B: 2 sensitivities (1 DF + 1 FX)
    desk_b_sensi_ids = worker.get_sensitivity_ids_for_scope(desk_b)
    assert len(desk_b_sensi_ids) == 2

    desk_b_values = worker.get_scope_sensitivity_values(desk_b)
    assert len(desk_b_values) == 2
    for i, sid_val in enumerate(desk_b_sensi_ids):
        name = worker.get_sensitivity_name(SensitivityId(int(sid_val)))
        if name == "FX/EURUSD":
            assert desk_b_values[i] == pytest.approx(500000.0 * K_DF1Y, abs=0.01)
        elif name == "USD-SOFR/45671":
            assert desk_b_values[i] == pytest.approx(500000.0 * (K_FX_EURUSD - 1.08), abs=0.01)


def test_scope_filter():
    worker = make_worker()
    desk_a = worker.register_aggregation_scope("DESK_A")
    desk_b = worker.register_aggregation_scope("DESK_B")

    worker.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", [desk_a])
    worker.add_trades("T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", [desk_b])

    # Calculate only DESK_A
    opts = CalculateOptions()
    opts.compute_risk = True
    opts.scope_ids = [desk_a]
    worker.calculate(opts)

    desk_a_values = worker.get_scope_sensitivity_values(desk_a)
    assert len(desk_a_values) == 5

    expected_swap = swap_npv(1000000.0, 0.05, K_DF1Y, K_DF2Y, K_DF3Y, K_DF4Y, K_DF5Y)
    assert worker.get_price_by_scope(desk_a) == pytest.approx(expected_swap, abs=0.01)

    # DESK_B was not calculated
    with pytest.raises(RuntimeError):
        worker.get_scope_sensitivity_values(desk_b)
    with pytest.raises(RuntimeError):
        worker.get_price_by_scope(desk_b)


def test_trade_level_off():
    worker = make_worker()
    scope = worker.register_aggregation_scope("SCOPE")
    worker.add_trades(
        "T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025",
        [scope],
    )

    opts = CalculateOptions()
    opts.trade_level = False
    worker.calculate(opts)

    with pytest.raises(RuntimeError):
        worker.get_prices()

    expected_swap = swap_npv(1000000.0, 0.05, K_DF1Y, K_DF2Y, K_DF3Y, K_DF4Y, K_DF5Y)
    expected_fxfwd = 500000.0 * (K_FX_EURUSD - 1.08) * K_DF1Y
    assert worker.get_price_by_scope(scope) == pytest.approx(
        expected_swap + expected_fxfwd, abs=0.01
    )


def test_vector_sensitivity_accessors():
    worker = make_worker()
    worker.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029")

    worker.register_bucket_with_id("DiscountCurve/USD/1Y", BucketId(100))
    worker.register_bucket_with_id("DiscountCurve/USD/5Y", BucketId(105))
    worker.map_sensitivity_to_bucket_by_name("USD-SOFR/45671", "DiscountCurve/USD/1Y")
    worker.map_sensitivity_to_bucket_by_name("USD-SOFR/47131", "DiscountCurve/USD/5Y")

    opts = CalculateOptions()
    opts.compute_risk = True
    worker.calculate(opts)

    default_scope = worker.get_default_scope_id()

    sensi_ids = worker.get_sensitivity_ids_for_scope(default_scope)
    sensi_values = worker.get_scope_sensitivity_values(default_scope)
    assert len(sensi_ids) == len(sensi_values)
    assert len(sensi_ids) == 5

    for i, sid_val in enumerate(sensi_ids):
        name = worker.get_sensitivity_name(SensitivityId(int(sid_val)))
        if name == "USD-SOFR/47131":
            assert sensi_values[i] == pytest.approx(1050000.0, abs=0.01)
        else:
            assert sensi_values[i] == pytest.approx(50000.0, abs=0.01)

    bucket_ids = worker.get_scope_bucket_ids(default_scope)
    bucket_values = worker.get_scope_bucket_values(default_scope)
    assert isinstance(bucket_ids, BucketIdArray)
    assert len(bucket_ids) == len(bucket_values)
    assert len(bucket_ids) == 2

    for i, bid_val in enumerate(bucket_ids):
        if bid_val == 100:
            assert bucket_values[i] == pytest.approx(50000.0, abs=0.01)
        elif bid_val == 105:
            assert bucket_values[i] == pytest.approx(1050000.0, abs=0.01)


# ═══════════════════════════════════════════════════════════════════════════
# Trade-level risk tests
# ═══════════════════════════════════════════════════════════════════════════

def test_trade_level_risk_single_swap():
    worker = make_worker()
    trade_ids = worker.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029")
    assert len(trade_ids) == 1
    t1 = TradeId(int(trade_ids[0]))

    sensi_ids = worker.get_sensitivity_ids_for_trade(t1)
    assert len(sensi_ids) == 5

    opts = CalculateOptions()
    opts.trade_level_risk = True
    worker.calculate(opts)

    sensi_values = worker.get_trade_sensitivity_values(t1)
    assert len(sensi_values) == 5

    for i, sid_val in enumerate(sensi_ids):
        name = worker.get_sensitivity_name(SensitivityId(int(sid_val)))
        if name == "USD-SOFR/47131":
            assert sensi_values[i] == pytest.approx(1050000.0, abs=0.01)
        else:
            assert sensi_values[i] == pytest.approx(50000.0, abs=0.01)


def test_trade_level_risk_two_trades():
    worker = make_worker()
    trade_ids = worker.add_trades(
        "T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025"
    )
    assert len(trade_ids) == 2
    t1 = TradeId(int(trade_ids[0]))
    t2 = TradeId(int(trade_ids[1]))

    opts = CalculateOptions()
    opts.trade_level_risk = True
    worker.calculate(opts)

    # T1 (Swap): 6 sensitivities (shares kernel with T2)
    t1_sensi_ids = worker.get_sensitivity_ids_for_trade(t1)
    assert len(t1_sensi_ids) == 6

    t1_values = worker.get_trade_sensitivity_values(t1)
    assert len(t1_values) == 6

    for i, sid_val in enumerate(t1_sensi_ids):
        name = worker.get_sensitivity_name(SensitivityId(int(sid_val)))
        if name == "FX/EURUSD":
            assert t1_values[i] == pytest.approx(0.0, abs=0.01)
        elif name == "USD-SOFR/47131":
            assert t1_values[i] == pytest.approx(1050000.0, abs=0.01)
        else:
            assert t1_values[i] == pytest.approx(50000.0, abs=0.01)

    # T2 (FxFwd): 6 sensitivities
    t2_sensi_ids = worker.get_sensitivity_ids_for_trade(t2)
    assert len(t2_sensi_ids) == 6

    t2_values = worker.get_trade_sensitivity_values(t2)
    assert len(t2_values) == 6

    for i, sid_val in enumerate(t2_sensi_ids):
        name = worker.get_sensitivity_name(SensitivityId(int(sid_val)))
        if name == "FX/EURUSD":
            assert t2_values[i] == pytest.approx(500000.0 * K_DF1Y, abs=0.01)
        elif name == "USD-SOFR/45671":
            assert t2_values[i] == pytest.approx(500000.0 * (K_FX_EURUSD - 1.08), abs=0.01)
        else:
            assert t2_values[i] == pytest.approx(0.0, abs=0.01)


def test_trade_level_risk_scope_filter():
    worker = make_worker()
    desk_a = worker.register_aggregation_scope("DESK_A")
    desk_b = worker.register_aggregation_scope("DESK_B")

    t1_ids = worker.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", [desk_a])
    t2_ids = worker.add_trades("T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", [desk_b])

    opts = CalculateOptions()
    opts.trade_level_risk = True
    opts.scope_ids = [desk_a]
    worker.calculate(opts)

    # T1 in DESK_A should have trade-level risk
    t1_values = worker.get_trade_sensitivity_values(TradeId(int(t1_ids[0])))
    assert len(t1_values) == 5

    # T2 in DESK_B should throw
    with pytest.raises(RuntimeError):
        worker.get_trade_sensitivity_values(TradeId(int(t2_ids[0])))


def test_trade_level_risk_with_buckets():
    worker = make_worker()
    worker.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029")
    trade_ids = worker.get_all_trade_ids()
    assert len(trade_ids) == 1
    t1 = TradeId(int(trade_ids[0]))

    worker.register_bucket_with_id("DiscountCurve/USD/1Y", BucketId(100))
    worker.register_bucket_with_id("DiscountCurve/USD/5Y", BucketId(105))
    worker.map_sensitivity_to_bucket_by_name("USD-SOFR/45671", "DiscountCurve/USD/1Y")
    worker.map_sensitivity_to_bucket_by_name("USD-SOFR/47131", "DiscountCurve/USD/5Y")

    opts = CalculateOptions()
    opts.trade_level_risk = True
    worker.calculate(opts)

    bucket_ids = worker.get_trade_bucket_ids(t1)
    assert isinstance(bucket_ids, BucketIdArray)
    assert len(bucket_ids) == 2

    bucket_values = worker.get_trade_bucket_values(t1)
    assert len(bucket_values) == 2

    for i, bid_val in enumerate(bucket_ids):
        if bid_val == 100:
            assert bucket_values[i] == pytest.approx(50000.0, abs=0.01)
        elif bid_val == 105:
            assert bucket_values[i] == pytest.approx(1050000.0, abs=0.01)

if __name__ == "__main__":
    pytest.main([__file__])
