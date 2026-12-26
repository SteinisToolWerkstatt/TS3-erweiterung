"""Windows integration test. Runs only against disposable TS3 profiles."""
import ctypes
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time
from contextlib import closing


IDS = {"16658", "16913", "16914", "17169", "17170"}


def fixture(profile):
    with closing(sqlite3.connect(profile / "settings.db")) as db, db:
        db.execute("CREATE TABLE Application(timestamp INTEGER, key VARCHAR UNIQUE, value VARCHAR)")
        db.execute("CREATE TABLE Notifications(timestamp INTEGER NOT NULL, key VARCHAR NOT NULL UNIQUE, value VARCHAR)")
        db.executemany("INSERT INTO Notifications VALUES (100,?,?)", [
            ("SoundPack", "default"), ("default/Disabled", "88000,16913"),
            ("Corp/Disabled", "19999,17170"), ("NotifyWhichSounds", "1")])


def values(profile):
    with closing(sqlite3.connect(profile / "settings.db")) as db:
        if not db.execute("SELECT 1 FROM sqlite_master WHERE name='Notifications'").fetchone():
            return {}
        return dict(db.execute("SELECT key,value FROM Notifications"))


def helper_run(helper, profile, mode):
    ini = profile / "kanalansage-namen.ini"
    ini.write_text(f"[Meldungen]\nPaket={mode}\n", encoding="utf-16")
    # A wait-only process handle, just like the TS3 plugin hands to the real helper.
    with subprocess.Popen([sys.executable, "-c", "import sys; sys.stdin.read()"],
                          stdin=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW) as host:
        api = ctypes.WinDLL("kernel32", use_last_error=True)
        api.OpenProcess.restype = ctypes.c_void_p
        handle = api.OpenProcess(0x00100000, True, host.pid)
        assert handle
        startup = subprocess.STARTUPINFO()
        startup.lpAttributeList = {"handle_list": [handle]}
        before = values(profile)
        try:
            with subprocess.Popen([str(helper), str(ini), str(handle)], startupinfo=startup,
                                  creationflags=subprocess.CREATE_NO_WINDOW) as child:
                time.sleep(0.1)
                assert child.poll() is None and values(profile) == before
                host.stdin.close()
                assert child.wait(timeout=15) == 0
        finally:
            api.CloseHandle(ctypes.c_void_p(handle))


def test_changes(helper):
    with tempfile.TemporaryDirectory(prefix="TS3-Meldungen-") as work:
        profile = Path(work)
        fixture(profile)
        original = values(profile)
        helper_run(helper, profile, "*")
        active = values(profile)
        assert set(active["default/Disabled"].split(",")) == IDS | {"88000"}
        assert active["Corp/Disabled"] == original["Corp/Disabled"]
        helper_run(helper, profile, "*")
        assert values(profile) == active
        # A manual, unrelated edit must survive switching packs and undo.
        with closing(sqlite3.connect(profile / "settings.db")) as db, db:
            db.execute("UPDATE Notifications SET value=value||',88111' WHERE key='default/Disabled'")
        helper_run(helper, profile, "pack/Corp")
        selected = values(profile)
        assert selected["default/Disabled"] == "88000,16913,88111"
        assert set(selected["Corp/Disabled"].split(",")) == IDS | {"19999"}
        helper_run(helper, profile, "!")
        restored = values(profile)
        assert restored == dict(original, **{"default/Disabled": "88000,16913,88111"})
        helper_run(helper, profile, "!")
        assert values(profile) == restored
        with closing(sqlite3.connect(profile / "settings.db")) as db, db:
            db.execute("DROP TABLE Notifications")
        helper_run(helper, profile, "*")
        assert set(values(profile)["default/Disabled"].split(",")) == IDS


if __name__ == "__main__":
    helper, smoke, dll, scratch = map(Path, sys.argv[1:])
    test_changes(helper)
    fixture(scratch)
    subprocess.run([str(smoke), str(dll), str(scratch)], check=True)
    # Native plugin shutdown must actually launch the helper for this profile.
    for _ in range(100):
        if set(values(scratch)["default/Disabled"].split(",")) == IDS | {"88000"}:
            break
        time.sleep(0.1)
    else:
        raise AssertionError("Native plugin did not apply settings after shutdown")
    print("TS3 notification setup: automatic, deferred, idempotent, pack switch, restore, fresh profile OK")
