"""Cashflow API — Python bindings.

These pin BEHAVIOUR, not shape. Each test states what would break in production
if it failed, because a cashflow report can be plausibly wrong in several ways
that no type check catches: a sign convention flipped, a leg dropped, flows
frozen at their recording values, gross netted before the split.

Run:
    PYTHONPATH=build/python python3 -m pytest python/test_cashflows.py -v
"""
import numpy as np
import pytest

from aadc_valuation_worker import (
    AADCMockValuationWorker, MockConfig, CalculateOptions,
    CashflowDetail, FlowAmountField, TradeId, InMemoryResultStorage,
)

BOOK = ("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "T2:FxFwd:500000:1.08:USD-SOFR:EURUSD:15-Jan-2024:14-Jan-2025;"
        "T3:Bond:2000000:0.04:USD-SOFR::15-Jan-2024:13-Jan-2029")


def make_worker(record_cashflows=True, storage=None):
    cfg = MockConfig(); cfg.build()
    w = AADCMockValuationWorker(cfg)
    if record_cashflows:
        # RECORD-TIME switch: outputs are baked into the tape at stopRecording(),
        # so this cannot be turned on after add_trades().
        w.set_record_cashflows(True)
    if storage is not None:
        w.set_result_storage(storage)      # BEFORE add_trades, to catch the schema push
    scope = w.register_aggregation_scope("DESK")
    ids = w.add_trades(BOOK, [scope])
    return w, scope, ids


def calc(w, detail=CashflowDetail.SCOPE_ONLY, **kw):
    o = CalculateOptions()
    o.cashflow_detail = detail
    for k, v in kw.items():
        setattr(o, k, v)
    w.calculate(o)
    return o


# ───────────────────────────────────────────────────────────────────────────
# Recording
# ───────────────────────────────────────────────────────────────────────────

def test_flows_are_recorded():
    w, _, _ = make_worker()
    assert w.cashflow_count() > 0
    assert w.get_cashflow_backend_id() == "mock"


def test_no_flows_when_not_requested():
    """recordCashflows is off by default: the tape must not carry flow outputs
    nobody asked for, because they cannot be removed without re-recording."""
    w, _, _ = make_worker(record_cashflows=False)
    assert w.cashflow_count() == 0


def test_record_switch_after_add_trades_is_too_late():
    """Turning it on post-hoc must not silently appear to work -- outputs are
    baked in at stopRecording()."""
    w, _, _ = make_worker(record_cashflows=False)
    w.set_record_cashflows(True)
    calc(w)
    assert w.cashflow_count() == 0, "flag flipped after recording must not fabricate flows"


# ───────────────────────────────────────────────────────────────────────────
# Reconciliation — the check that catches sign errors and dropped legs
# ───────────────────────────────────────────────────────────────────────────

def test_scope_flows_reconcile_to_scope_npv():
    w, scope, _ = make_worker()
    calc(w)
    assert w.get_cashflow_pv_base_by_scope(scope) == pytest.approx(
        w.get_price_by_scope(scope), rel=1e-12)


def test_per_trade_flows_reconcile_to_trade_npv():
    w, _, ids = make_worker()
    calc(w, CashflowDetail.PER_FLOW)
    for t in ids:
        flows = w.get_flows_for_trade(TradeId(int(t)))
        assert len(flows) > 0
        s = w.get_flow_values_for(flows, FlowAmountField.PRESENT_VALUE_BASE).sum()
        assert s == pytest.approx(w.get_price(TradeId(int(t))), rel=1e-9)


# ───────────────────────────────────────────────────────────────────────────
# The point of marking flows as outputs: they refresh from the replay
# ───────────────────────────────────────────────────────────────────────────

def test_flows_refresh_on_market_tick():
    """If flows were frozen at their recording values this passes reconciliation
    at t0 and is wrong on every subsequent tick -- the failure mode marking them
    as outputs exists to prevent."""
    w, scope, _ = make_worker()
    calc(w)
    before = w.get_cashflow_pv_base_by_scope(scope)

    ids = w.get_market_input_ids()
    vals = np.array(w.get_market_data(), dtype=float)
    w.update_market_data(ids, vals + 0.002)
    calc(w)
    after = w.get_cashflow_pv_base_by_scope(scope)

    assert after != before, "flows did not move: frozen at recording values"
    assert after == pytest.approx(w.get_price_by_scope(scope), rel=1e-12)


# ───────────────────────────────────────────────────────────────────────────
# Detail levels
# ───────────────────────────────────────────────────────────────────────────

def test_per_flow_accessors_raise_under_scope_only():
    """Must fail loudly rather than return stale or empty data."""
    w, _, _ = make_worker()
    calc(w, CashflowDetail.SCOPE_ONLY)
    with pytest.raises(RuntimeError, match="PerFlow|ScopeOnly"):
        w.get_flow_values()
    w.get_cashflow_aggregates()          # aggregates work at either level


def test_aggregates_raise_when_detail_is_none():
    w, _, _ = make_worker()
    calc(w, CashflowDetail.NONE)
    with pytest.raises(RuntimeError):
        w.get_cashflow_aggregates()


def test_scope_only_and_per_flow_agree():
    """The fast path and the slow path must not disagree -- they read the same
    workspace by different routes."""
    w, scope, _ = make_worker()
    calc(w, CashflowDetail.SCOPE_ONLY)
    fast = w.get_cashflow_pv_base_by_scope(scope)
    calc(w, CashflowDetail.PER_FLOW)
    assert w.get_cashflow_pv_base_by_scope(scope) == pytest.approx(fast, rel=1e-12)
    assert w.get_flow_values(FlowAmountField.PRESENT_VALUE_BASE).sum() == pytest.approx(
        fast, rel=1e-9)


# ───────────────────────────────────────────────────────────────────────────
# Aggregation shape
# ───────────────────────────────────────────────────────────────────────────

def test_aggregate_columns():
    w, _, _ = make_worker(); calc(w)
    a = w.get_cashflow_aggregates()
    for c in ("ScopeId", "Scope", "FlowType", "Currency", "PayDateSerial",
              "InflowAmount", "OutflowAmount", "PresentValue", "PresentValueBase",
              "InflowCount", "OutflowCount"):
        assert c in a, f"missing aggregate column {c}"
    n = len(a["ScopeId"])
    assert all(len(v) == n for v in a.values())


def test_gross_split_not_netted():
    """+X in and -X out on the same day must NOT collapse to zero: that zero is
    the settlement requirement a liquidity ladder exists to show."""
    w, _, _ = make_worker(); calc(w)
    a = w.get_cashflow_aggregates()
    assert a["InflowAmount"].sum() > 0
    assert a["OutflowAmount"].sum() < 0, "sign convention: pay is negative"


def test_gross_survives_rebucketing():
    """Because the split happens AT THE FLOW, gross is associative under any
    later regrouping."""
    w, _, _ = make_worker(); calc(w)
    fine = w.get_cashflow_aggregates()
    coarse = w.get_cashflow_aggregates(by_pay_date=False)
    assert coarse["InflowAmount"].sum() == pytest.approx(fine["InflowAmount"].sum(), rel=1e-12)
    assert coarse["OutflowAmount"].sum() == pytest.approx(fine["OutflowAmount"].sum(), rel=1e-12)
    assert len(coarse["ScopeId"]) < len(fine["ScopeId"])


def test_pay_date_present_so_a_ladder_is_possible():
    """Without PayDate in the key the fast path cannot feed a ladder at all."""
    w, _, _ = make_worker(); calc(w)
    a = w.get_cashflow_aggregates()
    assert (a["PayDateSerial"] != 0).all()
    assert len(set(a["PayDateSerial"].tolist())) > 1, "flows must resolve in time"


def test_collapsing_time_preserves_the_total():
    w, scope, _ = make_worker(); calc(w)
    fine = w.get_cashflow_aggregates()["PresentValueBase"].sum()
    flat = w.get_cashflow_aggregates(by_pay_date=False)["PresentValueBase"].sum()
    assert flat == pytest.approx(fine, rel=1e-12)
    assert flat == pytest.approx(w.get_price_by_scope(scope), rel=1e-12)


def test_flow_types_are_backend_bound():
    """The worker groups the BACKEND's strings without interpreting them. The
    mock vocabulary deliberately shares nothing with ORE's or rateslib's."""
    w, _, _ = make_worker(); calc(w)
    types = set(w.get_cashflow_aggregates()["FlowType"])
    assert "FixedCoupon" in types
    assert "Interest" not in types      # ORE's word
    assert "FixedPeriod" not in types   # rateslib's word


# ───────────────────────────────────────────────────────────────────────────
# Weights
# ───────────────────────────────────────────────────────────────────────────

def test_cancellation_moves_npv_and_flows_together():
    """The two views must never disagree about a cancellation."""
    w, scope, ids = make_worker()
    calc(w)
    npv0, cf0 = w.get_price_by_scope(scope), w.get_cashflow_pv_base_by_scope(scope)
    w.cancel_trades(np.array([ids[0]], dtype=np.int64))
    calc(w)
    assert (w.get_cashflow_pv_base_by_scope(scope) - cf0) == pytest.approx(
        w.get_price_by_scope(scope) - npv0, rel=1e-9)


def test_per_flow_values_are_unweighted():
    """Weights are an AGGREGATION concept; a per-flow report shows what the flow
    is, not the position's contribution."""
    w, _, ids = make_worker()
    calc(w, CashflowDetail.PER_FLOW)
    t = TradeId(int(ids[0]))
    before = w.get_flow_values_for(w.get_flows_for_trade(t),
                                   FlowAmountField.PRESENT_VALUE_BASE).copy()
    w.set_trade_weight(t, 0.5)
    calc(w, CashflowDetail.PER_FLOW)
    after = w.get_flow_values_for(w.get_flows_for_trade(t),
                                 FlowAmountField.PRESENT_VALUE_BASE)
    np.testing.assert_allclose(after, before, rtol=1e-12)


# ───────────────────────────────────────────────────────────────────────────
# Schema / values split, and drill-down ordering
# ───────────────────────────────────────────────────────────────────────────

def test_schema_is_static_and_values_are_numeric():
    """Metadata never changes between ticks; only the three amounts move. That
    is why they are separate calls and why the sink pushes the schema once."""
    w, _, _ = make_worker()
    calc(w, CashflowDetail.PER_FLOW)
    schema = w.get_cashflow_schema()
    v1 = w.get_cashflow_values()

    ids = w.get_market_input_ids()
    w.update_market_data(ids, np.array(w.get_market_data(), dtype=float) + 0.002)
    calc(w, CashflowDetail.PER_FLOW)

    assert w.get_cashflow_schema()["PayDateSerial"].tolist() == \
           schema["PayDateSerial"].tolist(), "schema must be stable across ticks"
    v2 = w.get_cashflow_values()
    for k, arr in v2.items():
        assert arr.dtype == np.float64
    assert v1["PresentValueBase"].tolist() != v2["PresentValueBase"].tolist()


def test_drill_down_order_is_stable():
    """Guaranteed (legOrdinal, payDate, sequenceNo). Without it a drill-down
    reorders between ticks and looks broken."""
    w, _, ids = make_worker()
    calc(w, CashflowDetail.PER_FLOW)
    t = TradeId(int(ids[0]))
    first = w.get_flows_for_trade(t).tolist()
    calc(w, CashflowDetail.PER_FLOW)
    assert w.get_flows_for_trade(t).tolist() == first

    sch = w.get_cashflow_schema()
    idx = {int(f): i for i, f in enumerate(sch["FlowId"])}
    keys = [(int(sch["LegOrdinal"][idx[f]]), int(sch["PayDateSerial"][idx[f]]),
             int(sch["SequenceNo"][idx[f]])) for f in first]
    assert keys == sorted(keys)


def test_table_matches_schema_plus_values():
    w, _, _ = make_worker()
    calc(w, CashflowDetail.PER_FLOW)
    tbl = w.get_cashflow_table()
    assert len(tbl["FlowId"]) == w.cashflow_count()
    np.testing.assert_allclose(tbl["PresentValueBase"],
                               w.get_cashflow_values()["PresentValueBase"], rtol=1e-12)


# ───────────────────────────────────────────────────────────────────────────
# Sink
# ───────────────────────────────────────────────────────────────────────────

def test_schema_pushed_once_values_never_under_scope_only():
    """A schema push leaking into the tick loop is the regression the
    static-once / numeric-per-tick split exists to prevent."""
    store = InMemoryResultStorage()
    w, _, _ = make_worker(storage=store)
    for _ in range(5):
        calc(w, CashflowDetail.SCOPE_ONLY, store_cashflows=True)   # calculate() auto-stores
    assert store.schema_push_count() == 1
    assert store.value_push_count() == 0, "ScopeOnly must not serialise per-flow vectors"
    assert store.aggregate_push_count() == 5 * len(w.get_all_scope_ids())


def test_per_flow_pushes_values():
    store = InMemoryResultStorage()
    w, _, _ = make_worker(storage=store)
    calc(w, CashflowDetail.PER_FLOW, store_cashflows=True)
    assert store.value_push_count() == 1
