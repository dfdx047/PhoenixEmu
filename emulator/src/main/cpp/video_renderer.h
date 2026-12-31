// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 DFD (dfdx047)
// Additional terms under GPLv3 Section 7(b) apply to DFD (dfdx047) contributions; see NOTICE.

#pragma once

#include <android/native_window.h>
#include <cstddef>

extern "C" {

void phoenix_video_inicializar(ANativeWindow* window);

void phoenix_video_desenhar_quadro(const void *dados, unsigned largura,
                                   unsigned altura, size_t pitch);

void phoenix_video_finalizar();
void phoenix_video_definir_filtro(int modo);

}
