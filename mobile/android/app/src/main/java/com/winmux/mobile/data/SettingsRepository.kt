package com.winmux.mobile.data

import android.content.Context
import android.os.Build
import android.provider.Settings
import com.winmux.mobile.model.BridgeConfig
import java.net.URI
import java.net.URLDecoder
import java.nio.charset.StandardCharsets
import java.util.UUID

data class ParsedPairUri(
    val lanUrl: String,
    val remoteUrl: String,
    val code: String,
    val hostname: String,
    val certFingerprint: String,
)

class SettingsRepository(context: Context) {
    private val appContext = context.applicationContext
    private val prefs = appContext.getSharedPreferences("winmux_bridge_prefs", Context.MODE_PRIVATE)

    fun getOrCreateClientKey(): String {
        val androidId = runCatching {
            Settings.Secure.getString(appContext.contentResolver, Settings.Secure.ANDROID_ID)
        }.getOrNull()?.trim().orEmpty()
        if (androidId.isNotBlank() && androidId != "9774d56d682e549c") {
            return "android-$androidId"
        }
        val existing = prefs.getString("client_key", "")?.trim().orEmpty()
        if (existing.isNotBlank()) return existing
        val generated = "android-${UUID.randomUUID()}"
        prefs.edit().putString("client_key", generated).apply()
        return generated
    }

    fun loadConfig(): BridgeConfig {
        return BridgeConfig(
            lanUrl = prefs.getString("lan_url", "") ?: "",
            remoteUrl = prefs.getString("remote_url", "") ?: "",
            token = prefs.getString("token", "") ?: "",
            certFingerprint = prefs.getString("cert_fingerprint", "") ?: "",
            hostname = prefs.getString("hostname", "") ?: "",
            deviceName = prefs.getString("device_name", Build.MODEL ?: "Android") ?: "Android",
        )
    }

    fun saveConfig(config: BridgeConfig) {
        prefs.edit()
            .putString("lan_url", config.lanUrl.trim().trimEnd('/'))
            .putString("remote_url", config.remoteUrl.trim().trimEnd('/'))
            .putString("token", config.token.trim())
            .putString("cert_fingerprint", config.certFingerprint.trim().lowercase().replace(":", ""))
            .putString("hostname", config.hostname.trim())
            .putString("device_name", config.deviceName.trim())
            .apply()
    }

    fun clearPairing() {
        prefs.edit().remove("token").remove("cert_fingerprint").apply()
    }

    companion object {
        /**
         * 解析 dubhe://pair 或 winmux://pair 配对深链。
         * 使用标准 JVM 的 URI 与 URLDecoder 而非 android.net.Uri，既保持 Android 运行时行为一致，
         * 又允许在纯 JVM 单元测试中直接验证配对协议解析。
         */
        fun parsePairUri(raw: String): ParsedPairUri? {
            val trimmed = raw.trim()
            if (!trimmed.startsWith("winmux://pair", ignoreCase = true) &&
                !trimmed.startsWith("dubhe://pair", ignoreCase = true)
            ) {
                return null
            }
            val uri = runCatching { URI(trimmed) }.getOrNull() ?: return null
            val params = parseQueryParams(uri.rawQuery)
            return ParsedPairUri(
                lanUrl = params["lan"].orEmpty().trim(),
                remoteUrl = params["remote"].orEmpty().trim(),
                code = params["code"].orEmpty().trim(),
                hostname = params["host"].orEmpty().trim(),
                certFingerprint = params["fp"].orEmpty().trim().lowercase().replace(":", ""),
            )
        }

        private fun parseQueryParams(rawQuery: String?): Map<String, String> {
            if (rawQuery.isNullOrEmpty()) return emptyMap()
            val result = linkedMapOf<String, String>()
            for (segment in rawQuery.split('&')) {
                if (segment.isEmpty()) continue
                val eqIndex = segment.indexOf('=')
                val rawKey = if (eqIndex >= 0) segment.substring(0, eqIndex) else segment
                val rawVal = if (eqIndex >= 0) segment.substring(eqIndex + 1) else ""
                val key = decodeQueryComponent(rawKey)
                if (key.isNotEmpty() && !result.containsKey(key)) {
                    result[key] = decodeQueryComponent(rawVal)
                }
            }
            return result
        }

        private fun decodeQueryComponent(value: String): String {
            return runCatching {
                URLDecoder.decode(value, StandardCharsets.UTF_8.name())
            }.getOrDefault(value)
        }
    }
}
