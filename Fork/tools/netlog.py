#!/usr/bin/env python3
"""Records what pages ask of the network, without what they send and without secrets.

Connects to the DevTools server of a browser started with --devtools[=port], which listens on this computer
only, and writes one line of JSON for each request to the hosts named:

  when it started, the method, the host and the path, the names of the query parameters, what asked for it,
  the status, the type and the size of the reply, how long it took, the names of the request headers and of
  the reply headers.

What it leaves out, so that a record can be shown to someone else:

  * the body of every request: it is never asked for;
  * cookies: they are never asked for, and the headers that carry them are kept by name only;
  * the value of every header that is not on the short list below, which holds no secret;
  * the value of every query parameter;
  * the text of every reply, but for one that refuses something: of that the status, and the codes and
    messages of its "errors" where it is JSON. With --steps, the names of the steps of a sign-in flow that a
    reply to one of the paths named lists are kept as well. No other part of a reply is written.

    python Fork/tools/netlog.py --hosts x.com,twitter.com --out sign-in.jsonl

Stop it with Ctrl+C. It ends by itself when the browser closes.
"""

import argparse
import collections
import json
import re
import socket
import sys
import time
import urllib.parse

# Headers whose values say how a request was made and hold nothing of the person or the session.
HEADERS_KEPT_WITH_THEIR_VALUES = frozenset(
    [
        "accept",
        "accept-encoding",
        "accept-language",
        "cache-control",
        "content-encoding",
        "content-length",
        "content-type",
        "retry-after",
        "sec-fetch-dest",
        "sec-fetch-mode",
        "sec-fetch-site",
        "server",
        "user-agent",
        "x-rate-limit-limit",
        "x-rate-limit-remaining",
        "x-rate-limit-reset",
        "x-response-time",
    ]
)

# Of a message that a server wrote into a refusal, this much is kept.
LONGEST_MESSAGE_KEPT = 300


def host_is_wanted(host, wanted_hosts):
    """Whether `host` is one of `wanted_hosts` or lies below one of them."""
    host = (host or "").lower().rstrip(".")
    return any(host == wanted or host.endswith("." + wanted) for wanted in wanted_hosts)


def described_url(url):
    """The host and the path of `url`, and the names of its query parameters: never their values."""
    parts = urllib.parse.urlsplit(url)
    names = sorted({name for name, _ in urllib.parse.parse_qsl(parts.query, keep_blank_values=True)})
    return {"scheme": parts.scheme, "host": (parts.hostname or "").lower(), "path": parts.path, "query_names": names}


def described_headers(headers):
    """The names of `headers` in the order they came, with the values of those that hold no secret."""
    names = []
    values = {}
    for header in headers or []:
        name = str(header.get("name", "")).lower()
        if not name:
            continue
        names.append(name)
        if name in HEADERS_KEPT_WITH_THEIR_VALUES:
            values[name] = str(header.get("value", ""))[:LONGEST_MESSAGE_KEPT]
    return {"names": names, "values": values}


def errors_of(reply):
    """The codes and messages of the errors that a JSON reply lists."""
    errors = reply.get("errors") if isinstance(reply, dict) else None
    if isinstance(errors, dict):
        errors = [errors]
    if not isinstance(errors, list):
        error = reply.get("error") if isinstance(reply, dict) else None
        errors = [{"message": error}] if isinstance(error, str) else []
    kept = []
    for error in errors:
        if isinstance(error, str):
            kept.append({"message": error[:LONGEST_MESSAGE_KEPT]})
        elif isinstance(error, dict):
            entry = {}
            if isinstance(error.get("code"), (int, str)):
                entry["code"] = error["code"]
            if isinstance(error.get("message"), str):
                entry["message"] = error["message"][:LONGEST_MESSAGE_KEPT]
            if entry:
                kept.append(entry)
    return kept


def step_names_of(reply):
    """The names of the steps a sign-in flow's reply lists."""
    subtasks = reply.get("subtasks") if isinstance(reply, dict) else None
    if not isinstance(subtasks, list):
        return []
    return [str(subtask["subtask_id"])[:80] for subtask in subtasks if isinstance(subtask, dict) and "subtask_id" in subtask]


def kept_of_reply(status, mime_type, text, keeps_steps):
    """What is written of a reply's text: nothing, unless it refuses something or lists the steps of a flow."""
    kept = {}
    reply = None
    if "json" in (mime_type or "").lower():
        try:
            reply = json.loads(text)
        except ValueError:
            reply = None
    errors = errors_of(reply) if reply is not None else []
    if errors:
        kept["errors"] = errors
    if keeps_steps and reply is not None:
        steps = step_names_of(reply)
        if steps:
            kept["steps"] = steps
        if isinstance(reply, dict) and isinstance(reply.get("status"), str):
            kept["flow_status"] = reply["status"][:40]
    if status >= 400 and reply is None:
        kept["reply_was_not_json"] = True
        kept["reply_characters"] = len(text or "")
    return kept


class Connection:
    """One client of a DevTools server: packets are the length of a JSON text, a colon, and the text."""

    def __init__(self, port, timeout):
        self.socket = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        self.socket.settimeout(1.0)
        self.received = b""

    def send(self, packet):
        text = json.dumps(packet).encode("utf-8")
        self.socket.sendall(str(len(text)).encode("ascii") + b":" + text)

    def packets(self):
        """Every whole packet that has come, waiting at most a second for more. None once the server has gone."""
        try:
            data = self.socket.recv(1 << 16)
            if not data:
                return None
            self.received += data
        except socket.timeout:
            pass
        except OSError:
            return None
        packets = []
        while True:
            colon = self.received.find(b":")
            if colon < 0:
                break
            length = int(self.received[:colon])
            if len(self.received) < colon + 1 + length:
                break
            packets.append(json.loads(self.received[colon + 1 : colon + 1 + length].decode("utf-8")))
            self.received = self.received[colon + 1 + length :]
        return packets


class Recorder:
    def __init__(self, connection, wanted_hosts, step_paths, out):
        self.connection = connection
        self.wanted_hosts = wanted_hosts
        self.step_paths = step_paths
        self.out = out
        # What each actor is still to answer, in the order it was asked.
        self.awaited = collections.defaultdict(collections.deque)
        self.watched_tabs = set()
        self.requests = {}
        self.written = 0

    def ask(self, actor, kind, on_answer, **parameters):
        packet = {"to": actor, "type": kind}
        packet.update(parameters)
        self.awaited[actor].append(on_answer)
        self.connection.send(packet)

    def list_tabs(self):
        self.ask("root", "listTabs", self.take_tabs)

    def take_tabs(self, answer):
        for tab in answer.get("tabs", []):
            actor = tab.get("actor")
            if actor and actor not in self.watched_tabs:
                self.watched_tabs.add(actor)
                self.ask(actor, "getWatcher", self.take_watcher, isServerTargetSwitchingEnabled=True)

    def take_watcher(self, answer):
        watcher = answer.get("actor")
        if watcher:
            self.ask(watcher, "watchTargets", lambda _: None, targetType="frame")

    def take_packet(self, packet):
        sender = packet.get("from")
        kind = packet.get("type")
        if "applicationType" in packet:
            # The server's greeting, which answers nothing.
            return
        if kind == "tabListChanged":
            self.list_tabs()
        elif kind == "resources-available-array":
            for resource_type, resources in packet.get("array", []):
                if resource_type == "network-event":
                    for resource in resources:
                        self.request_started(resource)
        elif kind == "resources-updated-array":
            for resource_type, updates in packet.get("array", []):
                if resource_type == "network-event":
                    for update in updates:
                        self.request_updated(update)
        elif kind is None and self.awaited[sender]:
            self.awaited[sender].popleft()(packet)

    def request_started(self, resource):
        url = described_url(resource.get("url", ""))
        if not host_is_wanted(url["host"], self.wanted_hosts):
            return
        self.requests[resource.get("resourceId")] = {
            "actor": resource.get("actor"),
            "started": resource.get("startedDateTime"),
            "started_ms": resource.get("timeStamp"),
            "method": resource.get("method"),
            "url": url,
            "asked_by": (resource.get("cause") or {}).get("type"),
            "is_navigation": bool(resource.get("isNavigationRequest")),
        }

    def request_updated(self, update):
        request = self.requests.get(update.get("resourceId"))
        if request is None:
            return
        updates = update.get("resourceUpdates") or {}
        if "status" in updates:
            request["status"] = int(updates["status"] or 0)
            request["reply_type"] = updates.get("mimeType", "")
            request["from_cache"] = bool(updates.get("fromCache"))
        if "contentSize" in updates:
            request["reply_bytes"] = updates.get("contentSize")
            request["took_ms"] = updates.get("totalTime")
        if updates.get("responseContentAvailable"):
            self.request_finished(update.get("resourceId"), request)

    def request_finished(self, resource_id, request):
        actor = request.pop("actor")
        del self.requests[resource_id]
        # A request that never got a reply has no status.
        status = request.setdefault("status", 0)

        def take_request_headers(answer):
            request["request_headers"] = described_headers(answer.get("headers"))

        def take_reply_headers(answer):
            request["reply_headers"] = described_headers(answer.get("headers"))
            if not wants_text:
                self.write(request)

        def take_content(answer):
            content = answer.get("content") or {}
            if content.get("encoding") is None and isinstance(content.get("text"), str):
                request.update(kept_of_reply(status, content.get("mimeType", ""), content["text"], keeps_steps))
            self.write(request)

        keeps_steps = any(pattern.search(request["url"]["path"]) for pattern in self.step_paths)
        wants_text = status >= 400 or keeps_steps or "json" in request.get("reply_type", "").lower()
        # The body and the cookies of the request are never asked for.
        self.ask(actor, "getRequestHeaders", take_request_headers)
        self.ask(actor, "getResponseHeaders", take_reply_headers)
        if wants_text:
            self.ask(actor, "getResponseContent", take_content)

    def write(self, request):
        self.out.write(json.dumps(request, sort_keys=True) + "\n")
        self.out.flush()
        self.written += 1


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", type=int, default=6000, help="the port the browser was started with (--devtools=port)")
    parser.add_argument("--hosts", required=True, help="hosts to record, with everything below them, separated by commas")
    parser.add_argument("--out", required=True, help="the file the lines are added to")
    parser.add_argument(
        "--steps",
        action="append",
        default=[],
        metavar="PATH-PATTERN",
        help="keep the names of the steps of a sign-in flow from replies to paths this pattern finds",
    )
    parser.add_argument("--wait", type=float, default=30.0, help="seconds to wait for the browser's DevTools server")
    arguments = parser.parse_args()

    wanted_hosts = [host.strip().lower() for host in arguments.hosts.split(",") if host.strip()]
    step_paths = [re.compile(pattern) for pattern in arguments.steps]
    waits_until = time.monotonic() + arguments.wait
    while True:
        try:
            connection = Connection(arguments.port, timeout=2.0)
            break
        except OSError:
            if time.monotonic() >= waits_until:
                print(f"No DevTools server on port {arguments.port}: start the browser with --devtools={arguments.port}")
                return 1
            time.sleep(0.5)

    with open(arguments.out, "a", encoding="utf-8") as out:
        recorder = Recorder(connection, wanted_hosts, step_paths, out)
        recorder.list_tabs()
        print(f"Recording requests to {', '.join(wanted_hosts)} into {arguments.out}. Ctrl+C stops.", flush=True)
        try:
            while True:
                packets = connection.packets()
                if packets is None:
                    break
                for packet in packets:
                    recorder.take_packet(packet)
        except KeyboardInterrupt:
            pass
        print(f"{recorder.written} requests written.", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
