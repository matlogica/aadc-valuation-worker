"""
Tests for ResultStorage Python bindings.

Validates InMemoryResultStorage round-trip through Python.
Trade-level data is grouped by kernel pack (packId = kernel index).
In our test setup: kernel 0 has T1, kernel 1 has T2.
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
    InMemoryResultStorage,
    TradeIdArray,
    ScopeIdArray,
    SensitivityIdArray,
    BucketIdArray,
)

# ═══════════════════════════════════════════════════════════════════════════
# Constants
# ═══════════════════════════════════════════════════════════════════════════

K_RATE = 0.03
K_DF1Y = math.exp(-K_RATE * 1.0)
K_DF2Y = math.exp(-K_RATE * 2.0)
K_DF3Y = math.exp(-K_RATE * 3.0)
K_DF4Y = math.exp(-K_RATE * 4.0)
K_DF5Y = math.exp(-K_RATE * 5.0)
K_FX_EURUSD = 1.10


def swap_npv(notional, fixed_rate, df1, df2, df3, df4, df5):
    fixed_leg = notional * fixed_rate * (df1 + df2 + df3 + df4 + df5)
    float_leg = notional * (1.0 - df5)
    return fixed_leg - float_leg


def expected_swap_npv():
    return swap_npv(1000000.0, 0.05, K_DF1Y, K_DF2Y, K_DF3Y, K_DF4Y, K_DF5Y)


def expected_fxfwd_npv():
    return 500000.0 * (K_FX_EURUSD - 1.08) * K_DF1Y


def make_worker_with_storage():
    """Create worker with two scopes, two trades, buckets, and InMemoryResultStorage."""
    config = MockConfig()
    config.build()
    worker = AADCMockValuationWorker(config)

    desk_a = worker.register_aggregation_scope("DESK_A")
    desk_b = worker.register_aggregation_scope("DESK_B")

    worker.add_trades(
        "T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", [desk_a]
    )
    worker.add_trades(
        "T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025", [desk_b]
    )

    worker.register_bucket_with_id("DiscountCurve/USD/1Y", BucketId(100))
    worker.register_bucket_with_id("DiscountCurve/USD/5Y", BucketId(105))
    worker.register_bucket_with_id("FX/EUR", BucketId(200))
    worker.map_sensitivity_to_bucket_by_name("USD-SOFR/45671", "DiscountCurve/USD/1Y")
    worker.map_sensitivity_to_bucket_by_name("USD-SOFR/47131", "DiscountCurve/USD/5Y")
    worker.map_sensitivity_to_bucket_by_name("FX/EURUSD", "FX/EUR")

    storage = InMemoryResultStorage()
    worker.set_result_storage(storage)

    return worker, storage, desk_a, desk_b


# ═══════════════════════════════════════════════════════════════════════════
# Tests
# ═══════════════════════════════════════════════════════════════════════════

def test_result_storage_basic():
    """Round-trip through InMemoryResultStorage from Python."""
    worker, storage, desk_a, desk_b = make_worker_with_storage()

    worker.calculate()

    stored_scopes = storage.get_stored_scope_ids()
    assert isinstance(stored_scopes, ScopeIdArray)
    assert len(stored_scopes) >= 2

    npv_a = storage.get_scope_npv(desk_a)
    assert npv_a == pytest.approx(expected_swap_npv(), abs=0.01)

    npv_b = storage.get_scope_npv(desk_b)
    assert npv_b == pytest.approx(expected_fxfwd_npv(), abs=0.01)


def test_result_storage_bucketed():
    """Verify numpy arrays for bucket IDs and values."""
    worker, storage, desk_a, desk_b = make_worker_with_storage()

    opts = CalculateOptions()
    opts.compute_risk = True
    worker.calculate(opts)

    bucket_ids = storage.get_scope_bucket_ids(desk_a)
    bucket_values = storage.get_scope_bucket_values(desk_a)

    assert isinstance(bucket_ids, BucketIdArray)
    assert isinstance(bucket_values, np.ndarray)
    assert len(bucket_ids) == len(bucket_values)
    assert len(bucket_ids) >= 2

    # Verify specific bucket values
    for i, bid in enumerate(bucket_ids):
        if bid == 100:
            assert bucket_values[i] == pytest.approx(50000.0, abs=0.01)
        elif bid == 105:
            assert bucket_values[i] == pytest.approx(1050000.0, abs=0.01)


def test_result_storage_sensitivities():
    """Verify per-input sensitivities storage controlled by store_sensitivities flag."""
    worker, storage, desk_a, desk_b = make_worker_with_storage()

    # With storeSensitivities=true
    opts = CalculateOptions()
    opts.compute_risk = True
    opts.store_sensitivities = True
    worker.calculate(opts)

    assert storage.has_scope_sensitivities(desk_a)
    sensi_ids = storage.get_scope_sensitivity_ids(desk_a)
    sensi_values = storage.get_scope_sensitivity_values(desk_a)
    assert isinstance(sensi_ids, SensitivityIdArray)
    assert len(sensi_ids) == 5
    assert len(sensi_values) == 5

    # Without storeSensitivities
    opts.store_sensitivities = False
    worker.calculate(opts)
    assert not storage.has_scope_sensitivities(desk_a)


def test_result_storage_trade_matrix():
    """Verify trade bucketed sensitivity matrix shape (pack-based)."""
    worker, storage, desk_a, desk_b = make_worker_with_storage()

    opts = CalculateOptions()
    opts.compute_risk = True
    opts.trade_level_risk = True
    worker.calculate(opts)

    # Pack 0 = kernel 0 = T1
    trade_ids = storage.get_trade_ids(0)
    assert isinstance(trade_ids, TradeIdArray)
    assert len(trade_ids) == 1

    trade_npvs = storage.get_trade_npvs(0)
    assert len(trade_npvs) == 1
    assert trade_npvs[0] == pytest.approx(expected_swap_npv(), abs=0.01)

    bucket_ids = storage.get_trade_bucket_ids(0)
    cols = storage.get_trade_bucketed_sensitivity_cols(0)
    assert cols == len(bucket_ids)

    risk_matrix = storage.get_trade_bucketed_sensitivities(0)
    assert len(risk_matrix) == len(trade_ids) * cols

    # Pack 1 = kernel 1 = T2
    trade_ids_b = storage.get_trade_ids(1)
    assert len(trade_ids_b) == 1
    trade_npvs_b = storage.get_trade_npvs(1)
    assert trade_npvs_b[0] == pytest.approx(expected_fxfwd_npv(), abs=0.01)

    # Verify pack IDs
    pack_ids = storage.get_trade_pack_ids()
    assert len(pack_ids) == 2
    assert pack_ids[0] == 0
    assert pack_ids[1] == 1


def test_result_storage_scope_filter():
    """With scopeIds filter, only filtered scopes stored."""
    worker, storage, desk_a, desk_b = make_worker_with_storage()

    opts = CalculateOptions()
    opts.compute_risk = True
    opts.scope_ids = [desk_a]
    worker.calculate(opts)

    stored = storage.get_stored_scope_ids()
    assert len(stored) == 1
    assert stored[0] == desk_a.value

    with pytest.raises(RuntimeError):
        storage.get_scope_npv(desk_b)


def test_result_storage_no_storage():
    """No storage set -- calculate works normally."""
    config = MockConfig()
    config.build()
    worker = AADCMockValuationWorker(config)

    worker.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029")

    assert worker.get_result_storage() is None
    worker.calculate()
    assert worker.get_price_by_scope(worker.get_default_scope_id()) == pytest.approx(
        expected_swap_npv(), abs=0.01
    )


def test_result_storage_calculation_id():
    """Verify calculationId is passed through to storage."""
    worker, storage, desk_a, desk_b = make_worker_with_storage()

    assert storage.get_calculation_id() == 0

    opts = CalculateOptions()
    opts.calculation_id = 42
    worker.calculate(opts)
    assert storage.get_calculation_id() == 42

    opts.calculation_id = 100
    worker.calculate(opts)
    assert storage.get_calculation_id() == 100


def test_result_storage_trade_pack_mapping():
    """Verify registerTradePack mapping (storage set before addTrades)."""
    config = MockConfig()
    config.build()
    worker = AADCMockValuationWorker(config)
    storage = InMemoryResultStorage()
    worker.set_result_storage(storage)

    desk_a = worker.register_aggregation_scope("A")
    tids = worker.add_trades(
        "T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", [desk_a]
    )

    pack_ids = storage.get_registered_pack_ids()
    assert len(pack_ids) == 1
    assert pack_ids[0] == 0

    pack_trades = storage.get_registered_pack_trade_ids(0)
    assert len(pack_trades) == 1
    assert pack_trades[0] == tids[0]

    assert storage.get_trade_pack_id(TradeId(int(tids[0]))) == 0
    assert storage.get_trade_index_in_pack(TradeId(int(tids[0]))) == 0


if __name__ == "__main__":
    pytest.main([__file__])
