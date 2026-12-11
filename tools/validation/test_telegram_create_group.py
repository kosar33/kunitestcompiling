"""Offline mutation-runner tests: no TDLib loading, credentials or sockets."""
from __future__ import annotations

import copy
import json
import os
from pathlib import Path
import stat
import tempfile
import unittest
from unittest.mock import patch

import telegram_create_group as runner


def auth(state):
    return {"@type": "updateAuthorizationState", "authorization_state": {"@type": state}}


def created():
    return {"@type": "createdBasicGroupChat", "@extra": runner.CREATE_EXTRA, "chat_id": -12345}


def chat():
    return {"@type": "chat", "@extra": runner.CHAT_EXTRA, "id": -12345,
            "title": "Test", "type": {"@type": "chatTypeBasicGroup", "basic_group_id": 12345}}


def group():
    return {"@type": "basicGroup", "@extra": runner.GROUP_EXTRA, "id": 12345,
            "member_count": 1, "is_active": True,
            "status": {"@type": "chatMemberStatusCreator", "is_member": True}}


class FakeTd:
    def __init__(self, path, *, overrides=None, closes=True, send_failure=None):
        self.path = path
        self.responses = []
        self.requests = []
        self.now = 0.0
        self.overrides = overrides or {}
        self.closes = closes
        self.send_failure = send_failure
        self.observed_pending = None
        self.observed_creation = None

    def clock(self):
        return self.now

    def send(self, request):
        self.requests.append(copy.deepcopy(request))
        kind = request["@type"]
        if kind == "createNewBasicGroupChat":
            self.observed_pending = json.loads(self.path.read_text())
        if kind == "getChat":
            self.observed_creation = json.loads(self.path.read_text())
        if kind == self.send_failure:
            raise RuntimeError("PRIVATE RAW SERVER TEXT")
        defaults = {
            "setTdlibParameters": [{"@type": "ok", "@extra": runner.PARAMETERS_EXTRA},
                                   auth("authorizationStateReady")],
            "createNewBasicGroupChat": [created()], "getChat": [chat()], "getBasicGroup": [group()],
            "close": [auth("authorizationStateClosed")] if self.closes else [],
        }
        self.responses.extend(self.overrides.get(kind, defaults[kind]))

    def receive(self, timeout):
        self.now += timeout
        if self.responses:
            return self.responses.pop(0)
        return None


@unittest.skipUnless(os.name == "posix", "POSIX private-file/TDLib operator runner")
class GroupRunnerTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        self.receipt = self.directory / "receipt.json"
        self.record = {"status": "reserved", "title": "Test", "creation_outcome": "not_sent",
                       "create_requests_sent": 0, "create_request_may_have_been_sent": False,
                       "self_only_verified": False, "close_completed": False}
        runner.reserve_receipt(self.receipt, self.record)

    def run_fake(self, **kwargs):
        td = FakeTd(self.receipt, **kwargs)
        result = runner.run_operation(td, {"@type": "setTdlibParameters"}, self.receipt,
                                      self.record, clock=td.clock)
        self.assertEqual(json.loads(self.receipt.read_text()), result)
        self.assertEqual(stat.S_IMODE(self.receipt.stat().st_mode), 0o600)
        self.assertNotIn("PRIVATE RAW SERVER TEXT", self.receipt.read_text())
        kinds = [request["@type"] for request in td.requests]
        self.assertLessEqual(kinds.count("createNewBasicGroupChat"), 1)
        self.assertLessEqual(kinds.count("close"), 1)
        self.assertTrue(set(kinds) <= runner.ALLOWED_REQUESTS)
        return td, result

    def test_success_pending_before_send_and_result_before_verification(self):
        td, result = self.run_fake()
        self.assertEqual(result["status"], "created")
        self.assertTrue(result["self_only_verified"])
        self.assertTrue(result["close_completed"])
        self.assertEqual(result["member_count"], 1)
        self.assertEqual(result["create_requests_sent"], 1)
        self.assertEqual(td.observed_pending["status"], "pending")
        self.assertEqual(td.observed_pending["creation_outcome"], "unknown")
        self.assertTrue(td.observed_pending["create_request_may_have_been_sent"])
        self.assertEqual(td.observed_creation["chat_id"], -12345)
        self.assertEqual(td.observed_creation["creation_outcome"], "confirmed")
        mutation = next(r for r in td.requests if r["@type"] == "createNewBasicGroupChat")
        self.assertEqual(mutation["user_ids"], [])
        self.assertEqual([r["@type"] for r in td.requests],
                         ["setTdlibParameters", "createNewBasicGroupChat", "getChat", "getBasicGroup", "close"])

    def test_repeated_ready_never_duplicates_mutation(self):
        td, result = self.run_fake(overrides={"createNewBasicGroupChat": [
            auth("authorizationStateReady"), auth("authorizationStateReady"), created()]})
        self.assertEqual(result["status"], "created")
        self.assertEqual(sum(r["@type"] == "createNewBasicGroupChat" for r in td.requests), 1)

    def test_ready_before_parameter_ack_is_supported(self):
        _, result = self.run_fake(overrides={"setTdlibParameters": [
            auth("authorizationStateReady"), {"@type": "ok", "@extra": runner.PARAMETERS_EXTRA}]})
        self.assertEqual(result["status"], "created")

    def test_no_interactive_login_for_any_wait_state(self):
        for state in ("authorizationStateWaitPhoneNumber", "authorizationStateWaitCode",
                      "authorizationStateWaitPassword", "authorizationStateWaitRegistration",
                      "authorizationStateWaitOtherDeviceConfirmation"):
            with self.subTest(state=state):
                record = copy.deepcopy(self.record)
                td = FakeTd(self.receipt, overrides={"setTdlibParameters": [auth(state)]})
                result = runner.run_operation(td, {"@type": "setTdlibParameters"}, self.receipt,
                                              record, clock=td.clock)
                self.assertEqual(result["create_requests_sent"], 0)
                self.assertEqual(result["error_class"], "existing_session_not_authorized")
                self.assertTrue(result["close_completed"])

    def test_parameter_rejection_closes_without_mutation_or_raw_error(self):
        _, result = self.run_fake(overrides={"setTdlibParameters": [
            {"@type": "error", "@extra": runner.PARAMETERS_EXTRA, "code": 400,
             "message": "PRIVATE RAW SERVER TEXT"}]})
        self.assertEqual(result["error_class"], "telegram_parameters_rejected")
        self.assertEqual(result["create_requests_sent"], 0)
        self.assertTrue(result["close_completed"])

    def test_rejected_creation_is_not_retried(self):
        _, result = self.run_fake(overrides={"createNewBasicGroupChat": [
            {"@type": "error", "@extra": runner.CREATE_EXTRA, "code": 429,
             "message": "PRIVATE RAW SERVER TEXT"}]})
        self.assertEqual(result["creation_outcome"], "rejected")
        self.assertEqual(result["create_requests_sent"], 1)
        self.assertTrue(result["close_completed"])

    def test_wrong_old_nested_chat_schema_is_unknown_not_false(self):
        _, result = self.run_fake(overrides={"createNewBasicGroupChat": [
            {"@type": "createdBasicGroupChat", "@extra": runner.CREATE_EXTRA,
             "chat": {"id": -12345, "title": "Test"}}]})
        self.assertEqual(result["status"], "outcome_unknown_do_not_retry")
        self.assertNotIn("chat_id", result)

    def test_lost_response_retains_uncertain_pending_and_closes(self):
        td, result = self.run_fake(overrides={"createNewBasicGroupChat": []})
        self.assertEqual(result["status"], "outcome_unknown_do_not_retry")
        self.assertTrue(result["create_request_may_have_been_sent"])
        self.assertTrue(result["close_completed"])
        self.assertLessEqual(td.now, runner.OPERATION_TIMEOUT + runner.CLOSE_TIMEOUT)

    def test_missing_close_keeps_success_and_has_bounded_failure(self):
        td, result = self.run_fake(closes=False)
        self.assertEqual(result["status"], "created_unverified")
        self.assertEqual(result["creation_outcome"], "confirmed")
        self.assertEqual(result["chat_id"], -12345)
        self.assertFalse(result["close_completed"])
        self.assertEqual(result["error_class"], "bounded_close_timeout")
        self.assertLessEqual(td.now, runner.OPERATION_TIMEOUT + runner.CLOSE_TIMEOUT)

    def test_close_send_failure_preserves_created_group(self):
        _, result = self.run_fake(send_failure="close")
        self.assertEqual(result["status"], "created_unverified")
        self.assertEqual(result["chat_id"], -12345)

    def test_send_exception_keeps_unknown_and_does_not_retry(self):
        _, result = self.run_fake(send_failure="createNewBasicGroupChat")
        self.assertEqual(result["status"], "outcome_unknown_do_not_retry")
        self.assertTrue(result["create_request_may_have_been_sent"])

    def test_pending_write_failure_never_sends_mutation(self):
        original = runner.write_receipt

        def guarded(path, record):
            if record["status"] == "pending":
                raise OSError("PRIVATE RAW SERVER TEXT")
            original(path, record)

        with patch.object(runner, "write_receipt", guarded):
            td, result = self.run_fake()
        self.assertEqual(result["create_requests_sent"], 0)
        self.assertNotIn("createNewBasicGroupChat", [r["@type"] for r in td.requests])

    def test_late_creation_during_close_is_recorded(self):
        _, result = self.run_fake(overrides={"createNewBasicGroupChat": [],
                                           "close": [created(), auth("authorizationStateClosed")]})
        self.assertEqual(result["creation_outcome"], "confirmed")
        self.assertEqual(result["chat_id"], -12345)
        self.assertEqual(result["status"], "created_unverified")
        self.assertTrue(result["close_completed"])

    def test_two_members_fails_self_only_verification(self):
        response = group()
        response["member_count"] = 2
        _, result = self.run_fake(overrides={"getBasicGroup": [response]})
        self.assertFalse(result["self_only_verified"])
        self.assertEqual(result["status"], "created_unverified")
        self.assertEqual(result["error_class"], "self_only_verification_failed")

    def test_non_owner_or_non_member_fails_verification(self):
        for status in ({"@type": "chatMemberStatusMember"},
                       {"@type": "chatMemberStatusCreator", "is_member": False}):
            with self.subTest(status=status):
                response = group()
                response["status"] = status
                _, result = self.run_fake(overrides={"getBasicGroup": [response]})
                self.assertFalse(result["self_only_verified"])
                self.assertEqual(result["status"], "created_unverified")
                self.record.update(creation_outcome="not_sent", self_only_verified=False)

    def test_wrong_chat_id_title_or_type_never_checks_unrelated_group(self):
        for changes in ({"id": -99}, {"title": "Other"},
                        {"type": {"@type": "chatTypeSupergroup", "supergroup_id": 99}}):
            with self.subTest(changes=changes):
                response = chat()
                response.update(changes)
                record = copy.deepcopy(self.record)
                td = FakeTd(self.receipt, overrides={"getChat": [response]})
                result = runner.run_operation(td, {"@type": "setTdlibParameters"}, self.receipt,
                                              record, clock=td.clock)
                self.assertEqual(result["error_class"], "created_chat_verification_failed")
                self.assertNotIn("getBasicGroup", [r["@type"] for r in td.requests])

    def test_receipt_collision_and_partial_receipt_refuse_before_private_read(self):
        for content in ("", "{", '{"status":"pending"}'):
            self.receipt.write_text(content)
            with patch.object(runner, "parameters_from_file") as fields, patch.object(runner, "TdJson") as td:
                with self.assertRaisesRegex(runner.Refusal, "receipt_exists_do_not_retry"):
                    runner.main(["--env-file", "missing", "--tdjson", "missing",
                                 "--receipt", str(self.receipt), "--confirm-create-group"])
                fields.assert_not_called()
                td.assert_not_called()
            self.assertEqual(self.receipt.read_text(), content)
        with self.assertRaises(FileExistsError):
            runner.reserve_receipt(self.receipt, self.record)

    def test_dangling_receipt_symlink_blocks_retry(self):
        link = self.directory / "dangling.json"
        link.symlink_to(self.directory / "absent")
        with self.assertRaisesRegex(runner.Refusal, "receipt_exists_do_not_retry"):
            runner.main(["--env-file", "missing", "--tdjson", "missing", "--receipt", str(link),
                         "--confirm-create-group"])

    def test_no_confirmation_opens_nothing(self):
        with patch.object(runner.os, "open") as opened, patch.object(runner, "TdJson") as td:
            with self.assertRaisesRegex(runner.Refusal, "explicit_confirmation_required"):
                runner.main(["--env-file", "missing", "--tdjson", "missing", "--receipt", "missing"])
            opened.assert_not_called()
            td.assert_not_called()

    def test_private_environment_permissions_and_symlinks_rejected(self):
        env = self.directory / "test.env"
        env.write_text("KUNI_TELEGRAM_API_ID=1\n")
        env.chmod(0o644)
        with self.assertRaisesRegex(runner.Refusal, "private_environment_permissions_or_size"):
            runner.private_fields(env)
        link = self.directory / "env-link"
        link.symlink_to(env)
        with self.assertRaises(OSError):
            runner.private_fields(link)

    def test_private_env_only_selected_fields_and_existing_relative_database(self):
        env = self.directory / "test.env"
        (self.directory / "session").mkdir()
        data = ("KUNI_TELEGRAM_API_ID=1\nKUNI_TELEGRAM_API_HASH=" + "a" * 32
                + "\nKUNI_TELEGRAM_DATABASE_DIRECTORY='session'\nKUNI_TELEGRAM_FILES_DIRECTORY=\n"
                + "KUNI_TELEGRAM_CODE=PRIVATE RAW SERVER TEXT\nKUNI_LLM_KEY=PRIVATE RAW SERVER TEXT\n")
        env.write_text(data)
        env.chmod(0o600)
        result = runner.parameters_from_file(env)
        self.assertEqual(result["database_directory"], str(self.directory / "session"))
        self.assertEqual(result["files_directory"], result["database_directory"])
        self.assertNotIn("PRIVATE RAW SERVER TEXT", json.dumps(result))
        env.write_text(data + "KUNI_TELEGRAM_API_ID=2\n")
        with self.assertRaisesRegex(runner.Refusal, "duplicate_private_field"):
            runner.private_fields(env)

    def test_transport_refuses_unknown_and_repeated_methods(self):
        td = runner.TdJson.__new__(runner.TdJson)
        td.sent = set()
        td.client_id = 1
        class Library:
            def td_send(self, *args):
                pass
        td.lib = Library()
        with self.assertRaisesRegex(runner.Refusal, "request_not_allowed_or_repeated"):
            td.send({"@type": "sendMessage"})
        td.send({"@type": "close"})
        with self.assertRaisesRegex(runner.Refusal, "request_not_allowed_or_repeated"):
            td.send({"@type": "close"})

    def test_safe_logging_is_configured_before_client_and_without_callback(self):
        calls = []
        class Function:
            def __init__(self, action):
                self.action = action
            def __call__(self, *args):
                return self.action(*args)
        class Library:
            td_execute = Function(lambda raw: calls.append(json.loads(raw)) or b'{"@type":"ok"}')
            td_create_client_id = Function(lambda: calls.append("client") or 1)
            td_send = Function(lambda *args: None)
            td_receive = Function(lambda timeout: None)
        with patch.object(runner.ctypes, "CDLL", return_value=Library()):
            td = runner.TdJson(Path("fake-library"))
        self.assertEqual(td.client_id, 1)
        self.assertEqual(calls, [{"@type": "setLogStream", "log_stream": {"@type": "logStreamEmpty"}},
                                 {"@type": "setLogVerbosityLevel", "new_verbosity_level": 0}, "client"])


if __name__ == "__main__":
    unittest.main()
