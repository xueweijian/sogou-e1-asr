#include "asr_engine.h"

#include <algorithm>
#include <chrono>
#include <vector>

namespace sogou_e1 {

AsrEngine::AsrEngine(AudioRingBuffer<int16_t>& asr_ring, UiBridge& ui_bridge)
    : asr_ring_(asr_ring), ui_bridge_(ui_bridge) {}

AsrEngine::~AsrEngine() {
    Shutdown();
}

bool AsrEngine::Prewarm(const AppConfig& config,
                        std::unique_ptr<IAsrBackend> custom_backend) {
    Shutdown();
    config_ = config;
    PublishAsrState(AsrState::Loading);

    vad_ = VadGate(16000, config.enable_vad, 500, 350);
    {
        std::lock_guard<std::mutex> llock(lang_mutex_);
        sv_language_ = config.sv_language.empty() ? "auto" : config.sv_language;
    }

    AsrModelConfig mcfg;
    mcfg.kind = config.asr_backend;
    mcfg.model_dir = config.asr_model_dir;
    mcfg.sv_model_path = config.sv_model_path;
    mcfg.sv_language = config.sv_language;
    mcfg.ncnn_chunk_dir = config.ncnn_chunk_dir;
    mcfg.num_threads = std::max(1, config.asr_threads);
    mcfg.sample_rate = 16000;
    mcfg.use_greedy_search = true;
    mcfg.rule2_min_trailing_silence = 1.2f;

    if (custom_backend) {
        backend_ = std::move(custom_backend);
    } else {
        backend_ = CreateAsrBackend(mcfg);
    }

    if (!backend_ || !backend_->Initialize(mcfg)) {
        // Fall back to mock backend if real model path is missing so recording never fails.
        mcfg.kind = AsrBackendKind::Mock;
        backend_ = CreateAsrBackend(mcfg);
        if (!backend_ || !backend_->Initialize(mcfg)) {
            PublishAsrState(AsrState::Error);
            return false;
        }
    }

    stop_worker_.store(false, std::memory_order_release);
    session_active_.store(false, std::memory_order_release);
    drain_requested_.store(false, std::memory_order_release);
    prewarmed_.store(true, std::memory_order_release);
    PublishAsrState(AsrState::Ready);

    worker_thread_ = std::thread(&AsrEngine::WorkerLoop, this);
    return true;
}

void AsrEngine::Shutdown() {
    StopSession(1500);
    stop_worker_.store(true, std::memory_order_release);
    asr_ring_.NotifyAll();
    worker_cv_.notify_all();
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    backend_.reset();
    prewarmed_.store(false, std::memory_order_release);
    PublishAsrState(AsrState::Uninitialized);
}

bool AsrEngine::StartSession(const std::string& txt_path, const std::string& srt_path) {
    if (!prewarmed_.load(std::memory_order_acquire) || !backend_) {
        return false;
    }

    // Ensure any previous session finished draining.
    StopSession(2000);

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        pending_txt_path_ = txt_path;
        pending_srt_path_ = srt_path;
        drain_requested_.store(false, std::memory_order_release);
        session_active_.store(true, std::memory_order_release);
    }
    worker_cv_.notify_all();
    return true;
}

void AsrEngine::StopSession(uint32_t drain_timeout_ms) {
    if (!session_active_.load(std::memory_order_acquire)) {
        return;
    }
    drain_requested_.store(true, std::memory_order_release);
    asr_ring_.NotifyAll();
    worker_cv_.notify_all();

    std::unique_lock<std::mutex> lock(state_mutex_);
    session_done_cv_.wait_for(lock,
                              std::chrono::milliseconds(drain_timeout_ms),
                              [&]() { return !session_active_.load(std::memory_order_acquire); });
}

std::string AsrEngine::AddBookmark(uint64_t offset_ms) {
    std::string label;
    {
        std::lock_guard<std::mutex> lock(writer_mutex_);
        if (writer_.IsOpen()) {
            label = writer_.WriteBookmark(offset_ms);
        } else {
            label = TranscriptWriter::FormatBookmarkLabel(offset_ms);
        }
    }
    ui_bridge_.AppendBookmark(offset_ms, label);
    return label;
}

void AsrEngine::SetThermalThrottle(bool throttled, bool pause_asr) {
    thermal_throttled_.store(throttled, std::memory_order_release);
    thermal_paused_.store(pause_asr, std::memory_order_release);
}

void AsrEngine::SetSvLanguage(const std::string& lang) {
    std::lock_guard<std::mutex> lock(lang_mutex_);
    sv_language_ = lang.empty() ? "auto" : lang;
}

std::string AsrEngine::SvLanguage() const {
    std::lock_guard<std::mutex> lock(lang_mutex_);
    return sv_language_;
}

void AsrEngine::SetDecodeBusyCallback(std::function<void(bool)> cb) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    decode_busy_cb_ = std::move(cb);
}

std::string AsrEngine::ActiveModelName() const {
    return backend_ ? (backend_->BackendName() + ":" + backend_->ModelName()) : "none";
}

void AsrEngine::PublishAsrState(AsrState state, int queued_utterances) {
    asr_state_.store(state, std::memory_order_release);
    queued_utterances_.store(queued_utterances, std::memory_order_relaxed);
    ui_bridge_.UpdateAsrStatus(state,
                               last_rtf_.load(std::memory_order_relaxed),
                               BacklogSeconds(),
                               asr_ring_.FillRatio() * 100.0f,
                               ActiveModelName(),
                               queued_utterances);
}

void AsrEngine::WorkerLoop() {
    while (!stop_worker_.load(std::memory_order_acquire)) {
        {
            std::unique_lock<std::mutex> lock(state_mutex_);
            worker_cv_.wait(lock, [&]() {
                return stop_worker_.load(std::memory_order_acquire) ||
                       session_active_.load(std::memory_order_acquire);
            });
        }

        if (stop_worker_.load(std::memory_order_acquire)) {
            break;
        }
        if (session_active_.load(std::memory_order_acquire)) {
            if (backend_ && backend_->IsBatchUtteranceBackend()) {
                ProcessBatchUtteranceSession();
            } else {
                ProcessAudioSession();
            }
        }
    }
}

void AsrEngine::ProcessBatchUtteranceSession() {
    std::string txt_path;
    std::string srt_path;
    std::function<void(bool)> busy_cb;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        txt_path = pending_txt_path_;
        srt_path = pending_srt_path_;
        busy_cb = decode_busy_cb_;
    }

    {
        std::lock_guard<std::mutex> wlock(writer_mutex_);
        writer_.Open(txt_path, srt_path);
    }

    last_partial_.clear();
    last_rtf_.store(0.0f, std::memory_order_relaxed);
    if (busy_cb) busy_cb(false);
    PublishAsrState(AsrState::Ready, 0);

    static constexpr size_t kMaxQueuedUtterances = 6;
    std::mutex q_mutex;
    std::condition_variable q_cv;
    std::deque<UtteranceChunk> utt_queue;
    std::atomic<bool> feeder_done{false};

    // Feeder thread drains asr_ring_ continuously -> UtteranceSegmenter -> bounded 6-utt queue.
    std::thread feeder([&]() {
        UtteranceSegmenterConfig scfg;
        scfg.sample_rate = 16000;
        scfg.preroll_ms = 350;
        scfg.min_speech_ms = 350;
        scfg.end_silence_ms = 450;
        scfg.max_utterance_ms = 5000;
        scfg.enable_silence_folding = true;
        UtteranceSegmenter segmenter(scfg);

        std::vector<int16_t> pcm_chunk(1600);
        std::vector<UtteranceChunk> produced;
        bool was_in_utt = false;

        while (!stop_worker_.load(std::memory_order_acquire)) {
            const size_t popped = asr_ring_.Pop(pcm_chunk.data(), pcm_chunk.size());
            if (popped == 0) {
                if (drain_requested_.load(std::memory_order_acquire)) {
                    break;
                }
                asr_ring_.WaitForData(320, std::chrono::milliseconds(40), stop_worker_);
                continue;
            }

            produced.clear();
            segmenter.Feed(pcm_chunk.data(), popped, produced);

            if (segmenter.IsInUtterance() && !was_in_utt) {
                ui_bridge_.UpdatePartialTranscript("...", 0);
            }
            was_in_utt = segmenter.IsInUtterance();

            if (!produced.empty()) {
                int qsz = 0;
                {
                    std::lock_guard<std::mutex> ql(q_mutex);
                    for (auto& u : produced) {
                        if (utt_queue.size() >= kMaxQueuedUtterances) {
                            utt_queue.pop_front();
                        }
                        utt_queue.push_back(std::move(u));
                    }
                    qsz = static_cast<int>(utt_queue.size());
                }
                PublishAsrState(AsrState::Transcribing, qsz);
                q_cv.notify_one();
            }
        }

        produced.clear();
        segmenter.Flush(produced);
        if (!produced.empty()) {
            std::lock_guard<std::mutex> ql(q_mutex);
            for (auto& u : produced) {
                if (utt_queue.size() >= kMaxQueuedUtterances) {
                    utt_queue.pop_front();
                }
                utt_queue.push_back(std::move(u));
            }
        }
        feeder_done.store(true, std::memory_order_release);
        q_cv.notify_all();
    });

    while (!stop_worker_.load(std::memory_order_acquire)) {
        if (thermal_paused_.load(std::memory_order_acquire)) {
            if (busy_cb) busy_cb(false);
            PublishAsrState(AsrState::Throttled, queued_utterances_.load(std::memory_order_relaxed));
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            if (feeder_done.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> ql(q_mutex);
                if (utt_queue.empty()) break;
            }
            continue;
        }

        UtteranceChunk utt;
        int remaining_after_pop = 0;
        {
            std::unique_lock<std::mutex> ql(q_mutex);
            q_cv.wait(ql, [&]() {
                return stop_worker_.load(std::memory_order_acquire) ||
                       !utt_queue.empty() ||
                       feeder_done.load(std::memory_order_acquire);
            });
            if (utt_queue.empty()) {
                if (feeder_done.load(std::memory_order_acquire) ||
                    stop_worker_.load(std::memory_order_acquire)) {
                    break;
                }
                continue;
            }
            utt = std::move(utt_queue.front());
            utt_queue.pop_front();
            remaining_after_pop = static_cast<int>(utt_queue.size());
        }

        if (busy_cb) busy_cb(true);
        PublishAsrState(remaining_after_pop > 1 ? AsrState::CatchingUp : AsrState::Transcribing,
                        remaining_after_pop + 1);

        const auto t0 = std::chrono::steady_clock::now();
        const std::string raw_text = backend_->DecodeUtterance(
            utt.samples_16k.data(), utt.samples_16k.size(), SvLanguage());
        const auto t1 = std::chrono::steady_clock::now();

        const double decode_sec = std::chrono::duration<double>(t1 - t0).count();
        const double audio_sec = static_cast<double>(utt.samples_16k.size()) / 16000.0;
        if (audio_sec > 0.01) {
            const float inst_rtf = static_cast<float>(decode_sec / audio_sec);
            const float prev_rtf = last_rtf_.load(std::memory_order_relaxed);
            const float smoothed =
                (prev_rtf <= 0.0f) ? inst_rtf : (0.7f * prev_rtf + 0.3f * inst_rtf);
            last_rtf_.store(smoothed, std::memory_order_relaxed);
        }

        const std::string clean = TranscriptWriter::StripSenseVoiceTags(raw_text);
        if (!clean.empty()) {
            CommitUtterance(clean, utt.start_ms, utt.end_ms,
                            utt.ended_by_pause ? 1200 : 500, utt.ended_by_pause);
        }

        int q_now = 0;
        {
            std::lock_guard<std::mutex> ql(q_mutex);
            q_now = static_cast<int>(utt_queue.size());
        }
        if (q_now == 0) {
            // Drop CPU to 408 MHz between utterances to stay below 55C thermal trip!
            if (busy_cb) busy_cb(false);
            PublishAsrState(AsrState::Ready, 0);
        } else {
            PublishAsrState(q_now > 1 ? AsrState::CatchingUp : AsrState::Transcribing, q_now);
        }

        if (thermal_throttled_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    if (feeder.joinable()) {
        feeder.join();
    }
    if (busy_cb) busy_cb(false);

    {
        std::lock_guard<std::mutex> wlock(writer_mutex_);
        writer_.Close();
    }
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        session_active_.store(false, std::memory_order_release);
        drain_requested_.store(false, std::memory_order_release);
    }
    PublishAsrState(AsrState::Ready, 0);
    session_done_cv_.notify_all();
}

void AsrEngine::ProcessAudioSession() {
    std::string txt_path;
    std::string srt_path;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        txt_path = pending_txt_path_;
        srt_path = pending_srt_path_;
    }

    vad_.Reset();
    {
        std::lock_guard<std::mutex> wlock(writer_mutex_);
        writer_.Open(txt_path, srt_path);
    }
    backend_->StartStream();

    last_partial_.clear();
    utterance_start_ms_ = 0;
    processed_samples_ = 0;
    mid_pause_punctuated_ = false;
    bool silence_reset_done = false;
    bool has_unflushed_speech = false;
    uint64_t tail_zeros_fed_ms = 0;
    last_rtf_.store(0.0f, std::memory_order_relaxed);

    PublishAsrState(AsrState::Transcribing);

    std::vector<int16_t> pcm_chunk(1600);  // 100ms at 16kHz
    std::vector<float> float_samples;
    const std::vector<float> zero_pad_100ms(1600, 0.0f);
    auto last_status_push = std::chrono::steady_clock::now();

    auto flush_tail_zeros = [&](uint64_t ms_to_feed) {
        while (ms_to_feed > 0) {
            const uint64_t step_ms = std::min<uint64_t>(100, ms_to_feed);
            const size_t n = static_cast<size_t>((step_ms * 16000ULL) / 1000ULL);
            backend_->AcceptWaveform(zero_pad_100ms.data(), n);
            while (backend_->IsReadyToDecode()) {
                backend_->DecodeStep();
            }
            tail_zeros_fed_ms += step_ms;
            ms_to_feed -= step_ms;
        }
        const std::string p = TranscriptWriter::FormatBilingualItn(backend_->GetPartialResult());
        if (!p.empty() && p != last_partial_) {
            last_partial_ = p;
            ui_bridge_.UpdatePartialTranscript(p, utterance_start_ms_);
        }
    };

    while (!stop_worker_.load(std::memory_order_acquire)) {
        if (thermal_paused_.load(std::memory_order_acquire)) {
            PublishAsrState(AsrState::Throttled);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            if (drain_requested_.load(std::memory_order_acquire) && asr_ring_.AvailableRead() == 0) {
                break;
            }
            continue;
        }

        const size_t popped = asr_ring_.Pop(pcm_chunk.data(), pcm_chunk.size());
        if (popped == 0) {
            if (drain_requested_.load(std::memory_order_acquire)) {
                break;
            }
            asr_ring_.WaitForData(320, std::chrono::milliseconds(40), stop_worker_);
            continue;
        }

        const uint64_t chunk_start_ms = (processed_samples_ * 1000ULL) / 16000ULL;
        processed_samples_ += popped;
        const uint64_t chunk_end_ms = (processed_samples_ * 1000ULL) / 16000ULL;

        const VadFrameResult vad_res =
            vad_.ProcessChunk(pcm_chunk.data(), popped, float_samples);

        if (vad_res.should_feed_asr && !float_samples.empty()) {
            silence_reset_done = false;
            has_unflushed_speech = true;
            tail_zeros_fed_ms = 0;
            if (last_partial_.empty()) {
                utterance_start_ms_ = chunk_start_ms;
            }

            const auto t0 = std::chrono::steady_clock::now();
            backend_->AcceptWaveform(float_samples.data(), float_samples.size());
            while (backend_->IsReadyToDecode()) {
                backend_->DecodeStep();
            }
            const auto t1 = std::chrono::steady_clock::now();

            const double decode_sec =
                std::chrono::duration<double>(t1 - t0).count();
            const double audio_sec =
                static_cast<double>(float_samples.size()) / 16000.0;
            if (audio_sec > 0.001) {
                const float inst_rtf = static_cast<float>(decode_sec / audio_sec);
                const float prev_rtf = last_rtf_.load(std::memory_order_relaxed);
                const float smoothed =
                    (prev_rtf <= 0.0f) ? inst_rtf : (0.7f * prev_rtf + 0.3f * inst_rtf);
                last_rtf_.store(smoothed, std::memory_order_relaxed);
            }

            const std::string partial = TranscriptWriter::FormatBilingualItn(backend_->GetPartialResult());
            if (!partial.empty() && partial != last_partial_) {
                last_partial_ = partial;
                mid_pause_punctuated_ = false;
                ui_bridge_.UpdatePartialTranscript(partial, utterance_start_ms_);
            }

            if (backend_->IsEndpoint() && !last_partial_.empty()) {
                CommitUtterance(last_partial_, utterance_start_ms_, chunk_end_ms,
                                vad_res.silence_ms, true);
                backend_->ResetEndpoint();
                last_partial_.clear();
                has_unflushed_speech = false;
                tail_zeros_fed_ms = 0;
                mid_pause_punctuated_ = false;
            }
        } else {
            // Feed trailing zero-padding (~800 ms) so short utterances trapped in
            // Zipformer chunk lookahead (640/960 ms) decode BEFORE commit/ResetEndpoint().
            if (has_unflushed_speech && tail_zeros_fed_ms < 800) {
                flush_tail_zeros(100);
                if (backend_->IsEndpoint() && !last_partial_.empty()) {
                    CommitUtterance(last_partial_, utterance_start_ms_, chunk_end_ms,
                                    vad_res.silence_ms, true);
                    backend_->ResetEndpoint();
                    last_partial_.clear();
                    has_unflushed_speech = false;
                    tail_zeros_fed_ms = 0;
                    mid_pause_punctuated_ = false;
                    silence_reset_done = true;
                }
            }

            // Pause-based punctuation / line-break formatting during silence.
            if (vad_res.silence_ms > 1000) {
                if (has_unflushed_speech && tail_zeros_fed_ms < 800) {
                    flush_tail_zeros(800 - tail_zeros_fed_ms);
                }
                if (!last_partial_.empty()) {
                    CommitUtterance(last_partial_, utterance_start_ms_, chunk_end_ms,
                                    vad_res.silence_ms, true);
                    backend_->ResetEndpoint();
                    last_partial_.clear();
                    has_unflushed_speech = false;
                    tail_zeros_fed_ms = 0;
                    mid_pause_punctuated_ = false;
                    silence_reset_done = true;
                } else if (vad_res.silence_ms > 1200 && !silence_reset_done) {
                    // Only reset streaming state AFTER tail-padding flush & commit!
                    backend_->ResetEndpoint();
                    has_unflushed_speech = false;
                    tail_zeros_fed_ms = 0;
                    silence_reset_done = true;
                }
            } else if (!last_partial_.empty() &&
                       vad_res.silence_ms >= 400 && vad_res.silence_ms <= 800 &&
                       !mid_pause_punctuated_) {
                const std::string formatted =
                    TranscriptWriter::FormatPauseText(last_partial_, vad_res.silence_ms, false);
                if (formatted != last_partial_) {
                    last_partial_ = formatted;
                    ui_bridge_.UpdatePartialTranscript(last_partial_, utterance_start_ms_);
                }
                mid_pause_punctuated_ = true;
            }
        }

        // Elastic thermal pacing & catch-up status reporting.
        if (thermal_throttled_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        const auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_status_push).count() >= 200) {
            const float backlog = BacklogSeconds();
            AsrState st = AsrState::Transcribing;
            if (thermal_throttled_.load(std::memory_order_acquire)) {
                st = AsrState::Throttled;
            } else if (backlog > 1.5f) {
                st = AsrState::CatchingUp;
            }
            PublishAsrState(st);
            last_status_push = now;
        }
    }

    // Flush trailing lookahead + ASR state on session stop.
    if (has_unflushed_speech && tail_zeros_fed_ms < 800) {
        flush_tail_zeros(800 - tail_zeros_fed_ms);
    }
    backend_->InputFinished();
    while (backend_->IsReadyToDecode()) {
        backend_->DecodeStep();
    }
    const std::string tail = TranscriptWriter::FormatBilingualItn(backend_->GetPartialResult());
    if (!tail.empty()) {
        last_partial_ = tail;
    }
    if (!last_partial_.empty()) {
        const uint64_t end_ms = (processed_samples_ * 1000ULL) / 16000ULL;
        CommitUtterance(last_partial_, utterance_start_ms_, end_ms, 1500, true);
        last_partial_.clear();
    }

    backend_->EndStream();
    {
        std::lock_guard<std::mutex> wlock(writer_mutex_);
        writer_.Close();
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        session_active_.store(false, std::memory_order_release);
        drain_requested_.store(false, std::memory_order_release);
    }
    PublishAsrState(AsrState::Ready);
    session_done_cv_.notify_all();
}

void AsrEngine::CommitUtterance(const std::string& raw_text,
                                uint64_t start_ms,
                                uint64_t end_ms,
                                uint64_t pause_ms,
                                bool final_line) {
    const std::string formatted =
        TranscriptWriter::FormatPauseText(raw_text, pause_ms, final_line);
    if (formatted.empty()) {
        return;
    }

    {
        std::lock_guard<std::mutex> wlock(writer_mutex_);
        writer_.WriteSegment(start_ms, end_ms, formatted, final_line);
    }

    TranscriptSegment seg;
    seg.start_ms = start_ms;
    seg.end_ms = end_ms;
    seg.text = formatted;
    seg.is_final = true;
    ui_bridge_.AppendFinalSegment(seg);
}

}  // namespace sogou_e1
