import unittest

from pgsp_format import parse
from pgsp_solve import path_order, solve
from test_pgsp_project import profile
from test_pgsp_trace import trace


class SolverTest(unittest.TestCase):
    def setUp(self):
        self.data = profile((24, list(range(20))))
        self.path = [0, 4, 1, 5, 2, 3]

    def rows(self, sample, opposite=False, primary=False):
        first = list(range(6))
        second = first if opposite else self.path
        w = 0 if primary else 1
        return ([(v, 0, 0, 256, 0, sample, 3, w) for v in first] +
                [(v, i, 0, 0, 1, sample, 1, w) for i, v in enumerate(second)] +
                [(v, 0, 0, 259, 0, sample, 4, 4) for v in (9, 8, 7, 6, 11, 10)] +
                [(v, i, 0, 1, 1, sample, 0, 0) for i, v in enumerate(first) if primary])

    def test_weighted_merge_and_fixed_slots(self):
        rows = self.rows(1) + self.rows(2)
        log = trace(self.data, rows)
        out, reports = solve(self.data, log)
        self.assertEqual(len(reports), 1)
        self.assertEqual((out, reports), solve(self.data, log))
        self.assertEqual(list(parse(out)[0].order), self.path + list(range(6, 20)))
        self.assertEqual(out[-16:], self.data[-16:])

    def test_holdout_and_primary_veto(self):
        for rows in [self.rows(1) + self.rows(2, True),
                     self.rows(1, primary=True) + self.rows(2, primary=True),
                     self.rows(1)[:6] + self.rows(2)[:6]]:
            self.assertEqual(solve(self.data, trace(self.data, rows)), (self.data, []))

    def test_aggregate_gain_cannot_trade_away_primary_walk(self):
        rows = []
        for sample in (1, 2):
            rows.extend((v, v, 0, 0, 1, sample, 0, 0) for v in range(6))
            for consumer in (1, 2, 3):
                rows.extend((v, i, 0, consumer, 1, sample, 1, 0)
                            for i, v in enumerate(self.path))
        self.assertEqual(solve(self.data, trace(self.data, rows)), (self.data, []))

    def test_graph_cycle_and_ties(self):
        edges = {(2, 0): 3, (0, 2): 5, (1, 2): 5, (2, 1): 2}
        self.assertEqual(list(path_order([1, 2, 0], edges)), [0, 2, 1])

    def test_bad_evidence(self):
        with self.assertRaisesRegex(ValueError, "two sampled"):
            solve(self.data, trace(self.data, self.rows(1)))
        with self.assertRaisesRegex(ValueError, "conflicting"):
            solve(self.data, trace(self.data, self.rows(1) + self.rows(2, primary=True)))
