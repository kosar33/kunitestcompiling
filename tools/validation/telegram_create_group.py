#!/usr/bin/env python3
"""Explicit, one-shot creation of a self-only basic group using an existing session.

POSIX operator tool for the TDLib 1.8.62 JSON API, not an application test gate.
Never logs raw TDLib responses or reads phone/code/password/provider fields.
Any existing receipt, including an incomplete one, prohibits another attempt.
"""
from __future__ import annotations

import argparse
import ctypes
import json
import os
from pathlib import Path
import stat
import tempfile
import time


PRIVATE_MODE = 0o600
OPERATION_TIMEOUT = 60.0
CLOSE_TIMEOUT = 10.0
PARAMETERS_EXTRA = "kuni-set-parameters"
CREATE_EXTRA = "kuni-create-empty-group-once"
CHAT_EXTRA = "kuni-verify-created-chat"
GROUP_EXTRA = "kuni-verify-created-membership"
ALLOWED_REQUESTS = frozenset({
    "setTdlibParameters", "createNewBasicGroupChat", "getChat", "getBasicGroup", "close",
})


class Refusal(Exception):
    """An allowlisted error category, never raw server or filesystem text."""


def private_fields(path: Path) -> dict[str, str]:
    wanted = {"KUNI_TELEGRAM_" + name for name in (
        "API_ID", "API_HASH", "DATABASE_DIRECTORY", "FILES_DIRECTORY",
    )}
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "r", encoding="utf-8") as source:
        info = os.fstat(source.fileno())
        if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid()
                or stat.S_IMODE(info.st_mode) != PRIVATE_MODE or info.st_size > 65536):
            raise Refusal("private_environment_permissions_or_size")
        fields: dict[str, str] = {}
        for raw in source:
            line = raw.strip()
            if line.startswith("export "):
                line = line[7:].lstrip()
            key, separator, value = line.partition("=")
            if not separator or key not in wanted:
                continue
            if key in fields:
                raise Refusal("duplicate_private_field")
            value = value.strip()
            if value[:1] in {"'", '"'}:
                if len(value) < 2 or value[-1] != value[0]:
                    raise Refusal("malformed_private_field")
                value = value[1:-1]
            else:
                value = value.split(" #", 1)[0].rstrip()
            fields[key] = value
    if set(fields) != wanted:
        raise Refusal("missing_private_field")
    return fields


def parameters_from_file(path: Path) -> dict[str, object]:
    fields = private_fields(path)
    try:
        api_id = int(fields["KUNI_TELEGRAM_API_ID"])
    except ValueError:
        raise Refusal("invalid_api_credentials") from None
    api_hash = fields["KUNI_TELEGRAM_API_HASH"]
    if not (1 <= api_id <= 2147483647 and len(api_hash) == 32
            and all(c in "0123456789abcdefABCDEF" for c in api_hash)):
        raise Refusal("invalid_api_credentials")
    database = fields["KUNI_TELEGRAM_DATABASE_DIRECTORY"]
    if not database:
        raise Refusal("existing_database_required")

    def existing_directory(value: str) -> str:
        directory = Path(value)
        if not directory.is_absolute():
            directory = path.absolute().parent / directory
        directory = directory.resolve(strict=True)
        if not directory.is_dir():
            raise Refusal("existing_database_required")
        return str(directory)

    return {
        "@type": "setTdlibParameters", "@extra": PARAMETERS_EXTRA,
        "use_test_dc": False,
        "database_directory": existing_directory(database),
        "files_directory": existing_directory(fields["KUNI_TELEGRAM_FILES_DIRECTORY"] or database),
        "database_encryption_key": "", "use_file_database": False,
        "use_chat_info_database": False, "use_message_database": True,
        "use_secret_chats": True, "api_id": api_id, "api_hash": api_hash,
        "system_language_code": "en", "device_model": "Desktop",
        "system_version": "Linux", "application_version": "0.0.2",
    }


def sync_directory(path: Path) -> None:
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def reserve_receipt(path: Path, record: dict[str, object]) -> None:
    """Exclusive reservation before opening TDLib; even a partial file blocks retry."""
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, PRIVATE_MODE)
    with os.fdopen(fd, "w", encoding="utf-8") as output:
        os.fchmod(output.fileno(), PRIVATE_MODE)
        json.dump(record, output, sort_keys=True)
        output.write("\n")
        output.flush()
        os.fsync(output.fileno())
    sync_directory(path.parent)


def write_receipt(path: Path, record: dict[str, object]) -> None:
    fd, temporary = tempfile.mkstemp(prefix=".telegram-group-receipt-", dir=path.parent)
    temporary_path = Path(temporary)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as output:
            os.fchmod(output.fileno(), PRIVATE_MODE)
            json.dump(record, output, indent=2, sort_keys=True)
            output.write("\n")
            output.flush()
            os.fsync(output.fileno())
        # Both paths are fixed inside the already-resolved private receipt directory.
        os.replace(temporary_path, path)
        sync_directory(path.parent)
    finally:
        if temporary_path.exists():
            temporary_path.unlink()


class TdJson:
    def __init__(self, path: Path) -> None:
        self.lib = ctypes.CDLL(str(path))
        self.lib.td_execute.argtypes = [ctypes.c_char_p]
        self.lib.td_execute.restype = ctypes.c_char_p
        self.lib.td_create_client_id.argtypes = []
        self.lib.td_create_client_id.restype = ctypes.c_int
        self.lib.td_send.argtypes = [ctypes.c_int, ctypes.c_char_p]
        self.lib.td_send.restype = None
        self.lib.td_receive.argtypes = [ctypes.c_double]
        self.lib.td_receive.restype = ctypes.c_char_p
        # No Python log callback: a level-0 callback returns into a fatal crash.
        # Empty stream suppresses raw TDLib logs before any account data is passed.
        for request in (
            {"@type": "setLogStream", "log_stream": {"@type": "logStreamEmpty"}},
            {"@type": "setLogVerbosityLevel", "new_verbosity_level": 0},
        ):
            raw = self.lib.td_execute(json.dumps(request).encode())
            if not raw or json.loads(raw).get("@type") != "ok":
                raise Refusal("safe_logging_setup_failed")
        self.client_id = self.lib.td_create_client_id()
        self.sent: set[str] = set()

    def send(self, request: dict[str, object]) -> None:
        kind = request.get("@type")
        if kind not in ALLOWED_REQUESTS or kind in self.sent:
            raise Refusal("request_not_allowed_or_repeated")
        self.sent.add(kind)
        self.lib.td_send(self.client_id, json.dumps(request, separators=(",", ":")).encode())

    def receive(self, timeout: float) -> dict[str, object] | None:
        raw = self.lib.td_receive(timeout)
        if not raw:
            return None
        result = json.loads(raw)
        if not isinstance(result, dict) or result.get("@client_id") != self.client_id:
            return None
        return result


def safe_error(response: dict[str, object], category: str) -> dict[str, object]:
    code = response.get("code")
    return {"error_code": code if type(code) is int else None, "error_class": category}


def authorization_state(response: dict[str, object]) -> str | None:
    if response.get("@type") != "updateAuthorizationState":
        return None
    state = response.get("authorization_state")
    return state.get("@type") if isinstance(state, dict) else None


def run_operation(td, parameters: dict[str, object], receipt: Path,
                  record: dict[str, object], *, clock=time.monotonic) -> dict[str, object]:
    ready = False
    parameters_ok = False
    create_sent = False
    closed = False
    failure: dict[str, object] | None = None
    basic_group_id: int | None = None

    def creation_result(response: dict[str, object]) -> None:
        nonlocal failure
        if record["creation_outcome"] != "unknown":
            return
        record["create_requests_sent"] = 1
        if response.get("@type") == "error":
            record["creation_outcome"] = "rejected"
            failure = safe_error(response, "telegram_creation_rejected")
        elif (response.get("@type") == "createdBasicGroupChat"
                and type(response.get("chat_id")) is int and response["chat_id"] != 0):
            # TDLib 1.8.62 returns chat_id, not a nested chat object.
            record.update(status="created_unverified", creation_outcome="confirmed", chat_id=response["chat_id"])
        else:
            failure = {"error_class": "malformed_creation_result"}
        # Persist the actual outcome immediately, before verification or close.
        write_receipt(receipt, record)

    try:
        td.send(parameters)
        deadline = clock() + OPERATION_TIMEOUT
        while clock() < deadline:
            response = td.receive(min(0.5, max(0.0, deadline - clock())))
            if response is None:
                continue
            kind = response.get("@type")
            extra = response.get("@extra")
            state = authorization_state(response)
            if state == "authorizationStateClosed":
                closed = True
                failure = {"error_class": "unexpected_session_close"}
                break
            if state == "authorizationStateReady":
                ready = True
            elif state not in {None, "authorizationStateWaitTdlibParameters"}:
                failure = {"error_class": "existing_session_not_authorized"}
                break
            if extra == PARAMETERS_EXTRA:
                if kind != "ok":
                    failure = safe_error(response, "telegram_parameters_rejected")
                    break
                parameters_ok = True
            elif extra == CREATE_EXTRA:
                creation_result(response)
                if failure is not None:
                    break
                td.send({"@type": "getChat", "@extra": CHAT_EXTRA, "chat_id": record["chat_id"]})
            elif extra == CHAT_EXTRA:
                chat_type = response.get("type")
                if not (kind == "chat" and response.get("id") == record.get("chat_id")
                        and response.get("title") == record["title"] and isinstance(chat_type, dict)
                        and chat_type.get("@type") == "chatTypeBasicGroup"
                        and type(chat_type.get("basic_group_id")) is int
                        and chat_type["basic_group_id"] > 0):
                    failure = safe_error(response, "created_chat_verification_failed")
                    break
                basic_group_id = chat_type["basic_group_id"]
                td.send({"@type": "getBasicGroup", "@extra": GROUP_EXTRA, "basic_group_id": basic_group_id})
            elif extra == GROUP_EXTRA:
                status = response.get("status")
                if not (kind == "basicGroup" and response.get("id") == basic_group_id
                        and type(response.get("member_count")) is int and response["member_count"] == 1
                        and response.get("is_active") is True and isinstance(status, dict)
                        and status.get("@type") == "chatMemberStatusCreator" and status.get("is_member") is True):
                    failure = safe_error(response, "self_only_verification_failed")
                    break
                record.update(self_only_verified=True, member_count=1)
                write_receipt(receipt, record)
                break
            if ready and parameters_ok and not create_sent:
                record.update(status="pending", creation_outcome="unknown", create_request_may_have_been_sent=True)
                # This durable marker MUST precede the non-idempotent request.
                write_receipt(receipt, record)
                td.send({"@type": "createNewBasicGroupChat", "@extra": CREATE_EXTRA,
                         "user_ids": [], "title": record["title"], "message_auto_delete_time": 0})
                create_sent = True
                record["create_requests_sent"] = 1
                write_receipt(receipt, record)
        else:
            failure = {"error_class": "bounded_operation_timeout"}
    except (Exception, KeyboardInterrupt):
        failure = {"error_class": "operator_runner_failure"}
    finally:
        try:
            if not closed:
                td.send({"@type": "close", "@extra": "kuni-close"})
                deadline = clock() + CLOSE_TIMEOUT
                while clock() < deadline:
                    response = td.receive(min(0.5, max(0.0, deadline - clock())))
                    if response is None:
                        continue
                    if response.get("@extra") == CREATE_EXTRA:
                        # A late success is still a creation, never a safe retry.
                        creation_result(response)
                    if authorization_state(response) == "authorizationStateClosed":
                        closed = True
                        break
        except (Exception, KeyboardInterrupt):
            failure = failure or {"error_class": "bounded_close_failed"}
    record.update(ready=ready, create_requests_sent=int(create_sent), close_completed=closed)
    if not closed:
        failure = failure or {"error_class": "bounded_close_timeout"}
    if failure is not None:
        record.update(failure)
    if record["creation_outcome"] == "confirmed":
        record["status"] = "created" if record["self_only_verified"] and closed and failure is None else "created_unverified"
    elif record["creation_outcome"] == "unknown":
        record["status"] = "outcome_unknown_do_not_retry"
    else:
        record["status"] = "failed_do_not_retry"
    write_receipt(receipt, record)
    return record


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--env-file", type=Path, required=True)
    parser.add_argument("--tdjson", type=Path, required=True)
    parser.add_argument("--receipt", type=Path, required=True)
    parser.add_argument("--title", default="Kuni interactive test")
    parser.add_argument("--confirm-create-group", action="store_true")
    args = parser.parse_args(argv)
    if not args.confirm_create_group:
        raise Refusal("explicit_confirmation_required")
    if os.name != "posix":
        raise Refusal("posix_operator_tool_required")
    if not 1 <= len(args.title) <= 128 or any(ord(c) < 32 for c in args.title):
        raise Refusal("invalid_group_title")
    # Do not resolve the final component: even a dangling symlink blocks retry.
    receipt = args.receipt.parent.resolve(strict=True) / args.receipt.name
    if os.path.lexists(receipt):
        raise Refusal("receipt_exists_do_not_retry")
    parent = receipt.parent.stat()
    if parent.st_uid != os.getuid() or stat.S_IMODE(parent.st_mode) & 0o022:
        raise Refusal("receipt_directory_must_not_be_shared_writable")
    library = args.tdjson.resolve(strict=True)
    if not library.is_file():
        raise Refusal("tdjson_library_missing")
    # Do not let native crash dumps retain credentials or account updates.
    import resource
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    parameters = parameters_from_file(args.env_file)
    record: dict[str, object] = {
        "version": 1, "status": "reserved", "creation_outcome": "not_sent",
        "title": args.title, "create_requests_sent": 0,
        "create_request_may_have_been_sent": False, "close_completed": False,
        "self_only_verified": False,
        "scope": "one self-only basic group; no user messages, invitations, other mutations or provider requests",
    }
    try:
        reserve_receipt(receipt, record)
    except FileExistsError:
        raise Refusal("receipt_exists_do_not_retry") from None
    try:
        td = TdJson(library)
    except Exception:
        record.update(status="failed_do_not_retry", error_class="tdjson_setup_failed")
        write_receipt(receipt, record)
        raise Refusal("tdjson_setup_failed") from None
    result = run_operation(td, parameters, receipt, record)
    # No account/chat identifiers, secrets, raw updates or raw error text in stdout.
    public = {key: result[key] for key in (
        "status", "title", "creation_outcome", "create_requests_sent", "self_only_verified", "close_completed",
    )}
    if "error_class" in result:
        public["error_class"] = result["error_class"]
    print(json.dumps(public, sort_keys=True))
    return 0 if result["status"] == "created" else 1


def entrypoint() -> int:
    try:
        return main()
    except Refusal as error:
        print(json.dumps({"status": "refused", "error_class": str(error)}, sort_keys=True))
        return 2
    except (Exception, KeyboardInterrupt):
        print(json.dumps({"status": "failed", "error_class": "operator_runner_failure"}, sort_keys=True))
        return 1


if __name__ == "__main__":
    raise SystemExit(entrypoint())
