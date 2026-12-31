// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 DFD (dfdx047)
// Additional terms under GPLv3 Section 7(b) apply to DFD (dfdx047) contributions; see NOTICE.

package com.dfdx047.phoenixemu.emulator

import android.graphics.Bitmap

internal enum class AbaDoMenu {
    JOGO, ESTADOS, AJUSTES, CONTROLES, CONQUISTAS
}

internal enum class Acao {
    SALVAR_ESTADO, CARREGAR_ESTADO, SLOT_ANTERIOR, SLOT_PROXIMO, AVANCAR, VOLTAR, MENU, REINICIAR
}

internal data class SlotData(
    val slotNumber: Int,
    val exists: Boolean,
    val dateText: String,
    val timeText: String,
    val bitmap: Bitmap?,
)
