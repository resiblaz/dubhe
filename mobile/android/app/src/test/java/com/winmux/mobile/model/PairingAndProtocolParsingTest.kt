package com.winmux.mobile.model

import com.winmux.mobile.data.SettingsRepository
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 验证配对深链（双轨 dubhe:// 与 winmux://）以及 Bridge JSON 协议反序列化容错。
 */
class PairingAndProtocolParsingTest {
    @Test
    fun parsesDubheAndWinmuxPairUris() {
        val dubheUri = "dubhe://pair?lan=https%3A%2F%2F192.168.1.10%3A47710&remote=https%3A%2F%2Fdemo.trycloudflare.com&code=482910&host=DEV-PC&fp=AA:BB:CC:DD"
        val parsedDubhe = SettingsRepository.parsePairUri(dubheUri)
        assertNotNull(parsedDubhe)
        assertEquals("https://192.168.1.10:47710", parsedDubhe!!.lanUrl)
        assertEquals("https://demo.trycloudflare.com", parsedDubhe.remoteUrl)
        assertEquals("482910", parsedDubhe.code)
        assertEquals("DEV-PC", parsedDubhe.hostname)
        assertEquals("aabbccdd", parsedDubhe.certFingerprint)

        val winmuxUri = "winmux://pair?lan=http%3A%2F%2F10.0.0.2%3A47710&code=123456"
        val parsedWinmux = SettingsRepository.parsePairUri(winmuxUri)
        assertNotNull(parsedWinmux)
        assertEquals("http://10.0.0.2:47710", parsedWinmux!!.lanUrl)
        assertEquals("123456", parsedWinmux.code)

        assertNull(SettingsRepository.parsePairUri("https://example.com/pair?code=123456"))
        assertNull(SettingsRepository.parsePairUri(""))
    }

    @Test
    fun parsesBridgeSnapshotAndDefaultsSafely() {
        val empty = ModelParsers.parseSnapshot(null)
        assertFalse(empty.connected)
        assertTrue(empty.workspaces.isEmpty())

        val json = JSONObject(
            """
            {
              "connected": true,
              "permissions": { "sendInput": true, "readContent": true },
              "workspaces": [
                {
                  "id": "ws-1",
                  "index": 0,
                  "title": "Dubhe Core",
                  "selected": true,
                  "pinned": true,
                  "gitBranch": "develop",
                  "listeningPorts": [47710, 0, -1],
                  "panes": [
                    {
                      "id": 2,
                      "surfaceId": "sf-1",
                      "active": true,
                      "title": "claude",
                      "hasActiveChild": true,
                      "agentKind": "claude",
                      "runningSinceMs": 1733500000000
                    }
                  ]
                }
              ],
              "systemStatus": {
                "hostname": "WORKSTATION",
                "cpuPercent": 24.5,
                "memoryUsedMb": 12000,
                "memoryTotalMb": 32768
              }
            }
            """.trimIndent()
        )

        val snap = ModelParsers.parseSnapshot(json)
        assertTrue(snap.connected)
        assertTrue(snap.permissions.sendInput)
        assertEquals(1, snap.workspaces.size)
        val ws = snap.workspaces.first()
        assertEquals("Dubhe Core", ws.title)
        assertEquals(listOf(47710), ws.listeningPorts)
        assertEquals(1, ws.panes.size)
        assertEquals("working", ws.panes.first().runtimeState)
        assertEquals(1733500000000L, ws.panes.first().runningSinceMs)
        assertEquals("WORKSTATION", snap.systemStatus.hostname)
        assertEquals(1, snap.systemStatus.totalWorkspaces)
    }

    @Test
    fun parsesUsageSummaryRateLimitsAndDecisions() {
        val usageJson = JSONObject(
            """
            {
              "claude": {
                "currentModel": "claude-opus-4-6",
                "today": { "inputTokens": 1000, "outputTokens": 500, "totalTokens": 1500, "turns": 3 },
                "week": { "totalTokens": 9000, "sessions": 4 },
                "cacheHitPercent": 82,
                "rateLimits": {
                  "primary": { "usedPercent": 35.5, "windowMinutes": 300, "resetsAt": "2026-12-08T00:00:00Z" }
                }
              },
              "totals": {
                "last24hTokens": 1500,
                "weekTokens": 9000,
                "estimatedCost24hUsd": 0.42,
                "estimatedCostWeekUsd": 2.15,
                "cacheHitPercent": 82
              }
            }
            """.trimIndent()
        )
        val usage = ModelParsers.parseUsageSummary(usageJson)
        assertEquals("claude-opus-4-6", usage.claude.currentModel)
        assertEquals(1500L, usage.claude.last24h.totalTokens)
        assertEquals(82, usage.totals.cacheHitPercent)
        assertNotNull(usage.claude.primaryLimit)
        assertEquals(35.5, usage.claude.primaryLimit!!.usedPercent, 0.001)
        assertTrue(usage.claude.primaryLimit!!.resetsAtMs > 0L)

        val decisionsJson = JSONArray(
            """
            [
              {
                "id": "dec-1",
                "kind": "permissionRequest",
                "agent": "codex",
                "paneId": null,
                "toolName": "Bash",
                "toolInput": "git status",
                "options": [
                  { "id": "allow", "label": "允许", "style": "primary" }
                ]
              }
            ]
            """.trimIndent()
        )
        val decisions = ModelParsers.parseDecisions(decisionsJson)
        assertEquals(1, decisions.size)
        assertNull(decisions.first().paneId)
        assertEquals("allow", decisions.first().options.first().id)
    }
}
