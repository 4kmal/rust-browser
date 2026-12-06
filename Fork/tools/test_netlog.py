#!/usr/bin/env python3
"""Tests of what netlog.py keeps and leaves out. Run: python Fork/tools/test_netlog.py"""

import io
import json
import re
import unittest

import netlog


class FakeConnection:
    def __init__(self):
        self.sent = []

    def send(self, packet):
        self.sent.append(packet)


class WhatIsKept(unittest.TestCase):
    def test_a_host_is_wanted_with_everything_below_it_and_nothing_beside_it(self):
        self.assertTrue(netlog.host_is_wanted("x.com", ["x.com"]))
        self.assertTrue(netlog.host_is_wanted("API.X.com", ["x.com"]))
        self.assertFalse(netlog.host_is_wanted("notx.com", ["x.com"]))
        self.assertFalse(netlog.host_is_wanted("x.com.example", ["x.com"]))
        self.assertFalse(netlog.host_is_wanted("", ["x.com"]))

    def test_a_url_keeps_the_names_of_its_query_parameters_and_none_of_their_values(self):
        described = netlog.described_url("https://api.example.test/1.1/flow/task.json?flow_name=sign-in&token=SECRET")
        self.assertEqual(described["host"], "api.example.test")
        self.assertEqual(described["path"], "/1.1/flow/task.json")
        self.assertEqual(described["query_names"], ["flow_name", "token"])
        self.assertNotIn("SECRET", json.dumps(described))
        self.assertNotIn("sign-in", json.dumps(described))

    def test_headers_keep_their_names_and_only_the_values_that_hold_no_secret(self):
        described = netlog.described_headers(
            [
                {"name": "Cookie", "value": "session=SECRET"},
                {"name": "Authorization", "value": "Bearer SECRET"},
                {"name": "X-Csrf-Token", "value": "SECRET"},
                {"name": "Content-Type", "value": "application/json"},
            ]
        )
        self.assertEqual(described["names"], ["cookie", "authorization", "x-csrf-token", "content-type"])
        self.assertEqual(described["values"], {"content-type": "application/json"})
        self.assertNotIn("SECRET", json.dumps(described))

    def test_a_reply_that_refuses_keeps_the_codes_and_messages_of_its_errors_and_nothing_else(self):
        text = json.dumps({"errors": [{"code": 399, "message": "Try again.", "token": "SECRET"}], "flow_token": "SECRET"})
        kept = netlog.kept_of_reply(400, "application/json; charset=utf-8", text, keeps_steps=False)
        self.assertEqual(kept, {"errors": [{"code": 399, "message": "Try again."}]})

    def test_a_reply_that_refuses_nothing_keeps_nothing(self):
        text = json.dumps({"flow_token": "SECRET", "subtasks": [{"subtask_id": "EnterCode", "secret": "SECRET"}]})
        self.assertEqual(netlog.kept_of_reply(200, "application/json", text, keeps_steps=False), {})

    def test_the_steps_of_a_flow_are_kept_by_name_where_asked_for(self):
        text = json.dumps(
            {"flow_token": "SECRET", "status": "success", "subtasks": [{"subtask_id": "EnterCode", "secret": "SECRET"}]}
        )
        kept = netlog.kept_of_reply(200, "application/json", text, keeps_steps=True)
        self.assertEqual(kept, {"steps": ["EnterCode"], "flow_status": "success"})

    def test_a_refusal_that_is_not_json_keeps_only_its_length(self):
        kept = netlog.kept_of_reply(403, "text/html", "<p>SECRET</p>", keeps_steps=True)
        self.assertEqual(kept, {"reply_was_not_json": True, "reply_characters": 13})

    def test_a_long_message_is_cut(self):
        text = json.dumps({"errors": [{"message": "m" * 1000}]})
        kept = netlog.kept_of_reply(400, "application/json", text, keeps_steps=False)
        self.assertEqual(len(kept["errors"][0]["message"]), netlog.LONGEST_MESSAGE_KEPT)


class WhatIsAskedOfTheBrowser(unittest.TestCase):
    def recorded(self, url, status, mime_type, reply_text, reply_headers, request_headers, steps=()):
        connection = FakeConnection()
        out = io.StringIO()
        recorder = netlog.Recorder(connection, ["example.test"], [re.compile(pattern) for pattern in steps], out)
        available = {
            "resourceId": 7,
            "actor": "event7",
            "url": url,
            "method": "POST",
            "startedDateTime": "2026-01-01T00:00:00.000Z",
            "timeStamp": 1,
            "cause": {"type": "fetch"},
        }
        recorder.take_packet({"from": "frame", "type": "resources-available-array", "array": [["network-event", [available]]]})

        def update(updates):
            entry = {"resourceId": 7, "resourceUpdates": updates}
            recorder.take_packet({"from": "frame", "type": "resources-updated-array", "array": [["network-event", [entry]]]})

        update({"status": str(status), "mimeType": mime_type})
        update({"contentSize": len(reply_text), "totalTime": 12, "responseContentAvailable": True})
        answers = {
            "getRequestHeaders": {"from": "event7", "headers": request_headers},
            "getResponseHeaders": {"from": "event7", "headers": reply_headers},
            "getResponseContent": {"from": "event7", "content": {"text": reply_text, "mimeType": mime_type, "encoding": None}},
        }
        for packet in list(connection.sent):
            recorder.take_packet(answers[packet["type"]])
        return connection.sent, out.getvalue()

    def test_the_body_and_the_cookies_of_a_request_are_never_asked_for(self):
        sent, _ = self.recorded(
            "https://api.example.test/flow?step=2",
            400,
            "application/json",
            json.dumps({"errors": [{"code": 1, "message": "No."}]}),
            [{"name": "set-cookie", "value": "id=SECRET"}],
            [{"name": "cookie", "value": "id=SECRET"}],
        )
        asked = [packet["type"] for packet in sent]
        self.assertEqual(asked, ["getRequestHeaders", "getResponseHeaders", "getResponseContent"])

    def test_a_line_holds_what_happened_and_no_secret(self):
        _, written = self.recorded(
            "https://api.example.test/flow?step=SECRET",
            400,
            "application/json",
            json.dumps({"errors": [{"code": 1, "message": "No."}], "flow_token": "SECRET"}),
            [{"name": "set-cookie", "value": "id=SECRET"}, {"name": "content-type", "value": "application/json"}],
            [{"name": "cookie", "value": "id=SECRET"}, {"name": "authorization", "value": "Bearer SECRET"}],
        )
        line = json.loads(written)
        self.assertNotIn("SECRET", written)
        self.assertEqual(line["status"], 400)
        self.assertEqual(line["method"], "POST")
        self.assertEqual(line["url"]["path"], "/flow")
        self.assertEqual(line["errors"], [{"code": 1, "message": "No."}])
        self.assertEqual(line["request_headers"]["names"], ["cookie", "authorization"])
        self.assertEqual(line["reply_headers"]["values"], {"content-type": "application/json"})

    def test_a_request_to_another_host_is_not_recorded(self):
        sent, written = self.recorded("https://other.test/flow", 400, "application/json", "{}", [], [])
        self.assertEqual(sent, [])
        self.assertEqual(written, "")

    def test_the_text_of_a_reply_that_is_no_json_and_refuses_nothing_is_not_asked_for(self):
        sent, written = self.recorded("https://example.test/page", 200, "text/html", "<p>SECRET</p>", [], [])
        self.assertEqual([packet["type"] for packet in sent], ["getRequestHeaders", "getResponseHeaders"])
        self.assertNotIn("SECRET", written)
        self.assertEqual(json.loads(written)["status"], 200)


if __name__ == "__main__":
    unittest.main()
