package com.winmux.mobile.ui.screens

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.winmux.mobile.data.WinmuxRepository
import com.winmux.mobile.model.AgentModelConfig
import com.winmux.mobile.model.AgentUsageInfo
import com.winmux.mobile.model.AllModelsConfig
import com.winmux.mobile.model.AllUsageSummary
import com.winmux.mobile.model.ConnectionState
import com.winmux.mobile.model.SystemStatusInfo
import com.winmux.mobile.model.UsageBucketPoint
import com.winmux.mobile.model.UsageModelItem
import com.winmux.mobile.ui.components.AgentBadgeIcon
import com.winmux.mobile.ui.theme.WinmuxColors
import kotlinx.coroutines.launch
import kotlin.math.max
import kotlin.math.roundToInt

private val BentoCardBg = Color(0xFF12151E)
private val BentoCardBorder = Color(0x1EFFFFFF)
private val BentoTrackBg = Color(0x18FFFFFF)
private val ClaudeCoral = Color(0xFFE08256)
private val ClaudeAmber = Color(0xFFEAB367)
private val CodexEmerald = Color(0xFF3DDC97)
private val CodexSky = Color(0xFF6BA5F7)
private val AgyIndigo = Color(0xFF7AA2F7)

@Composable
fun StatusScreen(
    systemStatus: SystemStatusInfo,
    usage: AllUsageSummary,
    models: AllModelsConfig,
    connectionState: ConnectionState,
    onRefresh: () -> Unit,
) {
    val scope = rememberCoroutineScope()
    var feedback by remember { mutableStateOf<String?>(null) }
    var range7d by remember { mutableStateOf(false) }
    var providerFilter by remember { mutableStateOf("all") }

    LaunchedEffect(connectionState) {
        if (connectionState is ConnectionState.Connected) {
            onRefresh()
        }
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 14.dp, vertical = 10.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        // Top Header: Title + 1d/7d + Refresh
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Column(modifier = Modifier.weight(1f)) {
                Text("用量 · 状态 · 模型", fontSize = 19.sp, fontWeight = FontWeight.Bold, color = WinmuxColors.TextPrimary)
                Text(
                    if (systemStatus.hostname.isNotBlank()) "本机 ${systemStatus.hostname} · Bridge 在线 ${formatDuration(systemStatus.bridgeUptimeSec)}"
                    else "Token 用量、电脑资源与默认模型配置",
                    fontSize = 12.sp,
                    color = WinmuxColors.TextSecondary,
                )
            }
            RangeTogglePill(range7d = range7d, onToggle = { range7d = it })
            IconButton(onClick = onRefresh) {
                Icon(Icons.Default.Refresh, contentDescription = "刷新", tint = WinmuxColors.TextSecondary)
            }
        }

        if (feedback != null) {
            Card(
                colors = CardDefaults.cardColors(containerColor = WinmuxColors.Running.copy(alpha = 0.14f)),
                border = BorderStroke(1.dp, WinmuxColors.Running.copy(alpha = 0.45f)),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Text(feedback!!, color = WinmuxColors.Running, fontSize = 12.sp, modifier = Modifier.padding(10.dp))
            }
        }

        // Provider filter pills
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            listOf("all" to "全部", "claude" to "Claude", "codex" to "Codex", "agy" to "AGY").forEach { (key, label) ->
                val selected = providerFilter == key
                Box(
                    modifier = Modifier
                        .clip(RoundedCornerShape(8.dp))
                        .background(if (selected) Color(0x267AA2F7) else Color(0x0DFFFFFF))
                        .clickable { providerFilter = key }
                        .padding(horizontal = 11.dp, vertical = 5.dp),
                ) {
                    Text(
                        label,
                        fontSize = 11.5.sp,
                        fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Medium,
                        color = if (selected) Color(0xFF93B4FA) else WinmuxColors.TextSecondary,
                    )
                }
            }
        }

        // Bento Card 1: Tokens Hero + Bar Chart
        UsageTokensChartCard(
            buckets = if (range7d) usage.buckets7d else usage.buckets24h,
            range7d = range7d,
            providerFilter = providerFilter,
        )

        // Bento Card 2: By Model
        UsageByModelCard(
            models = (if (range7d) usage.models7d else usage.models24h)
                .filter { providerFilter == "all" || it.provider == providerFilter }
                .take(6),
        )

        // Bento Provider Cards (Claude / Codex / Antigravity)
        ClaudeProviderCard(usage = usage.claude)
        CodexProviderCard(usage = usage.codex)
        AgyProviderCard(usage = usage.agy)

        // Offline Summary Footer
        Row(
            modifier = Modifier.fillMaxWidth().padding(horizontal = 2.dp),
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Text("纯本地离线统计 · 零外网请求", fontSize = 11.sp, color = WinmuxColors.TextSecondary)
            Text(
                "周估算 ~${formatUsd(usage.totals.estimatedCostWeekUsd)} · 缓存 ${usage.totals.cacheHitPercent}%",
                fontSize = 11.sp,
                fontFamily = FontFamily.Monospace,
                color = WinmuxColors.TextSecondary,
            )
        }

        // Host Runtime Status Card
        HostRuntimeCard(systemStatus = systemStatus)

        // Default Model Switchers
        Text("默认模型切换（全局配置）", fontSize = 15.sp, fontWeight = FontWeight.SemiBold, color = WinmuxColors.TextPrimary)
        ModelSwitcherCard(
            title = "Claude Code",
            config = models.claude,
            onApply = { newModel, effort ->
                scope.launch {
                    WinmuxRepository.updateDefaultModel("claude", newModel, effort)
                        .onSuccess { feedback = "已切换 Claude 默认模型为：$newModel" }
                        .onFailure { feedback = "切换失败：${it.message}" }
                }
            },
        )
        ModelSwitcherCard(
            title = "Codex CLI",
            config = models.codex,
            onApply = { newModel, effort ->
                scope.launch {
                    WinmuxRepository.updateDefaultModel("codex", newModel, effort)
                        .onSuccess {
                            val effortText = effort?.takeIf(String::isNotBlank)?.let { " (推理:$it)" }.orEmpty()
                            feedback = "已切换 Codex 默认模型为：$newModel$effortText"
                        }
                        .onFailure { feedback = "切换失败：${it.message}" }
                }
            },
        )
        ModelSwitcherCard(
            title = "Antigravity (AGY)",
            config = models.agy,
            onApply = { newModel, effort ->
                scope.launch {
                    WinmuxRepository.updateDefaultModel("agy", newModel, effort)
                        .onSuccess { feedback = "已切换 AGY 默认模型为：$newModel" }
                        .onFailure { feedback = "切换失败：${it.message}" }
                }
            },
        )

        Spacer(Modifier.height(24.dp))
    }
}

@Composable
private fun RangeTogglePill(range7d: Boolean, onToggle: (Boolean) -> Unit) {
    Row(
        modifier = Modifier
            .clip(RoundedCornerShape(8.dp))
            .background(Color(0x14FFFFFF))
            .padding(2.dp),
        horizontalArrangement = Arrangement.spacedBy(2.dp),
    ) {
        listOf(false to "1d", true to "7d").forEach { (is7d, text) ->
            val active = range7d == is7d
            Box(
                modifier = Modifier
                    .clip(RoundedCornerShape(6.dp))
                    .background(if (active) Color(0x26FFFFFF) else Color.Transparent)
                    .clickable { onToggle(is7d) }
                    .padding(horizontal = 9.dp, vertical = 4.dp),
            ) {
                Text(
                    text,
                    fontFamily = FontFamily.Monospace,
                    fontSize = 11.sp,
                    fontWeight = FontWeight.SemiBold,
                    color = if (active) WinmuxColors.TextPrimary else WinmuxColors.TextSecondary,
                )
            }
        }
    }
}

@Composable
private fun UsageTokensChartCard(
    buckets: List<UsageBucketPoint>,
    range7d: Boolean,
    providerFilter: String,
) {
    val values = buckets.map { it.tokensFor(providerFilter) }
    val totalTokens = values.sum()
    val maxVal = max(values.maxOrNull() ?: 0L, 1L)
    var peakIdx = 0
    for (i in values.indices) {
        if (values[i] > values[peakIdx]) peakIdx = i
    }
    val peakLabel = buckets.getOrNull(peakIdx)?.label.orEmpty().ifBlank { "--" }
    val peakVal = values.getOrNull(peakIdx) ?: 0L

    Card(
        colors = CardDefaults.cardColors(containerColor = BentoCardBg),
        border = BorderStroke(1.dp, BentoCardBorder),
        shape = RoundedCornerShape(14.dp),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Column(modifier = Modifier.padding(14.dp)) {
            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text(
                    if (range7d) "TOKENS · 近 7 天" else "TOKENS · 近 24 小时",
                    fontSize = 10.5.sp,
                    fontWeight = FontWeight.SemiBold,
                    letterSpacing = 0.6.sp,
                    color = WinmuxColors.TextSecondary,
                )
                Text(
                    if (providerFilter == "all") "3 agents" else providerFilter.uppercase(),
                    fontSize = 10.5.sp,
                    fontFamily = FontFamily.Monospace,
                    color = WinmuxColors.TextSecondary,
                )
            }
            Spacer(Modifier.height(4.dp))
            Text(
                formatTokens(totalTokens),
                fontSize = 30.sp,
                fontWeight = FontWeight.Bold,
                color = WinmuxColors.TextPrimary,
            )
            Text(
                "${if (range7d) "峰值日期" else "峰值时段"} · $peakLabel · ${formatTokens(peakVal)} tokens",
                fontSize = 11.sp,
                fontFamily = FontFamily.Monospace,
                color = WinmuxColors.TextSecondary,
            )
            Spacer(Modifier.height(14.dp))

            if (buckets.isNotEmpty()) {
                Row(
                    modifier = Modifier.fillMaxWidth().height(80.dp),
                    horizontalArrangement = Arrangement.spacedBy(3.dp),
                    verticalAlignment = Alignment.Bottom,
                ) {
                    buckets.forEachIndexed { idx, _ ->
                        val v = values[idx]
                        val fraction = if (v <= 0L) 0f else (v.toFloat() / maxVal.toFloat()).coerceIn(0.08f, 1f)
                        Box(
                            modifier = Modifier.weight(1f).fillMaxHeight(),
                            contentAlignment = Alignment.BottomCenter,
                        ) {
                            if (v <= 0L) {
                                Box(
                                    modifier = Modifier
                                        .width(if (range7d) 10.dp else 5.dp)
                                        .height(3.dp)
                                        .clip(RoundedCornerShape(2.dp))
                                        .background(Color(0x4094A3B8)),
                                )
                            } else {
                                val brush = if (idx == peakIdx) {
                                    Brush.verticalGradient(listOf(Color(0xFFC3D6FF), AgyIndigo, Color(0xFF4D6FD6)))
                                } else {
                                    Brush.verticalGradient(listOf(Color(0xFF9DB9FF), Color(0xFF688AE8), Color(0xFF3D56A8)))
                                }
                                Box(
                                    modifier = Modifier
                                        .fillMaxWidth(if (range7d) 0.55f else 0.85f)
                                        .fillMaxHeight(fraction)
                                        .clip(RoundedCornerShape(topStart = 5.dp, topEnd = 5.dp, bottomStart = 2.dp, bottomEnd = 2.dp))
                                        .background(brush),
                                )
                            }
                        }
                    }
                }
                Spacer(Modifier.height(6.dp))
                val axisLabels = if (range7d) {
                    buckets.map { it.label }
                } else if (buckets.size >= 24) {
                    listOf(0, 6, 12, 18, 23).map { buckets[it].label }
                } else {
                    emptyList()
                }
                if (axisLabels.isNotEmpty()) {
                    Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                        axisLabels.forEach { lbl ->
                            Text(lbl, fontSize = 10.sp, fontFamily = FontFamily.Monospace, color = WinmuxColors.TextSecondary)
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun UsageByModelCard(models: List<UsageModelItem>) {
    val maxTok = max(models.maxOfOrNull { it.totalTokens } ?: 0L, 1L)
    Card(
        colors = CardDefaults.cardColors(containerColor = BentoCardBg),
        border = BorderStroke(1.dp, BentoCardBorder),
        shape = RoundedCornerShape(14.dp),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Column(modifier = Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("按模型分布", fontSize = 10.5.sp, fontWeight = FontWeight.SemiBold, letterSpacing = 0.6.sp, color = WinmuxColors.TextSecondary)
                Text("${models.size} 个模型", fontSize = 10.5.sp, fontFamily = FontFamily.Monospace, color = WinmuxColors.TextSecondary)
            }
            if (models.isEmpty()) {
                Text("该时段暂无模型 Token 记录", fontSize = 12.sp, color = WinmuxColors.TextSecondary)
            } else {
                models.forEachIndexed { idx, item ->
                    val color = when (item.provider) {
                        "claude" -> if (idx == 0) ClaudeCoral else ClaudeAmber
                        "codex" -> CodexEmerald
                        else -> AgyIndigo
                    }
                    val fraction = (item.totalTokens.toFloat() / maxTok.toFloat()).coerceIn(0.04f, 1f)
                    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.SpaceBetween,
                        ) {
                            Row(
                                modifier = Modifier.weight(1f),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(7.dp),
                            ) {
                                Box(modifier = Modifier.size(8.dp).clip(RoundedCornerShape(2.5.dp)).background(color))
                                Text(
                                    item.model,
                                    fontFamily = FontFamily.Monospace,
                                    fontSize = 11.5.sp,
                                    color = WinmuxColors.TextPrimary,
                                    maxLines = 1,
                                    overflow = TextOverflow.Ellipsis,
                                )
                            }
                            Spacer(Modifier.width(8.dp))
                            Text(
                                formatTokens(item.totalTokens),
                                fontFamily = FontFamily.Monospace,
                                fontSize = 11.5.sp,
                                fontWeight = FontWeight.SemiBold,
                                color = WinmuxColors.TextSecondary,
                            )
                        }
                        Box(modifier = Modifier.fillMaxWidth().height(4.dp).clip(RoundedCornerShape(2.dp)).background(BentoTrackBg)) {
                            Box(modifier = Modifier.fillMaxWidth(fraction).fillMaxHeight().clip(RoundedCornerShape(2.dp)).background(color))
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun ClaudeProviderCard(usage: AgentUsageInfo) {
    Card(
        colors = CardDefaults.cardColors(containerColor = BentoCardBg),
        border = BorderStroke(1.dp, BentoCardBorder),
        shape = RoundedCornerShape(14.dp),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Column(modifier = Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Row(modifier = Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(7.dp)) {
                    AgentBadgeIcon(agentKind = "claude", size = 18.dp)
                    Text("CLAUDE", fontSize = 11.5.sp, fontWeight = FontWeight.Bold, color = WinmuxColors.TextPrimary)
                    TierPill("本地估算", ClaudeCoral)
                }
                Text(formatAgo(usage.updatedAt), fontSize = 10.sp, fontFamily = FontFamily.Monospace, color = WinmuxColors.TextSecondary)
            }
            InlineBarRow("缓存命中率", usage.cacheHitPercent / 100f, "${usage.cacheHitPercent}%", "", ClaudeCoral)
            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("估算周费用", fontSize = 11.5.sp, color = WinmuxColors.TextSecondary)
                Text(formatUsd(usage.estimatedCostWeekUsd), fontFamily = FontFamily.Monospace, fontSize = 12.sp, fontWeight = FontWeight.SemiBold, color = Color(0xFFF0A47C))
            }
            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("24h / 7d", fontSize = 11.sp, color = WinmuxColors.TextSecondary)
                Text("${formatTokens(usage.last24h.totalTokens)} / ${formatTokens(usage.week.totalTokens)}", fontFamily = FontFamily.Monospace, fontSize = 11.sp, color = WinmuxColors.TextSecondary)
            }
        }
    }
}

@Composable
private fun CodexProviderCard(usage: AgentUsageInfo) {
    val hasQuota = usage.secondaryLimit != null || usage.primaryLimit != null
    Card(
        colors = CardDefaults.cardColors(containerColor = BentoCardBg),
        border = BorderStroke(1.dp, BentoCardBorder),
        shape = RoundedCornerShape(14.dp),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Column(modifier = Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Row(modifier = Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(7.dp)) {
                    AgentBadgeIcon(agentKind = "codex", size = 18.dp)
                    Text("CODEX", fontSize = 11.5.sp, fontWeight = FontWeight.Bold, color = WinmuxColors.TextPrimary)
                    TierPill(if (hasQuota) "实时配额" else "本地估算", CodexEmerald)
                }
                Text(
                    formatAgo(if (usage.rateLimitsUpdatedAt > 0) usage.rateLimitsUpdatedAt else usage.updatedAt),
                    fontSize = 10.sp,
                    fontFamily = FontFamily.Monospace,
                    color = WinmuxColors.TextSecondary,
                )
            }
            usage.secondaryLimit?.let { wk ->
                InlineBarRow("周配额", (wk.usedPercent / 100.0).toFloat(), "${wk.usedPercent.roundToInt()}%", formatResetCountdown(wk.resetsAtMs), CodexSky)
            }
            usage.primaryLimit?.let { h5 ->
                InlineBarRow("5h 窗口", (h5.usedPercent / 100.0).toFloat(), "${h5.usedPercent.roundToInt()}%", formatResetCountdown(h5.resetsAtMs), CodexEmerald)
            }
            if (!hasQuota) {
                InlineBarRow("缓存命中率", usage.cacheHitPercent / 100f, "${usage.cacheHitPercent}%", "", CodexEmerald)
            }
            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("估算周费用", fontSize = 11.5.sp, color = WinmuxColors.TextSecondary)
                Text("${formatUsd(usage.estimatedCostWeekUsd)} · ${formatTokens(usage.week.totalTokens)}", fontFamily = FontFamily.Monospace, fontSize = 11.5.sp, color = WinmuxColors.TextPrimary)
            }
        }
    }
}

@Composable
private fun AgyProviderCard(usage: AgentUsageInfo) {
    Card(
        colors = CardDefaults.cardColors(containerColor = BentoCardBg),
        border = BorderStroke(1.dp, BentoCardBorder),
        shape = RoundedCornerShape(14.dp),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Column(modifier = Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Row(modifier = Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(7.dp)) {
                    AgentBadgeIcon(agentKind = "agy", size = 18.dp)
                    Text("ANTIGRAVITY", fontSize = 11.5.sp, fontWeight = FontWeight.Bold, color = WinmuxColors.TextPrimary)
                    TierPill("本地日志", AgyIndigo)
                }
                Text(formatAgo(usage.updatedAt), fontSize = 10.sp, fontFamily = FontFamily.Monospace, color = WinmuxColors.TextSecondary)
            }
            InlineBarRow("缓存命中率", usage.cacheHitPercent / 100f, "${usage.cacheHitPercent}%", "", AgyIndigo)
            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("7日活跃", fontSize = 11.5.sp, color = WinmuxColors.TextSecondary)
                Text("${max(usage.turns7d, usage.week.turnsOrSessions)} 轮 · ${usage.sessions7d} 会话", fontFamily = FontFamily.Monospace, fontSize = 11.5.sp, color = WinmuxColors.TextPrimary)
            }
            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("24h / 7d", fontSize = 11.sp, color = WinmuxColors.TextSecondary)
                Text("${formatTokens(usage.last24h.totalTokens)} / ${formatTokens(usage.week.totalTokens)}", fontFamily = FontFamily.Monospace, fontSize = 11.sp, color = WinmuxColors.TextSecondary)
            }
        }
    }
}

@Composable
private fun TierPill(text: String, color: Color) {
    Box(
        modifier = Modifier
            .clip(RoundedCornerShape(4.dp))
            .background(color.copy(alpha = 0.16f))
            .padding(horizontal = 5.dp, vertical = 1.5.dp),
    ) {
        Text(text, fontFamily = FontFamily.Monospace, fontSize = 9.5.sp, fontWeight = FontWeight.SemiBold, color = color)
    }
}

@Composable
private fun InlineBarRow(label: String, fraction: Float, valueText: String, trailingDim: String, barColor: Color) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        Text(label, fontSize = 11.5.sp, color = WinmuxColors.TextSecondary)
        Box(modifier = Modifier.weight(1f).height(5.dp).clip(RoundedCornerShape(3.dp)).background(BentoTrackBg)) {
            Box(modifier = Modifier.fillMaxWidth(fraction.coerceIn(0f, 1f)).fillMaxHeight().clip(RoundedCornerShape(3.dp)).background(barColor))
        }
        Text(valueText, fontFamily = FontFamily.Monospace, fontSize = 11.5.sp, fontWeight = FontWeight.SemiBold, color = WinmuxColors.TextPrimary)
        if (trailingDim.isNotBlank()) {
            Text(trailingDim, fontFamily = FontFamily.Monospace, fontSize = 10.sp, color = WinmuxColors.TextSecondary)
        }
    }
}

@Composable
private fun HostRuntimeCard(systemStatus: SystemStatusInfo) {
    Card(
        colors = CardDefaults.cardColors(containerColor = WinmuxColors.Surface),
        border = BorderStroke(1.dp, WinmuxColors.Border),
        shape = RoundedCornerShape(12.dp),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Column(modifier = Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("电脑运行状态", fontWeight = FontWeight.SemiBold, color = WinmuxColors.TextPrimary, fontSize = 14.sp)
                Text(
                    if (systemStatus.winmuxConnected) "Winmux 在线" else "Winmux 未连接",
                    color = if (systemStatus.winmuxConnected) WinmuxColors.Running else WinmuxColors.Danger,
                    fontSize = 12.sp,
                    fontWeight = FontWeight.SemiBold,
                )
            }

            Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                    Text("CPU (${systemStatus.cpuCores} 线程)", fontSize = 12.sp, color = WinmuxColors.TextSecondary)
                    Text("${"%.1f".format(systemStatus.cpuPercent)}%", fontSize = 12.sp, fontFamily = FontFamily.Monospace, color = WinmuxColors.TextPrimary)
                }
                LinearProgressIndicator(
                    progress = { (systemStatus.cpuPercent / 100.0).toFloat().coerceIn(0f, 1f) },
                    modifier = Modifier.fillMaxWidth().height(6.dp),
                    color = if (systemStatus.cpuPercent > 80) WinmuxColors.Danger else WinmuxColors.Accent,
                    trackColor = WinmuxColors.Bg,
                )
            }

            val usedGb = systemStatus.memoryUsedMb / 1024.0
            val totalGb = systemStatus.memoryTotalMb / 1024.0
            Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                    Text("内存", fontSize = 12.sp, color = WinmuxColors.TextSecondary)
                    Text(
                        "${"%.1f".format(usedGb)} / ${"%.1f".format(totalGb)} GB (${"%.0f".format(systemStatus.memoryPercent)}%)",
                        fontSize = 12.sp,
                        fontFamily = FontFamily.Monospace,
                        color = WinmuxColors.TextPrimary,
                    )
                }
                LinearProgressIndicator(
                    progress = { (systemStatus.memoryPercent / 100.0).toFloat().coerceIn(0f, 1f) },
                    modifier = Modifier.fillMaxWidth().height(6.dp),
                    color = if (systemStatus.memoryPercent > 85) WinmuxColors.Attention else WinmuxColors.Running,
                    trackColor = WinmuxColors.Bg,
                )
            }

            HorizontalDivider(color = WinmuxColors.Border, thickness = 0.5.dp)

            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                StatPill("运行中", "${systemStatus.workingPanes}", WinmuxColors.Running)
                StatPill("待处理", "${systemStatus.waitingPanes}", WinmuxColors.Attention)
                StatPill("空闲", "${systemStatus.idlePanes}", WinmuxColors.TextSecondary)
                StatPill("总终端", "${systemStatus.totalPanes}", WinmuxColors.TextPrimary)
            }
        }
    }
}

@Composable
private fun StatPill(label: String, value: String, color: Color) {
    Column(horizontalAlignment = Alignment.CenterHorizontally) {
        Text(value, fontFamily = FontFamily.Monospace, fontWeight = FontWeight.Bold, fontSize = 16.sp, color = color)
        Text(label, fontSize = 11.sp, color = WinmuxColors.TextSecondary)
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun ModelSwitcherCard(
    title: String,
    config: AgentModelConfig,
    onApply: (model: String, reasoningEffort: String?) -> Unit,
) {
    var selectedModel by remember(config.currentModel) { mutableStateOf(config.currentModel) }
    var customModel by remember(config.currentModel) { mutableStateOf(config.currentModel) }
    var selectedEffort by remember(config.reasoningEffort) { mutableStateOf(config.reasoningEffort) }

    Card(
        colors = CardDefaults.cardColors(containerColor = WinmuxColors.Surface),
        border = BorderStroke(1.dp, WinmuxColors.Border),
        shape = RoundedCornerShape(12.dp),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Column(modifier = Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                AgentBadgeIcon(agentKind = config.agent, size = 20.dp)
                Text(title, fontWeight = FontWeight.SemiBold, fontSize = 14.sp, color = WinmuxColors.TextPrimary)
            }

            if (config.availableModels.isNotEmpty()) {
                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    config.availableModels.forEach { m ->
                        FilterChip(
                            selected = selectedModel == m,
                            onClick = {
                                selectedModel = m
                                customModel = m
                            },
                            label = { Text(m, fontSize = 11.5.sp, fontFamily = FontFamily.Monospace) },
                        )
                    }
                }
            }

            if (config.availableReasoningEfforts.isNotEmpty()) {
                Text("推理强度", fontSize = 11.sp, color = WinmuxColors.TextSecondary)
                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    config.availableReasoningEfforts.forEach { effort ->
                        FilterChip(
                            selected = selectedEffort == effort,
                            onClick = { selectedEffort = effort },
                            label = { Text(effort, fontSize = 11.sp) },
                        )
                    }
                }
            }

            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                modifier = Modifier.fillMaxWidth(),
            ) {
                OutlinedTextField(
                    value = customModel,
                    onValueChange = {
                        customModel = it
                        selectedModel = it
                    },
                    label = { Text("自定义模型名", fontSize = 11.sp) },
                    singleLine = true,
                    modifier = Modifier.weight(1f),
                )
                Button(
                    enabled = customModel.isNotBlank(),
                    onClick = { onApply(customModel.trim(), selectedEffort.takeIf(String::isNotBlank)) },
                ) {
                    Text("应用")
                }
            }
        }
    }
}

private fun formatTokens(count: Long): String = when {
    count >= 1_000_000_000L -> "${"%.2f".format(count / 1_000_000_000.0).removeSuffix(".00")}B"
    count >= 1_000_000L -> "${"%.1f".format(count / 1_000_000.0)}M"
    count >= 1_000L -> "${"%.1f".format(count / 1_000.0)}K"
    else -> "$count"
}

private fun formatUsd(usd: Double): String = "$${"%.2f".format(usd.coerceAtLeast(0.0))}"

private fun formatAgo(tsMs: Long): String {
    if (tsMs <= 0L) return "--"
    val mins = ((System.currentTimeMillis() - tsMs) / 60_000L).coerceAtLeast(0L)
    return when {
        mins < 1L -> "刚刚"
        mins < 60L -> "${mins}m前"
        mins < 2880L -> "${mins / 60L}h前"
        else -> "${mins / 1440L}d前"
    }
}

private fun formatResetCountdown(resetsAtMs: Long): String {
    if (resetsAtMs <= 0L) return ""
    val remMin = ((resetsAtMs - System.currentTimeMillis()) / 60_000L).coerceAtLeast(0L)
    if (remMin <= 0L) return "<1m"
    val days = remMin / 1440L
    val hours = (remMin % 1440L) / 60L
    val mins = remMin % 60L
    return when {
        days > 0L -> "${days}d ${hours}h"
        hours > 0L -> "${hours}h ${mins}m"
        else -> "${mins}m"
    }
}

private fun formatDuration(totalSec: Long): String {
    if (totalSec <= 0L) return "0s"
    val h = totalSec / 3600
    val m = (totalSec % 3600) / 60
    val s = totalSec % 60
    return when {
        h > 0 -> "${h}h ${m}m"
        m > 0 -> "${m}m ${s}s"
        else -> "${s}s"
    }
}
