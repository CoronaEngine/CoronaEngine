"""`dev.py build A B C` 必须构建全部 target —— 曾经只构建第一个且静默丢弃其余。

回归背景（2026-10-07）：`dev.py` 的 `execute()` 里写的是 `target = targets[0]`，
而同一函数又用 `target_family_for_targets(targets)` 校验了**全部** target，
于是"传多个同族 target"会合法通过、然后只构建第一个。
这直接误导过一次验收：以为 3 个测试目标已重建，实际只有引擎被重建。
"""

import sys
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from build_tools import dev  # noqa: E402
from build_tools import workflow  # noqa: E402
from build_tools.source_workspaces import EDITOR, HORIZON


class SourceWorkspaceWorkflowTests(unittest.TestCase):
    def test_install_prepares_both_sources_before_conan(self):
        calls = mock.Mock()
        with mock.patch.object(dev, "ensure_workspace", calls.ensure), \
                mock.patch.object(dev, "conan_install", calls.conan):
            dev.install("RelWithDebInfo", "examples")
        self.assertEqual(calls.mock_calls[:2], [
            mock.call.ensure(dev.REPO_ROOT, HORIZON),
            mock.call.ensure(dev.REPO_ROOT, EDITOR),
        ])
        self.assertEqual([call[0] for call in calls.mock_calls], ["ensure", "ensure", "conan"])

    def test_sync_commands_select_only_the_requested_source(self):
        for command, workspace in (("editor-sync", EDITOR), ("horizon-sync", HORIZON)):
            with self.subTest(command=command), \
                    mock.patch.object(dev, "sync_workspace") as sync, \
                    mock.patch.object(dev, "install") as install:
                dev.execute(dev.create_parser().parse_args([command]))
                sync.assert_called_once_with(dev.REPO_ROOT, workspace)
                install.assert_not_called()

    def test_status_checks_both_live_remotes_without_synchronizing(self):
        with mock.patch.object(dev, "ensure_git"), mock.patch.object(dev, "run_command"), \
                mock.patch.object(dev, "inspect_workspace"), \
                mock.patch.object(dev, "remote_version_advice", return_value=()) as remote, \
                mock.patch.object(dev, "stale_workspace_paths", return_value=()) as stale, \
                mock.patch.object(dev, "ensure_workspace") as ensure, \
                mock.patch.object(dev, "sync_workspace") as sync:
            dev.execute(dev.create_parser().parse_args(["status"]))
        self.assertEqual(remote.call_args_list, [
            mock.call(dev.REPO_ROOT, HORIZON), mock.call(dev.REPO_ROOT, EDITOR),
        ])
        # Every workspace is also checked for edits the lock no longer contains.
        self.assertEqual(stale.call_args_list, [
            mock.call(dev.REPO_ROOT, HORIZON), mock.call(dev.REPO_ROOT, EDITOR),
        ])
        ensure.assert_not_called()
        sync.assert_not_called()


class CmakeBuildForwardsEveryTargetTests(unittest.TestCase):
    def _record_cmake_command(self, *call_args):
        recorded = []

        def fake_run_command(command, **_kwargs):
            recorded.append(command)

        with mock.patch.object(workflow, "assert_cache_matches_repo"), \
                mock.patch.object(workflow, "repair_ninja_cache"), \
                mock.patch.object(workflow, "load_conan_build_environment", return_value={}), \
                mock.patch.object(workflow, "run_command", side_effect=fake_run_command):
            workflow.cmake_build(*call_args)
        return recorded

    def test_multiple_targets_all_reach_cmake(self):
        recorded = self._record_cmake_command(
            Path("."), "RelWithDebInfo",
            ["corona_engine", "corona_cef_app_tests", "corona_ui_surface_lifecycle_tests"],
            "examples",
        )
        self.assertEqual(1, len(recorded), recorded)
        command = recorded[0]
        self.assertIn("--target", command)
        for target in ("corona_engine", "corona_cef_app_tests", "corona_ui_surface_lifecycle_tests"):
            self.assertIn(target, command, f"{target} 被丢弃了：{command}")

    def test_single_target_still_works(self):
        recorded = self._record_cmake_command(Path("."), "RelWithDebInfo", "corona_engine", "examples")
        self.assertEqual(1, len(recorded))
        self.assertIn("corona_engine", recorded[0])


class ExecuteForwardsEveryParsedTargetTests(unittest.TestCase):
    def test_parser_keeps_every_positional_target(self):
        with mock.patch.object(dev, "execute") as execute:
            self.assertEqual(dev.main([
                "build", "--target-family", "examples", "--configuration", "RelWithDebInfo",
                "corona_engine", "corona_cef_app_tests", "corona_ui_surface_lifecycle_tests",
            ]), 0)
        self.assertEqual(
            ["corona_engine", "corona_cef_app_tests", "corona_ui_surface_lifecycle_tests"],
            execute.call_args.args[0].targets,
        )

    def test_execute_passes_every_target_to_cmake_build(self):
        with mock.patch.object(dev, "install"), \
                mock.patch.object(dev, "ensure_ninja"), \
                mock.patch.object(dev, "cmake_configure"), \
                mock.patch.object(dev, "cmake_build") as cmake_build:
            self.assertEqual(dev.main([
                "build", "--target-family", "examples",
                "corona_engine", "corona_cef_app_tests", "corona_ui_surface_lifecycle_tests",
            ]), 0)
        cmake_build.assert_called_once()
        forwarded = cmake_build.call_args.args[2]
        self.assertEqual(
            ["corona_engine", "corona_cef_app_tests", "corona_ui_surface_lifecycle_tests"],
            list(forwarded),
            f"execute() 没有把全部 target 交给 cmake_build：{forwarded!r}",
        )

    def test_execute_falls_back_to_the_default_target(self):
        args = dev.create_parser().parse_args(["build-fast"])
        with mock.patch.object(dev, "ensure_workspaces"), \
                mock.patch.object(dev, "ensure_ninja"), \
                mock.patch.object(dev, "cmake_build") as cmake_build:
            dev.execute(args)
        forwarded = list(cmake_build.call_args.args[2])
        self.assertEqual([dev.DEFAULT_TARGET], forwarded)


class TargetFamilyValidationTests(unittest.TestCase):
    def test_mixed_families_are_still_rejected(self):
        with self.assertRaises(ValueError):
            dev.target_family_for_targets(["corona_engine", "some_core_only_target"])

    def test_same_family_is_accepted(self):
        # 两个 `*_tests` 目标同属 tests 族（`corona_engine` 属 examples 族，混传会被拒绝——这是既有行为）。
        self.assertEqual(
            "tests",
            dev.target_family_for_targets(["corona_cef_app_tests", "corona_cef_popup_overlay_tests"]),
        )


if __name__ == "__main__":
    unittest.main()
