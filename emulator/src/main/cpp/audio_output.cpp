// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 DFD (dfdx047)
// Additional terms under GPLv3 Section 7(b) apply to DFD (dfdx047) contributions; see NOTICE.

#include "audio_output.h"
#include <oboe/Oboe.h>
#include <atomic>
#include <vector>
#include <cstring>
#include <algorithm>
#include <mutex>
#include <chrono>
#include "verificador_audio.h"

namespace {
    std::vector<int16_t> g_ring;
    std::atomic<size_t> g_head{0};
    std::atomic<size_t> g_tail{0};
    size_t g_capacity = 0;
    size_t g_frames_per_video_frame = 0;

    std::atomic<float> g_volume{1.0f};

    double g_sample_rate_saved = 44100.0;

    std::shared_ptr<oboe::AudioStream> g_stream;
    std::mutex g_stream_mutex;
    // Flag atomica para evitar lock de g_stream_mutex no hot-path (phoenix_audio_enviar / laco).
    std::atomic<bool> g_stream_ativo{false};

    // Contador atômico de falhas consecutivas do stream (ErrorTimeout/Disconnected)
    std::atomic<int> g_falhas_consecutivas{0};
    // Frames desde a última falha (para resetar falhas_consecutivas)
    std::atomic<uint64_t> g_falhas_ultimo_delta{0};
    // Tempo do último underrun detectado (ms monotônicos)
    std::atomic<int64_t> g_ultimo_underron_ms{0};
    // Contador de underruns no momento da última verificação
    std::atomic<uint64_t> g_ultimo_underron_count{0};
    // Tempo da última tentativa de reconexão (ms monotônicos)
    std::atomic<int64_t> g_ultimo_reconectar_ms{0};
    // Flag: áudio morto — pacing por relógio de vídeo
    std::atomic<bool> g_audio_morto{false};
    // Frames realmente consumidos pelo callback de áudio
    std::atomic<uint64_t> g_frames_consumidos{0};
    // Frames no último check de recuperação (para calcular delta)
    std::atomic<uint64_t> g_frames_ultimo_check{0};
    // Quando o stream ficou ativo pela última vez (ms monotônicos, para timeout de 3 s)
    std::atomic<int64_t> g_stream_ativo_ultimo_ms{0};

    int64_t agora_ms() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    void phoenix_audio_reabrir_locked();
    void phoenix_audio_reabrir();

    class AudioCallback : public oboe::AudioStreamDataCallback, public oboe::AudioStreamErrorCallback {
    public:
        oboe::DataCallbackResult onAudioReady(
                oboe::AudioStream *audioStream,
                void *audioData,
                int32_t numFrames) override {

            // Conta toda invocação do callback, independente de haver dados.
            // Necessário para detecção de recuperação do áudio morto.
            g_frames_consumidos.fetch_add(static_cast<uint64_t>(numFrames), std::memory_order_relaxed);

            // Quando áudio morto, descarta amostras do core para o ring buffer não encher.
            if (g_audio_morto.load(std::memory_order_acquire)) {
                std::memset(audioData, 0, static_cast<size_t>(numFrames) * 2 * sizeof(int16_t));
                return oboe::DataCallbackResult::Continue;
            }

            auto* dst = static_cast<int16_t*>(audioData);
            size_t head = g_head.load(std::memory_order_acquire);
            size_t tail = g_tail.load(std::memory_order_relaxed);

            size_t available = (head >= tail) ? (head - tail) : (g_capacity - tail + head);
            size_t to_read = std::min(static_cast<size_t>(numFrames), available);

            if (to_read > 0) {
                if (tail + to_read <= g_capacity) {
                    std::memcpy(dst, &g_ring[tail * 2], to_read * 2 * sizeof(int16_t));
                } else {
                    size_t part1 = g_capacity - tail;
                    size_t part2 = to_read - part1;
                    std::memcpy(dst, &g_ring[tail * 2], part1 * 2 * sizeof(int16_t));
                    std::memcpy(dst + part1 * 2, &g_ring[0], part2 * 2 * sizeof(int16_t));
                }

                float vol = g_volume.load(std::memory_order_relaxed);
                if (vol != 1.0f) {
                    for (size_t i = 0; i < to_read * 2; ++i) {
                        float sample = dst[i] * vol;
                        if (sample > 32767.0f) sample = 32767.0f;
                        else if (sample < -32768.0f) sample = -32768.0f;
                        dst[i] = static_cast<int16_t>(sample);
                    }
                }

                g_tail.store((tail + to_read) % g_capacity, std::memory_order_release);
                audio_saude_consumiu(numFrames, to_read);
            } else {
                audio_saude_consumiu(numFrames, 0);
            }

            if (to_read < static_cast<size_t>(numFrames)) {
                std::memset(dst + to_read * 2, 0, (numFrames - to_read) * 2 * sizeof(int16_t));
            }

            return oboe::DataCallbackResult::Continue;
        }

        void onErrorAfterClose(oboe::AudioStream *oboeStream, oboe::Result error) override {
            g_stream_ativo.store(false, std::memory_order_release);
            __android_log_print(ANDROID_LOG_ERROR, "PhoenixAudio", "Stream desconectado: %s", oboe::convertToText(error));
            int falhas = ++g_falhas_consecutivas;
            if (falhas >= 3 && !g_audio_morto.load(std::memory_order_acquire)) {
                g_audio_morto.store(true, std::memory_order_release);
                __android_log_print(ANDROID_LOG_ERROR, "PhoenixAudio", "audio morto, pacing por relógio");
            }
            phoenix_audio_reabrir();
        }
    };

    AudioCallback g_callback;

    // Requer g_stream_mutex ja adquirido pelo chamador.
    void phoenix_audio_reabrir_locked() {
        // Cooldown de 10 s: só reabre se tempo suficiente passou desde a última tentativa
        if (g_audio_morto.load(std::memory_order_acquire)) {
            int64_t agora = agora_ms();
            int64_t ult = g_ultimo_reconectar_ms.load(std::memory_order_relaxed);
            if (ult > 0 && (agora - ult) < 10000) {
                if (g_stream) g_stream.reset();
                g_stream_ativo.store(false, std::memory_order_release);
                return;
            }
            g_ultimo_reconectar_ms.store(agora, std::memory_order_relaxed);
        }

        if (g_stream) {
            g_stream.reset();
        }
        g_stream_ativo.store(false, std::memory_order_release);

        oboe::AudioStreamBuilder builder;
        builder.setDirection(oboe::Direction::Output)
               ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
               ->setSharingMode(oboe::SharingMode::Exclusive)
               ->setFormat(oboe::AudioFormat::I16)
               ->setChannelCount(2)
               ->setSampleRate(static_cast<int32_t>(g_sample_rate_saved))
               ->setSampleRateConversionQuality(oboe::SampleRateConversionQuality::Medium)
               ->setDataCallback(&g_callback)
               ->setErrorCallback(&g_callback);

        oboe::Result result = builder.openStream(g_stream);
        if (result == oboe::Result::OK && g_stream) {
            audio_saude_iniciar();
            g_stream->requestStart();
            g_stream_ativo.store(true, std::memory_order_release);
            g_frames_ultimo_check.store(g_frames_consumidos.load(std::memory_order_relaxed), std::memory_order_relaxed);
            g_stream_ativo_ultimo_ms.store(agora_ms(), std::memory_order_relaxed);
        } else {
            __android_log_print(ANDROID_LOG_ERROR, "PhoenixAudio", "Falha ao reabrir stream: %s", oboe::convertToText(result));
            if (g_stream) g_stream.reset();
            g_stream_ativo.store(false, std::memory_order_release);
        }
    }

    void phoenix_audio_reabrir() {
        std::lock_guard<std::mutex> lock(g_stream_mutex);
        phoenix_audio_reabrir_locked();
    }
}

extern "C" {

void phoenix_audio_inicializar(double sample_rate, double fps) {
    std::lock_guard<std::mutex> lock(g_stream_mutex);
    if (g_stream) return;

    if (fps <= 0.0) fps = 60.0;
    if (sample_rate <= 0.0) sample_rate = 44100.0;
    g_sample_rate_saved = sample_rate;

    g_frames_per_video_frame = static_cast<size_t>(sample_rate / fps);
    g_capacity = g_frames_per_video_frame * 4 + 1;

    g_ring.resize(g_capacity * 2);
    g_head.store(0);
    g_tail.store(0);
    g_frames_ultimo_check.store(0, std::memory_order_relaxed);

    oboe::AudioStreamBuilder builder;
    builder.setDirection(oboe::Direction::Output)
           ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
           ->setSharingMode(oboe::SharingMode::Exclusive)
           ->setFormat(oboe::AudioFormat::I16)
           ->setChannelCount(2)
           ->setSampleRate(static_cast<int32_t>(sample_rate))
           ->setSampleRateConversionQuality(oboe::SampleRateConversionQuality::Medium)
           ->setDataCallback(&g_callback)
           ->setErrorCallback(&g_callback);

    oboe::Result result = builder.openStream(g_stream);
    if (result != oboe::Result::OK) {
        __android_log_print(ANDROID_LOG_ERROR, "PhoenixAudio", "Falha ao abrir stream: %s", oboe::convertToText(result));
        if (g_stream) g_stream.reset();
        g_stream_ativo.store(false, std::memory_order_release);
    } else {
        g_stream_ativo.store(true, std::memory_order_release);
    }
}

void phoenix_audio_iniciar_stream() {
    std::lock_guard<std::mutex> lock(g_stream_mutex);
    if (g_stream) {
        audio_saude_iniciar();
        g_stream->requestStart();
        g_stream_ativo.store(true, std::memory_order_release);
    }
}

bool phoenix_audio_ativo() {
    return g_stream_ativo.load(std::memory_order_acquire);
}

size_t phoenix_audio_ocupacao() {
    size_t tail = g_tail.load(std::memory_order_acquire);
    size_t head = g_head.load(std::memory_order_relaxed);
    return (head >= tail) ? (head - tail) : (g_capacity - tail + head);
}

size_t phoenix_audio_enviar(const int16_t *dados, size_t quadros) {
    if (!dados || quadros == 0) return 0;
    if (!phoenix_audio_ativo()) return quadros; // DESCARTA

    if (g_audio_morto.load(std::memory_order_acquire)) {
        return quadros; // DESCARTA amostras quando áudio está morto
    }

    size_t tail = g_tail.load(std::memory_order_acquire);
    size_t head = g_head.load(std::memory_order_relaxed);
    size_t cap_usable = (g_capacity > 1) ? (g_capacity - 1) : 1;
    size_t occupancy = (head >= tail) ? (head - tail) : (g_capacity - tail + head);

    // Dynamic Rate Control (DRC): ajuste suave (±0.5%) na taxa de saída para manter
    // ocupação próxima de 50% sem underruns/overruns por deriva de clock.
    constexpr double DRC_MAX_SKEW = 0.005;
    double target = static_cast<double>(cap_usable) * 0.5;
    double delta = std::clamp((target - static_cast<double>(occupancy)) / target, -1.0, 1.0);
    double ratio = 1.0 + DRC_MAX_SKEW * delta;

    const int16_t *src_ptr = dados;
    size_t out_frames = quadros;
    thread_local std::vector<int16_t> drc_buf;

    if (quadros >= 8 && std::abs(ratio - 1.0) > 0.0005) {
        out_frames = static_cast<size_t>(static_cast<double>(quadros) * ratio + 0.5);
        if (out_frames < 1) out_frames = 1;
        if (out_frames != quadros) {
            drc_buf.resize(out_frames * 2);
            double step = static_cast<double>(quadros - 1) / static_cast<double>(std::max<size_t>(out_frames - 1, 1));
            for (size_t i = 0; i < out_frames; ++i) {
                double pos = i * step;
                size_t idx = static_cast<size_t>(pos);
                double frac = pos - static_cast<double>(idx);
                size_t idx2 = std::min(idx + 1, quadros - 1);
                drc_buf[i * 2] = static_cast<int16_t>(
                    dados[idx * 2] * (1.0 - frac) + dados[idx2 * 2] * frac);
                drc_buf[i * 2 + 1] = static_cast<int16_t>(
                    dados[idx * 2 + 1] * (1.0 - frac) + dados[idx2 * 2 + 1] * frac);
            }
            src_ptr = drc_buf.data();
        }
    }

    size_t free_space = (tail > head) ? (tail - head - 1) : (g_capacity - head + tail - 1);
    size_t to_write = std::min(out_frames, free_space);

    if (to_write > 0) {
        if (head + to_write <= g_capacity) {
            std::memcpy(&g_ring[head * 2], src_ptr, to_write * 2 * sizeof(int16_t));
        } else {
            size_t part1 = g_capacity - head;
            size_t part2 = to_write - part1;
            std::memcpy(&g_ring[head * 2], src_ptr, part1 * 2 * sizeof(int16_t));
            std::memcpy(&g_ring[0], src_ptr + part1 * 2, part2 * 2 * sizeof(int16_t));
        }
        g_head.store((head + to_write) % g_capacity, std::memory_order_release);
    }

    size_t current_occupancy = (head + to_write >= tail) ? (head + to_write - tail) : (g_capacity - tail + head + to_write);
    audio_saude_produziu(out_frames, to_write, current_occupancy, g_capacity - 1);

    return quadros;
}

void phoenix_audio_finalizar() {
    std::lock_guard<std::mutex> lock(g_stream_mutex);
    g_stream_ativo.store(false, std::memory_order_release);
    if (g_stream) {
        g_stream->requestStop();
        g_stream->close();
        g_stream.reset();
    }
}

size_t phoenix_audio_espaco_livre() {
    size_t tail = g_tail.load(std::memory_order_acquire);
    size_t head = g_head.load(std::memory_order_relaxed);
    return (tail > head) ? (tail - head - 1) : (g_capacity - head + tail - 1);
}

size_t phoenix_audio_tamanho_minimo() {
    return g_frames_per_video_frame;
}

void phoenix_audio_relatar() {
    audio_saude_relatar();
}

void phoenix_audio_pausar() {
    std::lock_guard<std::mutex> lock(g_stream_mutex);
    if (g_stream && g_stream->getState() == oboe::StreamState::Started) {
        g_stream->requestPause();
    }
}

void phoenix_audio_flush_ring_buffer() {
    size_t old_head = g_head.load(std::memory_order_relaxed);
    size_t old_tail = g_tail.load(std::memory_order_acquire);
    g_head.store(old_tail, std::memory_order_release);
}

bool phoenix_audio_audio_morto() {
    return g_audio_morto.load(std::memory_order_acquire);
}

void phoenix_audio_reiniciar_saude() {
    g_falhas_consecutivas.store(0, std::memory_order_release);
    audio_saude_iniciar();
    phoenix_audio_flush_ring_buffer();
    g_ultimo_underron_ms.store(agora_ms(), std::memory_order_relaxed);
}

bool phoenix_audio_tentar_reabrir_se_morto() {
    if (!g_audio_morto.load(std::memory_order_acquire)) return false;

    int64_t agora = agora_ms();
    int64_t ult = g_ultimo_reconectar_ms.load(std::memory_order_relaxed);
    int64_t diff_ms = (ult > 0) ? (agora - ult) : 10000;

    bool stream_nulo = false;
    bool stream_nao_started = false;
    {
        std::lock_guard<std::mutex> lock(g_stream_mutex);
        if (!g_stream) {
            stream_nulo = true;
        } else {
            stream_nao_started = (g_stream->getState() != oboe::StreamState::Started);
        }
    }

    if ((stream_nulo || stream_nao_started) && diff_ms >= 10000) {
        __android_log_print(ANDROID_LOG_INFO, "PhoenixAudio", "tentando reabrir áudio morto");
        phoenix_audio_reabrir();
        return true;
    }
    return false;
}

bool phoenix_audio_verificar_recuperacao() {
    if (!g_audio_morto.load(std::memory_order_acquire)) return false;

    // Verifica se o stream existe e está Started
    if (phoenix_audio_ativo()) {
        uint64_t frames_atual = g_frames_consumidos.load(std::memory_order_relaxed);
        uint64_t frames_ultimo = g_frames_ultimo_check.load(std::memory_order_relaxed);
        auto diff = frames_atual - frames_ultimo;

        int64_t agora = agora_ms();
        int64_t ativo_ult = g_stream_ativo_ultimo_ms.load(std::memory_order_relaxed);
        int64_t diff_tempo_ms = (ativo_ult > 0) ? (agora - ativo_ult) : 0;

        if (diff >= 48000) {
            __android_log_print(ANDROID_LOG_INFO, "PhoenixAudio", "audio recuperou, pacing normal");
            g_audio_morto.store(false, std::memory_order_release);
            g_falhas_consecutivas.store(0, std::memory_order_release);
            audio_saude_iniciar();
            phoenix_audio_flush_ring_buffer();
            return true;
        }

        if (diff_tempo_ms > 3000) {
            // Tempo limite atingido sem avanço suficiente: conta como nova falha
            g_audio_morto.store(true, std::memory_order_release);
            __android_log_print(ANDROID_LOG_ERROR, "PhoenixAudio", "audio ainda morto após 3 s, falha na recuperação");
            g_falhas_consecutivas.store(0, std::memory_order_release);
            // Atualiza tracking para não repetir o log todo segundo
            g_stream_ativo_ultimo_ms.store(agora, std::memory_order_relaxed);
            g_frames_ultimo_check.store(frames_atual, std::memory_order_relaxed);
            // Reseta tracking para próxima tentativa de reabrir
            g_ultimo_underron_ms.store(0, std::memory_order_relaxed);
            g_ultimo_underron_count.store(0, std::memory_order_relaxed);
            return false;
        }

        // Ainda dentro da janela de 3 s: atualiza tracking e espera
        g_ultimo_underron_count.store(frames_atual, std::memory_order_relaxed);
        g_ultimo_underron_ms.store(agora, std::memory_order_relaxed);
        return false;
    }

    // Stream inativo: reseta tracking para próxima tentativa
    g_ultimo_underron_ms.store(0, std::memory_order_relaxed);
    g_ultimo_underron_count.store(0, std::memory_order_relaxed);
    return false;
}

void phoenix_audio_retomar() {
    std::lock_guard<std::mutex> lock(g_stream_mutex);

    // A) g_stream nulo: retorna sem fazer nada.
    if (!g_stream) {
        return;
    }

    auto estadoAntes = g_stream->getState();

    // B) estado Started: retorna sem fazer nada.
    if (estadoAntes == oboe::StreamState::Started) {
        return;
    }

    // C) estado Pausing: espera até 200 ms por Paused.
    if (estadoAntes == oboe::StreamState::Pausing) {
        oboe::AudioStream *raw = g_stream.get();
        oboe::StreamState prev = oboe::StreamState::Pausing;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        while (std::chrono::steady_clock::now() < deadline) {
            oboe::StreamState next = oboe::StreamState::Paused;
            oboe::Result res = raw->waitForStateChange(prev, &next, 50);
            if (res == oboe::Result::OK || next == oboe::StreamState::Paused) {
                break;
            }
            prev = next;
        }
    }

    // Releitura do estado após espera.
    estadoAntes = g_stream->getState();

    // SÓ reabra se Disconnected/Closed/Uninitialized.
    if (estadoAntes == oboe::StreamState::Disconnected ||
        estadoAntes == oboe::StreamState::Closed ||
        estadoAntes == oboe::StreamState::Uninitialized) {
        phoenix_audio_reabrir_locked();
        return;
    }

    // Estado Paused ou Stopped: chama requestStart().
    oboe::Result r = g_stream->requestStart();

    // Se requestStart() retornar erro, reabra o stream.
    if (r != oboe::Result::OK) {
        phoenix_audio_reabrir_locked();
    } else {
        g_stream_ativo.store(true, std::memory_order_release);
    }
}

void phoenix_audio_reset_falhas_consumo_normal() {
    uint64_t frames_atual = g_frames_consumidos.load(std::memory_order_relaxed);
    uint64_t ultimo = g_falhas_ultimo_delta.load(std::memory_order_relaxed);
    int64_t diff = static_cast<int64_t>(frames_atual) - static_cast<int64_t>(ultimo);
    if (diff >= 96000) {
        g_falhas_consecutivas.store(0, std::memory_order_release);
        g_falhas_ultimo_delta.store(frames_atual, std::memory_order_relaxed);
    }
}

void phoenix_audio_definir_volume(float volume) {
    float v = std::clamp(volume, 0.0f, 1.0f);
    g_volume.store(v, std::memory_order_relaxed);
}

} // extern "C"
