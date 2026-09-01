"""Which flow amounts are live on the tape, and which are constant.

This is the mock-backend half of a pair; the ORE worker carries the same file
against its `irswap` fixture. Both pin the same claim, because the claim is
about the API contract rather than about any one backend.

THE CLAIM
---------
"Cashflow amounts are passive" is false as a general statement. An amount is
passive for one of two quite different reasons:

  1. It is genuinely CONSTANT. A fixed coupon is notional x rate -- static trade
     data on both sides. Nothing can make it move, because it depends on
     nothing. (aadc-ng would happily mark it as an output anyway -- a constant
     gets a slot and replays fine; the backends skip the slot as an
     optimisation, not because they cannot. See mockAppendFlow.)
  2. The engine FORCED it passive. In ORE, `DiscountingFxForwardEngine` applies
     AAD_PASSIVE to its own `cf.amount`; the value could have stayed live and
     was deliberately stripped.

A projected floating coupon is neither. Its amount is a function of the
discount curve, so it is marked as an output and re-read from the workspace on
every replay -- which is the entire reason the cashflow report marks outputs
rather than caching record-time numbers.

The mock swap's float leg models this as projected coupons

    amount_i = -N * (DF_prev/DF_i - 1)

which telescope to the pricer's float leg -N*(1 - DF_end) exactly, so the
reconciliation identity is untouched by the anatomy change.

WHAT WOULD BREAK IN PRODUCTION
------------------------------
If a projected amount were frozen, PV would still reconcile against NPV at the
recorded market (both wrong together is indistinguishable from both right), and
the error would only surface as a mispriced forward after a tick. That is why
these tests assert on the RESPONSE to a tick and not on a single snapshot.
"""
import numpy as np
import pytest

from aadc_valuation_worker import (
    AADCMockValuationWorker, CalculateOptions, CashflowDetail, FlowAmountField,
    MarketInputId, MockConfig,
    FLOW_FIELD_AMOUNT, FLOW_FIELD_PRESENT_VALUE_BASE, FLOW_FIELDS_DEFAULT,
)

# One swap (fixed vs projected float) and one bond, so the assertions cover a
# leg whose amounts are constant alongside a leg whose amounts are not.
BOOK = ("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029;"
        "T3:Bond:2000000:0.04:USD-SOFR::15-Jan-2024:13-Jan-2029")


def make_worker():
    cfg = MockConfig(); cfg.build()
    w = AADCMockValuationWorker(cfg)
    w.set_record_cashflows(True)          # RECORD-TIME, before add_trades
    scope = w.register_aggregation_scope("DESK")
    w.add_trades(BOOK, [scope])
    opts = CalculateOptions()
    opts.cashflow_detail = CashflowDetail.PER_FLOW
    w.calculate(opts)
    return w, scope, opts


def _types(w):
    return np.array(w.get_cashflow_schema()["FlowType"])


def _bump(w, opts, dz):
    """Mock market inputs are plain zero rates, so a direct shift is correct.

    Contrast the ORE fixture, where UseSpreadedTermStructures makes every input
    a spread DISCOUNT FACTOR reading 1.0 and the same `+= dz` silently produces
    a sensitivity with the wrong sign.
    """
    md = np.array(w.get_market_data()).copy() + dz
    w.set_market_data(md)
    w.calculate(opts)


# ───────────────────────────────────────────────────────────────────────────
# Shape
# ───────────────────────────────────────────────────────────────────────────

def test_swap_has_a_fixed_and_a_projected_float_leg():
    """Guards the fixture: the contrast between legs is the point of the test."""
    w, _, _ = make_worker()
    sch = w.get_cashflow_schema()
    leg, typ = np.array(sch["LegOrdinal"]), np.array(sch["FlowType"])
    assert set(typ[leg == 0]) == {"FixedCoupon", "Coupon", "Redemption"}
    assert set(typ[leg == 1]) == {"FloatCoupon"}
    # Five annual periods, one projected coupon each -- not a notional exchange.
    assert (typ == "FloatCoupon").sum() == 5
    assert (typ == "FixedCoupon").sum() == 5


# ───────────────────────────────────────────────────────────────────────────
# Live vs constant
# ───────────────────────────────────────────────────────────────────────────

def test_projected_float_amounts_move_on_a_curve_tick():
    """Each is a marked output, re-read from the workspace rather than cached."""
    w, _, opts = make_worker()
    typ = _types(w)
    before = np.array(w.get_flow_values(FlowAmountField.AMOUNT))
    _bump(w, opts, 0.01)
    after = np.array(w.get_flow_values(FlowAmountField.AMOUNT))
    moved = ~np.isclose(before, after, rtol=0, atol=1e-9)
    assert moved[typ == "FloatCoupon"].all(), "a projected amount was frozen"


def test_constant_amounts_never_move():
    """FixedCoupon / Coupon / Redemption are notional x rate -- nothing to move."""
    w, _, opts = make_worker()
    typ = _types(w)
    before = np.array(w.get_flow_values(FlowAmountField.AMOUNT))
    _bump(w, opts, 0.01)
    after = np.array(w.get_flow_values(FlowAmountField.AMOUNT))
    const = np.isin(typ, ["FixedCoupon", "Coupon", "Redemption"])
    assert np.allclose(before[const], after[const], rtol=0, atol=1e-9)


def test_a_constant_amount_still_has_a_live_pv():
    """A passive amount does NOT make a passive row: PV = amount x DF."""
    w, _, opts = make_worker()
    typ = _types(w)
    p0 = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE))
    _bump(w, opts, 0.01)
    p1 = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE))
    fixed = typ == "FixedCoupon"
    assert (~np.isclose(p0[fixed], p1[fixed], rtol=0, atol=1e-9)).all()


# ───────────────────────────────────────────────────────────────────────────
# The anatomy change must not disturb the reconciliation identity
# ───────────────────────────────────────────────────────────────────────────

def test_projected_coupons_telescope_to_the_pricers_float_leg():
    """sum(-N*(DF_prev - DF_i)) == -N*(1 - DF_end), before AND after a tick.

    This is what licenses replacing the old telescoped notional exchange: the
    PV is identical, only the decomposition changed.
    """
    w, scope, opts = make_worker()
    for dz in (0.0, 0.01, -0.005):
        if dz:
            _bump(w, opts, dz)
        pv = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE))
        assert pv.sum() == pytest.approx(w.get_price_by_scope(scope), rel=1e-9)


def test_flow_types_stay_backend_bound():
    """The mock vocabulary must not collide with ORE's or rateslib's."""
    w, _, _ = make_worker()
    types = set(_types(w))
    assert "FloatCoupon" in types
    assert not (types & {"Interest", "InterestProjected"})   # ORE
    assert not (types & {"FixedPeriod", "FloatPeriod"})      # rateslib


# ───────────────────────────────────────────────────────────────────────────
# Tape health
# ───────────────────────────────────────────────────────────────────────────

def test_nothing_was_frozen_at_record_time():
    """No active value converted to passive while recording this book.

    The mock marks a flow amount as an output only when isRandom() says it is
    live, so a non-zero count here would mean something upstream of the report
    froze a value or a branch -- both silent at t0 and wrong on the next tick.
    """
    w, _, _ = make_worker()
    assert w.passive_conversion_count() == 0


# ───────────────────────────────────────────────────────────────────────────
# Regressions found by review — each of these once passed vacuously
# ───────────────────────────────────────────────────────────────────────────

@pytest.mark.parametrize("end,label", [
    ("13-Jan-2029", "exactly 5 x 365 — the old fixture, the ONLY aligned case"),
    ("15-Jan-2029", "+2 days"),
    ("15-Jul-2029", "+6 months"),
    ("01-Jun-2024", "shorter than one coupon period"),
])
def test_reconciles_at_any_maturity_not_just_the_365_grid(end, label):
    """sum(flow PV) == NPV for maturities OFF the 365-day grid.

    The float leg's coupons walk `start + 365k`, but mockPriceSwap's float leg is
    N*(1 - DF(endDate)) — measured to endDate. Without a final stub period the
    flows telescoped only to the last grid point, so the report disagreed with
    the price by the tail: 1.6e-3 at +2 days, and 1.7e-1 at +6 months.

    The flow total was IDENTICAL across all three, because it never depended on
    endDate at all — the clearest possible signal, and invisible for as long as
    every test used a maturity that is exactly 5 x 365. That is what makes this
    parametrisation the point of the test rather than decoration.
    """
    cfg = MockConfig(); cfg.build()
    w = AADCMockValuationWorker(cfg); w.set_record_cashflows(True)
    scope = w.register_aggregation_scope("DESK")
    w.add_trades(f"T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:{end}", [scope])
    opts = CalculateOptions(); opts.cashflow_detail = CashflowDetail.PER_FLOW
    w.calculate(opts)
    pv = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE_BASE)).sum()
    assert pv == pytest.approx(w.get_price_by_scope(scope), rel=1e-9), label


def test_the_same_trade_in_two_packs_is_not_counted_twice():
    """A trade id re-added in a second add_trades() must not duplicate its flows.

    registerTradesFromKernel skips a string id it has already seen, so the trade
    stays owned by the first pack. The cashflow resolver did not check ownership,
    so the second pack's rows resolved to the FIRST pack's TradeId and the same
    flows registered twice: 4 rows instead of 2, and a cashflow total of exactly
    double the NPV. NPV itself was right, so only the report was wrong — which is
    why nothing caught it.
    """
    cfg = MockConfig(); cfg.build()
    w = AADCMockValuationWorker(cfg); w.set_record_cashflows(True)
    scope = w.register_aggregation_scope("DESK")
    book = "T3:Bond:2000000:0.04:USD-SOFR::15-Jan-2024:13-Jan-2029"
    w.add_trades(book, [scope])
    w.add_trades(book, [scope])          # same id again
    opts = CalculateOptions(); opts.cashflow_detail = CashflowDetail.PER_FLOW
    w.calculate(opts)
    assert w.cashflow_count() == 2, "flows registered twice for one trade"
    pv = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE_BASE)).sum()
    assert pv == pytest.approx(w.get_price_by_scope(scope), rel=1e-9)


def test_add_trades_after_calculate_does_not_read_a_stale_accumulator():
    """Group definitions grow in add_trades(); the accumulators were sized only
    in calculate(). Reading aggregates in between looped over the NEW group count
    while indexing the OLD, shorter buffers.

    Asserts on the out-of-bounds read ITSELF, not on the reconciliation after the
    next calculate() — by then the resize has happened and the defect is
    invisible. Groups added since the last calculate() have been priced into
    nothing yet, so the only correct value for them is 0.0. Reading heap slack
    instead does not crash, which is why this needs an explicit assert: with
    MALLOC_PERTURB_=170 the new groups came back as 7.04569804e-315 and nan.

    Identifies the new groups by KEY, not by position. rollUpCashflowAggregates
    returns them from a std::map ordered by
    (scopeId, flowTypeIdx, currencyIdx, payDateSerial), so new groups interleave
    with old ones rather than appending. A positional tail slice only appeared to
    work because a second trade of a *different* product interns new flow types
    that happen to sort last; add a second trade of the same product with later
    pay dates and the new groups land at indices [5..9, 15..20], so the slice
    picks up already-priced rows and the test fails on correct code.
    """
    def keyed(w):
        a = w.get_cashflow_aggregates()
        keys = list(zip([str(t) for t in a["FlowType"]],
                        [str(c) for c in a["Currency"]],
                        [int(d) for d in a["PayDateSerial"]]))
        return a, dict(zip(keys, np.array(a["PresentValueBase"], dtype=float))), \
               dict(zip(keys, np.array(a["InflowCount"], dtype=np.int64)))

    cfg = MockConfig(); cfg.build()
    w = AADCMockValuationWorker(cfg); w.set_record_cashflows(True)
    scope = w.register_aggregation_scope("DESK")
    opts = CalculateOptions(); opts.cashflow_detail = CashflowDetail.PER_FLOW
    w.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", [scope])
    w.calculate(opts)
    _, before_pv, _ = keyed(w)

    # a second swap — same flow types, later pay dates — so the new groups
    # interleave and a positional slice would not find them
    w.add_trades("T2:Swap:500000:0.03:USD-SOFR::15-Jan-2024:13-Jan-2034", [scope])

    _, pv, cnt = keyed(w)                      # the read that used to go OOB
    fresh = [k for k in pv if k not in before_pv]
    assert fresh, "fixture no longer adds a group; test is vacuous"

    vals = np.array([pv[k] for k in fresh])
    assert np.isfinite(vals).all(), f"unfilled groups read non-finite: {vals}"
    assert (vals == 0.0).all(), f"unfilled groups read stale memory: {vals}"

    counts = np.array([cnt[k] for k in fresh])
    assert (counts == 0).all(), f"unfilled group counts read stale memory: {counts}"

    w.calculate(opts)
    pvsum = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE_BASE)).sum()
    assert pvsum == pytest.approx(w.get_price_by_scope(scope), rel=1e-9)


def test_incomplete_capture_is_flagged_not_silent():
    """A filtered report must SAY it is filtered.

    `include_past_cashflows` defaults to False in both backends, so a trade that
    started in the past has flows the pricer still values and the report omits.
    Measured on a 2020-start swap: flows 89,415 against an NPV of 289,415 — a
    200k discrepancy that looked exactly like a reconciliation bug.

    The invariant `sum(PV base) == NPV` holds only over a COMPLETE set, so the
    fix is not to force the filter off but to make the incompleteness visible.
    """
    def run(include_past):
        cfg = MockConfig(); cfg.build()
        w = AADCMockValuationWorker(cfg)
        w.set_record_cashflows(True)
        w.set_include_past_cashflows(include_past)
        scope = w.register_aggregation_scope("DESK")
        w.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2020:13-Jan-2029", [scope])
        opts = CalculateOptions(); opts.cashflow_detail = CashflowDetail.PER_FLOW
        w.calculate(opts)
        pv = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE_BASE)).sum()
        flags = np.array(w.get_cashflow_aggregates()["PartialCoverage"])
        return pv, w.get_price_by_scope(scope), flags

    pv, npv, flags = run(False)
    assert flags.all(), "filtered report did not set PartialCoverage"
    assert pv != pytest.approx(npv, rel=1e-9), "fixture no longer exercises the filter"

    pv, npv, flags = run(True)
    assert not flags.any(), "complete report wrongly marked partial"
    assert pv == pytest.approx(npv, rel=1e-9)


def test_masking_the_pv_field_is_flagged_as_not_reconciling():
    """The reconcile flag must account for the FIELD MASK, not just the filters.

    PresentValueBase is only marked as a kernel output when the caller asks for
    it. Mask it off and the flow rows keep whatever value they had at RECORDING
    time, because readFlowValue() has no output slot to read and falls back to
    the recorded one. So sum(PV base) freezes while the NPV moves with the
    market — the report silently stops reconciling.

    That is precisely what the flag exists to rule out, and it did not cover
    this case: measured with cashflowFields = Amount only, the sum stayed at
    89,396.46 while the NPV went to 79,492.43 after a tick, and the report was
    still flagged as guaranteed to reconcile.
    """
    def run(mask):
        cfg = MockConfig(); cfg.build()
        w = AADCMockValuationWorker(cfg)
        w.set_record_cashflows(True)
        w.set_include_past_cashflows(True)
        w.set_cashflow_fields(mask)
        scope = w.register_aggregation_scope("DESK")
        w.add_trades("T1:Swap:1000000:0.05:USD-SOFR::15-Jan-2024:13-Jan-2029", [scope])
        opts = CalculateOptions(); opts.cashflow_detail = CashflowDetail.PER_FLOW
        w.calculate(opts)
        partial = np.array(w.get_cashflow_aggregates()["PartialCoverage"])
        return w, scope, opts, partial

    # full mask: PV base is an output, the report reconciles and says so
    w, scope, opts, partial = run(FLOW_FIELDS_DEFAULT)
    assert not partial.any(), "complete report wrongly flagged partial"
    pv = np.array(w.get_flow_values(FlowAmountField.PRESENT_VALUE_BASE)).sum()
    assert pv == pytest.approx(w.get_price_by_scope(scope), rel=1e-9)

    # Any masked-off summed column breaks reconciliation, and must be flagged.
    # Not just the PV base: markField() early-returns for every cleared bit, so
    # that column keeps its recording-time value and freezes while the NPV moves.
    # Measured on this swap after a +100bp tick (NPV 89,396.46 -> 40,815.79):
    #   PVB only    -> Amount and PV both frozen
    #   PVB|Amount  -> PV frozen
    # both of which a PVB-only guard reported as clean.
    for mask, label in ((FLOW_FIELD_AMOUNT,                        "Amount only"),
                        (FLOW_FIELD_PRESENT_VALUE_BASE,            "PV base only"),
                        (FLOW_FIELD_PRESENT_VALUE_BASE
                         | FLOW_FIELD_AMOUNT,                      "PV base + Amount")):
        _, _, _, partial = run(mask)
        assert partial.all(), (
            f"{label}: a summed column is masked off, but the report still "
            f"claims it reconciles"
        )


def test_cancelled_trades_do_not_inflate_flow_counts():
    """weight 0 must drop the row, not accumulate a zero.

    `in = (cash >= 0.0)` is true for cash == 0.0, so a cancelled flow still
    incremented inflowCount — amounts were right, counts were not.
    """
    cfg = MockConfig(); cfg.build()
    w = AADCMockValuationWorker(cfg); w.set_record_cashflows(True)
    scope = w.register_aggregation_scope("DESK")
    ids = w.add_trades("T3:Bond:2000000:0.04:USD-SOFR::15-Jan-2024:13-Jan-2029", [scope])
    opts = CalculateOptions(); opts.cashflow_detail = CashflowDetail.PER_FLOW
    w.calculate(opts)
    before = np.array(w.get_cashflow_aggregates()["InflowCount"]).sum()
    w.cancel_trades(ids)
    w.calculate(opts)
    after = np.array(w.get_cashflow_aggregates()["InflowCount"]).sum()
    assert before > 0 and after == 0, f"cancelled flows still counted: {before} -> {after}"
