import unittest

from bench import chunks, summary, chat_request


class BenchTest(unittest.TestCase):
    def test_first_phrase_only(self):
        self.assertEqual(list(chunks(["Thủ đô của Việt", " Nam", " là Hà ", "Nội."], 5)),
                         ["Thủ đô của Việt Nam", "là Hà Nội."])

    def test_sentence_flush_and_decimal(self):
        self.assertEqual(list(chunks(["Pi is 3.", "14. Good", " morning"], 0)),
                         ["Pi is 3.14.", "Good morning"])

    def test_native_prompt_parity(self):
        req = chat_request("qwen3:0.6b", "hello", "en")
        self.assertEqual(req["messages"][1]["content"], "hello\n(Reply in English.)")
        self.assertFalse(req["think"])
        self.assertEqual(req["options"]["num_ctx"], 4096)

    def test_short_prompt_is_monolingual(self):
        vi = chat_request("gemma3:1b", "Xin chào", "vi", brief=True)["messages"]
        self.assertIn("tiếng Việt", vi[0]["content"])
        self.assertEqual(vi[1]["content"], "Xin chào")
        en = chat_request("gemma3:1b", "hello", "en", brief=True)["messages"]
        self.assertIn("English", en[0]["content"])
        self.assertNotIn("tiếng Việt", en[0]["content"])

    def test_failed_turns_not_counted_as_zero(self):
        data = [{"audio_ms": 900, "total_ms": 2500}, {"error": "empty"},
                {"audio_ms": 500, "total_ms": 1300}]
        self.assertEqual(summary(data), {"ok": 2, "failed": 1, "audio_ms": 700,
                                         "total_ms": 1900})
        self.assertIsNone(summary([data[1]])["audio_ms"])


class ReplayTest(unittest.IsolatedAsyncioTestCase):
    async def test_frame_pipeline(self):
        import io
        import json
        import wave
        import httpx
        from bench import pipe_turn

        buf = io.BytesIO()
        with wave.open(buf, "wb") as f:
            f.setparams((1, 2, 16000, 0, "NONE", ""))
            f.writeframes(bytes(640))

        def respond(req):
            if req.url.path.endswith("/speech"):
                return httpx.Response(200, content=buf.getvalue())
            if req.url.path.endswith("/transcriptions"):
                return httpx.Response(200, json={"text": "hello"})
            if not json.loads(req.content)["stream"]:
                return httpx.Response(200, json={"done": True})
            parts = [dict(message=dict(content="Hello from your test voice "), done=False),
                     dict(message=dict(content="assistant."), done=True, eval_count=5,
                          eval_duration=100000000)]
            return httpx.Response(200, text="\n".join(map(json.dumps, parts)))

        async with httpx.AsyncClient(transport=httpx.MockTransport(respond)) as client:
            clips = []
            row = await pipe_turn(client, "test", bytes(640), 16000, 5, clips=clips)
        self.assertEqual(clips, [(bytes(640), 16000)] * 2)
        self.assertNotIn("error", row)
        self.assertEqual(row["clips"], 2)
        self.assertLessEqual(row["heard_ms"], row["token_ms"])
        self.assertLessEqual(row["token_ms"], row["audio_ms"])
        self.assertLessEqual(row["audio_ms"], row["total_ms"])


class MetricsTest(unittest.TestCase):
    def test_word_edits(self):
        from report import word_errors
        self.assertEqual(word_errors("Thủ đô?", "THỦ ĐÔ"), (0, 2))
        self.assertEqual(word_errors("How many minutes", "how many monitors"), (1, 3))
        self.assertEqual(word_errors("một hai", "số một"), (2, 2))

    def test_missing_pair_is_rejected(self):
        from report import paired
        with self.assertRaises(ValueError):
            paired([dict(case="vi1", path="native", repeat=0, audio_ms=400)])
