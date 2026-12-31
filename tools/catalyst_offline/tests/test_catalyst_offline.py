"""Synthetic offline tests. No game, no input, no screen capture.

Run from the repository root:
    python -m unittest discover -s tools/catalyst_offline/tests -v
"""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from tools.catalyst_offline.gates import evaluate_comparison, evaluate_run
from tools.catalyst_offline.screen_state import (
    NavigationMachine,
    Observation,
    ScreenState,
    manifest_digest,
    validate_template_manifest,
)
from tools.catalyst_offline.telemetry_percentiles import (
    analyze_file,
    compare,
    percentile,
    slowest_fraction_mean,
    summarize,
)

S = ScreenState


def obs(state, t, conf=0.99, alive=True, item=None):
    return Observation(state, conf, t, process_alive=alive, highlighted_item=item)


def feed(machine, state, start_t, count=3, **kw):
    for i in range(count):
        machine.observe(obs(state, start_t + i, **kw))
    return machine


def happy_machine():
    m = NavigationMachine()
    feed(m, S.PRESS_START, 1)
    feed(m, S.MAIN_MENU, 10, item="continue_career")
    feed(m, S.LOADING, 20)
    feed(m, S.GAMEPLAY, 40)
    return m


class NavigationTest(unittest.TestCase):
    def test_happy_path_reaches_gameplay_and_allows_timing(self):
        m = happy_machine()
        self.assertIs(m.state, S.GAMEPLAY)
        self.assertTrue(m.timing_allowed)
        self.assertEqual(m.permitted_action(), "skating_input")
        self.assertEqual(
            [s for s, _ in m.history],
            [S.UNKNOWN, S.PRESS_START, S.MAIN_MENU, S.LOADING, S.GAMEPLAY],
        )

    def test_no_input_or_timing_before_gameplay(self):
        m = NavigationMachine()
        self.assertIsNone(m.permitted_action())
        self.assertFalse(m.timing_allowed)
        feed(m, S.PRESS_START, 1)
        self.assertEqual(m.permitted_action(), "press_start")
        m.mark_action_issued()
        self.assertIsNone(m.permitted_action())  # issued once, no spam
        feed(m, S.MAIN_MENU, 10, item="continue_career")
        self.assertEqual(m.permitted_action(), "select_continue_career")
        feed(m, S.LOADING, 20)
        self.assertIsNone(m.permitted_action())  # wait only while loading
        self.assertFalse(m.timing_allowed)

    def test_single_frame_and_low_confidence_never_advance(self):
        m = NavigationMachine()
        m.observe(obs(S.PRESS_START, 1))
        self.assertIs(m.state, S.UNKNOWN)
        feed(m, S.PRESS_START, 2, count=3, conf=0.50)
        self.assertIs(m.state, S.UNKNOWN)
        # Streak resets on an unknown frame between confirmations.
        m.observe(obs(S.PRESS_START, 10))
        m.observe(obs(S.PRESS_START, 11))
        m.observe(obs(S.UNKNOWN, 12))
        m.observe(obs(S.PRESS_START, 13))
        self.assertIs(m.state, S.UNKNOWN)

    def test_menu_without_continue_career_highlight_never_confirms(self):
        m = NavigationMachine()
        feed(m, S.PRESS_START, 1)
        feed(m, S.MAIN_MENU, 10, item="options")
        self.assertIs(m.state, S.PRESS_START)
        feed(m, S.MAIN_MENU, 20, item=None)
        self.assertIs(m.state, S.PRESS_START)

    def test_process_death_aborts_and_forbids_all_input(self):
        # The 2026-12-30 crash: inputs must stop the moment the game dies.
        m = happy_machine()
        m.observe(obs(S.GAMEPLAY, 100, alive=False))
        self.assertTrue(m.aborted)
        self.assertEqual(m.abort_reason, "process_died")
        self.assertIsNone(m.permitted_action())
        self.assertFalse(m.timing_allowed)
        feed(m, S.GAMEPLAY, 110)  # aborted is terminal
        self.assertTrue(m.aborted)

    def test_unexpected_state_aborts_instead_of_pushing_through(self):
        m = NavigationMachine()
        feed(m, S.PRESS_START, 1)
        # Gameplay straight from Press START means navigation went wrong.
        feed(m, S.GAMEPLAY, 10)
        self.assertTrue(m.aborted)
        self.assertIn("unexpected_state_gameplay", m.abort_reason)

    def test_state_timeout_aborts(self):
        m = NavigationMachine(timeouts_s={**NavigationMachine().timeouts_s,
                                          S.LOADING: 5.0})
        feed(m, S.PRESS_START, 1)
        feed(m, S.MAIN_MENU, 10, item="continue_career")
        feed(m, S.LOADING, 20)  # entered loading at t=22
        m.observe(obs(S.LOADING, 100))
        self.assertTrue(m.aborted)
        self.assertEqual(m.abort_reason, "timeout_in_loading")


def valid_manifest():
    def entry(state, **extra):
        base = {
            "state": state,
            "source_screenshot_sha256": "a" * 64,
            "roi": [0.1, 0.1, 0.9, 0.9],
            "threshold": 0.92,
            "capture_resolution": [1920, 1080],
        }
        base.update(extra)
        return base

    return {"schema": 1, "templates": [
        entry("press_start"),
        entry("main_menu", highlighted_item="continue_career"),
        entry("loading"),
        entry("gameplay"),
    ]}


class ManifestTest(unittest.TestCase):
    def test_valid_manifest_and_stable_digest(self):
        manifest = valid_manifest()
        self.assertEqual(validate_template_manifest(manifest), [])
        self.assertEqual(manifest_digest(manifest), manifest_digest(valid_manifest()))

    def test_manifest_problems_are_named(self):
        manifest = valid_manifest()
        manifest["templates"] = manifest["templates"][:2]  # drop loading/gameplay
        manifest["templates"][0]["source_screenshot_sha256"] = "not-a-hash"
        manifest["templates"][1]["highlighted_item"] = "options"
        problems = validate_template_manifest(manifest)
        self.assertTrue(any("sha256" in p for p in problems))
        self.assertTrue(any("continue_career" in p for p in problems))
        self.assertTrue(any("missing templates" in p for p in problems))


class TelemetryTest(unittest.TestCase):
    def test_percentile_and_tail_mean_known_values(self):
        values = [float(v) for v in range(1, 101)]  # 1..100 ms
        self.assertAlmostEqual(percentile(values, 0.50), 50.5)
        self.assertAlmostEqual(percentile(values, 0.99), 99.01)
        self.assertAlmostEqual(slowest_fraction_mean(values, 0.01), 100.0)
        self.assertAlmostEqual(slowest_fraction_mean(values, 0.10), 95.5)

    def test_summarize_known_cadence(self):
        result = summarize([20.0] * 100)
        self.assertEqual(result["frames"], 100)
        self.assertAlmostEqual(result["effective_guest_swap_fps"], 50.0)
        self.assertAlmostEqual(result["percentiles_ms"]["p99"], 20.0)
        self.assertEqual(result["frames_over_ms"]["50.0"], 0)
        with self.assertRaises(ValueError):
            summarize([])

    def test_analyze_csv_window_and_partial_tail(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "frames.csv"
            path.write_text(
                "frame_time_us\n0\n20000\n20000\n40000\n9999,", encoding="utf-8")
            result = analyze_file(path)
            self.assertEqual(result["frames"], 3)
            self.assertTrue(result["incomplete_tail_discarded"])
            self.assertAlmostEqual(result["frame_ms"]["maximum"], 40.0)
            windowed = analyze_file(path, start_seconds=0.04, end_seconds=0.08)
            self.assertEqual(windowed["frames"], 1)
            bad = Path(tmp) / "bad.csv"
            bad.write_text("nope\n1\n", encoding="utf-8")
            with self.assertRaises(ValueError):
                analyze_file(bad)

    def test_compare_reports_deltas_without_a_verdict(self):
        with tempfile.TemporaryDirectory() as tmp:
            paths = []
            for name, us in (("a.csv", 20000), ("b.csv", 25000)):
                p = Path(tmp) / name
                p.write_text("frame_time_us\n" + f"{us}\n" * 50, encoding="utf-8")
                paths.append(p)
            delta = compare(analyze_file(paths[0]), analyze_file(paths[1]))
            self.assertAlmostEqual(delta["mean_frame_ms"]["delta"], 5.0)
            self.assertIn("none", delta["verdict"])


def valid_evidence(**overrides):
    evidence = {
        "evidence_source": "autonomous_driver",
        "process_alive_throughout": True,
        "focused_throughout": True,
        "state_history": ["press_start", "main_menu", "loading", "gameplay"],
        "abort_reason": None,
        "inputs": [
            {"state": "press_start", "action": "press_start", "at_seconds": 5},
            {"state": "main_menu", "action": "select_continue_career", "at_seconds": 12},
            {"state": "gameplay", "action": "skating_input", "at_seconds": 60},
        ],
        "gameplay_confirmed_at_seconds": 55.0,
        "timing_started_at_seconds": 55.0,
        "gameplay_seconds": 180.0,
        "frames_in_window": 9000,
        "config": {
            "backend": "d3d11", "adapter": "GTX 570", "optimizations": "all",
            "render_scale": 1, "frame_rate_mode": "unlimited",
            "template_manifest_sha256": "b" * 64,
        },
    }
    evidence.update(overrides)
    return evidence


class GatesTest(unittest.TestCase):
    def test_valid_run_passes(self):
        report = evaluate_run(valid_evidence())
        self.assertTrue(report.valid, report.failures)

    def test_20261230_failure_modes_are_invalid(self):
        # Blind inputs after the crash.
        report = evaluate_run(valid_evidence(
            process_alive_throughout=False,
            abort_reason="process_died",
            inputs=[{"state": "aborted", "action": "skating_input", "at_seconds": 9}],
        ))
        self.assertFalse(report.valid)
        self.assertTrue(any("process_not_alive" in f for f in report.failures))
        self.assertTrue(any("input_in_forbidden_state" in f for f in report.failures))
        # Skating keys scrolling the menu.
        report = evaluate_run(valid_evidence(inputs=[
            {"state": "main_menu", "action": "skating_input", "at_seconds": 9}]))
        self.assertTrue(any("skating_input_outside_gameplay" in f
                            for f in report.failures))
        # Timing before confirmed gameplay, and a manual screenshot as evidence.
        report = evaluate_run(valid_evidence(timing_started_at_seconds=10.0))
        self.assertTrue(any("timing_started_before" in f for f in report.failures))
        report = evaluate_run(valid_evidence(evidence_source="manual_screenshot"))
        self.assertFalse(report.valid)

    def test_short_or_thin_windows_are_invalid(self):
        self.assertFalse(evaluate_run(valid_evidence(frames_in_window=100)).valid)
        self.assertFalse(evaluate_run(valid_evidence(gameplay_seconds=5)).valid)
        self.assertFalse(evaluate_run(valid_evidence(
            state_history=["press_start", "gameplay"])).valid)

    def test_comparison_needs_three_matched_runs(self):
        runs = [valid_evidence() for _ in range(3)]
        self.assertTrue(evaluate_comparison(runs).valid)
        self.assertFalse(evaluate_comparison(runs[:2]).valid)
        mismatched = valid_evidence()
        mismatched["config"] = {**mismatched["config"], "adapter": "RX 5700 XT"}
        report = evaluate_comparison([valid_evidence(), valid_evidence(), mismatched])
        self.assertTrue(any("config_differs:adapter" in f for f in report.failures))


if __name__ == "__main__":
    unittest.main()
