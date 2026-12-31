// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 DFD (dfdx047)
// Additional terms under GPLv3 Section 7(b) apply to DFD (dfdx047) contributions; see NOTICE.

/**
 * Ponte JNI.
 *
 * ESTADO: esqueleto (Fase 4a).
 *
 * Regra que vale para tudo aqui: a thread do emulador e nativa e dedicada.
 * Ela chama retro_run() num laco proprio e NUNCA toca em Compose. A
 * comunicacao de volta acontece por estado compartilhado (o bitmask de
 * input, o ring buffer de audio) ou por postagem no looper da UI.
 */
#include <jni.h>
#include <android/log.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <chrono>
#include <vector>
#include <pthread.h>
#include <android/native_window_jni.h>

#include "libretro_core.h"
#include "video_renderer.h"
#include "audio_output.h"
#include "ra_bridge.h"

std::atomic<uint32_t> g_botoes[2] = {};
std::atomic<bool> g_pedido_reset{false};
std::mutex g_sram_mutex;
std::string g_sram_path;
std::atomic<bool> g_pedido_salvar_sram{false};

std::atomic<int> g_ff_velocidade{1};
std::atomic<bool> g_pular_video{false};

std::atomic<bool> g_rewind{false};
std::vector<std::vector<uint8_t>> g_rewind_buffer;
std::vector<std::vector<uint8_t>> g_rewind_ra_buffer;
size_t g_rewind_head = 0;
size_t g_rewind_slot_size = 0;
std::atomic<size_t> g_rewind_count{0};

std::atomic<int> g_pedido_estado_tipo{0};
std::string g_pedido_estado_caminho;
std::atomic<int> g_pedido_estado_resultado{0};

std::atomic<float> g_stats_fps{0.0f};
std::atomic<float> g_stats_ms_medio{0.0f};
std::atomic<float> g_stats_ms_max{0.0f};

extern std::atomic<bool> g_av_dirty;

namespace {

phoenix::LibretroCore g_nucleo;
std::thread g_thread_emulador;
std::atomic<bool> g_rodando{false};
std::atomic<bool> g_pausado{false};
std::atomic<bool> g_reiniciar_pacing{false};
ANativeWindow* g_janela = nullptr;

std::string paraStdString(JNIEnv *env, jstring texto) {
    if (texto == nullptr) return {};
    const char *bruto = env->GetStringUTFChars(texto, nullptr);
    std::string resultado(bruto != nullptr ? bruto : "");
    if (bruto != nullptr) env->ReleaseStringUTFChars(texto, bruto);
    return resultado;
}

void lacoEmulador() {
    pthread_setname_np(pthread_self(), "PhoenixEmu");
    using clock = std::chrono::steady_clock;
    double fps = g_nucleo.obterFps();
    if (fps <= 0.0) fps = 60.0;
    double sample_rate = g_nucleo.obterSampleRate();
    if (sample_rate <= 0.0) sample_rate = 44100.0;

    phoenix_audio_inicializar(sample_rate, fps);

    size_t quadros_minimos = phoenix_audio_tamanho_minimo();
    constexpr int ALVO_QUADROS = 2;
    bool stream_iniciado = false;
    int ff_anterior = 1;

    auto proximo_relato = clock::now() + std::chrono::seconds(1);
    auto intervalo = std::chrono::nanoseconds(static_cast<long long>(1'000'000'000.0 / fps));
    auto proximo_quadro = clock::now();

    auto avancar_relogio = [&]() {
        proximo_quadro += intervalo;
        auto agora_clk = clock::now();
        if (proximo_quadro < agora_clk - intervalo * 3) {
            proximo_quadro = agora_clk;
        }
    };

    int quadros_contados = 0;
    float tempo_acumulado_ms = 0.0f;
    float tempo_max_ms = 0.0f;

    int quadro_rewind_captura = 0;
    bool rewind_anterior = false;
    auto ultimo_quadro_forcado = clock::now();

    auto processar_quadro_normal = [&]() {
        auto t0 = clock::now();
        g_nucleo.rodarQuadro();
        auto t1 = clock::now();

        if (!g_rewind_buffer.empty()) {
            quadro_rewind_captura++;
            if (quadro_rewind_captura >= 2) {
                quadro_rewind_captura = 0;
                if (g_nucleo.salvarEstado(g_rewind_buffer[g_rewind_head].data(), g_rewind_slot_size)) {
                    if (g_rewind_head < g_rewind_ra_buffer.size()) {
                        phoenix_ra_serializar_estado(g_rewind_ra_buffer[g_rewind_head]);
                    }
                    g_rewind_head = (g_rewind_head + 1) % g_rewind_buffer.size();
                    size_t count = g_rewind_count.load(std::memory_order_relaxed);
                    if (count < g_rewind_buffer.size()) {
                        g_rewind_count.store(count + 1, std::memory_order_relaxed);
                    }
                }
            }
        }

        float ms = std::chrono::duration<float, std::milli>(t1 - t0).count();
        tempo_acumulado_ms += ms;
        if (ms > tempo_max_ms) tempo_max_ms = ms;
        quadros_contados++;
    };

    while (g_rodando.load(std::memory_order_acquire)) {
        if (g_av_dirty.exchange(false, std::memory_order_acquire)) {
            double novo_fps = g_nucleo.obterFps();
            if (novo_fps > 0.0 && novo_fps != fps) {
                fps = novo_fps;
                intervalo = std::chrono::nanoseconds(static_cast<long long>(1'000'000'000.0 / fps));
                proximo_quadro = clock::now();
            }
        }
        int tipo_pedido = g_pedido_estado_tipo.load(std::memory_order_acquire);
        if (tipo_pedido != 0) {
            std::string caminho = g_pedido_estado_caminho;
            if (tipo_pedido == 1) {
                size_t sz = g_nucleo.tamanhoEstado();
                if (sz > 0) {
                    std::vector<uint8_t> buf(sz);
                    if (g_nucleo.salvarEstado(buf.data(), sz)) {
                        std::string tmp = caminho + ".tmp";
                        FILE* f = fopen(tmp.c_str(), "wb");
                        if (f) {
                            size_t escritos = fwrite(buf.data(), 1, sz, f);
                            int fechado = fclose(f);
                            if (escritos == sz && fechado == 0 && rename(tmp.c_str(), caminho.c_str()) == 0) {
                                phoenix_ra_salvar_arquivo(caminho + ".ra");
                                g_pedido_estado_resultado.store(1, std::memory_order_relaxed);
                                __android_log_print(ANDROID_LOG_INFO, "PhoenixLibretro", "estado: salvar ok (%zu bytes)", sz);
                            } else {
                                remove(tmp.c_str());
                                g_pedido_estado_resultado.store(-1, std::memory_order_relaxed);
                                __android_log_print(ANDROID_LOG_ERROR, "PhoenixLibretro", "estado: falha de I/O ao salvar");
                            }
                        } else {
                            g_pedido_estado_resultado.store(-1, std::memory_order_relaxed);
                            __android_log_print(ANDROID_LOG_ERROR, "PhoenixLibretro", "estado: falha ao abrir arquivo temporario");
                        }
                    } else {
                        g_pedido_estado_resultado.store(-1, std::memory_order_relaxed);
                        __android_log_print(ANDROID_LOG_INFO, "PhoenixLibretro", "estado: falhou");
                    }
                } else {
                    g_pedido_estado_resultado.store(-1, std::memory_order_relaxed);
                    __android_log_print(ANDROID_LOG_INFO, "PhoenixLibretro", "estado: falhou");
                }
            } else if (tipo_pedido == 2) {
                FILE* f = fopen(caminho.c_str(), "rb");
                if (f) {
                    long pos = (fseek(f, 0, SEEK_END) == 0) ? ftell(f) : -1L;
                    bool seek_ok = (pos > 0) && (fseek(f, 0, SEEK_SET) == 0);
                    size_t sz = seek_ok ? static_cast<size_t>(pos) : 0;
                    size_t min_sz = g_nucleo.tamanhoEstado();
                    if (seek_ok && min_sz > 0 && sz >= min_sz) {
                        std::vector<uint8_t> buf(sz);
                        size_t lidos = fread(buf.data(), 1, sz, f);
                        fclose(f);
                        if (lidos == sz && g_nucleo.carregarEstado(buf.data(), sz)) {
                            phoenix_ra_carregar_arquivo(caminho + ".ra");
                            g_rewind_head = 0;
                            g_rewind_count.store(0, std::memory_order_relaxed);
                            g_pedido_estado_resultado.store(2, std::memory_order_relaxed);
                            __android_log_print(ANDROID_LOG_INFO, "PhoenixLibretro", "estado: carregar ok");
                        } else {
                            g_pedido_estado_resultado.store(-2, std::memory_order_relaxed);
                            __android_log_print(ANDROID_LOG_ERROR, "PhoenixLibretro", "estado: falhou ao carregar");
                        }
                    } else {
                        fclose(f);
                        g_pedido_estado_resultado.store(-2, std::memory_order_relaxed);
                        __android_log_print(ANDROID_LOG_ERROR, "PhoenixLibretro", "estado: tamanho invalido (%ld)", pos);
                    }
                } else {
                    g_pedido_estado_resultado.store(-2, std::memory_order_relaxed);
                    __android_log_print(ANDROID_LOG_INFO, "PhoenixLibretro", "estado: falhou");
                }
            }
            g_pedido_estado_tipo.store(0, std::memory_order_release);
        }

        if (g_pedido_reset.exchange(false, std::memory_order_relaxed)) {
            g_nucleo.reiniciar();
            g_rewind_head = 0;
            g_rewind_count.store(0, std::memory_order_relaxed);
        }

        bool pausado = g_pausado.load(std::memory_order_acquire);
        if (pausado) {
            // Pausa REAL: nao roda retro_run, nao avanca relógio de pacing.
            // Pedidos de estado ja foram atendidos acima.
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            phoenix_ra_idle();

            auto agora = clock::now();
            if (agora >= proximo_relato) {
                g_stats_fps.store(static_cast<float>(quadros_contados), std::memory_order_relaxed);
                g_stats_ms_medio.store(quadros_contados > 0 ? tempo_acumulado_ms / quadros_contados : 0.0f, std::memory_order_relaxed);
                g_stats_ms_max.store(tempo_max_ms, std::memory_order_relaxed);

                quadros_contados = 0;
                tempo_acumulado_ms = 0.0f;
                tempo_max_ms = 0.0f;

                proximo_relato = agora + std::chrono::seconds(1);
            }
        } else {
            // Reinício do pacing: se g_reiniciar_pacing for true, reseta proximo_quadro e ultimo_quadro_forcado.
            if (g_reiniciar_pacing.exchange(false, std::memory_order_acquire)) {
                proximo_quadro = clock::now();
                ultimo_quadro_forcado = clock::now();
            }

            if (g_pedido_salvar_sram.exchange(false, std::memory_order_relaxed)) {
                std::string sram_local;
                {
                    std::lock_guard<std::mutex> lock(g_sram_mutex);
                    sram_local = g_sram_path;
                }
                if (!sram_local.empty()) {
                    g_nucleo.salvarSram(sram_local);
                }
            }

            int vel = g_ff_velocidade.load(std::memory_order_relaxed);
            if (vel != ff_anterior) {
                if (ff_anterior > 1 && vel == 1) {
                    __android_log_print(ANDROID_LOG_INFO, "PhoenixLibretro", "ff: terminou");
                }
                ff_anterior = vel;
                proximo_quadro = clock::now();
            }

            bool rewind_atual = g_rewind.load(std::memory_order_relaxed);
            if (rewind_anterior && !rewind_atual) {
                __android_log_print(ANDROID_LOG_INFO, "PhoenixLibretro", "rewind: terminou");
                proximo_quadro = clock::now();
            }
            rewind_anterior = rewind_atual;

            if (rewind_atual) {
                auto agora_inicio = clock::now();
                if (agora_inicio >= proximo_quadro) {
                    size_t count = g_rewind_count.load(std::memory_order_relaxed);
                    if (count > 0 && !g_rewind_buffer.empty()) {
                        g_rewind_head = (g_rewind_head == 0) ? (g_rewind_buffer.size() - 1) : (g_rewind_head - 1);
                        g_nucleo.carregarEstado(g_rewind_buffer[g_rewind_head].data(), g_rewind_slot_size);
                        if (g_rewind_head < g_rewind_ra_buffer.size() && !g_rewind_ra_buffer[g_rewind_head].empty()) {
                            phoenix_ra_desserializar_estado(g_rewind_ra_buffer[g_rewind_head].data(),
                                                            g_rewind_ra_buffer[g_rewind_head].size());
                        } else {
                            phoenix_ra_resetou();
                        }

                        auto t0 = clock::now();
                        g_nucleo.rodarQuadro();
                        auto t1 = clock::now();

                        float ms = std::chrono::duration<float, std::milli>(t1 - t0).count();
                        tempo_acumulado_ms += ms;
                        if (ms > tempo_max_ms) tempo_max_ms = ms;
                        quadros_contados++;

                        count--;
                        g_rewind_count.store(count, std::memory_order_relaxed);
                        quadro_rewind_captura = 0;
                    }
                    avancar_relogio();
                } else {
                    std::this_thread::sleep_until(proximo_quadro);
                }
            } else if (vel > 1) {
                auto agora_inicio_ff = clock::now();
                if (agora_inicio_ff >= proximo_quadro) {
                    for (int i = 0; i < vel; ++i) {
                        g_pular_video.store(i != vel - 1, std::memory_order_relaxed);
                        auto t0 = clock::now();
                        g_nucleo.rodarQuadro();
                        auto t1 = clock::now();

                        float ms = std::chrono::duration<float, std::milli>(t1 - t0).count();
                        tempo_acumulado_ms += ms;
                        if (ms > tempo_max_ms) tempo_max_ms = ms;
                        quadros_contados++;
                    }
                    g_pular_video.store(false, std::memory_order_relaxed);
                    avancar_relogio();
                } else {
                    std::this_thread::sleep_until(proximo_quadro);
                }
            } else {
                // Áudio morto: não espera buffer, usa só relógio de vídeo
                static bool audio_morto_log_feito = false;
                if (phoenix_audio_audio_morto()) {
                    if (!audio_morto_log_feito) {
                        __android_log_print(ANDROID_LOG_INFO, "PhoenixPausa", "audio morto, pacing por relógio");
                        audio_morto_log_feito = true;
                    }
                    processar_quadro_normal();
                    avancar_relogio();
                    std::this_thread::sleep_until(proximo_quadro);
                } else {
                    audio_morto_log_feito = false;
                    // Áudio saudável: comportamento normal
                    if (phoenix_audio_ativo()) {
                        const size_t alvo = ALVO_QUADROS * quadros_minimos;
                        const size_t ocup = phoenix_audio_ocupacao();
                        if (!stream_iniciado) {
                            if (ocup >= alvo) {
                                phoenix_audio_iniciar_stream();
                                stream_iniciado = true;
                            }
                        }

                        if (ocup < alvo) {
                            processar_quadro_normal();
                            proximo_quadro = clock::now();
                            ultimo_quadro_forcado = proximo_quadro;
                        } else {
                            // Buffer cheio: se durar mais de 100ms, forçar quadro; caso contrário
                            // dorme proporcionalmente ao excedente de áudio para evitar ~1000 wakeups/s.
                            auto agora_wait = clock::now();
                            if (agora_wait - ultimo_quadro_forcado > std::chrono::milliseconds(100)) {
                                processar_quadro_normal();
                                proximo_quadro = agora_wait;
                                ultimo_quadro_forcado = agora_wait;
                            } else {
                                size_t excedente = (ocup - alvo) + (quadros_minimos / 3);
                                auto espera_us = static_cast<long long>(
                                    static_cast<double>(excedente) * 1'000'000.0 / sample_rate);
                                if (espera_us < 2000) espera_us = 2000;
                                if (espera_us > 10000) espera_us = 10000;
                                std::this_thread::sleep_for(std::chrono::microseconds(espera_us));
                            }
                        }
                    } else {
                        processar_quadro_normal();
                        avancar_relogio();
                        std::this_thread::sleep_until(proximo_quadro);
                    }
                }
            }

            auto agora = clock::now();
            if (agora >= proximo_relato) {
                if (phoenix_audio_tentar_reabrir_se_morto()) {
                    g_reiniciar_pacing.store(true, std::memory_order_release);
                }
                if (phoenix_audio_verificar_recuperacao()) {
                    g_reiniciar_pacing.store(true, std::memory_order_release);
                }
                if (stream_iniciado && phoenix_audio_ativo()) {
                    phoenix_audio_relatar();
                }

                phoenix_audio_reset_falhas_consumo_normal();

                g_stats_fps.store(static_cast<float>(quadros_contados), std::memory_order_relaxed);
                g_stats_ms_medio.store(quadros_contados > 0 ? tempo_acumulado_ms / quadros_contados : 0.0f, std::memory_order_relaxed);
                g_stats_ms_max.store(tempo_max_ms, std::memory_order_relaxed);

                quadros_contados = 0;
                tempo_acumulado_ms = 0.0f;
                tempo_max_ms = 0.0f;

                proximo_relato = agora + std::chrono::seconds(1);
            }
        }
    }

    phoenix_audio_finalizar();
}

void inicializarRewind() {
    g_rewind_slot_size = g_nucleo.tamanhoEstado();
    if (g_rewind_slot_size > 0) {
        constexpr size_t MAX_REWIND_BYTES = 128 * 1024 * 1024;
        size_t n = std::min<size_t>(MAX_REWIND_BYTES / g_rewind_slot_size, 1200);
        g_rewind_buffer.assign(n, std::vector<uint8_t>(g_rewind_slot_size));
        g_rewind_ra_buffer.assign(n, std::vector<uint8_t>());
        double fps = g_nucleo.obterFps();
        if (fps <= 0.0) fps = 60.0;
        __android_log_print(ANDROID_LOG_INFO, "PhoenixLibretro", "rewind: %zu estados de %zu bytes (%.1f s)",
                            n, g_rewind_slot_size, static_cast<double>(n) * 2.0 / fps);
    } else {
        g_rewind_buffer.clear();
        g_rewind_buffer.shrink_to_fit();
        g_rewind_ra_buffer.clear();
        g_rewind_ra_buffer.shrink_to_fit();
    }
    g_rewind_head = 0;
    g_rewind_count.store(0, std::memory_order_relaxed);
}

void liberarRewind() {
    g_rewind_buffer.clear();
    g_rewind_buffer.shrink_to_fit();
    g_rewind_ra_buffer.clear();
    g_rewind_ra_buffer.shrink_to_fit();
    g_rewind_slot_size = 0;
    g_rewind_head = 0;
    g_rewind_count.store(0, std::memory_order_relaxed);
}

void pararLacoInterno() {
    if (!g_rodando.load(std::memory_order_acquire)) return;

    g_rodando.store(false, std::memory_order_release);
    if (g_thread_emulador.joinable()) {
        g_thread_emulador.join();
    }

    phoenix_video_finalizar();
    if (g_janela != nullptr) {
        ANativeWindow_release(g_janela);
        g_janela = nullptr;
    }

    g_rewind_head = 0;
    g_rewind_count.store(0, std::memory_order_relaxed);
    g_pausado.store(false, std::memory_order_release);
}

} // namespace

extern std::string g_system_dir;
extern std::string g_saves_dir;

extern "C" {

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeDefinirPastas(
    JNIEnv *env, jobject /*thiz*/, jstring sistema, jstring saves) {
    g_system_dir = paraStdString(env, sistema);
    g_saves_dir = paraStdString(env, saves);
}

JNIEXPORT jstring JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeInfo(
    JNIEnv *env, jobject /*thiz*/) {
    return env->NewStringUTF(g_nucleo.obterInfo().c_str());
}

JNIEXPORT jboolean JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeCarregar(
    JNIEnv *env, jobject /*thiz*/, jstring caminhoDoSo) {
    const std::string caminho = paraStdString(env, caminhoDoSo);
    if (!g_nucleo.carregar(caminho)) return JNI_FALSE;
    return g_nucleo.iniciar() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeCarregarJogo(
    JNIEnv *env, jobject /*thiz*/, jbyteArray rom, jstring caminhoDoJogo) {
    const std::string caminhoStr = paraStdString(env, caminhoDoJogo);
    const char* caminho = caminhoStr.empty() ? nullptr : caminhoStr.c_str();

    bool ok = false;
    if (rom == nullptr) {
        ok = g_nucleo.carregarJogo(nullptr, 0, caminho);
    } else {
        jsize tamanho = env->GetArrayLength(rom);
        if (tamanho > 0) {
            std::vector<uint8_t> copia(static_cast<size_t>(tamanho));
            env->GetByteArrayRegion(rom, 0, tamanho, reinterpret_cast<jbyte *>(copia.data()));
            if (!env->ExceptionCheck()) {
                ok = g_nucleo.carregarJogo(copia.data(), copia.size(), caminho);
            } else {
                env->ExceptionClear();
            }
        }
    }

    if (ok) {
        inicializarRewind();
    } else {
        liberarRewind();
    }
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativePrecisaDeFullPath(
    JNIEnv * /*env*/, jobject /*thiz*/) {
    return g_nucleo.precisaDeFullPath() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeCarregarSram(
    JNIEnv *env, jobject /*thiz*/, jstring caminho) {
    g_nucleo.carregarSram(paraStdString(env, caminho));
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeSalvarSram(
    JNIEnv *env, jobject /*thiz*/, jstring caminho) {
    g_nucleo.salvarSram(paraStdString(env, caminho));
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeDefinirCaminhoSram(
    JNIEnv *env, jobject /*thiz*/, jstring caminho) {
    std::string novo = paraStdString(env, caminho);
    std::lock_guard<std::mutex> lock(g_sram_mutex);
    g_sram_path = std::move(novo);
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativePedirSalvarSram(
    JNIEnv * /*env*/, jobject /*thiz*/) {
    g_pedido_salvar_sram.store(true, std::memory_order_relaxed);
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeIniciarLaco(
    JNIEnv *env, jobject /*thiz*/, jobject surface) {
    if (g_rodando.load(std::memory_order_acquire)) return;

    if (surface != nullptr) {
        g_janela = ANativeWindow_fromSurface(env, surface);
        phoenix_video_inicializar(g_janela);
    }

    g_rodando.store(true, std::memory_order_release);
    g_pausado.store(false, std::memory_order_release);
    g_thread_emulador = std::thread(lacoEmulador);
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativePararLaco(
    JNIEnv * /*env*/, jobject /*thiz*/) {
    pararLacoInterno();
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeDefinirPausa(
    JNIEnv * /*env*/, jobject /*thiz*/, jboolean pausado) {
    bool p = (pausado == JNI_TRUE);
    bool antes = g_pausado.exchange(p, std::memory_order_release);
    // Se antes == p, retorne sem fazer nada.
    if (antes == p) return;

    if (p) {
        // transição false→true: pausar
        phoenix_audio_pausar();
    } else {
        // transição true→false: retomar/flush
        phoenix_audio_flush_ring_buffer();
        phoenix_audio_retomar();
        g_reiniciar_pacing.store(true, std::memory_order_release);
    }
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeDefinirBotoes(
    JNIEnv * /*env*/, jobject /*thiz*/, jint porta, jint mascara) {
    if (porta < 0 || porta > 1) return;
    g_botoes[porta].store(static_cast<uint32_t>(mascara), std::memory_order_relaxed);
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeDescarregar(
    JNIEnv * /*env*/, jobject /*thiz*/) {
    pararLacoInterno();
    liberarRewind();
    g_nucleo.descarregar();
}

JNIEXPORT jfloat JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeObterAspectRatio(
    JNIEnv * /*env*/, jobject /*thiz*/) {
    return g_nucleo.obterAspectRatio();
}

JNIEXPORT jint JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeObterLarguraNativa(
    JNIEnv * /*env*/, jobject /*thiz*/) {
    return g_nucleo.obterLarguraNativa();
}

JNIEXPORT jint JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeObterAlturaNativa(
    JNIEnv * /*env*/, jobject /*thiz*/) {
    return g_nucleo.obterAlturaNativa();
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeReiniciar(
    JNIEnv * /*env*/, jobject /*thiz*/) {
    g_pedido_reset.store(true, std::memory_order_relaxed);
}

JNIEXPORT jint JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeTamanhoEstado(
    JNIEnv * /*env*/, jobject /*thiz*/) {
    if (g_rodando.load(std::memory_order_acquire)) {
        __android_log_print(ANDROID_LOG_INFO, "PhoenixLibretro", "estado: laço rodando");
        return 0;
    }
    size_t sz = g_nucleo.tamanhoEstado();
    return static_cast<jint>(sz);
}

JNIEXPORT jbyteArray JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeSalvarEstado(
    JNIEnv *env, jobject /*thiz*/) {
    if (g_rodando.load(std::memory_order_acquire)) {
        __android_log_print(ANDROID_LOG_INFO, "PhoenixLibretro", "estado: laço rodando");
        return nullptr;
    }
    size_t sz = g_nucleo.tamanhoEstado();
    if (sz == 0) return nullptr;
    jbyteArray arr = env->NewByteArray(static_cast<jsize>(sz));
    if (!arr) return nullptr;
    std::vector<jbyte> buf(sz);
    if (!g_nucleo.salvarEstado(buf.data(), sz)) {
        env->DeleteLocalRef(arr);
        return nullptr;
    }
    env->SetByteArrayRegion(arr, 0, static_cast<jsize>(sz), buf.data());
    return arr;
}

JNIEXPORT jboolean JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeCarregarEstado(
    JNIEnv *env, jobject /*thiz*/, jbyteArray dados) {
    if (g_rodando.load(std::memory_order_acquire)) {
        __android_log_print(ANDROID_LOG_INFO, "PhoenixLibretro", "estado: laço rodando");
        return JNI_FALSE;
    }
    if (!dados) return JNI_FALSE;
    jsize tam = env->GetArrayLength(dados);
    if (tam == 0) return JNI_FALSE;
    std::vector<jbyte> buf(tam);
    env->GetByteArrayRegion(dados, 0, tam, buf.data());
    bool ok = g_nucleo.carregarEstado(buf.data(), static_cast<size_t>(tam));
    if (ok) {
        phoenix_ra_resetou();
        g_rewind_head = 0;
        g_rewind_count.store(0, std::memory_order_relaxed);
    }
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeDefinirAvancoRapido(
    JNIEnv * /*env*/, jobject /*thiz*/, jint velocidade) {
    g_ff_velocidade.store(velocidade, std::memory_order_relaxed);
}

JNIEXPORT jfloatArray JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeObterStats(
    JNIEnv *env, jobject /*thiz*/) {
    jfloatArray arr = env->NewFloatArray(3);
    if (arr) {
        float stats[3];
        stats[0] = g_stats_fps.load(std::memory_order_relaxed);
        stats[1] = g_stats_ms_medio.load(std::memory_order_relaxed);
        stats[2] = g_stats_ms_max.load(std::memory_order_relaxed);
        env->SetFloatArrayRegion(arr, 0, 3, stats);
    }
    return arr;
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeDefinirRewind(
    JNIEnv * /*env*/, jobject /*thiz*/, jboolean ativo) {
    g_rewind.store(ativo == JNI_TRUE, std::memory_order_relaxed);
}

JNIEXPORT jfloat JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeObterRewindSegundos(
    JNIEnv * /*env*/, jobject /*thiz*/) {
    double fps = g_nucleo.obterFps();
    if (fps <= 0.0) fps = 60.0;
    size_t count = g_rewind_count.load(std::memory_order_relaxed);
    return static_cast<jfloat>((double)count * 2.0 / fps);
}

JNIEXPORT jboolean JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativePedirEstado(
    JNIEnv *env, jobject /*thiz*/, jint tipo, jstring caminho) {
    if (g_pedido_estado_tipo.load(std::memory_order_acquire) != 0) return JNI_FALSE;
    g_pedido_estado_caminho = paraStdString(env, caminho);
    g_pedido_estado_tipo.store(tipo, std::memory_order_release);
    return JNI_TRUE;
}

JNIEXPORT jint JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeResultadoEstado(
    JNIEnv * /*env*/, jobject /*thiz*/) {
    return g_pedido_estado_resultado.exchange(0, std::memory_order_relaxed);
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeDefinirVolume(JNIEnv *env, jobject thiz, jfloat volume) {
    phoenix_audio_definir_volume(volume);
}

JNIEXPORT void JNICALL
Java_com_dfdx047_phoenixemu_emulator_NucleoLibretro_nativeDefinirFiltroVideo(JNIEnv * /*env*/, jobject /*thiz*/, jint modo) {
    phoenix_video_definir_filtro(modo);
}

JNIEXPORT jboolean JNICALL
Java_com_dfdx047_phoenixemu_emulator_RaNativo_nativeRaIniciar(
    JNIEnv *env, jobject /*thiz*/, jstring usuario, jstring token, jstring hash, jint consoleId, jboolean hardcore) {
    return phoenix_ra_iniciar(env, &g_nucleo, paraStdString(env, usuario), paraStdString(env, token),
                              paraStdString(env, hash), consoleId, hardcore == JNI_TRUE)
               ? JNI_TRUE : JNI_FALSE;
}

} // extern "C"
