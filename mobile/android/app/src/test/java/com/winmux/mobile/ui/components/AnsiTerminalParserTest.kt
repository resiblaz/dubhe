package com.winmux.mobile.ui.components

import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextDecoration
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 验证 ANSI 转义序列解析、OSC 清理以及纯文本终端语法高亮。
 */
class AnsiTerminalParserTest {
    @Test
    fun handlesEmptyInput() {
        val parsed = AnsiTerminalParser.parse("")
        assertEquals("", parsed.text)
        assertTrue(parsed.spanStyles.isEmpty())
    }

    @Test
    fun parsesSgrColorsStylesAndReset() {
        val raw = "\u001B[1;3;4;31mFAIL\u001B[0m \u001B[38;2;10;20;30mRGB\u001B[39m"
        val parsed = AnsiTerminalParser.parse(raw)

        assertEquals("FAIL RGB", parsed.text)
        val failSpan = parsed.spanStyles.first { it.start == 0 && it.end == 4 }.item
        assertEquals(FontWeight.Bold, failSpan.fontWeight)
        assertEquals(FontStyle.Italic, failSpan.fontStyle)
        assertEquals(TextDecoration.Underline, failSpan.textDecoration)
        assertEquals(Color(0xFFEF4444), failSpan.color)

        val rgbSpan = parsed.spanStyles.first { it.start == 5 && it.end == 8 }.item
        assertEquals(Color(10, 20, 30), rgbSpan.color)
        assertEquals(FontWeight.Normal, rgbSpan.fontWeight)
    }

    @Test
    fun stripsOscTitleSequencesAndCarriageReturns() {
        // OSC 0 窗口标题分别测试 BEL (\u0007) 与 ST (ESC \) 两种终止符
        val raw = "\u001B]0;Dubhe Shell\u0007\u001B]9;9;F:\\codes\\dubhe\u001B\\line1\r\nline2"
        val parsed = AnsiTerminalParser.parse(raw)
        assertEquals("line1\nline2", parsed.text)
    }

    @Test
    fun highlightsPlainTerminalPromptDiffAndStatuses() {
        val raw = listOf(
            "PS F:\\codes\\dubhe> git diff",
            "@@ -1,2 +1,2 @@",
            "+added line",
            "-removed line",
            "PASS: 33 assertions",
            "error: build failed",
            "warning: deprecated option",
        ).joinToString("\n")

        val parsed = AnsiTerminalParser.parse(raw)
        assertEquals(raw, parsed.text)
        // 验证至少产生了提示符前缀、diff 增删、成功/错误/警告等多段样式
        assertTrue(parsed.spanStyles.size >= 8)
        assertTrue(parsed.spanStyles.any { it.item.color == Color(0xFF60A5FA) && it.item.fontWeight == FontWeight.SemiBold })
        assertTrue(parsed.spanStyles.any { it.item.color == Color(0xFF4ADE80) })
        assertTrue(parsed.spanStyles.any { it.item.color == Color(0xFFF87171) })
        assertTrue(parsed.spanStyles.any { it.item.color == Color(0xFFFBBF24) })
    }
}
