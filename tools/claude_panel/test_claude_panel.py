"""Tests of the Claude panel sidecar (plan §5a): every billing case and error condition, with a scripted fake SDK
client that yields the SDK's real message types. Run: python -m unittest test_claude_panel (from this folder)."""

import asyncio
import io
import json
import os
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from unittest import mock

import claude_agent_sdk as sdk

sys.path.insert(0, str(Path(__file__).resolve().parent))
import claude_panel as cp  # noqa: E402

SCRIPT = Path(__file__).resolve().parent / "claude_panel.py"


# ---- SDK messages ----

def stream(text):
    return sdk.StreamEvent(uuid="u", session_id="s", event={"type": "content_block_delta",
                                                            "delta": {"type": "text_delta", "text": text}})


def rate_limit(status, window="five_hour", overage=None, resets_at=1765000000, disabled=None):
    info = sdk.RateLimitInfo(status=status, resets_at=resets_at, rate_limit_type=window, utilization=0.9,
                             overage_status=overage, overage_disabled_reason=disabled)
    return sdk.RateLimitEvent(rate_limit_info=info, uuid="u", session_id="s")


def assistant(text="hi", error=None, tool=None):
    content = [sdk.TextBlock(text=text)]
    if tool:
        content.append(sdk.ToolUseBlock(id="t1", name=tool, input={"path": "x"}))
    return sdk.AssistantMessage(content=content, model="m", error=error)


def result(is_error=False, subtype="success", api_status=None, errors=None, text="done"):
    return sdk.ResultMessage(subtype=subtype, duration_ms=1, duration_api_ms=1, is_error=is_error, num_turns=1,
                             session_id="sess", total_cost_usd=0.01, usage={"input_tokens": 3},
                             result=None if is_error else text, errors=errors, api_error_status=api_status)


def system(subtype, data):
    return sdk.SystemMessage(subtype=subtype, data=data)


def init(status="connected", extra=(), key_source="none"):
    servers = [{"name": cp.SERVER, "status": status}] + [{"name": n, "status": "connected"} for n in extra]
    return system("init", {"mcp_servers": servers, "apiKeySource": key_source})


# ---- fake client ----

class FakeClient:
    """Each query takes the next scripted turn: a list of messages, or callables that return one (awaited)."""

    def __init__(self, options, turns, connect_error=None, query_error=None):
        self.options = options
        self.turns = list(turns)
        self.connect_error = connect_error
        self.query_error = query_error
        self.prompts = []
        self.interrupts = 0
        self.disconnected = False
        self.current = []

    async def connect(self):
        if self.connect_error:
            raise self.connect_error

    async def query(self, text):
        self.prompts.append(text)
        if self.query_error:
            raise self.query_error
        self.current = self.turns.pop(0) if self.turns else [result()]
        self.interrupted = False

    async def receive_response(self):
        for item in self.current:
            if self.interrupted:
                break
            if callable(item):
                item = await item(self)
            yield item
            await asyncio.sleep(0)
            if isinstance(item, sdk.ResultMessage):
                return
        yield result(is_error=self.interrupted, subtype="error_during_execution" if self.interrupted else "success")

    async def interrupt(self):
        self.interrupts += 1
        self.interrupted = True

    async def get_context_usage(self):
        return {"totalTokens": 1234, "maxTokens": 200000}

    async def set_model(self, model=None):
        self.models = getattr(self, "models", []) + [model]

    async def disconnect(self):
        self.disconnected = True


class Harness:
    def __init__(self, turns=(), **client_args):
        self.sent = []
        self.clients = []

        def factory(options):
            client = FakeClient(options, turns, **client_args)
            self.clients.append(client)
            return client

        self.sidecar = cp.Sidecar(sdk, factory, self.sent.append, approval_timeout=5)
        self.sidecar.find_engine = lambda: ("C:\\x\\claude.exe", "")

    @property
    def client(self):
        return self.clients[-1]

    async def line(self, msg):
        data = msg if isinstance(msg, bytes) else json.dumps(msg).encode("utf-8")
        await self.sidecar.handle_line(data)

    async def start(self, **extra):
        await self.line({"type": "start", "conversationId": "c1", "bridge": "bridge.exe", "pipe": r"\\.\pipe\x",
                         "cwd": "C:\\proj", **extra})

    async def prompt(self, text="go", wait=True):
        await self.line({"type": "prompt", "conversationId": "c1", "text": text})
        if wait and self.sidecar.turn is not None:
            await asyncio.wait_for(self.sidecar.turn, 5)

    def of(self, kind):
        return [m for m in self.sent if m["type"] == kind]

    def logs(self, kind):
        return [m for m in self.of("log") if m["kind"] == kind]


# ---- guards ----

class EnvironmentTests(unittest.TestCase):
    def test_a_clean_environment_is_fine(self):
        self.assertIsNone(cp.environment_problem({"PATH": "C:\\x", "USERPROFILE": "C:\\u"}))

    def test_an_api_key_the_ide_did_not_choose_refuses(self):
        problem = cp.environment_problem({"ANTHROPIC_API_KEY": "sk-x"})
        self.assertIn("ANTHROPIC_API_KEY", problem)

    def test_names_are_case_blind_and_empty_values_do_not_count(self):
        self.assertIsNotNone(cp.environment_problem({"anthropic_api_key": "sk"}))
        self.assertIsNone(cp.environment_problem({"ANTHROPIC_API_KEY": ""}))

    def test_every_billed_provider_switch_refuses(self):
        for name in ("CLAUDE_CODE_USE_BEDROCK", "CLAUDE_CODE_USE_VERTEX", "CLAUDE_CODE_USE_FOUNDRY",
                     "CLAUDE_CODE_USE_ANTHROPIC_AWS", "AWS_ACCESS_KEY_ID", "AWS_PROFILE", "ANTHROPIC_AUTH_TOKEN",
                     "CLAUDE_CODE_OAUTH_TOKEN", "ANTHROPIC_BASE_URL", "GOOGLE_APPLICATION_CREDENTIALS",
                     "ANTHROPIC_VERTEX_PROJECT_ID", "ANTHROPIC_AWS_WORKSPACE_ID"):
            with self.subTest(name=name):
                self.assertIsNotNone(cp.environment_problem({name: "1"}))
                self.assertIsNotNone(cp.environment_problem({name: "1", "ANTHROPIC_API_KEY": "k",
                                                             cp.API_KEY_MARKER: "1"}))

    def test_the_ides_chosen_key_is_allowed_alone(self):
        self.assertIsNone(cp.environment_problem({"ANTHROPIC_API_KEY": "k", cp.API_KEY_MARKER: "1"}))
        self.assertIsNotNone(cp.environment_problem({cp.API_KEY_MARKER: "1"}))

    def test_the_process_refuses_to_start_with_a_stray_key(self):
        env = {k: v for k, v in os.environ.items() if not cp.credential_variables({k: v})}
        env["ANTHROPIC_API_KEY"] = "sk-test-not-real"
        env.pop(cp.API_KEY_MARKER, None)
        proc = subprocess.run([sys.executable, str(SCRIPT)], input=b"", capture_output=True, env=env, timeout=60)
        self.assertEqual(proc.returncode, 3)
        first = json.loads(proc.stdout.decode("utf-8").splitlines()[0])
        self.assertEqual(first["type"], "error")
        self.assertEqual(first["kind"], "environment")
        self.assertTrue(first["fatal"])


class ClassifyTests(unittest.TestCase):
    def test_rate_limit_events(self):
        cases = [
            ({"status": "allowed"}, "ok"),
            ({"status": "allowed_warning"}, "warn"),
            ({"status": "rejected", "rate_limit_type": "five_hour"}, "limit"),
            ({"status": "rejected", "rate_limit_type": "seven_day"}, "limit"),
            ({"status": "rejected", "rate_limit_type": "five_hour", "overage_status": "rejected"}, "limit"),
            ({"status": "rejected", "rate_limit_type": "five_hour", "overage_status": "allowed"}, "paid"),
            ({"status": "rejected", "rate_limit_type": "five_hour", "overage_status": "allowed_warning"}, "paid"),
            ({"status": "allowed", "rate_limit_type": "overage"}, "paid"),
            ({"status": "allowed_warning", "rate_limit_type": "overage"}, "paid"),
            ({"status": "rejected", "rate_limit_type": "overage"}, "paid"),
            ({"status": "rejected", "rate_limit_type": "overage", "overage_disabled_reason": "off"}, "limit"),
            ({"status": "allowed", "overage_status": "allowed"}, "overageAvailable"),
        ]
        for info, expected in cases:
            with self.subTest(info=info):
                self.assertEqual(cp.classify_rate_limit(info), expected)

    def test_failures(self):
        cases = [
            ((429, []), "limit"),
            ((None, ["You've hit your usage limit"]), "limit"),
            ((None, ["Turn on extra usage to keep going"]), "paid"),
            ((None, ["Continue with API credits?"]), "paid"),
            ((402, []), "billing"),
            ((None, ["Your credit balance is too low"]), "billing"),
            ((401, []), "auth"),
            ((None, ["Invalid API key"]), "auth"),
            ((529, []), "server"),
            ((500, []), "server"),
            ((None, ["something odd"]), "error"),
            ((None, []), None),
        ]
        for (status, texts), expected in cases:
            with self.subTest(status=status, texts=texts):
                self.assertEqual(cp.classify_failure(status, texts), expected)


# ---- the sidecar ----

class TurnTests(unittest.IsolatedAsyncioTestCase):
    async def test_a_normal_turn_streams_and_ends_with_usage_and_context(self):
        h = Harness([[init(), stream("Hel"), stream("lo"), assistant("Hello"), result()]])
        await h.start()
        self.assertEqual(len(h.of("started")), 1)
        await h.prompt()
        self.assertEqual("".join(m["text"] for m in h.of("delta")), "Hello")
        self.assertEqual(h.of("account")[0]["auth"], "login")
        end = h.of("turnEnd")[0]
        self.assertEqual(end["sessionId"], "sess")
        self.assertEqual(end["usage"]["input_tokens"], 3)
        self.assertEqual(h.of("turnFinished")[0]["stopReason"], "completed")
        self.assertEqual(h.of("context")[0]["usage"]["totalTokens"], 1234)
        self.assertEqual(h.of("context")[0]["systemAppend"], cp.SYSTEM_APPEND)
        self.assertEqual(h.client.interrupts, 0)
        self.assertTrue(h.logs("AssistantMessage"))   # the message log gets every SDK message

    async def test_a_failed_context_read_is_reported_not_only_logged(self):
        h = Harness([[init(), result()]])
        await h.start()
        await h.prompt()

        async def broken():
            raise RuntimeError("engine gone")
        h.client.get_context_usage = broken
        await h.line({"type": "contextRequest"})
        reply = h.of("context")[-1]
        self.assertIn("engine gone", reply["error"])
        self.assertNotIn("usage", reply)
        self.assertEqual(reply["systemAppend"], cp.SYSTEM_APPEND)
        self.assertTrue(h.logs("contextFailed"))

    async def test_the_options_keep_the_engine_isolated(self):
        h = Harness()
        await h.start()
        o = h.client.options
        self.assertEqual(o.setting_sources, [])
        self.assertIn("strict-mcp-config", o.extra_args)
        self.assertEqual(list(o.mcp_servers), [cp.SERVER])
        self.assertEqual(o.mcp_servers[cp.SERVER]["args"], ["--no-launch", "--pipe", r"\\.\pipe\x"])
        for tool in ("Edit", "Write", "MultiEdit", "NotebookEdit", "Bash"):
            self.assertIn(tool, o.disallowed_tools)
        self.assertFalse(cp.credential_variables(o.env or {}))
        self.assertIsNotNone(o.can_use_tool)
        # Built-ins: only the path-gated three, and none of them pre-approved (that would skip can_use_tool).
        self.assertEqual(o.tools, ["Read", "Grep", "Glob"])
        for tool in ("Read", "Grep", "Glob"):
            self.assertNotIn(tool, o.allowed_tools)
        self.assertTrue(all(t.startswith(cp.MCP_PREFIX) for t in o.allowed_tools))
        for tool in ("read_document", "open_document", "debug_source"):   # they name a file: path-gated
            self.assertNotIn(cp.MCP_PREFIX + tool, o.allowed_tools)

    async def test_the_folders_claude_md_goes_into_the_fixed_system_prompt(self):
        h = Harness([[init(), result()]])
        await h.start(conventions="Use tabs.\n")
        o = h.client.options
        self.assertEqual(o.setting_sources, [])   # the engine still reads no settings of its own
        self.assertTrue(o.system_prompt["append"].startswith(cp.SYSTEM_APPEND))
        self.assertIn("CLAUDE.md", o.system_prompt["append"])
        self.assertTrue(o.system_prompt["append"].endswith("Use tabs.\n"))
        await h.prompt()
        self.assertIn("Use tabs.", h.of("context")[0]["systemAppend"])
        self.assertEqual(h.client.prompts, ["go"], "the conventions are not in the user message")

    def test_conventions_are_capped_and_empty_ones_add_nothing(self):
        self.assertEqual(cp.system_append(None), cp.SYSTEM_APPEND)
        self.assertEqual(cp.system_append("  \n"), cp.SYSTEM_APPEND)
        long = cp.system_append("\u00e9" * 20000)
        self.assertLessEqual(len(long.encode("utf-8")) - len(cp.SYSTEM_APPEND.encode("utf-8")), cp.CONVENTIONS_MAX_BYTES + 200)

    async def test_an_api_key_account_is_reported(self):
        h = Harness([[init(key_source="ANTHROPIC_API_KEY"), result()]])
        await h.start()
        await h.prompt()
        self.assertEqual(h.of("account")[0]["auth"], "apiKey")


class ConversationTests(unittest.IsolatedAsyncioTestCase):
    async def test_a_stored_session_is_resumed(self):
        h = Harness([[init(), result()]])
        h.sidecar.find_session = lambda sid, cwd: "C:/x/" + sid + ".jsonl"
        await h.start(resumeSessionId="0f8fad5b-d9cb-469f-a165-70867728950e", model="sonnet")
        self.assertEqual(h.client.options.resume, "0f8fad5b-d9cb-469f-a165-70867728950e")
        self.assertEqual(h.client.options.model, "sonnet")
        self.assertEqual(len(h.of("started")), 1)

    async def test_a_session_the_engine_no_longer_has_is_not_started(self):
        h = Harness()
        h.sidecar.find_session = lambda sid, cwd: None
        await h.start(resumeSessionId="0f8fad5b-d9cb-469f-a165-70867728950e")
        self.assertEqual(h.of("error")[0]["kind"], "sessionNotFound")
        self.assertFalse(h.of("started"))
        self.assertFalse(h.clients, "no engine was started")

    async def test_a_new_conversation_drops_what_was_allowed_for_the_last(self):
        h = Harness()
        await h.start()
        h.sidecar.allowed_this_conversation.add("build")
        await h.start()
        self.assertEqual(h.sidecar.allowed_this_conversation, set())

    async def test_the_model_changes_between_turns_and_waits_for_a_running_one(self):
        gate = asyncio.Event()

        async def wait(client):
            await gate.wait()
            return assistant("done")
        h = Harness([[init(), wait, result()]])
        await h.start()
        await h.line({"type": "setModel", "model": "haiku"})
        self.assertEqual(h.client.models, ["haiku"])
        self.assertEqual(h.of("modelSet")[-1]["model"], "haiku")
        await h.prompt(wait=False)
        await asyncio.sleep(0)
        await h.line({"type": "setModel", "model": "opus"})
        self.assertEqual(h.client.models, ["haiku"], "not during the turn")
        gate.set()
        await asyncio.wait_for(h.sidecar.turn, 5)
        self.assertEqual(h.client.models, ["haiku", "opus"])

    async def test_finding_and_deleting_the_engines_transcript(self):
        h = Harness()
        deleted = []
        h.sidecar.find_session = lambda sid, cwd: None if sid == "gone" else "C:/p/" + sid + ".jsonl"
        h.sidecar.delete_session = lambda sid, cwd: deleted.append((sid, cwd))
        await h.line({"type": "findSession", "requestId": "r1", "sessionId": "s1", "cwd": "C:/p"})
        self.assertEqual(h.of("sessionFound")[-1], {"type": "sessionFound", "requestId": "r1", "found": True, "path": "C:/p/s1.jsonl"})
        await h.line({"type": "findSession", "requestId": "r2", "sessionId": "gone"})
        self.assertFalse(h.of("sessionFound")[-1]["found"])
        await h.line({"type": "deleteSession", "requestId": "r3", "sessionId": "s1", "cwd": "C:/p"})
        self.assertTrue(h.of("sessionDeleted")[-1]["deleted"])
        self.assertEqual(deleted, [("s1", "C:/p")])

        def missing(sid, cwd):
            raise FileNotFoundError("Session s2 not found")
        h.sidecar.delete_session = missing
        await h.line({"type": "deleteSession", "requestId": "r4", "sessionId": "s2"})
        self.assertFalse(h.of("sessionDeleted")[-1]["deleted"])
        self.assertIn("not found", h.of("sessionDeleted")[-1]["text"])


class LimitTests(unittest.IsolatedAsyncioTestCase):
    async def assert_limit(self, turn, window):
        h = Harness([turn, [result()]])
        await h.start()
        await h.prompt()
        reached = h.of("limitReached")
        self.assertEqual(len(reached), 1, h.sent)
        self.assertEqual(reached[0]["window"], window)
        self.assertEqual(h.client.interrupts, 1)
        self.assertEqual(h.of("turnFinished")[-1]["stopReason"], "limit")
        self.assertFalse(h.of("paidUsageDetected"))
        # refused until cleared, and nothing reaches the engine meanwhile
        await h.prompt("again")
        self.assertEqual(h.of("refused")[-1]["reason"], "limitReached")
        self.assertEqual(h.client.prompts, ["go"])
        await h.line({"type": "limitCleared"})
        await h.prompt("after reset")
        self.assertEqual(h.client.prompts, ["go", "after reset"])
        return h

    async def test_a_warning_only_reports(self):
        h = Harness([[init(), rate_limit("allowed_warning"), assistant(), result()]])
        await h.start()
        await h.prompt()
        self.assertEqual(h.of("rateLimit")[0]["status"], "allowed_warning")
        self.assertFalse(h.of("limitReached"))
        self.assertEqual(h.client.interrupts, 0)

    async def test_the_five_hour_limit_stops_the_turn(self):
        h = await self.assert_limit([init(), rate_limit("rejected", "five_hour"), assistant("never")], "five_hour")
        self.assertEqual(h.of("limitReached")[0]["resetsAt"], 1765000000)

    async def test_the_weekly_limit_stops_the_turn(self):
        await self.assert_limit([init(), rate_limit("rejected", "seven_day")], "seven_day")

    async def test_a_429_result_without_an_event_stops_the_turn(self):
        await self.assert_limit([init(), result(is_error=True, api_status=429)], None)

    async def test_a_rate_limit_error_on_the_assistant_message_stops_the_turn(self):
        await self.assert_limit([init(), assistant("", error="rate_limit")], None)

    async def test_a_billing_error_stops_the_turn(self):
        await self.assert_limit([init(), assistant("", error="billing_error")], "billing")

    async def test_a_limit_text_in_an_exception_stops_the_turn(self):
        h = Harness(query_error=RuntimeError("API Error: 429 rate_limit_error"))
        await h.start()
        await h.prompt()
        self.assertEqual(len(h.of("limitReached")), 1)
        await h.prompt("again")
        self.assertEqual(h.of("refused")[-1]["reason"], "limitReached")


class PaidUsageTests(unittest.IsolatedAsyncioTestCase):
    async def assert_paid(self, turn):
        h = Harness([turn, [result()]])
        await h.start()
        await h.prompt()
        self.assertEqual(len(h.of("paidUsageDetected")), 1, h.sent)
        self.assertEqual(h.client.interrupts, 1)
        self.assertEqual(h.of("turnFinished")[-1]["stopReason"], "paid")
        # stays stopped: limitCleared does not clear it, a new conversation does not either
        await h.line({"type": "limitCleared"})
        await h.prompt("again")
        await h.start()
        await h.prompt("new conversation")
        refusals = h.of("refused")
        self.assertEqual([r["reason"] for r in refusals], ["paidUsageDetected", "paidUsageDetected"])
        self.assertTrue(all(c.prompts in ([], ["go"]) for c in h.clients))
        return h

    async def test_an_overage_window_stops_everything(self):
        await self.assert_paid([init(), rate_limit("allowed", "overage"), assistant("never")])

    async def test_a_spent_window_with_overage_allowed_stops_everything(self):
        await self.assert_paid([init(), rate_limit("rejected", "five_hour", overage="allowed")])

    async def test_a_result_mentioning_extra_usage_stops_everything(self):
        await self.assert_paid([init(), result(is_error=True, errors=["Using extra usage at API rates"])])

    async def test_tool_approvals_are_denied_once_stopped(self):
        h = Harness([[init(), rate_limit("allowed", "overage")]])
        await h.start()
        await h.prompt()
        decision = await h.sidecar.can_use_tool("mcp__codetools__edit_document", {}, None)
        self.assertIsInstance(decision, sdk.PermissionResultDeny)
        self.assertFalse(h.of("approve"))

    async def test_overage_merely_available_is_reported_not_stopped(self):
        h = Harness([[init(), rate_limit("allowed", "five_hour", overage="allowed"), assistant(), result()]])
        await h.start()
        await h.prompt()
        self.assertEqual(h.of("rateLimit")[0]["overageStatus"], "allowed")
        self.assertFalse(h.of("paidUsageDetected"))
        self.assertFalse(h.of("limitReached"))
        self.assertEqual(h.client.interrupts, 0)

    async def test_an_engine_offer_of_paid_usage_is_refused(self):
        offer = system("notification", {"text": "Usage limit reached. Continue with usage credits?"})
        h = Harness([[init(), offer, assistant("never")], [result()]])
        await h.start()
        await h.prompt()
        self.assertEqual(len(h.of("paidOfferRefused")), 1)
        self.assertEqual(h.client.interrupts, 1)
        self.assertFalse(h.of("paidUsageDetected"))
        await h.prompt("again")
        self.assertEqual(h.of("refused")[-1]["reason"], "limitReached")
        self.assertEqual(h.client.prompts, ["go"])

    async def test_the_models_own_words_about_billing_do_not_stop_anything(self):
        h = Harness([[init(), assistant("Pay-as-you-go and usage credits are account settings."), result()]])
        await h.start()
        await h.prompt()
        self.assertFalse(h.of("paidUsageDetected"))
        self.assertFalse(h.of("paidOfferRefused"))


class EngineTests(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def install(self, *parts):
        exe = self.root.joinpath(*parts, "claude.exe")
        exe.parent.mkdir(parents=True, exist_ok=True)
        exe.write_bytes(b"")
        return str(exe)

    def find(self, path="", version=cp.MINIMUM_ENGINE):
        return cp.find_engine({"PATH": path, "USERPROFILE": str(self.root / "home")}, lambda exe: version)

    def test_path_comes_before_the_installers_folder(self):
        home = self.install("home", ".local", "bin")
        self.assertEqual(self.find(), (home, ""))
        tools = self.install("tools")
        self.assertEqual(self.find(str(self.root / "tools")), (tools, ""))

    def test_none_installed_says_how_to_get_it(self):
        (self.root / "npm").mkdir()
        (self.root / "npm" / "claude.cmd").write_bytes(b"")
        exe, text = self.find(str(self.root / "npm"))
        self.assertIsNone(exe)
        self.assertIn("install.ps1", text)

    def test_the_working_directory_is_never_searched(self):
        self.install("here")
        before = os.getcwd()
        self.addCleanup(os.chdir, before)
        os.chdir(self.root / "here")
        self.assertIsNone(self.find(os.pathsep.join([".", ""]))[0])
        os.chdir(before)

    def test_an_old_or_silent_one_is_refused(self):
        self.install("home", ".local", "bin")
        exe, text = self.find(version=(2, 1, 347))
        self.assertIsNone(exe)
        self.assertIn("claude update", text)
        self.assertIsNone(self.find(version=None)[0])
        self.assertIsNotNone(self.find(version=(2, 2, 0))[0])

    def test_a_program_that_is_no_claude_has_no_version(self):
        self.assertIsNone(cp.engine_version(self.install("broken")))

    def test_the_minimum_is_the_sdks_own(self):
        from claude_agent_sdk._cli_version import __cli_version__
        self.assertEqual(".".join(map(str, cp.MINIMUM_ENGINE)), __cli_version__)

    async def test_nothing_starts_without_one_and_a_later_start_works(self):
        h = Harness()
        h.sidecar.find_engine = lambda: (None, "not installed")
        await h.start()
        self.assertEqual((h.of("error")[0]["kind"], h.of("error")[0]["text"]), ("engineMissing", "not installed"))
        self.assertEqual(h.clients, [])
        h.sidecar.find_engine = lambda: ("C:\\x\\claude.exe", "")
        await h.start()
        self.assertEqual(h.client.options.cli_path, "C:\\x\\claude.exe")
        self.assertTrue(h.of("started"))


class ErrorTests(unittest.IsolatedAsyncioTestCase):
    async def test_not_signed_in_is_an_error_without_retry(self):
        h = Harness([[init(), assistant("", error="authentication_failed")]])
        await h.start()
        await h.prompt()
        self.assertEqual(h.of("error")[0]["kind"], "auth")
        self.assertEqual(len(h.client.prompts), 1)
        self.assertEqual(h.client.interrupts, 1)

    async def test_a_401_result_is_an_auth_error(self):
        h = Harness([[init(), result(is_error=True, api_status=401)]])
        await h.start()
        await h.prompt()
        self.assertEqual(h.of("error")[0]["kind"], "auth")

    async def test_an_overloaded_server_ends_the_turn(self):
        h = Harness([[init(), result(is_error=True, api_status=529)]])
        await h.start()
        await h.prompt()
        self.assertEqual(h.of("error")[0]["kind"], "server")
        self.assertEqual(h.of("turnFinished")[0]["stopReason"], "server")

    async def test_an_sdk_exception_ends_the_turn_visibly(self):
        h = Harness(query_error=RuntimeError("CLI process died"))
        await h.start()
        await h.prompt()
        self.assertIn("CLI process died", h.of("error")[0]["text"])
        self.assertEqual(h.of("turnFinished")[0]["stopReason"], "error")
        await h.prompt("again")   # not stuck
        self.assertEqual(len(h.client.prompts), 2)

    async def test_a_connect_failure_is_reported(self):
        h = Harness(connect_error=RuntimeError("Claude Code not found"))
        await h.start()
        self.assertEqual(h.of("error")[0]["kind"], "start")
        await h.prompt()
        self.assertEqual(h.of("refused")[0]["reason"], "notStarted")

    async def test_max_turns_ends_with_that_reason(self):
        h = Harness([[init(), result(is_error=True, subtype="error_max_turns")]])
        await h.start()
        await h.prompt()
        self.assertEqual(h.of("turnFinished")[0]["stopReason"], "maxTurns")
        self.assertFalse(h.of("error"))

    async def test_missing_ide_tools_end_the_turn(self):
        h = Harness([[init(status="failed"), assistant("improvising")]])
        await h.start()
        await h.prompt()
        self.assertEqual(h.of("error")[0]["kind"], "toolsUnavailable")
        self.assertEqual(h.client.interrupts, 1)

    async def test_other_mcp_servers_are_logged(self):
        h = Harness([[init(extra=("claude.ai Docs",)), result()]])
        await h.start()
        await h.prompt()
        self.assertEqual(h.logs("unexpectedMcpServers")[0]["data"]["names"], ["claude.ai Docs"])


class ProtocolTests(unittest.IsolatedAsyncioTestCase):
    async def test_bad_lines_are_counted_and_the_session_goes_on(self):
        h = Harness([[init(), result()]])
        for bad in (b"\xff\xfe not utf-8", b"{not json", b"[1,2]", b'"text"', b'{"no":"type"}',
                    b'{"type":"teleport"}', b'{"type":"prompt"}', b'{"type":"approval"}'):
            await h.line(bad)
        self.assertEqual(h.sidecar.protocol_errors, 8)
        await h.start()
        await h.prompt()
        self.assertEqual(h.of("turnFinished")[0]["stopReason"], "completed")

    async def test_a_prompt_before_start_or_during_a_turn_is_refused(self):
        gate = asyncio.Event()

        async def wait_for_gate(client):
            await gate.wait()
            return assistant("late")

        h = Harness([[init(), wait_for_gate, result()]])
        await h.prompt()
        self.assertEqual(h.of("refused")[0]["reason"], "notStarted")
        await h.start()
        await h.prompt(wait=False)
        await asyncio.sleep(0.05)
        await h.prompt("second", wait=False)
        self.assertEqual(h.of("refused")[-1]["reason"], "turnRunning")
        gate.set()
        await asyncio.wait_for(h.sidecar.turn, 5)
        self.assertEqual(h.client.prompts, ["go"])

    async def test_interrupt_without_a_turn_or_twice_is_harmless(self):
        gate = asyncio.Event()

        async def wait_for_gate(client):
            await gate.wait()
            return assistant("late")

        h = Harness([[init(), wait_for_gate, result()]])
        await h.line({"type": "interrupt"})
        await h.start()
        await h.line({"type": "interrupt"})
        await h.prompt(wait=False)
        await asyncio.sleep(0.05)
        await h.line({"type": "interrupt"})
        await h.line({"type": "interrupt"})
        gate.set()
        await asyncio.wait_for(h.sidecar.turn, 5)
        self.assertEqual(h.client.interrupts, 1)
        self.assertEqual(h.of("turnFinished")[0]["stopReason"], "user")

    def test_an_over_long_line_is_dropped_and_the_next_one_arrives(self):
        async def run():
            loop = asyncio.get_running_loop()
            queue = asyncio.Queue()
            dropped = []
            data = io.BytesIO(b"x" * 100 + b"\n" + b'{"type":"ok"}\n')
            with mock.patch.object(cp, "MAX_LINE_BYTES", 32):
                thread = threading.Thread(target=cp.read_lines, args=(data, loop, queue, dropped.append))
                thread.start()
                lines = []
                while (line := await asyncio.wait_for(queue.get(), 5)) is not None:
                    lines.append(line)
                thread.join()
            return lines, dropped

        lines, dropped = asyncio.run(run())
        self.assertEqual(lines, [b'{"type":"ok"}\n'])
        self.assertEqual(dropped, [101])

    async def test_serve_says_ready_and_shuts_down(self):
        sent = []
        clients = []

        def factory(options):
            clients.append(FakeClient(options, [[init(), stream("hi"), result()]]))
            return clients[-1]

        lines = [{"type": "start", "conversationId": "c1", "bridge": "b", "pipe": "p"},
                 {"type": "contextRequest"}, {"type": "shutdown"}]
        stdin = io.BytesIO(b"".join(json.dumps(m).encode() + b"\n" for m in lines))
        code = await cp.serve(sdk, factory, stdin, sent.append)
        self.assertEqual(code, 0)
        self.assertEqual(sent[0]["type"], "ready")
        self.assertEqual(sent[0]["protocol"], cp.PROTOCOL_VERSION)
        self.assertTrue(any(m["type"] == "context" for m in sent))
        self.assertTrue(clients[0].disconnected)

    async def test_a_context_request_before_any_conversation_says_so(self):
        sent = []
        lines = [{"type": "contextRequest"}, {"type": "shutdown"}]
        stdin = io.BytesIO(b"".join(json.dumps(m).encode() + b"\n" for m in lines))
        await cp.serve(sdk, lambda o: FakeClient(o, []), stdin, sent.append)
        context = [m for m in sent if m["type"] == "context"]
        self.assertEqual(len(context), 1)
        self.assertIn("No conversation", context[0]["error"])
        self.assertNotIn("usage", context[0])

    async def test_eof_ends_serve(self):
        code = await cp.serve(sdk, lambda o: FakeClient(o, []), io.BytesIO(b""), lambda m: None)
        self.assertEqual(code, 0)


class ApprovalTests(unittest.IsolatedAsyncioTestCase):
    async def ask(self, h, name="mcp__codetools__edit_document"):
        task = asyncio.create_task(h.sidecar.can_use_tool(name, {"path": "C:\\a.cpp"}, None))
        for _ in range(100):
            await asyncio.sleep(0.01)
            if len(h.of("approve")) > getattr(self, "seen", 0) or task.done():
                break
        self.seen = len(h.of("approve"))
        return task

    async def test_allow_deny_and_allow_for_the_conversation(self):
        h = Harness()
        await h.start()
        task = await self.ask(h)
        await h.line({"type": "approval", "requestId": h.of("approve")[-1]["requestId"], "decision": "allow"})
        self.assertIsInstance(await task, sdk.PermissionResultAllow)
        task = await self.ask(h)
        await h.line({"type": "approval", "requestId": h.of("approve")[-1]["requestId"], "decision": "deny",
                      "message": "no"})
        denied = await task
        self.assertIsInstance(denied, sdk.PermissionResultDeny)
        self.assertEqual(denied.message, "no")
        task = await self.ask(h)
        await h.line({"type": "approval", "requestId": h.of("approve")[-1]["requestId"], "decision": "allowSession"})
        self.assertIsInstance(await task, sdk.PermissionResultAllow)
        asked = len(h.of("approve"))
        self.assertIsInstance(await h.sidecar.can_use_tool("mcp__codetools__edit_document", {}, None),
                              sdk.PermissionResultAllow)
        self.assertEqual(len(h.of("approve")), asked)   # not asked again in this conversation
        await h.start()   # a new conversation asks again
        task = await self.ask(h)
        self.assertEqual(len(h.of("approve")), asked + 1)
        await h.line({"type": "approval", "requestId": h.of("approve")[-1]["requestId"], "decision": "deny"})
        await task

    async def test_an_unanswered_approval_times_out_as_a_deny(self):
        h = Harness()
        h.sidecar.approval_timeout = 0.05
        await h.start()
        decision = await h.sidecar.can_use_tool("mcp__codetools__build_run", {}, None)
        self.assertIsInstance(decision, sdk.PermissionResultDeny)
        self.assertEqual(len(h.of("approvalTimedOut")), 1)

    async def test_an_answer_for_an_unknown_request_is_ignored(self):
        h = Harness()
        await h.line({"type": "approval", "requestId": "nope", "decision": "allow"})
        self.assertEqual(h.sidecar.protocol_errors, 1)

    async def test_stopping_the_turn_denies_a_pending_approval(self):
        h = Harness()
        await h.start()
        task = await self.ask(h)
        await h.sidecar.stop("user", None)
        self.assertIsInstance(await task, sdk.PermissionResultDeny)


class PathGateTests(unittest.IsolatedAsyncioTestCase):
    """Read/Grep/Glob (plan §5b): the IDE classifies every path; nothing is pre-approved."""

    async def call(self, h, name, tool_input):
        before = len(h.of("checkPath"))
        task = asyncio.create_task(h.sidecar.can_use_tool(name, tool_input, None))
        for _ in range(200):
            await asyncio.sleep(0.005)
            if len(h.of("checkPath")) > before or task.done():
                break
        return task

    async def answer(self, h, entries):
        request = h.of("checkPath")[-1]
        await h.line({"type": "pathCheck", "requestId": request["requestId"], "paths": entries})

    def entry(self, path, kind="local drive", under=True):
        return {"path": path, "kind": kind, "local": kind == "local drive", "underFolder": under}

    async def test_a_read_under_the_open_folder_is_allowed_without_a_question(self):
        h = Harness()
        await h.start()
        task = await self.call(h, "Read", {"file_path": "C:\\proj\\src\\a.cpp"})
        self.assertEqual(h.of("checkPath")[-1]["paths"], ["C:\\proj\\src\\a.cpp"])
        await self.answer(h, [self.entry("C:\\proj\\src\\a.cpp")])
        self.assertIsInstance(await task, sdk.PermissionResultAllow)
        self.assertFalse(h.of("approve"))

    async def test_a_local_path_outside_the_folder_asks_and_allow_session_covers_only_that_path(self):
        h = Harness()
        await h.start()
        secret = "C:\\Users\\me\\.ssh\\id_rsa"
        task = await self.call(h, "Read", {"file_path": secret})
        await self.answer(h, [self.entry(secret, under=False)])
        for _ in range(100):
            await asyncio.sleep(0.005)
            if h.of("approve"):
                break
        card = h.of("approve")[-1]
        self.assertTrue(card["outsideFolder"])
        self.assertIn("outside the open folder", card["summary"])
        self.assertIn(secret, card["summary"])
        await h.line({"type": "approval", "requestId": card["requestId"], "decision": "allowSession"})
        self.assertIsInstance(await task, sdk.PermissionResultAllow)

        task = await self.call(h, "Read", {"file_path": secret})   # the same path: not asked again
        await self.answer(h, [self.entry(secret, under=False)])
        self.assertIsInstance(await task, sdk.PermissionResultAllow)
        self.assertEqual(len(h.of("approve")), 1)

        task = await self.call(h, "Read", {"file_path": "C:\\Users\\me\\.claude\\.credentials.json"})
        await self.answer(h, [self.entry("C:\\Users\\me\\.claude\\.credentials.json", under=False)])
        for _ in range(100):
            await asyncio.sleep(0.005)
            if len(h.of("approve")) == 2:
                break
        self.assertEqual(len(h.of("approve")), 2)   # another path asks again
        await h.line({"type": "approval", "requestId": h.of("approve")[-1]["requestId"], "decision": "deny"})
        self.assertIsInstance(await task, sdk.PermissionResultDeny)

    async def test_the_ides_file_reading_tools_are_gated_by_their_path_too(self):
        h = Harness()
        await h.start()
        inside = await self.call(h, cp.MCP_PREFIX + "read_document", {"path": "src\\a.cpp"})
        self.assertEqual(h.of("checkPath")[-1]["paths"], ["C:\\proj\\src\\a.cpp"])
        await self.answer(h, [self.entry("C:\\proj\\src\\a.cpp")])
        self.assertIsInstance(await inside, sdk.PermissionResultAllow)
        self.assertFalse(h.of("approve"))

        eula = "C:\\Users\\me\\Apps\\Eula.txt"
        task = await self.call(h, cp.MCP_PREFIX + "open_document", {"path": eula})
        await self.answer(h, [self.entry(eula, under=False)])
        for _ in range(100):
            await asyncio.sleep(0.005)
            if h.of("approve"):
                break
        card = h.of("approve")[-1]
        self.assertTrue(card["outsideFolder"])
        self.assertEqual(card["tool"], cp.MCP_PREFIX + "open_document")
        await h.line({"type": "approval", "requestId": card["requestId"], "decision": "deny"})
        self.assertIsInstance(await task, sdk.PermissionResultDeny)

        task = await self.call(h, cp.MCP_PREFIX + "debug_source", {"file": "\\\\127.0.0.1\\c$\\x.cpp"})
        await self.answer(h, [self.entry("\\\\127.0.0.1\\c$\\x.cpp", kind="network share", under=False)])
        self.assertIsInstance(await task, sdk.PermissionResultDeny)
        self.assertEqual(len(h.of("approve")), 1)

    async def test_a_share_network_drive_device_url_or_relative_path_is_denied_without_asking(self):
        cases = [("\\\\127.0.0.1\\c$\\x.txt", "network share", "Windows sign-in"),
                 ("Z:\\x.txt", "network drive", "Windows sign-in"),
                 ("\\\\.\\PhysicalDrive0", "device", "only read files on this computer"),
                 ("https://example.com/x", "URL", "only read files on this computer"),
                 ("x.txt", "relative", "not a full path")]
        for path, kind, reason in cases:
            h = Harness()
            await h.start()
            task = await self.call(h, "Read", {"file_path": path})
            await self.answer(h, [self.entry(path, kind=kind, under=False)])
            decision = await task
            self.assertIsInstance(decision, sdk.PermissionResultDeny, kind)
            self.assertIn(reason, decision.message, kind)
            self.assertFalse(h.of("approve"), kind)
            self.assertEqual(len(h.of("pathDenied")), 1, kind)

    async def test_one_bad_path_denies_the_whole_call(self):
        h = Harness()
        await h.start()
        task = await self.call(h, "Glob", {"pattern": "//server/share/**", "path": "C:\\proj"})
        wanted = h.of("checkPath")[-1]["paths"]
        await self.answer(h, [self.entry(wanted[0]), self.entry(wanted[1], kind="network share", under=False)])
        self.assertIsInstance(await task, sdk.PermissionResultDeny)
        self.assertFalse(h.of("approve"))

    async def test_no_answer_or_a_short_answer_denies(self):
        h = Harness()
        h.sidecar.path_check_timeout = 0.05
        await h.start()
        self.assertIsInstance(await h.sidecar.can_use_tool("Read", {"file_path": "C:\\proj\\a"}, None),
                              sdk.PermissionResultDeny)
        h.sidecar.path_check_timeout = 5
        task = await self.call(h, "Glob", {"pattern": "src/*.cpp"})
        await self.answer(h, [self.entry("C:\\proj")])   # two paths asked, one answered
        self.assertIsInstance(await task, sdk.PermissionResultDeny)

    async def test_stopping_the_turn_denies_a_pending_path_check(self):
        h = Harness()
        await h.start()
        task = await self.call(h, "Read", {"file_path": "C:\\proj\\a"})
        await h.sidecar.stop("user", None)
        self.assertIsInstance(await task, sdk.PermissionResultDeny)

    async def test_a_path_check_for_an_unknown_request_is_a_protocol_error(self):
        h = Harness()
        await h.line({"type": "pathCheck", "requestId": "nope", "paths": []})
        self.assertEqual(h.sidecar.protocol_errors, 1)

    async def test_unknown_built_ins_and_other_servers_are_denied_without_asking(self):
        h = Harness()
        await h.start()
        for name in ("WebFetch", "WebSearch", "Task", "TodoWrite", "Bash", "SomeNewTool", "mcp__other__read"):
            decision = await h.sidecar.can_use_tool(name, {"url": "http://x"}, None)
            self.assertIsInstance(decision, sdk.PermissionResultDeny, name)
        self.assertFalse(h.of("approve"))
        self.assertFalse(h.of("checkPath"))


class PathHookTests(unittest.IsolatedAsyncioTestCase):
    """The PreToolUse hook (plan §5b): every Read/Grep/Glob is checked before the engine decides anything."""

    async def hook(self, h, name, tool_input, entries):
        matcher = h.client.options.hooks["PreToolUse"][0]
        before = len(h.of("checkPath"))
        task = asyncio.create_task(matcher.hooks[0]({"tool_name": name, "tool_input": tool_input}, "t1", None))
        for _ in range(200):
            await asyncio.sleep(0.005)
            if len(h.of("checkPath")) > before or task.done():
                break
        if entries is not None:
            await h.line({"type": "pathCheck", "requestId": h.of("checkPath")[-1]["requestId"], "paths": entries})
        return (await task).get("hookSpecificOutput")

    def entry(self, path, kind="local drive", under=True):
        return {"path": path, "kind": kind, "local": kind == "local drive", "underFolder": under}

    async def test_it_covers_every_built_in_and_refuses_when_it_fails(self):
        h = Harness()
        await h.start()
        matcher, = h.client.options.hooks["PreToolUse"]
        self.assertEqual(set(matcher.matcher.split("|")), set(cp.BUILTIN_TOOLS))
        self.assertEqual(matcher.on_failure, "block")
        self.assertGreater(matcher.timeout, cp.PATH_CHECK_TIMEOUT_SECONDS)

    async def test_under_the_folder_it_has_no_opinion_and_outside_it_asks(self):
        h = Harness()
        await h.start()
        self.assertIsNone(await self.hook(h, "Grep", {"pattern": "x"}, [self.entry("C:\\proj")]))
        self.assertEqual(h.of("checkPath")[-1]["paths"], ["C:\\proj"])
        asked = await self.hook(h, "Read", {"file_path": "C:\\other\\a"}, [self.entry("C:\\other\\a", under=False)])
        self.assertEqual(asked["permissionDecision"], "ask")
        self.assertIn("C:\\other\\a", asked["permissionDecisionReason"])
        self.assertFalse(h.of("approve"), "the card comes from can_use_tool, once")

    async def test_a_share_a_silent_ide_and_a_short_answer_are_refused(self):
        h = Harness()
        await h.start()
        share = "C:\\proj\\link\\a"   # a link in the folder that leads to a share
        denied = await self.hook(h, "Read", {"file_path": share}, [self.entry(share, kind="network share", under=False)])
        self.assertEqual(denied["permissionDecision"], "deny")
        self.assertIn("Windows sign-in", denied["permissionDecisionReason"])
        self.assertEqual(len(h.of("pathDenied")), 1)
        self.assertEqual((await self.hook(h, "Read", {"file_path": "a"}, []))["permissionDecision"], "deny")
        h.sidecar.path_check_timeout = 0.02
        self.assertEqual((await self.hook(h, "Read", {"file_path": "a"}, None))["permissionDecision"], "deny")

    async def test_a_stopped_turn_refuses_even_a_path_under_the_folder(self):
        h = Harness()
        await h.start()
        h.sidecar.stop_turn = "user"
        denied = await self.hook(h, "Read", {"file_path": "a"}, [self.entry("C:\\proj\\a")])
        self.assertEqual(denied["permissionDecision"], "deny")


class ToolPathTests(unittest.TestCase):
    def test_a_home_folder_path_is_the_home_folder(self):
        home = os.path.expanduser("~")
        self.assertEqual(cp.tool_paths("Read", {"file_path": "~/.ssh/id"}, "C:\\proj"), [home + "/.ssh/id"])
        self.assertEqual(cp.tool_paths("Grep", {"pattern": "x", "path": "~"}, "C:\\proj"), [home])
        self.assertEqual(cp.tool_paths("Glob", {"pattern": "~\\.ssh\\*"}, "C:\\proj")[1].replace("\\", "/"),
                         home.replace("\\", "/") + "/.ssh")
        self.assertEqual(cp.tool_paths("Read", {"file_path": " ~/.ssh/id"}, "C:\\proj"), [home + "/.ssh/id"])
        self.assertEqual(cp.tool_paths("Read", {"file_path": " D:\\x"}, "C:\\proj"), ["D:\\x"])
        self.assertEqual(cp.tool_paths("Glob", {"pattern": " D:/x/*"}, "C:\\proj"), ["C:\\proj", "D:/x"])
        self.assertEqual(cp.tool_paths("Read", {"file_path": "~tmp.txt"}, "C:\\proj"), ["C:\\proj\\~tmp.txt"])

    def test_read_grep_and_glob_paths_are_made_absolute_against_the_folder(self):
        self.assertEqual(cp.tool_paths("Read", {"file_path": "C:\\a\\b.cpp"}, "C:\\proj"), ["C:\\a\\b.cpp"])
        self.assertEqual(cp.tool_paths("Read", {"file_path": "src\\b.cpp"}, "C:\\proj"), ["C:\\proj\\src\\b.cpp"])
        self.assertEqual(cp.tool_paths("Read", {"file_path": "\\\\srv\\s\\f"}, "C:\\proj"), ["\\\\srv\\s\\f"])
        self.assertEqual(cp.tool_paths("Grep", {"pattern": "x"}, "C:\\proj"), ["C:\\proj"])
        self.assertEqual(cp.tool_paths("Grep", {"pattern": "x", "path": "D:\\other"}, "C:\\proj"), ["D:\\other"])
        self.assertEqual(cp.tool_paths("Read", {}, "C:\\proj"), ["C:\\proj"])
        self.assertEqual(cp.tool_paths("Read", {"file_path": "a"}, None), ["a"])   # stays relative: denied

    def test_a_glob_patterns_fixed_part_is_checked_too(self):
        self.assertEqual(cp.tool_paths("Glob", {"pattern": "**/*.cpp"}, "C:\\proj"), ["C:\\proj"])
        self.assertEqual(cp.tool_paths("Glob", {"pattern": "src/*.cpp"}, "C:\\proj"), ["C:\\proj", "C:\\proj\\src"])
        self.assertEqual(cp.tool_paths("Glob", {"pattern": "../../secret/*"}, "C:\\proj"),
                         ["C:\\proj", "C:\\proj\\../../secret"])
        self.assertEqual(cp.tool_paths("Glob", {"pattern": "C:/Users/*/.ssh/*"}, "C:\\proj"), ["C:\\proj", "C:/Users"])
        self.assertEqual(cp.tool_paths("Glob", {"pattern": "//server/share/**"}, "C:\\proj"),
                         ["C:\\proj", "//server/share"])
        self.assertEqual(cp.tool_paths("Glob", {"pattern": "\\\\server\\share\\*"}, "C:\\proj"),
                         ["C:\\proj", "//server/share"])

if __name__ == "__main__":
    unittest.main()
