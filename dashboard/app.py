"""
AADC LiveRisk Dashboard — FastAPI middleware

Connects to Hazelcast, deserializes binary blobs from HazelcastResultStorage,
serves JSON via REST and pushes live updates via WebSocket.

Usage:
    python3 -m uvicorn app:app --host 0.0.0.0 --port 5050
"""

import asyncio
import json
import logging
import struct
import time
from contextlib import asynccontextmanager
from pathlib import Path
from typing import Any

import hazelcast
from fastapi import FastAPI, Query, WebSocket, WebSocketDisconnect
from fastapi.responses import FileResponse, JSONResponse

logger = logging.getLogger("liverisk-dashboard")
logging.basicConfig(level=logging.INFO)

# ---------------------------------------------------------------------------
# Globals
# ---------------------------------------------------------------------------
hz_client: hazelcast.HazelcastClient | None = None
hz_map = None
ws_clients: set[WebSocket] = set()

MAP_NAME = "liverisk_test"
HZ_CLUSTER = "liverisk-cluster"
HZ_ADDRESS = "127.0.0.1:5701"

# Name map cache (refreshed periodically)
_name_cache: dict[str, Any] | None = None
_name_cache_time: float = 0.0
_NAME_CACHE_TTL = 5.0  # seconds


# ---------------------------------------------------------------------------
# Binary deserialization helpers (little-endian, matches C++ HazelcastResultStorage)
# ---------------------------------------------------------------------------

def _bytes(val) -> bytes:
    """Normalize hazelcast value to bytes."""
    if isinstance(val, (bytes, bytearray)):
        return bytes(val)
    if isinstance(val, list):
        # hazelcast-python-client may return list of signed int8
        return bytes(b & 0xFF for b in val)
    return bytes(val)


def decode_calculation_id(raw) -> int:
    buf = _bytes(raw)
    return struct.unpack_from("<q", buf, 0)[0]


def decode_scope_pricing(raw) -> float:
    buf = _bytes(raw)
    return struct.unpack_from("<d", buf, 0)[0]


def decode_id_value_list(raw) -> list[dict]:
    """Decode [int32 n][int64 id x n][double val x n] → [{id, value}]."""
    buf = _bytes(raw)
    n = struct.unpack_from("<i", buf, 0)[0]
    off = 4
    ids = []
    for _ in range(n):
        ids.append(struct.unpack_from("<q", buf, off)[0])
        off += 8
    values = []
    for _ in range(n):
        values.append(struct.unpack_from("<d", buf, off)[0])
        off += 8
    return [{"id": i, "value": v} for i, v in zip(ids, values)]


def decode_trade_pricing(raw) -> list[dict]:
    """Decode [int32 n][int64 tradeId x n][double npv x n]."""
    return decode_id_value_list(raw)


def decode_trade_risk(raw) -> dict:
    """Decode [int32 nT][int32 nB][int64 tradeId x nT][int64 bucketId x nB][double matrix nT*nB]."""
    buf = _bytes(raw)
    nT = struct.unpack_from("<i", buf, 0)[0]
    nB = struct.unpack_from("<i", buf, 4)[0]
    off = 8

    trade_ids = []
    for _ in range(nT):
        trade_ids.append(struct.unpack_from("<q", buf, off)[0])
        off += 8
    bucket_ids = []
    for _ in range(nB):
        bucket_ids.append(struct.unpack_from("<q", buf, off)[0])
        off += 8

    # Row-major: trade_ids x bucket_ids
    matrix = []
    for t in range(nT):
        row = []
        for b in range(nB):
            row.append(struct.unpack_from("<d", buf, off)[0])
            off += 8
        matrix.append(row)

    return {"tradeIds": trade_ids, "bucketIds": bucket_ids, "matrix": matrix}


def decode_trade_mapping(raw) -> list[dict]:
    """Decode [int32 n][{int64 tradeId, int64 packId, int32 idx} x n]."""
    buf = _bytes(raw)
    n = struct.unpack_from("<i", buf, 0)[0]
    off = 4
    entries = []
    for _ in range(n):
        tid = struct.unpack_from("<q", buf, off)[0]; off += 8
        pid = struct.unpack_from("<q", buf, off)[0]; off += 8
        idx = struct.unpack_from("<i", buf, off)[0]; off += 4
        entries.append({"tradeId": tid, "packId": pid, "indexInPack": idx})
    return entries


def _decode_json_meta(key: str) -> dict | None:
    """Read a Meta:* key from Hazelcast and decode as JSON."""
    raw = hz_map.get(key)
    if raw is None:
        return None
    return json.loads(_bytes(raw).decode("utf-8"))


# ---------------------------------------------------------------------------
# Name metadata
# ---------------------------------------------------------------------------

def get_name_maps() -> dict[str, Any]:
    """Read Meta:* keys from Hazelcast, cached for _NAME_CACHE_TTL seconds."""
    global _name_cache, _name_cache_time
    now = time.time()
    if _name_cache is not None and (now - _name_cache_time) < _NAME_CACHE_TTL:
        return _name_cache

    result: dict[str, Any] = {
        "scopeNames": _decode_json_meta("Meta:ScopeNames") or {},
        "bucketNames": _decode_json_meta("Meta:BucketNames") or {},
        "sensitivityNames": _decode_json_meta("Meta:SensitivityNames") or {},
        "tradeNames": _decode_json_meta("Meta:TradeNames") or {},
        "tradeScopes": _decode_json_meta("Meta:TradeScopes") or {},
    }
    _name_cache = result
    _name_cache_time = now
    return result


# ---------------------------------------------------------------------------
# Data assembly
# ---------------------------------------------------------------------------

async def get_all_keys() -> list[str]:
    keys = hz_map.key_set()
    return sorted(str(k) for k in keys)


async def get_calculation_id() -> int | None:
    val = hz_map.get("CalculationId")
    if val is None:
        return None
    return decode_calculation_id(val)


async def build_scopes_response() -> dict:
    calc_id = await get_calculation_id()
    keys = await get_all_keys()
    names = get_name_maps()

    # Discover scope IDs from keys like "Scope:1:pricing"
    scope_ids = set()
    for k in keys:
        if k.startswith("Scope:") and k.endswith(":pricing"):
            scope_ids.add(int(k.split(":")[1]))

    scopes = []
    for sid in sorted(scope_ids):
        scope_data: dict[str, Any] = {"scopeId": sid}

        # Add scope name
        scope_name = names["scopeNames"].get(str(sid))
        if scope_name:
            scope_data["name"] = scope_name

        # NPV
        pricing_val = hz_map.get(f"Scope:{sid}:pricing")
        if pricing_val is not None:
            scope_data["npv"] = decode_scope_pricing(pricing_val)

        # Bucketed risk
        risk_val = hz_map.get(f"Scope:{sid}:risk")
        if risk_val is not None:
            buckets = decode_id_value_list(risk_val)
            # Enrich with names
            for b in buckets:
                bname = names["bucketNames"].get(str(b["id"]))
                if bname:
                    b["name"] = bname
            scope_data["buckets"] = buckets

        # Sensitivities
        sensi_val = hz_map.get(f"Scope:{sid}:sensitivities")
        if sensi_val is not None:
            sensitivities = decode_id_value_list(sensi_val)
            for s in sensitivities:
                sname = names["sensitivityNames"].get(str(s["id"]))
                if sname:
                    s["name"] = sname
            scope_data["sensitivities"] = sensitivities

        scopes.append(scope_data)

    return {
        "calculationId": calc_id,
        "scopes": scopes,
        "names": {
            "buckets": names["bucketNames"],
            "scopes": names["scopeNames"],
        },
        "timestamp": time.time(),
    }


async def build_trades_response(scope_id: int | None = None) -> dict:
    """Build trade response. If scope_id is given, filter to trades in that scope."""
    names = get_name_maps()

    # If scope filtering, get the set of trade IDs in that scope
    scope_trade_ids: set[int] | None = None
    if scope_id is not None:
        trade_scopes = names["tradeScopes"]
        scope_trade_ids = set()
        for tid_str, sids in trade_scopes.items():
            if scope_id in sids:
                scope_trade_ids.add(int(tid_str))

    keys = await get_all_keys()

    # Discover pack IDs
    pack_ids = set()
    for k in keys:
        if k.startswith("Trade:") and k.endswith(":pricing"):
            pack_ids.add(int(k.split(":")[1]))

    # Flat trade list when scope filtering, pack-grouped otherwise
    all_trades: list[dict] = []

    for pid in sorted(pack_ids):
        pricing_val = hz_map.get(f"Trade:{pid}:pricing")
        if pricing_val is None:
            continue
        trade_pricing = decode_trade_pricing(pricing_val)

        risk_val = hz_map.get(f"Trade:{pid}:risk")
        risk_data = None
        if risk_val is not None:
            risk_data = decode_trade_risk(risk_val)

        for i, tp in enumerate(trade_pricing):
            tid = tp["id"]

            # Filter by scope if requested
            if scope_trade_ids is not None and tid not in scope_trade_ids:
                continue

            trade: dict[str, Any] = {"tradeId": tid, "npv": tp["value"], "packId": pid}

            # Trade name
            tname = names["tradeNames"].get(str(tid))
            if tname:
                trade["name"] = tname

            # Trade scopes
            trade_scope_ids = names["tradeScopes"].get(str(tid), [])
            trade_scope_names = []
            for tsid in trade_scope_ids:
                sn = names["scopeNames"].get(str(tsid), str(tsid))
                trade_scope_names.append(sn)
            trade["scopes"] = trade_scope_names

            # Buckets
            if risk_data is not None:
                buckets = []
                for j, bid in enumerate(risk_data["bucketIds"]):
                    entry: dict[str, Any] = {"id": bid, "value": risk_data["matrix"][i][j]}
                    bname = names["bucketNames"].get(str(bid))
                    if bname:
                        entry["name"] = bname
                    buckets.append(entry)
                trade["buckets"] = buckets

            all_trades.append(trade)

    if scope_id is not None:
        return {"trades": all_trades, "scopeId": scope_id}
    else:
        # Group by pack for backwards compatibility
        packs_map: dict[int, list] = {}
        for t in all_trades:
            pid = t.pop("packId", 0)
            packs_map.setdefault(pid, []).append(t)
        packs = [{"packId": pid, "trades": trades} for pid, trades in sorted(packs_map.items())]
        return {"packs": packs}


async def build_single_trade_pack(pack_id: int) -> dict:
    names = get_name_maps()
    pack_data: dict[str, Any] = {"packId": pack_id, "trades": []}

    pricing_val = hz_map.get(f"Trade:{pack_id}:pricing")
    if pricing_val is not None:
        trade_pricing = decode_trade_pricing(pricing_val)

        risk_val = hz_map.get(f"Trade:{pack_id}:risk")
        risk_data = None
        if risk_val is not None:
            risk_data = decode_trade_risk(risk_val)

        for i, tp in enumerate(trade_pricing):
            trade: dict[str, Any] = {"tradeId": tp["id"], "npv": tp["value"]}

            tname = names["tradeNames"].get(str(tp["id"]))
            if tname:
                trade["name"] = tname

            if risk_data is not None:
                buckets = []
                for j, bid in enumerate(risk_data["bucketIds"]):
                    entry: dict[str, Any] = {"id": bid, "value": risk_data["matrix"][i][j]}
                    bname = names["bucketNames"].get(str(bid))
                    if bname:
                        entry["name"] = bname
                    buckets.append(entry)
                trade["buckets"] = buckets
            pack_data["trades"].append(trade)

    return pack_data


# ---------------------------------------------------------------------------
# WebSocket broadcast
# ---------------------------------------------------------------------------

async def broadcast_update():
    global ws_clients
    if not ws_clients:
        return
    try:
        data = await build_scopes_response()

        # Read C++ timings from Meta:Timings
        timings = {}
        raw = hz_map.get("Meta:Timings")
        if raw:
            timings = json.loads(_bytes(raw).decode("utf-8"))

        timings["pullEndMs"] = int(time.time() * 1000)

        ws_send_ms = int(time.time() * 1000)
        timings["wsSendMs"] = ws_send_ms

        msg = {"type": "update", "data": data, "timings": timings}
        dead = set()
        for ws in ws_clients:
            try:
                await ws.send_json(msg)
            except Exception:
                dead.add(ws)
        ws_clients -= dead
    except Exception as e:
        logger.error(f"Broadcast error: {e}")


# ---------------------------------------------------------------------------
# Hazelcast entry listener
# ---------------------------------------------------------------------------

_debounce_task: asyncio.Task | None = None
_event_loop: asyncio.AbstractEventLoop | None = None


def _on_entry_event(event):
    """Called by hazelcast client thread on any map entry change."""
    global _debounce_task, _event_loop
    key = event.key
    # Only trigger full broadcast when CalculationId is updated (marks end of endStore)
    if key != "CalculationId":
        return
    if _event_loop is None:
        return

    async def _debounced():
        await asyncio.sleep(0.1)  # Small debounce
        await broadcast_update()

    def schedule():
        global _debounce_task
        if _debounce_task and not _debounce_task.done():
            _debounce_task.cancel()
        _debounce_task = _event_loop.create_task(_debounced())

    _event_loop.call_soon_threadsafe(schedule)


# ---------------------------------------------------------------------------
# App lifecycle
# ---------------------------------------------------------------------------

@asynccontextmanager
async def lifespan(app: FastAPI):
    global hz_client, hz_map, _event_loop
    _event_loop = asyncio.get_running_loop()

    logger.info(f"Connecting to Hazelcast at {HZ_ADDRESS}, map={MAP_NAME}")
    hz_client = hazelcast.HazelcastClient(
        cluster_name=HZ_CLUSTER,
        cluster_members=[HZ_ADDRESS],
    )
    hz_map = hz_client.get_map(MAP_NAME).blocking()

    # Register entry listener for live updates
    hz_map.add_entry_listener(
        include_value=False,
        added_func=_on_entry_event,
        updated_func=_on_entry_event,
    )
    logger.info("Hazelcast connected, entry listener registered")

    yield

    logger.info("Shutting down Hazelcast client")
    if hz_client:
        hz_client.shutdown()
    _event_loop = None


app = FastAPI(title="AADC LiveRisk Dashboard", lifespan=lifespan)


# ---------------------------------------------------------------------------
# REST endpoints
# ---------------------------------------------------------------------------

@app.get("/")
async def serve_index():
    return FileResponse(Path(__file__).parent / "index.html", media_type="text/html")


@app.get("/api/status")
async def api_status():
    calc_id = await get_calculation_id()
    keys = await get_all_keys()
    scope_count = sum(1 for k in keys if k.startswith("Scope:") and k.endswith(":pricing"))
    pack_count = sum(1 for k in keys if k.startswith("Trade:") and k.endswith(":pricing"))
    return {
        "connected": hz_client is not None,
        "calculationId": calc_id,
        "timestamp": time.time(),
        "scopeCount": scope_count,
        "packCount": pack_count,
    }


@app.get("/api/names")
async def api_names():
    return JSONResponse(get_name_maps())


@app.get("/api/scopes")
async def api_scopes():
    return JSONResponse(await build_scopes_response())


@app.get("/api/scope/{scope_id}")
async def api_scope(scope_id: int):
    pricing_val = hz_map.get(f"Scope:{scope_id}:pricing")
    if pricing_val is None:
        return JSONResponse({"error": f"Scope {scope_id} not found"}, status_code=404)

    names = get_name_maps()
    scope_data: dict[str, Any] = {"scopeId": scope_id}
    scope_name = names["scopeNames"].get(str(scope_id))
    if scope_name:
        scope_data["name"] = scope_name
    scope_data["npv"] = decode_scope_pricing(pricing_val)

    risk_val = hz_map.get(f"Scope:{scope_id}:risk")
    if risk_val is not None:
        buckets = decode_id_value_list(risk_val)
        for b in buckets:
            bname = names["bucketNames"].get(str(b["id"]))
            if bname:
                b["name"] = bname
        scope_data["buckets"] = buckets

    sensi_val = hz_map.get(f"Scope:{scope_id}:sensitivities")
    if sensi_val is not None:
        sensitivities = decode_id_value_list(sensi_val)
        for s in sensitivities:
            sname = names["sensitivityNames"].get(str(s["id"]))
            if sname:
                s["name"] = sname
        scope_data["sensitivities"] = sensitivities

    return scope_data


@app.get("/api/trades")
async def api_trades(scope: int | None = Query(default=None)):
    return JSONResponse(await build_trades_response(scope_id=scope))


@app.get("/api/trades/{pack_id}")
async def api_trades_pack(pack_id: int):
    return JSONResponse(await build_single_trade_pack(pack_id))


@app.get("/api/keys")
async def api_keys():
    keys = await get_all_keys()
    return {"keys": keys, "count": len(keys)}


# ---------------------------------------------------------------------------
# WebSocket endpoint
# ---------------------------------------------------------------------------

@app.websocket("/ws")
async def websocket_endpoint(ws: WebSocket):
    await ws.accept()
    ws_clients.add(ws)
    logger.info(f"WebSocket client connected ({len(ws_clients)} total)")
    try:
        # Send initial data
        data = await build_scopes_response()
        await ws.send_json({"type": "update", "data": data})
        # Keep alive — wait for client messages (ping/close)
        while True:
            msg = await ws.receive_text()
            if msg == "refresh":
                data = await build_scopes_response()
                await ws.send_json({"type": "update", "data": data})
    except WebSocketDisconnect:
        pass
    finally:
        ws_clients.discard(ws)
        logger.info(f"WebSocket client disconnected ({len(ws_clients)} total)")
