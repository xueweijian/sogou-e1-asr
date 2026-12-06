#include "utterance_segmenter.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace sogou_e1 {

UtteranceSegmenter::UtteranceSegmenter(UtteranceSegmenterConfig cfg)
    : cfg_(cfg),
      vad_(cfg.sample_rate, true, cfg.end_silence_ms, cfg.preroll_ms),
      frame_samples_(static_cast<size_t>((cfg.sample_rate * 20) / 1000)) {
    if (frame_samples_ == 0) {
        frame_samples_ = 320;
    }
    Reset();
}

void UtteranceSegmenter::Reset() {
    vad_.Reset();
    pending_pcm_.clear();
    preroll_frames_.clear();
    active_frames_.clear();
    in_utterance_ = false;
    stream_ms_ = 0;
    utt_start_ms_ = 0;
    active_speech_ms_ = 0;
    trailing_silence_ms_ = 0;
}

void UtteranceSegmenter::Feed(const int16_t* samples,
                              size_t count,
                              std::vector<UtteranceChunk>& out) {
    if (!samples || count == 0) {
        return;
    }
    pending_pcm_.insert(pending_pcm_.end(), samples, samples + count);

    size_t offset = 0;
    while (offset + frame_samples_ <= pending_pcm_.size()) {
        ProcessFrame(pending_pcm_.data() + offset, frame_samples_, out);
        offset += frame_samples_;
    }
    if (offset > 0) {
        pending_pcm_.erase(pending_pcm_.begin(),
                           pending_pcm_.begin() + static_cast<std::ptrdiff_t>(offset));
    }
}

void UtteranceSegmenter::Flush(std::vector<UtteranceChunk>& out) {
    if (!pending_pcm_.empty()) {
        const size_t orig = pending_pcm_.size();
        pending_pcm_.resize(frame_samples_, 0);
        ProcessFrame(pending_pcm_.data(), frame_samples_, out);
        (void)orig;
        pending_pcm_.clear();
    }
    if (in_utterance_ && !active_frames_.empty()) {
        EmitRange(active_frames_.size(), true, out);
        active_frames_.clear();
        in_utterance_ = false;
        active_speech_ms_ = 0;
        trailing_silence_ms_ = 0;
    }
}

void UtteranceSegmenter::ProcessFrame(const int16_t* frame_samples,
                                      size_t count,
                                      std::vector<UtteranceChunk>& out) {
    const uint64_t frame_ms = (static_cast<uint64_t>(count) * 1000ULL) / cfg_.sample_rate;
    const VadFrameResult vres = vad_.ProcessChunk(frame_samples, count, vad_scratch_);

    Frame f;
    f.pcm.resize(count);
    for (size_t i = 0; i < count; ++i) {
        f.pcm[i] = static_cast<float>(frame_samples[i]) / 32768.0f;
    }
    f.rms = vres.rms;
    f.is_speech = vres.is_speech;

    const size_t max_preroll_frames =
        std::max<size_t>(1, static_cast<size_t>(cfg_.preroll_ms / std::max<uint64_t>(1, frame_ms)));

    if (!in_utterance_) {
        if (f.is_speech) {
            in_utterance_ = true;
            // Prepend pre-roll frames so initial syllables are preserved.
            const uint64_t preroll_dur = preroll_frames_.size() * frame_ms;
            utt_start_ms_ = (stream_ms_ > preroll_dur) ? (stream_ms_ - preroll_dur) : 0;
            active_frames_.swap(preroll_frames_);
            preroll_frames_.clear();
            active_frames_.push_back(std::move(f));
            active_speech_ms_ = frame_ms;
            trailing_silence_ms_ = 0;
        } else {
            preroll_frames_.push_back(std::move(f));
            if (preroll_frames_.size() > max_preroll_frames) {
                preroll_frames_.erase(preroll_frames_.begin());
            }
        }
        stream_ms_ += frame_ms;
        return;
    }

    // Currently inside an utterance
    if (f.is_speech) {
        active_speech_ms_ += frame_ms;
        trailing_silence_ms_ = 0;
    } else {
        trailing_silence_ms_ += frame_ms;
    }
    active_frames_.push_back(std::move(f));
    stream_ms_ += frame_ms;

    // 1. Cut on end_silence_ms (450 ms) pause
    if (trailing_silence_ms_ >= cfg_.end_silence_ms) {
        EmitRange(active_frames_.size(), true, out);
        active_frames_.clear();
        in_utterance_ = false;
        active_speech_ms_ = 0;
        trailing_silence_ms_ = 0;
        return;
    }

    // 2. Cut at lowest-energy valley near 4-5 s if utterance reaches max_utterance_ms (5000 ms)
    const uint64_t cur_len_ms = active_frames_.size() * frame_ms;
    if (cur_len_ms >= cfg_.max_utterance_ms) {
        const size_t search_start = std::min(
            active_frames_.size() - 1,
            static_cast<size_t>(cfg_.valley_search_start_ms / std::max<uint64_t>(1, frame_ms)));
        size_t valley_idx = active_frames_.size() - 1;
        float min_rms = std::numeric_limits<float>::max();
        for (size_t i = search_start; i < active_frames_.size(); ++i) {
            if (active_frames_[i].rms < min_rms) {
                min_rms = active_frames_[i].rms;
                valley_idx = i;
            }
        }
        const size_t cut_count = std::max<size_t>(1, valley_idx + 1);
        EmitRange(cut_count, false, out);

        // Carry remaining tail frames after the valley into the next utterance.
        std::vector<Frame> remainder;
        remainder.reserve(active_frames_.size() - cut_count);
        uint64_t rem_speech_ms = 0;
        uint64_t rem_silence_ms = 0;
        for (size_t i = cut_count; i < active_frames_.size(); ++i) {
            if (active_frames_[i].is_speech) {
                rem_speech_ms += frame_ms;
                rem_silence_ms = 0;
            } else {
                rem_silence_ms += frame_ms;
            }
            remainder.push_back(std::move(active_frames_[i]));
        }
        active_frames_ = std::move(remainder);
        if (active_frames_.empty()) {
            in_utterance_ = false;
            active_speech_ms_ = 0;
            trailing_silence_ms_ = 0;
        } else {
            utt_start_ms_ = stream_ms_ - (active_frames_.size() * frame_ms);
            active_speech_ms_ = rem_speech_ms;
            trailing_silence_ms_ = rem_silence_ms;
        }
    }
}

std::vector<float> UtteranceSegmenter::FoldInternalSilences(const std::vector<float>& samples,
                                                            const std::vector<bool>& frame_is_speech,
                                                            size_t frame_samples,
                                                            uint64_t trigger_ms,
                                                            uint64_t target_ms,
                                                            int sample_rate) {
    if (samples.empty() || frame_is_speech.empty() || frame_samples == 0) {
        return samples;
    }

    const uint64_t frame_ms =
        std::max<uint64_t>(1, (static_cast<uint64_t>(frame_samples) * 1000ULL) / sample_rate);
    const size_t trigger_frames = static_cast<size_t>((trigger_ms + frame_ms - 1) / frame_ms);
    const size_t target_frames = std::max<size_t>(1, static_cast<size_t>((target_ms + frame_ms - 1) / frame_ms));
    const size_t total_frames = frame_is_speech.size();

    // Find first and last speech frame so we keep leading pre-roll intact and fold internal
    // pauses (>120ms -> 70ms) plus clamp trailing silence to <= 70ms.
    size_t first_speech = total_frames;
    size_t last_speech = 0;
    for (size_t i = 0; i < total_frames; ++i) {
        if (frame_is_speech[i]) {
            if (first_speech == total_frames) first_speech = i;
            last_speech = i;
        }
    }
    if (first_speech == total_frames) {
        return samples;
    }

    std::vector<float> out;
    out.reserve(samples.size());

    auto append_frame = [&](size_t fidx) {
        const size_t start = fidx * frame_samples;
        const size_t end = std::min(samples.size(), start + frame_samples);
        if (start < end) {
            out.insert(out.end(),
                       samples.begin() + static_cast<std::ptrdiff_t>(start),
                       samples.begin() + static_cast<std::ptrdiff_t>(end));
        }
    };

    // Keep leading pre-roll up to first_speech (or clamp excessive leading silence > 350ms)
    for (size_t i = 0; i < first_speech; ++i) {
        append_frame(i);
    }

    size_t i = first_speech;
    while (i <= last_speech) {
        if (frame_is_speech[i]) {
            append_frame(i);
            ++i;
            continue;
        }
        size_t j = i;
        while (j <= last_speech && !frame_is_speech[j]) {
            ++j;
        }
        const size_t silence_len = j - i;
        const size_t keep = (silence_len > trigger_frames) ? std::min(silence_len, target_frames) : silence_len;
        for (size_t k = 0; k < keep; ++k) {
            append_frame(i + k);
        }
        i = j;
    }

    // Trailing silence after last_speech: clamp to target_frames (70 ms)
    const size_t trail_avail = total_frames - (last_speech + 1);
    const size_t trail_keep = std::min(trail_avail, target_frames);
    for (size_t k = 0; k < trail_keep; ++k) {
        append_frame(last_speech + 1 + k);
    }

    return out;
}

void UtteranceSegmenter::EmitRange(size_t end_frame_idx,
                                   bool ended_by_pause,
                                   std::vector<UtteranceChunk>& out) {
    if (end_frame_idx == 0 || end_frame_idx > active_frames_.size()) {
        return;
    }
    const uint64_t frame_ms = (static_cast<uint64_t>(frame_samples_) * 1000ULL) / cfg_.sample_rate;

    uint64_t speech_ms = 0;
    for (size_t i = 0; i < end_frame_idx; ++i) {
        if (active_frames_[i].is_speech) {
            speech_ms += frame_ms;
        }
    }
    if (speech_ms < cfg_.min_speech_ms) {
        return;  // Ignore brief non-speech transient/click < min_speech_ms
    }

    UtteranceChunk chunk;
    chunk.start_ms = utt_start_ms_;
    chunk.end_ms = utt_start_ms_ + end_frame_idx * frame_ms;
    chunk.ended_by_pause = ended_by_pause;

    std::vector<float> raw;
    raw.reserve(end_frame_idx * frame_samples_);
    std::vector<bool> speech_flags;
    speech_flags.reserve(end_frame_idx);

    for (size_t i = 0; i < end_frame_idx; ++i) {
        raw.insert(raw.end(), active_frames_[i].pcm.begin(), active_frames_[i].pcm.end());
        speech_flags.push_back(active_frames_[i].is_speech);
    }

    if (cfg_.enable_silence_folding) {
        chunk.samples_16k = FoldInternalSilences(raw,
                                                 speech_flags,
                                                 frame_samples_,
                                                 cfg_.fold_pause_trigger_ms,
                                                 cfg_.fold_pause_target_ms,
                                                 cfg_.sample_rate);
    } else {
        chunk.samples_16k = std::move(raw);
    }

    if (!chunk.samples_16k.empty()) {
        out.push_back(std::move(chunk));
    }
}

}  // namespace sogou_e1
