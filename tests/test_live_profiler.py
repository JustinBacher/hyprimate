#!/usr/bin/env python3
"""Exercise collector attribution and session boundaries without compositor dependencies."""
import json
import os
import subprocess
import sys
import unittest

PROBE = sys.argv.pop(1)
CASES = {
    item["case"]: item["report"]
    for item in map(json.loads, subprocess.check_output(
        [PROBE], text=True, env={**os.environ, "HYPRIMATE_OUTPUT_TIMING": "1"}
    ).splitlines())
}


def row(report, style):
    return next(item for item in report["styles"] if item["style"] == style)


class LiveProfilerTests(unittest.TestCase):
    def test_worker_overload_is_reported(self):
        paper = row(CASES["measured"], "paper")
        self.assertAlmostEqual(paper["worker_dropped_seconds"], 0.15)
        self.assertEqual(paper["worker_overload_events"], 3)
        self.assertEqual(paper["worker_stretch_timeouts"], 1)
        self.assertEqual(paper["worker_clipped_poses"], 3)

    def test_idle_collector_storage_is_compact(self):
        idle = CASES["idle_storage"]
        self.assertFalse(idle["enabled"])
        self.assertEqual(idle["styles"], [])
        self.assertLess(idle["memory"]["collector_storage_bytes"], 4096)
        running = CASES["idle_running"]
        self.assertTrue(running["enabled"])
        self.assertEqual(running["styles"], [])
        self.assertLess(running["memory"]["collector_storage_bytes"], 4096)
        self.assertGreater(CASES["measured"]["memory"]["collector_storage_bytes"], 131072)
        self.assertGreater(CASES["outside_bounded"]["memory"]["collector_storage_bytes"], 0)

    def test_stop_releases_dead_collector_buffers(self):
        self.assertLess(
            CASES["stopped"]["memory"]["collector_storage_bytes"],
            CASES["measured"]["memory"]["collector_storage_bytes"],
        )
        self.assertEqual(CASES["stopped"], CASES["stopped_again"])

    def test_bounded_aggregate_and_outside_capacities(self):
        bounded = CASES["frame_aggregate_bound"]
        self.assertEqual(bounded["dropped_frame_aggregates"], 88)
        self.assertLess(bounded["memory"]["collector_storage_bytes"], 262144)
        smoke = row(bounded, "smoke")
        self.assertEqual(smoke["frame_submission_cpu"]["samples"], 512)
        self.assertEqual(smoke["frame_gpu_query_sum"]["samples"], 0)
        timing = CASES["outside_bounded"]["output_timing"]
        self.assertEqual(len(timing["outside_intervals"]), 512)
        self.assertEqual(timing["outside_dropped"], 88)
        self.assertLess(CASES["outside_bounded"]["memory"]["collector_storage_bytes"], 65536)

    def test_disabled_and_reset_do_not_capture(self):
        self.assertFalse(CASES["disabled"]["enabled"])
        self.assertEqual(CASES["disabled"]["styles"], [])
        self.assertEqual(CASES["new_session"]["styles"], [])
        self.assertEqual(CASES["stale_scope"]["styles"], [])
        self.assertEqual(CASES["reset_stopped"]["styles"], [])
        self.assertFalse(CASES["reset_stopped"]["enabled"])
        self.assertEqual(CASES["reset_stopped"]["generation"] % 2, 0)
        self.assertNotEqual(
            CASES["reset_stopped"]["generation"], CASES["stopped"]["generation"])

    def test_styles_domains_phases_and_workers_remain_separate(self):
        report = CASES["measured"]
        paper, smoke, cube = (row(report, style) for style in ("paper", "smoke", "cube"))
        self.assertEqual((paper["domain"], paper["operation"]), ("window", "close"))
        self.assertEqual((cube["domain"], cube["operation"]), ("workspace", "transition"))
        self.assertEqual(paper["gpu"]["p50_ms"], 2)
        self.assertEqual(smoke["gpu"]["p50_ms"], 4)
        self.assertEqual(cube["gpu"]["p50_ms"], 6)
        for phase in ("update", "worker"):
            self.assertEqual(paper["cpu"][phase]["thread_cpu"]["samples"], 1)
            self.assertGreater(paper["cpu"][phase]["thread_cpu"]["mean_ms"], 0)
            self.assertEqual(paper["cpu"][phase]["wall"]["samples"], 1)
        self.assertEqual(smoke["cpu"]["update"]["thread_cpu"]["samples"], 0)

    def test_pacing_deduplicates_passes_and_excludes_idle_and_other_outputs(self):
        paper = row(CASES["measured"], "paper")
        self.assertEqual(paper["drawn_frames"], 5)
        self.assertEqual(paper["presentation_events"], 5)
        self.assertEqual(paper["draw_intervals"]["samples"], 2)
        self.assertEqual(paper["presentation_intervals"]["samples"], 2)
        self.assertEqual(paper["presentation_intervals"]["max_ms"], 30)
        self.assertEqual(paper["late_presentation_intervals"], 1)
        self.assertEqual(paper["estimated_missed_refreshes"], 2)

    def test_first_draw_receipt_is_stable_and_absent_without_draw(self):
        first = row(CASES["first_draw"], "paper")["first_draw_monotonic_ns"]
        self.assertIsInstance(first, int)
        self.assertGreater(first, 0)
        self.assertEqual(row(CASES["measured"], "paper")["first_draw_monotonic_ns"], first)
        self.assertIsNone(row(CASES["measured"], "smoke")["first_draw_monotonic_ns"])

    def test_stopping_freezes_samples(self):
        self.assertEqual(CASES["stopped"], CASES["stopped_again"])
        self.assertFalse(CASES["stopped"]["enabled"])
        self.assertEqual(CASES["measured"]["styles"], CASES["stopped"]["styles"])

    def test_memory_is_explicitly_shared_or_lower_bound(self):
        report = CASES["measured"]
        self.assertTrue(report["memory"]["available"])
        self.assertGreater(report["memory"]["baseline_rss_bytes"], 0)
        memory = row(report, "paper")["memory"]
        self.assertGreater(memory["process_rss_observed_max_bytes"], 0)
        self.assertEqual(memory["resource_samples"], 2)
        self.assertEqual(memory["known_cpu_resource_peak_bytes"], 1000)
        self.assertEqual(memory["known_gpu_resource_peak_bytes"], 3000)
        self.assertTrue(any("entire compositor" in note for note in report["notes"]))

    def test_retained_percentiles_and_session_totals_have_distinct_scopes(self):
        report = CASES["bounded"]
        gpu = row(report, "paper")["gpu"]
        self.assertEqual(gpu["samples"], 600)
        self.assertEqual(gpu["retained_samples"], 512)
        self.assertEqual(gpu["p50_ms"], 343)
        self.assertEqual(gpu["mean_ms"], 299.5)
        self.assertEqual(gpu["max_ms"], 599)
        self.assertEqual(report["gpu_dropped_samples"], 1)
        self.assertEqual(report["gpu_disjoint_events"], 1)
        self.assertEqual(report["gpu_status"], "disjoint")

    def test_rejected_presentation_breaks_interval_sequence(self):
        report = CASES["rejected"]
        self.assertEqual(report["rejected_presentation_events"], 1)
        self.assertEqual(row(report, "paper")["presentation_intervals"]["samples"], 0)


    def test_untimestamped_success_uses_separate_callback_series(self):
        report = CASES["untimestamped"]
        paper = row(report, "paper")
        self.assertEqual(report["rejected_presentation_events"], 0)
        self.assertEqual(paper["presentation_events"], 3)
        self.assertEqual(paper["untimestamped_presentation_events"], 3)
        self.assertEqual(paper["presentation_intervals"]["samples"], 0)
        self.assertEqual(paper["presentation_callback_intervals"]["samples"], 2)

    def test_unassociated_output_events_cannot_inherit_a_style(self):
        paper = row(CASES["unassociated"], "paper")
        self.assertEqual(paper["presentation_events"], 2)
        self.assertEqual(paper["presentation_intervals"]["samples"], 0)
        self.assertEqual(paper["presentation_callback_intervals"]["samples"], 0)

    def test_frame_work_aggregates_windows_and_async_results_by_output(self):
        pending = row(CASES["frame_pending"], "smoke")
        self.assertEqual(pending["frame_submission_cpu"]["samples"], 2)
        self.assertEqual(pending["frame_gpu_query_sum"]["samples"], 1)
        self.assertEqual(pending["frame_gpu_query_sum"]["mean_ms"], 7)
        complete = row(CASES["frame_complete"], "smoke")
        self.assertEqual(complete["frame_submission_cpu"]["samples"], 3)
        self.assertEqual(complete["frame_gpu_query_sum"]["samples"], 2)
        self.assertEqual(complete["frame_gpu_query_sum"]["mean_ms"], 6)
        self.assertEqual(complete["frame_gpu_incomplete"], 1)
        self.assertEqual(CASES["frame_stale"]["styles"], [])

    def test_outside_nested_scopes_collapse_to_outermost(self):
        timing = CASES["outside_nested"]["output_timing"]
        self.assertTrue(timing["enabled"])
        self.assertEqual(timing["outside_dropped"], 0)
        intervals = timing["outside_intervals"]
        self.assertEqual(len(intervals), 1)
        interval = intervals[0]
        self.assertEqual(interval["monitor"], 11)
        self.assertEqual(interval["operation"], "outer")
        self.assertEqual(interval["wall_ns"], interval["end_monotonic_ns"] - interval["start_monotonic_ns"])
        self.assertGreaterEqual(interval["thread_cpu_ns"], 0)

    def test_outside_scope_started_inside_output_is_skipped(self):
        timing = CASES["outside_inside_output"]["output_timing"]
        self.assertEqual(timing["outside_intervals"], [])
        self.assertEqual(timing["outside_dropped"], 0)

    def test_outside_scope_crossing_output_epoch_is_dropped(self):
        timing = CASES["outside_epoch_crossing"]["output_timing"]
        self.assertEqual(timing["outside_intervals"], [])
        self.assertEqual(timing["outside_dropped"], 1)

    def test_outside_scope_from_stale_generation_is_discarded(self):
        timing = CASES["outside_stale_scope"]["output_timing"]
        self.assertEqual(timing["outside_intervals"], [])
        self.assertEqual(timing["outside_dropped"], 0)

    def test_output_sample_raw_fields_are_exact_and_initial_not_double_counted(self):
        timing = CASES["outside_raw_fields"]["output_timing"]
        monitors = timing["monitors"]
        self.assertEqual(len(monitors), 1)
        self.assertEqual(monitors[0]["id"], 11)
        frames = monitors[0]["frames"]
        self.assertEqual(len(frames), 1)
        frame = frames[0]
        self.assertEqual(frame["start_monotonic_ns"], 1_000_000_000)
        self.assertEqual(frame["total_wall_ns"], 500_000_000)
        self.assertEqual(frame["end_monotonic_ns"], frame["start_monotonic_ns"] + frame["total_wall_ns"])
        self.assertEqual(frame["end_monotonic_ns"], 1_500_000_000)
        self.assertEqual(frame["wall_ns"], 300_000_000)
        self.assertEqual(frame["thread_cpu_ns"], 60_000_000)
        self.assertEqual(frame["terminal_finish_wall_ns"], 1_450_000_000)
        self.assertEqual(frame["total_thread_cpu_ns"], 100_000_000)
        self.assertEqual(frame["initial_finish_wall_ns"], 200_000_000)
        # Total includes the initial finish once; legacy wall excludes it.
        self.assertEqual(frame["total_wall_ns"], frame["wall_ns"] + frame["initial_finish_wall_ns"])

    def test_output_sample_from_stale_generation_is_discarded(self):
        timing = CASES["outside_stale_sample"]["output_timing"]
        self.assertEqual(timing["monitors"], [])

    def test_dynamic_outside_operation_names_are_owned(self):
        # The caller mutated the backing string after the first scope
        # closed; temporaries must not dangle.
        timing = CASES["outside_dynamic_operation"]["output_timing"]
        self.assertEqual(timing["outside_dropped"], 0)
        intervals = timing["outside_intervals"]
        self.assertEqual(len(intervals), 2)
        self.assertEqual(
            [interval["operation"] for interval in intervals],
            ["dynamic-before-record", "temporary-operation"],
        )
        timing = CASES["outside_long_operation"]["output_timing"]
        self.assertEqual(timing["outside_dropped"], 0)
        self.assertEqual(
            [interval["operation"] for interval in timing["outside_intervals"]],
            ["long" + "x" * 76],
        )

    def test_nonfinite_worker_overload_values_are_rejected(self):
        paper = row(CASES["overload_nonfinite"], "paper")
        self.assertEqual(paper["worker_dropped_seconds"], 0.125)
        self.assertEqual(paper["worker_overload_events"], 2)
        self.assertEqual(paper["worker_stretch_timeouts"], 1)
        self.assertEqual(paper["worker_clipped_poses"], 2)

    def test_concurrent_lifecycle_reports_are_coherent(self):
        # The probe itself exits nonzero (failing collection) if any racing
        # report was malformed or generation-incoherent, or stopped reports
        # diverged; reaching this case already proves completion. Pin the
        # deterministic quiesced generation it leaves behind.
        report = CASES["concurrent_lifecycle"]
        self.assertFalse(report["enabled"])
        self.assertEqual(report["generation"] % 2, 0)
        self.assertEqual(len(report["styles"]), 1)
        paper = row(report, "paper")
        self.assertEqual(paper["gpu"]["samples"], 1)
        self.assertEqual(paper["gpu"]["p50_ms"], 2)

    def test_concurrent_growth_reports_are_coherent(self):
        cases = [
            CASES[name]
            for name in sorted(
                (key for key in CASES if key.startswith("concurrent_growth_")),
                key=lambda key: int(key.rsplit("_", 1)[1]),
            )
        ]
        self.assertTrue(cases)
        previous_samples = 0
        previous_styles = 0
        for report in cases:
            self.assertTrue(report["enabled"])
            self.assertEqual(report["generation"] % 2, 1)
            self.assertGreaterEqual(len(report["styles"]), previous_styles)
            previous_styles = len(report["styles"])
            timing = report["output_timing"]
            self.assertLessEqual(len(timing["outside_intervals"]), 512)
            self.assertLessEqual(len(timing["monitors"]), 16)
            for style in report["styles"]:
                series = [
                    style["gpu"],
                    style["frame_submission_cpu"],
                    style["frame_gpu_query_sum"],
                    style["draw_intervals"],
                    style["presentation_intervals"],
                    style["presentation_callback_intervals"],
                ]
                series += [
                    item
                    for phase in style["cpu"].values()
                    for item in phase.values()
                ]
                for item in series:
                    self.assertEqual(
                        item["retained_samples"], min(item["samples"], 512))
            paper_samples = row(report, "paper")["gpu"]["samples"]
            self.assertGreaterEqual(paper_samples, previous_samples)
            previous_samples = paper_samples
        self.assertEqual(previous_samples, 401)
        self.assertEqual(previous_styles, 33)
        self.assertEqual(len(timing["monitors"]), 8)
        self.assertEqual(len(timing["outside_intervals"]), 400)


if __name__ == "__main__":
    unittest.main()
