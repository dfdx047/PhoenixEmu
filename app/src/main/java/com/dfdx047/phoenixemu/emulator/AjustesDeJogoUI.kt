// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 DFD (dfdx047)
// Additional terms under GPLv3 Section 7(b) apply to DFD (dfdx047) contributions; see NOTICE.

package com.dfdx047.phoenixemu.emulator

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.res.stringResource
import com.dfdx047.phoenixemu.R
import kotlin.math.roundToInt

@Composable
internal fun ConteudoAbaAjustes(
    ajustes: AjustesDeJogo,
    aoMudarAjuste: (String, Any, String) -> Unit,
    aoLimparAjustesJogo: () -> Unit,
    paleta: PaletaMenu,
    acabamento: String,
) {
    var isSomenteEsteJogo by remember(ajustes.overrides) { mutableStateOf(ajustes.isSomenteEsteJogo()) }

    Column(verticalArrangement = Arrangement.spacedBy(16.dp)) {
        
        // --- Aplicar em ---
        Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
            Row(
                modifier = Modifier.fillMaxWidth().height(40.dp).clip(RoundedCornerShape(8.dp)).border(1.dp, paleta.destaque.copy(alpha = 0.5f), RoundedCornerShape(8.dp)),
                verticalAlignment = Alignment.CenterVertically
            ) {
                Box(
                    modifier = Modifier
                        .weight(1f).fillMaxHeight()
                        .let { m ->
                            if (!isSomenteEsteJogo) m.border(1.5.dp, paleta.destaque, RoundedCornerShape(8.dp)) else m
                        }
                        .background(if (!isSomenteEsteJogo) paleta.destaque.copy(alpha = 0.38f) else Color.Transparent)
                        .clickable {
                            isSomenteEsteJogo = false
                            aoMudarAjuste("escopo", false, "boolean")
                        },
                    contentAlignment = Alignment.Center
                ) {
                    Text(text = stringResource(R.string.ajustes_aplicar_todos), fontSize = 13.sp, fontWeight = if (!isSomenteEsteJogo) FontWeight.Bold else FontWeight.Normal, color = if (!isSomenteEsteJogo) paleta.destaque else paleta.texto)
                }
                Box(
                    modifier = Modifier
                        .weight(1f).fillMaxHeight()
                        .let { m ->
                            if (isSomenteEsteJogo) m.border(1.5.dp, paleta.destaque, RoundedCornerShape(8.dp)) else m
                        }
                        .background(if (isSomenteEsteJogo) paleta.destaque.copy(alpha = 0.38f) else Color.Transparent)
                        .clickable {
                            isSomenteEsteJogo = true
                            aoMudarAjuste("escopo", true, "boolean")
                        },
                    contentAlignment = Alignment.Center
                ) {
                    Text(text = stringResource(R.string.ajustes_aplicar_este), fontSize = 13.sp, fontWeight = if (isSomenteEsteJogo) FontWeight.Bold else FontWeight.Normal, color = if (isSomenteEsteJogo) paleta.destaque else paleta.texto)
                }
            }
            Text(
                text = if (isSomenteEsteJogo) stringResource(R.string.ajustes_estado_este) else stringResource(R.string.ajustes_estado_todos),
                fontSize = 11.sp, color = paleta.texto.copy(alpha = 0.7f)
            )
        }

        // --- VÍDEO ---
        Text(text = stringResource(R.string.ajustes_secao_video), fontSize = 11.sp, fontWeight = FontWeight.Bold, color = paleta.destaque.copy(alpha = 0.6f), letterSpacing = 2.sp)
        
        LinhaSegmentada(
            titulo = stringResource(R.string.ajustes_titulo_escala),
            dica = stringResource(R.string.ajustes_dica_escala),
            opcoes = listOf(
                stringResource(R.string.ajustes_op_escala_ajustar) to EscalaImagem.AJUSTAR.name,
                stringResource(R.string.ajustes_op_escala_1x) to EscalaImagem.X1.name,
                stringResource(R.string.ajustes_op_escala_2x) to EscalaImagem.X2.name,
                stringResource(R.string.ajustes_op_escala_3x) to EscalaImagem.X3.name
            ),
            selecionado = ajustes.escala.name,
            onSelect = { aoMudarAjuste(AjustesDeJogo.CHAVE_ESCALA, it, "string") },
            paleta = paleta
        )

        LinhaSegmentada(
            titulo = stringResource(R.string.ajustes_titulo_proporcao),
            dica = stringResource(R.string.ajustes_dica_proporcao),
            opcoes = listOf(
                stringResource(R.string.ajustes_op_proporcao_auto) to ProporcaoImagem.AUTOMATICA.name,
                stringResource(R.string.ajustes_op_proporcao_pixels_quadrados) to ProporcaoImagem.PIXELS_QUADRADOS.name,
                stringResource(R.string.ajustes_op_proporcao_4_3) to ProporcaoImagem.RATIO_4_3.name,
                stringResource(R.string.ajustes_op_proporcao_16_9) to ProporcaoImagem.RATIO_16_9.name,
                stringResource(R.string.ajustes_op_proporcao_esticar) to ProporcaoImagem.ESTICAR.name
            ),
            selecionado = ajustes.proporcao.name,
            onSelect = { aoMudarAjuste(AjustesDeJogo.CHAVE_PROPORCAO, it, "string") },
            paleta = paleta
        )

        LinhaSegmentada(
            titulo = stringResource(R.string.ajustes_titulo_filtro),
            dica = stringResource(R.string.ajustes_dica_filtro),
            opcoes = listOf(
                stringResource(R.string.ajustes_op_filtro_nitido) to FiltroImagem.NITIDO.name,
                stringResource(R.string.ajustes_op_filtro_linear) to FiltroImagem.LINEAR.name,
                stringResource(R.string.ajustes_op_filtro_scanlines) to FiltroImagem.SCANLINES.name,
                stringResource(R.string.ajustes_op_filtro_crt) to FiltroImagem.CRT.name,
                stringResource(R.string.ajustes_op_filtro_vizinho) to FiltroImagem.VIZINHO.name
            ),
            selecionado = ajustes.filtro.name,
            onSelect = { aoMudarAjuste(AjustesDeJogo.CHAVE_FILTRO, it, "string") },
            paleta = paleta
        )

        LinhaInterruptor(
            titulo = stringResource(R.string.ajustes_titulo_mostrar_fps),
            dica = stringResource(R.string.ajustes_dica_mostrar_fps),
            checado = ajustes.mostrarFps,
            onCheckedChange = { aoMudarAjuste(AjustesDeJogo.CHAVE_MOSTRAR_FPS, it, "boolean") },
            paleta = paleta
        )

        // --- ÁUDIO ---
        Text(text = stringResource(R.string.ajustes_secao_audio), fontSize = 11.sp, fontWeight = FontWeight.Bold, color = paleta.destaque.copy(alpha = 0.6f), letterSpacing = 2.sp)

        LinhaSlider(
            titulo = stringResource(R.string.ajustes_titulo_volume),
            dica = stringResource(R.string.ajustes_dica_volume),
            valor = ajustes.volume,
            onValueChange = { aoMudarAjuste(AjustesDeJogo.CHAVE_VOLUME, it, "float") },
            paleta = paleta,
            faixa = 0f..2f,
            passos = 39
        )

        LinhaInterruptor(
            titulo = stringResource(R.string.ajustes_titulo_mudo),
            dica = stringResource(R.string.ajustes_dica_mudo),
            checado = ajustes.mudo,
            onCheckedChange = { aoMudarAjuste(AjustesDeJogo.CHAVE_MUDO, it, "boolean") },
            paleta = paleta
        )

        // --- JOGO ---
        Text(text = stringResource(R.string.ajustes_secao_jogo), fontSize = 11.sp, fontWeight = FontWeight.Bold, color = paleta.destaque.copy(alpha = 0.6f), letterSpacing = 2.sp)
        
        LinhaSegmentada(
            titulo = stringResource(R.string.ajustes_titulo_velocidade_ff),
            dica = stringResource(R.string.ajustes_dica_velocidade_ff),
            opcoes = listOf(stringResource(R.string.ajustes_op_ff_2x) to 2, stringResource(R.string.ajustes_op_ff_3x) to 3, stringResource(R.string.ajustes_op_ff_4x) to 4),
            selecionado = ajustes.velocidadeFF,
            onSelect = { aoMudarAjuste(AjustesDeJogo.CHAVE_VELOCIDADE_FF, it, "int") },
            paleta = paleta
        )

        if (ajustes.isSomenteEsteJogo()) {
            Spacer(modifier = Modifier.height(16.dp))
            Box(
                modifier = Modifier.fillMaxWidth().height(48.dp).clip(RoundedCornerShape(8.dp)).background(paleta.fundoBotao).clickable(onClick = aoLimparAjustesJogo),
                contentAlignment = Alignment.Center
            ) {
                Text(text = stringResource(R.string.ajustes_botao_limpar), fontSize = 13.sp, fontWeight = FontWeight.Bold, color = paleta.destaque)
            }
        }
        
        Spacer(modifier = Modifier.height(32.dp))
    }
}

@Composable
@OptIn(ExperimentalLayoutApi::class)
internal fun LinhaSegmentada(
    titulo: String, dica: String, opcoes: List<Pair<String, Any>>, selecionado: Any, onSelect: (Any) -> Unit,
    paleta: PaletaMenu
) {
    var dicaAberta by remember { mutableStateOf(false) }

    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Row(modifier = Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Text(text = titulo, fontSize = 14.sp, color = paleta.texto, modifier = Modifier.weight(1f))
            Box(modifier = Modifier.size(32.dp).clip(RoundedCornerShape(16.dp)).background(paleta.fundoBotao).clickable { dicaAberta = !dicaAberta }, contentAlignment = Alignment.Center) {
                Text("?", fontSize = 14.sp, fontWeight = FontWeight.Bold, color = paleta.texto)
            }
        }
        AnimatedVisibility(dicaAberta) {
            Text(text = dica, fontSize = 12.sp, color = paleta.texto.copy(alpha = 0.8f), modifier = Modifier.padding(bottom = 8.dp))
        }
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(8.dp))
                .border(1.dp, paleta.destaque.copy(alpha = 0.5f), RoundedCornerShape(8.dp))
        ) {
            FlowRow(
                modifier = Modifier.fillMaxWidth(),
                verticalArrangement = Arrangement.spacedBy(2.dp),
                horizontalArrangement = Arrangement.spacedBy(2.dp)
            ) {
                opcoes.forEach { (rotulo, valor) ->
                    val isSelected = selecionado == valor
                    Box(
                        modifier = Modifier
                            .weight(1f)
                            .widthIn(min = 72.dp)
                            .height(40.dp)
                            .clip(RoundedCornerShape(8.dp))
                            .let { m ->
                                if (isSelected) m.border(1.5.dp, paleta.destaque, RoundedCornerShape(8.dp)) else m
                            }
                            .background(if (isSelected) paleta.destaque.copy(alpha = 0.38f) else Color.Transparent)
                            .clickable { onSelect(valor) }
                            .padding(horizontal = 6.dp),
                        contentAlignment = Alignment.Center,
                    ) {
                        Text(
                            text = rotulo,
                            fontSize = 12.sp,
                            maxLines = 1,
                            fontWeight = if (isSelected) FontWeight.Bold else FontWeight.Normal,
                            color = if (isSelected) paleta.destaque else paleta.texto
                        )
                    }
                }
            }
        }
    }
}

@Composable
internal fun LinhaInterruptor(
    titulo: String, dica: String, checado: Boolean, onCheckedChange: (Boolean) -> Unit,
    paleta: PaletaMenu
) {
    var dicaAberta by remember { mutableStateOf(false) }

    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Row(modifier = Modifier.fillMaxWidth().height(48.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(text = titulo, fontSize = 14.sp, color = paleta.texto, modifier = Modifier.weight(1f))
            Switch(
                checked = checado, onCheckedChange = onCheckedChange,
                colors = SwitchDefaults.colors(checkedThumbColor = paleta.destaque, checkedTrackColor = paleta.destaque.copy(alpha = 0.5f))
            )
            Spacer(modifier = Modifier.width(12.dp))
            Box(modifier = Modifier.size(32.dp).clip(RoundedCornerShape(16.dp)).background(paleta.fundoBotao).clickable { dicaAberta = !dicaAberta }, contentAlignment = Alignment.Center) {
                Text("?", fontSize = 14.sp, fontWeight = FontWeight.Bold, color = paleta.texto)
            }
        }
        AnimatedVisibility(dicaAberta) {
            Text(text = dica, fontSize = 12.sp, color = paleta.texto.copy(alpha = 0.8f), modifier = Modifier.padding(bottom = 8.dp))
        }
    }
}

@Composable
internal fun LinhaSlider(
    titulo: String, dica: String, valor: Float, onValueChange: (Float) -> Unit,
    paleta: PaletaMenu,
    faixa: ClosedFloatingPointRange<Float> = 0f..1f,
    passos: Int = 19
) {
    var dicaAberta by remember { mutableStateOf(false) }

    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Row(modifier = Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Text(text = titulo, fontSize = 14.sp, color = paleta.texto, modifier = Modifier.weight(1f))
            Text(text = "${(valor * 100).roundToInt()}%", fontSize = 14.sp, color = paleta.destaque, fontWeight = FontWeight.Bold)
            Spacer(modifier = Modifier.width(12.dp))
            Box(modifier = Modifier.size(32.dp).clip(RoundedCornerShape(16.dp)).background(paleta.fundoBotao).clickable { dicaAberta = !dicaAberta }, contentAlignment = Alignment.Center) {
                Text("?", fontSize = 14.sp, fontWeight = FontWeight.Bold, color = paleta.texto)
            }
        }
        AnimatedVisibility(dicaAberta) {
            Text(text = dica, fontSize = 12.sp, color = paleta.texto.copy(alpha = 0.8f), modifier = Modifier.padding(bottom = 8.dp))
        }
        Slider(
            value = valor, onValueChange = { onValueChange((it * 20).roundToInt() / 20f) },
            valueRange = faixa, steps = passos,
            colors = SliderDefaults.colors(thumbColor = paleta.destaque, activeTrackColor = paleta.destaque)
        )
    }
}
