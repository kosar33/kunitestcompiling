"""Offline tests for the explicit one-message Telegram group smoke runner."""
from __future__ import annotations

import json
import os
from pathlib import Path
import stat
import tempfile
import unittest
from unittest.mock import patch

import telegram_group_text_smoke as smoke


class FakeTd:
    def __init__(self, receipt: Path, member_count: int = 1):
        self.receipt = receipt
        self.member_count = member_count
        self.responses: list[dict[str, object]] = []
        self.requests: list[dict[str, object]] = []
        self.pending_at_send: dict[str, object] | None = None

    def send(self, request):
        self.requests.append(request)
        kind = request["@type"]
        if kind == "setTdlibParameters":
            self.responses.extend([
                {"@type": "ok", "@extra": smoke.base.PARAMETERS_EXTRA},
                {"@type": "updateAuthorizationState",
                 "authorization_state": {"@type": "authorizationStateReady"}},
            ])
        elif kind == "getChat":
            self.responses.append({"@type": "chat", "@extra": smoke.CHAT_EXTRA,
                                   "id": -123, "title": "Kuni interactive test",
                                   "type": {"@type": "chatTypeBasicGroup", "basic_group_id": 456}})
        elif kind == "getBasicGroup":
            self.responses.append({"@type": "basicGroup", "@extra": smoke.GROUP_EXTRA,
                                   "id": 456, "member_count": self.member_count,
                                   "is_active": True,
                                   "status": {"@type": "chatMemberStatusCreator", "is_member": True}})
        elif kind == "sendMessage":
            self.pending_at_send = json.loads(self.receipt.read_text())
            message = {"id": 999, "chat_id": -123, "is_outgoing": True,
                       "content": {"@type": "messageText",
                                   "text": {"text": smoke.MESSAGE_TEXT}},
                       "sending_state": {"@type": "messageSendingStatePending"}}
            self.responses.extend([
                {"@type": "message", "@extra": smoke.TEXT_EXTRA, **message},
                {"@type": "updateMessageSendSucceeded", "message": {
                    **message, "sending_state": None}, "old_message_id": 999},
            ])
        elif kind == "close":
            self.responses.append({"@type": "updateAuthorizationState",
                                   "authorization_state": {"@type": "authorizationStateClosed"}})
        else:
            raise AssertionError("unexpected method")

    def receive(self, timeout):
        if self.responses:
            return self.responses.pop(0)
        return None


@unittest.skipUnless(os.name == "posix", "POSIX operator runner")
class GroupTextSmokeTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.path = Path(self.tmp.name) / "receipt.json"
        smoke.base.reserve_receipt(self.path, {"status": "reserved"})

    def run_fake(self, member_count=1):
        td = FakeTd(self.path, member_count)
        result = smoke.run(td, {"@type": "setTdlibParameters"}, -123,
                           "Kuni interactive test", self.path)
        self.assertEqual(json.loads(self.path.read_text()), result)
        self.assertEqual(stat.S_IMODE(self.path.stat().st_mode), 0o600)
        methods = [r["@type"] for r in td.requests]
        self.assertLessEqual(methods.count("sendMessage"), 1)
        self.assertLessEqual(methods.count("close"), 1)
        self.assertTrue(set(methods) <= smoke.ALLOWED)
        return td, result

    def test_success_sends_one_exact_text_only_after_self_only_recheck(self):
        td, result = self.run_fake()
        self.assertEqual(result["status"], "sent")
        self.assertEqual(result["send_outcome"], "confirmed")
        self.assertEqual(result["send_requests_sent"], 1)
        self.assertTrue(result["close_completed"])
        self.assertEqual(td.pending_at_send["status"], "pending")
        self.assertEqual(td.pending_at_send["send_outcome"], "unknown")
        self.assertEqual([r["@type"] for r in td.requests],
                         ["setTdlibParameters", "getChat", "getBasicGroup", "sendMessage", "close"])
        request = next(r for r in td.requests if r["@type"] == "sendMessage")
        self.assertEqual(request["chat_id"], -123)
        self.assertEqual(request["input_message_content"]["text"]["text"], smoke.MESSAGE_TEXT)

    def test_more_than_one_member_refuses_to_send(self):
        td, result = self.run_fake(member_count=2)
        self.assertEqual(result["send_requests_sent"], 0)
        self.assertEqual(result["error_class"], "self_only_verification_failed")
        self.assertNotIn("sendMessage", [r["@type"] for r in td.requests])

    def test_explicit_gate_refuses_before_opening_any_file(self):
        with patch.object(smoke.os, "open") as opened, patch.object(smoke, "SafeTd") as client:
            with self.assertRaisesRegex(smoke.base.Refusal, "explicit_confirmation_required"):
                smoke.main(["--env-file", "missing", "--tdjson", "missing",
                            "--group-receipt", "missing", "--receipt", "missing"])
            opened.assert_not_called()
            client.assert_not_called()

    def test_transport_rejects_other_methods_and_duplicate_send(self):
        td = smoke.SafeTd.__new__(smoke.SafeTd)
        td.sent = set()
        td.client_id = 1
        class Library:
            def td_send(self, *_args):
                pass
        td.lib = Library()
        with self.assertRaisesRegex(smoke.base.Refusal, "request_not_allowed_or_repeated"):
            td.send({"@type": "deleteChatHistory"})
        request = {"@type": "sendMessage"}
        td.send(request)
        with self.assertRaisesRegex(smoke.base.Refusal, "request_not_allowed_or_repeated"):
            td.send(request)

    def test_text_request_targets_only_the_verified_group(self):
        request = smoke.create_message_request(-123)
        self.assertEqual(request["chat_id"], -123)
        self.assertEqual(request["input_message_content"]["text"]["text"], smoke.MESSAGE_TEXT)
        self.assertEqual(set(request), {"@type", "@extra", "chat_id", "input_message_content"})
        self.assertNotIn("KUNI_OWNER_CHAT_ID", json.dumps(request))


if __name__ == "__main__":
    unittest.main()
