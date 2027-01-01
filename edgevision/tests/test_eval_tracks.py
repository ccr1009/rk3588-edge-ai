"""小型关联日志夹具，仅测试统计口径，不参与实测。"""
import importlib.util
import unittest

from scripts.eval_tracks import audit, evaluate


def sample(frame, stage=None, identity=1):
    cars = [] if stage is None else [
        dict(index=0, box=[0, 0, 10, 10], score=.15 if stage == "low" else .6,
             stage=stage, id=identity)]
    return dict(frame_id=frame, epoch=0, seq=frame-1, t_ms=(frame-1)*40, cars=cars,
                reset=False, high=.25, low=.1, use_low=True)


class AuditTest(unittest.TestCase):
    def test_only_contiguous_low_run_is_bridged(self):
        rows = [sample(1), sample(2, "high"), sample(3, "low"), sample(4, "low"),
                sample(5, "high"), sample(6, "low"), sample(7), sample(8, "high")]
        result = audit(rows)
        self.assertEqual((result["low_run_count"], result["back_to_high"],
                          result["bridged_frames"], result["one_frame_gaps"]), (2, 1, 2, 1))

    def test_reject_low_birth_and_duplicates(self):
        with self.assertRaises(ValueError):
            audit([sample(1), sample(2, "low")])
        row = sample(2, "high")
        row["cars"] *= 2
        with self.assertRaises(ValueError):
            audit([sample(1), row])

    def test_reset_id_namespace(self):
        rows = [sample(1), sample(2, "high"), sample(1), sample(2, "high")]
        for row in rows[2:]:
            row["epoch"] = 1
            row["frame_id"] += 2
        self.assertEqual(audit(rows)["gap_count"], 0)
        self.assertEqual(audit(rows)["confirmed_ids"], 2)

    @unittest.skipUnless(importlib.util.find_spec("scipy"), "GT matching uses SciPy")
    def test_gt_occlusion_and_switch(self):
        rows = [sample(1), sample(2, "high"), sample(3), sample(4, "high"), sample(5, "high", 2)]
        visible = dict(cars=[dict(id=11, box=[0, 0, 10, 10])])
        truth = [dict(cars=[]), visible, dict(cars=[], occluded=[11]), visible, visible]
        result = evaluate(rows, truth)
        self.assertEqual((result["matched"], result["coverage"], result["recovery_rate"]), (3, 1, 1))
        self.assertEqual(result["switches"], [dict(frame=5, gt=11, old=1, new=2)])
        self.assertIsNone(evaluate([rows[0]], [truth[0]])["recovery_rate"])


if __name__ == "__main__":
    unittest.main()
