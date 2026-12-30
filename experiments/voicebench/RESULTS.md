# Đo giọng nói trên laptop ngày 30/12/2026

**Giữ Gemma 4 E2B QAT, Zipformer + Parakeet và Piper cho Live Agent.** Với Gemma 4, Pipecat đọc sớm tiết kiệm khoảng một phần mười giây trước khi có âm thanh. Kết quả này đủ để thử tiếp cách gửi yêu cầu và chia câu trong Win32. Chưa có dữ liệu về ngắt lời hay hội thoại dài để quyết định thay toàn bộ ứng dụng.

## 144 lượt từ PCM đến WAV

Máy Windows 11 Pro, i7-9850H 6 nhân 12 luồng, RAM 16 GB, Quadro T1000 4 GB. Live Agent `7c907c4`, Pipecat [`7d96b51`](https://github.com/harveyvibe/pipecat/tree/7d96b511273d93a84ba1a1c762a89ea3a70477e1), Python 3.11.4 và Ollama 0.40.26. Tất cả chạy cục bộ.

Mỗi ô là trung vị **ms tới WAV đầu / ms tạo xong toàn bộ WAV** của 12 lượt. Càng thấp càng tốt. Cột cuối là lượng bộ nhớ model do API Ollama báo, không phải mức VRAM đỉnh của máy.

| Model Ollama | Live Agent C++ | Pipecat hết câu | Pipecat đọc sớm | MiB |
|---|---:|---:|---:|---:|
| gemma4:e2b-it-qat | 1264 / 1448 | 1291 / 1390 | **1140 / 1338** | 1576 |
| qwen3:0.6b | 1224 / 1798 | 1244 / 1551 | **977** / 1673 | 885 |
| qwen3:1.7b | 1487 / 1605 | 1357 / 1357 | **1293** / 1451 | 1624 |
| gemma3:1b | **1259** / 1953 | 1552 / 1748 | 1261 / 1837 | 837 |

Với Gemma 4, Pipecat đọc sớm nhanh hơn native ở 10/12 cặp. Trung vị mức tiết kiệm từng cặp là **104 ms**. Hiệu hai trung vị độc lập là 124 ms. Riêng sáu lượt tiếng Việt, trung vị lần lượt là 1031 và 1146 ms. Sáu lượt tiếng Anh là 1248 và 1268 ms.

| Model | Số lượt đọc sớm nhanh hơn native | Trung vị chênh lệch từng cặp, ms | Token/s khi sinh chữ, Pipecat đọc sớm |
|---|---:|---:|---:|
| Gemma 4 E2B QAT | 10/12 | −104 | 42,2 |
| Qwen 3 0.6B | 12/12 | −165 | 89,5 |
| Qwen 3 1.7B | 10/12 | −169 | 57,4 |
| Gemma 3 1B | 9/12 | −59 | 56,2 |

**Cách đo.** Sáu câu kiến thức ngắn do Piper tạo, ba Việt và ba Anh, mỗi câu lặp hai lần. Luân phiên thứ tự ba đường chạy. Mỗi model chạy thành một nhóm riêng, nên tải nền và nhiệt độ có thể ảnh hưởng so sánh giữa các model. Cả ba đường dùng cùng PCM, prompt giọng nói, Zipformer + Parakeet, Piper, context 4096, tối đa 220 token, tắt thinking và đặt nhiệt độ 0 để so sánh thay vì 0,3 trong ứng dụng. Cả 48 bộ ba có bản chép lời và văn bản trả lời giống hệt nhau. Không có lượt lỗi.

Live Agent dùng hàm C++ `run_voice_turn` với chế độ đọc sớm sẵn có. Pipecat dùng các bộ xử lý riêng để nhận dạng, nhận token từ Ollama, tổng hợp và thu âm thanh đầu ra. Một biến thể chờ hết câu, một biến thể cắt ở dấu ngắt hoặc khoảng năm từ đầu. Cả hai bắt đầu làm nóng Ollama song song với nhận dạng. HTTPX tái sử dụng kết nối, còn native dùng WinHTTP và kiểm tra dịch vụ Ollama. Với Gemma 4, trung vị tới token đầu là 676 ms trên native và 610 ms trên Pipecat đọc sớm. Một phần chênh lệch đã xuất hiện trước bước chia câu.

**Phạm vi.** Đã nạp model trước khi bấm giờ. Không tính khởi tạo Python, thu mic, VAD, phát loa, lịch sử, màn hình hay ngắt lời. Khi thử lần đầu, Qwen 0.6B mất 208,5 giây từ PCM tới WAV đầu, chủ yếu do đợi yêu cầu làm nóng. Trong lần đo chính, yêu cầu chuẩn bị Gemma 3 mất 100,2 giây, Gemma 4 mất 24,8 giây và Qwen 1.7B mất 11,9 giây. Qwen 0.6B lúc đó đã nằm trong bộ nhớ. Các số khởi động chỉ là quan sát đơn lẻ với trạng thái cache khác nhau. Không dùng để xếp hạng.

## Nội dung câu trả lời

- Gemma 4 trả lời đúng cả năm câu nghe đúng, dùng đúng ngôn ngữ và hỏi lại khi câu hỏi bị nghe nhầm.
- Qwen 0.6B có âm thanh sớm nhất nhưng trả lời thủ đô Việt Nam là TP.HCM. Có câu tiếng Anh model đọc lại câu hỏi trước khi trả lời. Nghe được âm thanh sớm chưa chắc đã nghe được đáp án sớm.
- Qwen 1.7B trả lời Hà Nội đúng nhưng nói mặt trời mọc hướng Tây.
- Gemma 3 1B dùng lẫn ngôn ngữ, kể cả từ tiếng Ả Rập trong câu trả lời về số ngày trong tuần.

Đây là nhận xét trên sáu câu, không thể suy ra độ chính xác tổng quát. Câu “How many minutes are in an hour?” bị nghe thành “How many monitors are in an hour?” ở tất cả đường chạy chính nên được tách khỏi đánh giá kiến thức.

## Nhận dạng tiếng nói riêng

Mỗi engine có một lượt chuẩn bị bỏ qua, sau đó 12 lần nhận dạng không chạy LLM. Tính khoảng cách chỉnh sửa theo từ sau khi bỏ dấu câu và không phân biệt hoa thường. Giữ dấu tiếng Việt, không quy đổi chữ số sang chữ. Tổng 80 từ gồm hai lần phát cùng 40 từ.

| Engine | Thiết bị | Trung vị | Tỷ lệ lỗi từ |
|---|---|---:|---:|
| Zipformer + Parakeet | CPU | 376 ms | 2/80 · 2,5% |
| faster-whisper Tiny | CUDA int8_float16 | 348 ms | 20/80 · 25% |
| faster-whisper Base | CUDA int8_float16 | 566,5 ms | 20/80 · 25% |

Tiny chỉ tiết kiệm 28 ms so với bộ đang dùng. Cả hai Whisper nghe sai nhiều từ tiếng Việt trên giọng Piper. Nên đo lại với giọng thật và tiếng ồn thực tế trước khi đổi engine.

## Thử prompt ngắn trên Pipecat đọc sớm

Thêm 24 lượt độc lập. Mỗi model nhận sáu câu, mỗi câu chạy một lần với từng prompt theo thứ tự xen kẽ. Prompt ngắn chọn ngôn ngữ theo bản chép lời, yêu cầu trả lời trực tiếp trong một câu và không nhắc lại câu hỏi. Bảng ghi trung vị ms tới WAV đầu / ms tạo xong. So sánh trong cùng bảng vì điều kiện tải máy khác đợt chính.

| Model | Prompt hiện tại | Prompt ngắn | Nhanh hơn ở |
|---|---:|---:|---:|
| Gemma 3 1B | 1299 / 1845 | **896 / 896** | 4/6 câu |
| Qwen 3 1.7B | **1088 / 1213** | 1117 / 1275 | 3/6 câu |

**Phương án nhẹ để thử là Gemma 3 1B với `--brief`.** Cả năm câu nghe đúng đều có đáp án đúng và không trộn ngôn ngữ. Có câu model chỉ đáp “7”. Với câu nghe nhầm về màn hình, model lại bịa ra 2,5 đến 3 màn hình mỗi giờ. Tốc độ tốt một phần nhờ câu trả lời ngắn hơn. Chưa đánh giá chất lượng giọng đọc.

Với Qwen 1.7B, prompt ngắn vẫn trả lời sai hướng mặt trời mọc và còn đổi đáp án thủ đô từ Hà Nội thành TP.HCM. Không nên áp prompt này cho mọi model.

## Chạy lại và kiểm tra

[Hướng dẫn](README.md) · [144 lượt chính](replay.jsonl) · [24 lượt so prompt](prompts.jsonl) · [36 lượt STT và 3 lượt chuẩn bị](stt.jsonl)

~~~powershell
.cache/pcenv/Scripts/python.exe experiments/voicebench/report.py experiments/voicebench/replay.jsonl experiments/voicebench/prompts.jsonl experiments/voicebench/stt.jsonl
~~~

