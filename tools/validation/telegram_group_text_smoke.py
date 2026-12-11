#!/usr/bin/env python3
"""Send exactly one canned text smoke message to the verified self-only test group.

Manual POSIX operation only. Uses the existing TDLib session and the private group
creation receipt; never uses KUNI_OWNER_CHAT_ID, lists chats, prompts for credentials,
or logs raw TDLib objects. A durable receipt prevents retries after uncertain results.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import stat
import sys
import time

RUNNER_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(RUNNER_DIR))
import telegram_create_group as base  # noqa: E402

TEXT_EXTRA = "kuni-group-text-smoke"
CHAT_EXTRA = "kuni-group-text-check-chat"
GROUP_EXTRA = "kuni-group-text-check-membership"
MESSAGE_TEXT = "Kuni interactive check: text delivery test."
ALLOWED = {"setTdlibParameters", "getChat", "getBasicGroup", "sendMessage", "close"}


class SafeTd(base.TdJson):
    def send(self, request: dict[str, object]) -> None:
        kind = request.get("@type")
        if kind not in ALLOWED or kind in self.sent:
            raise base.Refusal("request_not_allowed_or_repeated")
        self.sent.add(kind)
        self.lib.td_send(self.client_id, json.dumps(request, separators=(",", ":")).encode())


def secure_json(path: Path) -> dict[str, object]:
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "r", encoding="utf-8") as source:
        info = os.fstat(source.fileno())
        if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid()
                or stat.S_IMODE(info.st_mode) != base.PRIVATE_MODE or info.st_size > 65536):
            raise base.Refusal("private_receipt_permissions_or_size")
        value = json.load(source)
    if not isinstance(value, dict):
        raise base.Refusal("invalid_private_receipt")
    return value


def create_message_request(chat_id: int) -> dict[str, object]:
    return {
        "@type": "sendMessage", "@extra": TEXT_EXTRA, "chat_id": chat_id,
        "input_message_content": {
            "@type": "inputMessageText",
            "text": {"@type": "formattedText", "text": MESSAGE_TEXT, "entities": []},
        },
    }


def run(td: SafeTd, parameters: dict[str, object], group_id: int, title: str,
        receipt: Path) -> dict[str, object]:
    result: dict[str, object] = {
        "status": "reserved", "title": title, "send_outcome": "not_sent",
        "send_requests_sent": 0, "close_completed": False,
    }
    ready = False
    parameters_ok = False
    chat_requested = False
    group_requested = False
    send_called = False
    outgoing_message_id: int | None = None
    closed = False
    failure: dict[str, object] | None = None

    try:
        td.send(parameters)
        deadline = time.monotonic() + base.OPERATION_TIMEOUT
        while time.monotonic() < deadline:
            response = td.receive(min(0.5, max(0.0, deadline - time.monotonic())))
            if response is None:
                continue
            kind, extra = response.get("@type"), response.get("@extra")
            state = base.authorization_state(response)
            if state == "authorizationStateClosed":
                closed = True
                failure = {"error_class": "unexpected_session_close"}
                break
            if state == "authorizationStateReady":
                ready = True
            elif state not in {None, "authorizationStateWaitTdlibParameters"}:
                failure = {"error_class": "existing_session_not_authorized"}
                break

            if extra == base.PARAMETERS_EXTRA:
                if kind != "ok":
                    failure = base.safe_error(response, "telegram_parameters_rejected")
                    break
                parameters_ok = True
            elif extra == CHAT_EXTRA:
                chat_type = response.get("type")
                if not (kind == "chat" and response.get("id") == group_id
                        and response.get("title") == title and isinstance(chat_type, dict)
                        and chat_type.get("@type") == "chatTypeBasicGroup"
                        and type(chat_type.get("basic_group_id")) is int):
                    failure = {"error_class": "created_chat_verification_failed"}
                    break
                td.send({"@type": "getBasicGroup", "@extra": GROUP_EXTRA,
                         "basic_group_id": chat_type["basic_group_id"]})
                group_requested = True
            elif extra == GROUP_EXTRA:
                status = response.get("status")
                if not (kind == "basicGroup" and response.get("member_count") == 1
                        and response.get("is_active") is True and isinstance(status, dict)
                        and status.get("@type") == "chatMemberStatusCreator"
                        and status.get("is_member") is True):
                    failure = {"error_class": "self_only_verification_failed"}
                    break
                # Persist before the one non-idempotent text send.
                result.update(status="pending", send_outcome="unknown", send_may_have_been_sent=True)
                base.write_receipt(receipt, result)
                td.send(create_message_request(group_id))
                send_called = True
                result["send_requests_sent"] = 1
                base.write_receipt(receipt, result)
            elif extra == TEXT_EXTRA:
                message = response
                content = message.get("content")
                text = content.get("text") if isinstance(content, dict) else None
                if (kind != "message" or message.get("chat_id") != group_id
                        or not isinstance(text, dict) or text.get("text") != MESSAGE_TEXT):
                    failure = base.safe_error(response, "text_send_verification_failed")
                    break
                if type(message.get("id")) is int:
                    outgoing_message_id = message["id"]
                sending = message.get("sending_state")
                if isinstance(sending, dict) and sending.get("@type") == "messageSendingStateFailed":
                    result["send_outcome"] = "rejected"
                    failure = {"error_class": "telegram_message_rejected"}
                    base.write_receipt(receipt, result)
                    break
                if not (isinstance(sending, dict)
                        and sending.get("@type") == "messageSendingStatePending"):
                    result.update(send_outcome="confirmed", message_id=outgoing_message_id)
                    base.write_receipt(receipt, result)
                    break
            elif kind == "updateMessageSendSucceeded":
                message = response.get("message")
                content = message.get("content") if isinstance(message, dict) else None
                text = content.get("text") if isinstance(content, dict) else None
                if (isinstance(message, dict) and message.get("chat_id") == group_id
                        and message.get("is_outgoing") is True and isinstance(text, dict)
                        and text.get("text") == MESSAGE_TEXT):
                    result.update(send_outcome="confirmed", message_id=message.get("id"))
                    base.write_receipt(receipt, result)
                    break
            elif kind == "updateMessageSendFailed":
                message = response.get("message")
                content = message.get("content") if isinstance(message, dict) else None
                text = content.get("text") if isinstance(content, dict) else None
                if (isinstance(message, dict) and message.get("chat_id") == group_id
                        and isinstance(text, dict) and text.get("text") == MESSAGE_TEXT):
                    result["send_outcome"] = "rejected"
                    failure = {"error_class": "telegram_message_rejected"}
                    base.write_receipt(receipt, result)
                    break

            if ready and parameters_ok and not chat_requested:
                td.send({"@type": "getChat", "@extra": CHAT_EXTRA, "chat_id": group_id})
                chat_requested = True
        else:
            failure = {"error_class": "bounded_operation_timeout"}
    except (Exception, KeyboardInterrupt):
        failure = {"error_class": "operator_runner_failure"}
    finally:
        try:
            if not closed:
                td.send({"@type": "close", "@extra": "kuni-close"})
                deadline = time.monotonic() + base.CLOSE_TIMEOUT
                while time.monotonic() < deadline:
                    response = td.receive(min(0.5, max(0.0, deadline - time.monotonic())))
                    if response and base.authorization_state(response) == "authorizationStateClosed":
                        closed = True
                        break
        except (Exception, KeyboardInterrupt):
            failure = failure or {"error_class": "bounded_close_failed"}

    result.update(send_requests_sent=int(send_called), close_completed=closed)
    if not closed:
        failure = failure or {"error_class": "bounded_close_timeout"}
    if failure is not None:
        result.update(failure)
    if result["send_outcome"] == "confirmed":
        result["status"] = "sent" if closed and failure is None else "sent_unverified_close"
    elif result["send_outcome"] == "unknown":
        result["status"] = "outcome_unknown_do_not_retry"
    else:
        result["status"] = "failed_do_not_retry"
    base.write_receipt(receipt, result)
    return result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--env-file", type=Path, required=True)
    parser.add_argument("--tdjson", type=Path, required=True)
    parser.add_argument("--group-receipt", type=Path, required=True)
    parser.add_argument("--receipt", type=Path, required=True)
    parser.add_argument("--confirm-send-text", action="store_true")
    args = parser.parse_args(argv)
    if not args.confirm_send_text:
        raise base.Refusal("explicit_confirmation_required")
    if os.name != "posix":
        raise base.Refusal("posix_operator_tool_required")
    receipt = args.receipt.parent.resolve(strict=True) / args.receipt.name
    if os.path.lexists(receipt):
        raise base.Refusal("receipt_exists_do_not_retry")
    parent = receipt.parent.stat()
    if parent.st_uid != os.getuid() or stat.S_IMODE(parent.st_mode) & 0o022:
        raise base.Refusal("receipt_directory_must_not_be_shared_writable")
    group_receipt = secure_json(args.group_receipt)
    group_id, title = group_receipt.get("chat_id"), group_receipt.get("title")
    if not (group_receipt.get("status") == "created" and group_receipt.get("self_only_verified") is True
            and group_receipt.get("member_count") == 1 and type(group_id) is int
            and isinstance(title, str) and title == "Kuni interactive test"):
        raise base.Refusal("verified_self_only_group_receipt_required")
    parameters = base.parameters_from_file(args.env_file)
    library = args.tdjson.resolve(strict=True)
    if not library.is_file():
        raise base.Refusal("tdjson_library_missing")
    try:
        base.reserve_receipt(receipt, {
            "version": 1, "status": "reserved", "send_outcome": "not_sent",
            "title": title, "send_requests_sent": 0,
            "scope": "one canned text message to the verified self-only test group; no other chat, users, or providers",
        })
    except FileExistsError:
        raise base.Refusal("receipt_exists_do_not_retry") from None
    try:
        td = SafeTd(library)
    except Exception:
        base.write_receipt(receipt, {"status": "failed_do_not_retry", "error_class": "tdjson_setup_failed"})
        raise base.Refusal("tdjson_setup_failed") from None
    outcome = run(td, parameters, group_id, title, receipt)
    public = {key: outcome[key] for key in (
        "status", "title", "send_outcome", "send_requests_sent", "close_completed",
    )}
    if "error_class" in outcome:
        public["error_class"] = outcome["error_class"]
    print(json.dumps(public, sort_keys=True))
    return 0 if outcome["status"] == "sent" else 1


def entrypoint() -> int:
    try:
        return main()
    except base.Refusal as error:
        print(json.dumps({"status": "refused", "error_class": str(error)}, sort_keys=True))
        return 2
    except (Exception, KeyboardInterrupt):
        print(json.dumps({"status": "failed", "error_class": "operator_runner_failure"}, sort_keys=True))
        return 1


if __name__ == "__main__":
    raise SystemExit(entrypoint())
