"""The sync loop must rest between tries, also when nothing is signed in and no sync ever succeeds."""
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from sleeve_helper.sync import Syncer  # noqa: E402


class Conf:
    def get(self, key, default=None):
        return {"sync_hours": 6}.get(key, default)


class Store:
    def get(self, key, default=""):
        return default


def test_rests_when_nothing_syncs():
    runs = []

    class Counting(Syncer):
        def run(self):
            runs.append(1)

    s = Counting(Store(), Conf(), None, {})
    time.sleep(0.5)
    assert len(runs) == 1
    s.start()
    time.sleep(0.3)
    assert len(runs) == 2   # asked for: it runs at once
    s.stop()


if __name__ == "__main__":
    test_rests_when_nothing_syncs()
    print("ok")
