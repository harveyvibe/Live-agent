# Thử Pipecat với Live Agent trên Windows

Xem [kết quả trên Quadro T1000](RESULTS.md). Bộ thử dùng [fork của harveyvibe](https://github.com/harveyvibe/pipecat) ở commit `7d96b511273d93a84ba1a1c762a89ea3a70477e1`. Phần tích hợp nằm trong thư mục này để có thể đổi phiên bản Pipecat độc lập với ứng dụng Win32. Bản clone nằm ở `experiments/pipecat` và được Git của Live Agent bỏ qua.

## Chuẩn bị một lần

Chạy tại thư mục gốc Live Agent với Python 3.11, uv, Ollama và MSYS2 UCRT64 có CMake, Ninja, GCC. Nếu đã cài sidecar, có thể bỏ qua dòng setup-voice. Các model được tải vào cache của máy.

~~~powershell
$env:Path = "C:\msys64\ucrt64\bin;$env:Path"
powershell -ExecutionPolicy Bypass -File scripts/setup-voice.ps1 -UseUv
powershell -ExecutionPolicy Bypass -File experiments/voicebench/setup.ps1
foreach ($m in 'qwen3:0.6b','qwen3:1.7b','gemma3:1b','gemma4:e2b-it-qat') { ollama pull $m }
~~~

Mở một PowerShell riêng ở thư mục gốc, chạy sidecar và chờ thông báo hoàn thành warmup. Lần đầu có thể phải tải thêm hai model tiếng Anh.

~~~powershell
$env:LIVE_AGENT_WHISPER_DEVICE = "auto"
.\voice\.venv\Scripts\python.exe voice/server.py --host 127.0.0.1 --port 31708 --preload-stt zipformer
~~~

## Thử một câu

Trong cửa sổ ban đầu, dùng file WAV mono PCM16 chứa trọn một câu. Chọn tên mới cho file đầu ra. Chương trình chỉ gọi dịch vụ loopback. Đổi tham số `--words 5` thành `--words 0` để chờ hết câu. Hai giọng Piper dùng cho tiếng Việt và tiếng Anh. Pipecat chọn giọng Việt nếu bản chép lời có ký tự ngoài ASCII, nên có thể chọn sai khi thiếu dấu hoặc có tên riêng nước ngoài.

~~~powershell
$env:PYTHONUTF8 = '1'
$env:LOGURU_LEVEL = 'WARNING'
$env:VOICE_PORT = '31708'
$py = '.cache/pcenv/Scripts/python.exe'
& $py experiments/voicebench/reply.py question.wav answer.wav --model gemma4:e2b-it-qat --words 5
& $py experiments/voicebench/reply.py question.wav brief.wav --model gemma3:1b --brief
~~~

## Đo lại

Giữ nguyên môi trường trên. Dùng tên file kết quả mới cho mỗi lần chạy. Mỗi model được nạp trước khi đo rồi được nhả khỏi Ollama sau nhóm đo. Tránh chạy cùng lúc với cuộc gọi khác tới Ollama. Lệnh đo STT sẽ tải thêm faster-whisper Tiny và Base nếu cần.

~~~powershell
& $py -m unittest discover -s experiments/voicebench
& $py experiments/voicebench/bench.py --output .cache/turns.jsonl
& $py experiments/voicebench/speech.py .cache/stt.jsonl
& $py experiments/voicebench/bench.py --prompt-test --models gemma3:1b qwen3:1.7b --repeat 1 --output .cache/prompts.jsonl
& $py experiments/voicebench/report.py .cache/turns.jsonl .cache/stt.jsonl .cache/prompts.jsonl
~~~

- Để chạy nhanh, thêm `--models qwen3:1.7b --cases vi1 en1 --repeat 1` vào lệnh bench.
- Thêm `--brief` vào lệnh reply để thử prompt một câu. Phép đo `--prompt-test` xen kẽ prompt mặc định và prompt này trên cùng pipeline Pipecat đọc sớm. Yêu cầu làm nóng lúc STT vẫn dùng prompt mặc định vì chưa biết ngôn ngữ.
- Câu hỏi được tạo một lần bằng Piper và giữ ở `.cache/voicebench`. File vi1.wav cũng dùng được làm đầu vào cho reply.py. Khi đổi câu trong CASES, đổi tên mẫu để tránh dùng lại cache cũ. Piper có thể tạo các bản đọc hơi khác nhau trên máy khác.
- Các mốc heard_ms, token_ms, audio_ms và total_ms đều tính từ lúc bắt đầu xử lý PCM. Mốc heard_ms bao gồm thời gian đợi cả STT và yêu cầu làm nóng Ollama song song. total_ms kết thúc khi đã tạo hết âm thanh. load_ms là thời gian một yêu cầu chuẩn bị trước cả nhóm, lặp lại trên từng dòng để tiện lọc. vram là số byte do Ollama báo cho model đang nạp.
- Các đường đo có chung Ollama, prompt và sidecar. Native gọi trực tiếp run_voice_turn với WinHTTP. Pipecat dùng PipelineWorker, các FrameProcessor riêng và HTTPX dùng lại kết nối. Chênh lệch gồm cả cách gửi HTTP, chọn giọng và tách câu. Không thể quy toàn bộ chênh lệch cho riêng framework.
- Chỉ thử từng lượt độc lập. Chưa đo mic, VAD, chặn phát khi người dùng nói tiếp, độ trễ loa, hội thoại nhiều lượt hay chia sẻ màn hình. Dừng sidecar thử nghiệm bằng Ctrl+C sau khi dùng.
