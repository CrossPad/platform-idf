import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import bench  # noqa: E402

SHARED = "/var/lib/crosspad-bench/bench.json"


def _status(lease=None, **extra):
    return {"path": SHARED, "shared": True,
            "devices": [{"device": "dev_1", "lease": lease}], **extra}


def test_a_free_board_names_the_table():
    ok, detail, _ = bench.lease_report(_status(), "dev_1", None)
    assert ok is True and detail == f"table {SHARED} (shared); free"


def test_a_per_user_table_is_named_as_such():
    ok, detail, _ = bench.lease_report(
        {"path": "/home/u/.local/state/crosspad-hil/bench.json", "shared": False,
         "devices": []}, "dev_1", None)
    assert ok is True and "(this user's own); free" in detail


def test_our_own_lease_passes():
    lease = {"holder": "me", "purpose": "smoke", "expires_at": "2026-12-23 01:40"}
    ok, detail, _ = bench.lease_report(_status(lease), "dev_1", "me")
    assert ok is True and "held by you (me)" in detail


def test_somebody_elses_lease_fails_with_the_claim_command():
    lease = {"holder": "guireg", "purpose": "rc check", "expires_at": "2026-12-23 01:40"}
    for holder in (None, "me"):
        ok, detail, fix = bench.lease_report(_status(lease), "dev_1", holder)
        assert ok is False and "claimed by guireg (rc check)" in detail
        assert "bench claim" in fix


def test_a_lease_outside_the_shared_table_fails():
    other = {"path": "/home/u/.local/state/crosspad-hil/bench.json",
             "leases": [{"device": "dev_1", "holder": "guireg",
                         "expires_at": "2026-12-23 01:40"}]}
    ok, detail, fix = bench.lease_report(_status(other_table=other), "dev_1", "me")
    assert ok is False and "claimed by guireg" in detail and other["path"] in detail
    assert "does not use the shared table" in fix
    # another board's lease there is not ours to worry about
    assert bench.lease_report(_status(other_table=other), "dev_2", "me")[0] is True


def test_an_error_from_crosspad_hil_is_shown_with_its_hint():
    status = {"ok": False, "error": {"code": "ENV", "message": "shared dir X is not safe",
                                     "hint": "sg crosspad-bench -c ..."}}
    ok, detail, fix = bench.lease_report(status, "dev_1", None)
    assert ok is False and detail == "ENV: shared dir X is not safe"
    assert fix == "sg crosspad-bench -c ..."


def test_an_older_crosspad_hil_without_the_field_still_reports():
    ok, detail, _ = bench.lease_report(
        {"path": SHARED, "devices": [{"device": "dev_1", "lease": None}]}, "dev_1", None)
    assert ok is True and detail == f"table {SHARED}; free"
    assert bench.lease_report(None, "dev_1", None)[0] is None
