#include "pch.h"
#include "fzf.h"

#include <array>
#include <mutex>
#include <unordered_map>

#undef CharLower
#undef CharUpper

using namespace fzf::matcher;

constexpr int16_t ScoreMatch = 16;
constexpr int16_t ScoreGapStart = -3;
constexpr int16_t ScoreGapExtension = -1;
constexpr int16_t BoundaryBonus = ScoreMatch / 2;
constexpr int16_t NonWordBonus = ScoreMatch / 2;
constexpr int16_t CamelCaseBonus = BoundaryBonus + ScoreGapExtension;
constexpr int16_t BonusConsecutive = -(ScoreGapStart + ScoreGapExtension);
constexpr int16_t BonusFirstCharMultiplier = 2;
constexpr size_t npos = std::numeric_limits<size_t>::max();

enum class CharClass : uint8_t
{
    NonWord = 0,
    CharLower = 1,
    CharUpper = 2,
    Digit = 3,
};

static std::vector<UChar32> utf16ToUtf32(std::wstring_view text)
{
    const UChar* data = reinterpret_cast<const UChar*>(text.data());
    int32_t dataLen = static_cast<int32_t>(text.size());
    int32_t cpCount = u_countChar32(data, dataLen);

    std::vector<UChar32> out(cpCount);

    UErrorCode status = U_ZERO_ERROR;
    u_strToUTF32(out.data(), static_cast<int32_t>(out.size()), nullptr, data, dataLen, &status);
    THROW_HR_IF(E_UNEXPECTED, status > U_ZERO_ERROR);

    return out;
}

static void foldStringUtf32(std::vector<UChar32>& str)
{
    for (auto& cp : str)
    {
        cp = u_foldCase(cp, U_FOLD_CASE_DEFAULT);
    }
}

static size_t trySkip(const std::vector<UChar32>& input, const UChar32 searchChar, size_t startIndex)
{
    for (size_t i = startIndex; i < input.size(); ++i)
    {
        if (input[i] == searchChar)
        {
            return i;
        }
    }
    return npos;
}

// Unlike the equivalent in fzf, this one does more than Unicode.
static size_t asciiFuzzyIndex(const std::vector<UChar32>& input, const std::vector<UChar32>& pattern)
{
    size_t idx = 0;
    size_t firstIdx = 0;
    for (size_t pi = 0; pi < pattern.size(); ++pi)
    {
        idx = trySkip(input, pattern[pi], idx);
        if (idx == npos)
        {
            return npos;
        }

        if (pi == 0 && idx > 0)
        {
            firstIdx = idx - 1;
        }

        idx++;
    }
    return firstIdx;
}

static int16_t calculateBonus(CharClass prevClass, CharClass currentClass)
{
    if (prevClass == CharClass::NonWord && currentClass != CharClass::NonWord)
    {
        return BoundaryBonus;
    }
    if ((prevClass == CharClass::CharLower && currentClass == CharClass::CharUpper) ||
        (prevClass != CharClass::Digit && currentClass == CharClass::Digit))
    {
        return CamelCaseBonus;
    }
    if (currentClass == CharClass::NonWord)
    {
        return NonWordBonus;
    }
    return 0;
}

static constexpr auto s_charClassLut = []() {
    std::array<CharClass, U_CHAR_CATEGORY_COUNT> lut{};
    lut.fill(CharClass::NonWord);
    lut[U_UPPERCASE_LETTER] = CharClass::CharUpper;
    lut[U_LOWERCASE_LETTER] = CharClass::CharLower;
    lut[U_MODIFIER_LETTER] = CharClass::CharLower;
    lut[U_OTHER_LETTER] = CharClass::CharLower;
    lut[U_DECIMAL_DIGIT_NUMBER] = CharClass::Digit;
    return lut;
}();

static CharClass classOf(UChar32 ch)
{
    return s_charClassLut[u_charType(ch)];
}

struct PinyinSyllable
{
    std::array<char, 7> Chars{};
    uint8_t Length{ 0 };

    std::string_view View() const noexcept
    {
        return { Chars.data(), Length };
    }
};

struct PinyinReadings
{
    static constexpr size_t MaxCount = 4;
    std::array<PinyinSyllable, MaxCount> Items{};
    uint8_t Count{ 0 };

    void Add(const std::string_view syllable) noexcept
    {
        if (syllable.empty() || syllable.size() > PinyinSyllable{}.Chars.size() || Count >= MaxCount)
        {
            return;
        }
        for (uint8_t i = 0; i < Count; ++i)
        {
            if (Items[i].View() == syllable)
            {
                return;
            }
        }
        auto& dst = Items[Count++];
        dst.Length = static_cast<uint8_t>(syllable.size());
        std::copy(syllable.begin(), syllable.end(), dst.Chars.begin());
    }
};

static constexpr bool isHanCodePoint(const UChar32 cp) noexcept
{
    return (cp >= 0x4E00 && cp <= 0x9FFF) ||
           (cp >= 0x3400 && cp <= 0x4DBF) ||
           (cp >= 0xF900 && cp <= 0xFAFF) ||
           (cp >= 0x20000 && cp <= 0x2EBEF) ||
           cp == 0x3007;
}

static constexpr bool isAsciiLower(const UChar32 cp) noexcept
{
    return cp >= 'a' && cp <= 'z';
}

static bool termContainsAsciiLetter(const std::vector<UChar32>& term) noexcept
{
    for (const auto cp : term)
    {
        if (isAsciiLower(cp))
        {
            return true;
        }
    }
    return false;
}

static void addPolyphoneReadings(const UChar32 cp, PinyinReadings& readings) noexcept
{
    switch (cp)
    {
    case 0x3007: readings.Add("ling"); break; // 〇
    case 0x91CD: readings.Add("chong"); readings.Add("zhong"); break; // 重 (重命名/重启)
    case 0x8C03: case 0x8ABF: readings.Add("tiao"); readings.Add("diao"); break; // 调/調 (调整/调试)
    case 0x884C: readings.Add("hang"); readings.Add("xing"); break; // 行 (命令行/运行)
    case 0x957F: case 0x9577: readings.Add("chang"); readings.Add("zhang"); break; // 长/長
    case 0x5F39: case 0x5F48: readings.Add("tan"); readings.Add("dan"); break; // 弹/彈 (弹窗)
    case 0x6A21: readings.Add("mu"); readings.Add("mo"); break; // 模
    case 0x85CF: readings.Add("cang"); readings.Add("zang"); break; // 藏 (隐藏/收藏)
    case 0x4F1A: case 0x6703: readings.Add("hui"); readings.Add("kuai"); break; // 会/會
    case 0x4E50: case 0x6A02: readings.Add("le"); readings.Add("yue"); break; // 乐/樂
    case 0x89E3: readings.Add("jie"); readings.Add("xie"); break; // 解
    case 0x5355: case 0x55AE: readings.Add("dan"); readings.Add("shan"); break; // 单/單
    case 0x53C2: case 0x53C3: readings.Add("can"); readings.Add("shen"); break; // 参/參
    case 0x5DEE: readings.Add("cha"); readings.Add("chai"); break; // 差
    case 0x6821: readings.Add("xiao"); readings.Add("jiao"); break; // 校 (校验)
    case 0x7387: readings.Add("lv"); readings.Add("lu"); readings.Add("shuai"); break; // 率
    case 0x89D2: readings.Add("jiao"); readings.Add("jue"); break; // 角
    case 0x5361: readings.Add("ka"); readings.Add("qia"); break; // 卡 (选项卡)
    case 0x7ED9: case 0x7D66: readings.Add("gei"); readings.Add("ji"); break; // 给/給
    case 0x90FD: readings.Add("dou"); readings.Add("du"); break; // 都
    case 0x5730: readings.Add("di"); readings.Add("de"); break; // 地
    case 0x5F97: readings.Add("de"); readings.Add("dei"); break; // 得
    case 0x4E86: readings.Add("le"); readings.Add("liao"); break; // 了
    case 0x7684: readings.Add("de"); readings.Add("di"); break; // 的
    case 0x6CA1: case 0x6C92: readings.Add("mei"); readings.Add("mo"); break; // 没/沒
    case 0x8BFB: case 0x8B80: readings.Add("du"); readings.Add("dou"); break; // 读/讀
    case 0x548C: readings.Add("he"); readings.Add("huo"); break; // 和
    case 0x7701: readings.Add("sheng"); readings.Add("xing"); break; // 省
    case 0x79D8: readings.Add("mi"); readings.Add("bi"); break; // 秘
    case 0x4FBF: readings.Add("bian"); readings.Add("pian"); break; // 便
    case 0x89C9: case 0x89BA: readings.Add("jue"); readings.Add("jiao"); break; // 觉/覺
    case 0x7740: case 0x8457: readings.Add("zhe"); readings.Add("zhao"); readings.Add("zhuo"); break; // 着/著
    case 0x7CFB: readings.Add("xi"); readings.Add("ji"); break; // 系
    case 0x4F20: case 0x50B3: readings.Add("chuan"); readings.Add("zhuan"); break; // 传/傳
    case 0x6570: case 0x6578: readings.Add("shu"); readings.Add("shuo"); break; // 数/數
    case 0x8FD8: case 0x9084: readings.Add("hai"); readings.Add("huan"); break; // 还/還 (还原)
    case 0x843D: readings.Add("luo"); readings.Add("la"); break; // 落
    case 0x964D: readings.Add("jiang"); readings.Add("xiang"); break; // 降
    case 0x5BBF: readings.Add("su"); readings.Add("xiu"); break; // 宿
    case 0x671D: readings.Add("chao"); readings.Add("zhao"); break; // 朝
    case 0x67E5: readings.Add("cha"); readings.Add("zha"); break; // 查
    case 0x62E9: case 0x64C7: readings.Add("ze"); readings.Add("zhai"); break; // 择/擇
    case 0x6298: readings.Add("zhe"); readings.Add("she"); break; // 折 (折叠)
    case 0x8BF4: case 0x8AAA: readings.Add("shuo"); readings.Add("shui"); break; // 说/說
    case 0x63D0: readings.Add("ti"); readings.Add("di"); break; // 提
    case 0x8584: readings.Add("bo"); readings.Add("bao"); break; // 薄
    case 0x9732: readings.Add("lu"); readings.Add("lou"); break; // 露
    case 0x8840: readings.Add("xue"); readings.Add("xie"); break; // 血
    case 0x58F3: case 0x6BBC: readings.Add("ke"); readings.Add("qiao"); break; // 壳/殼
    case 0x7F29: case 0x7E2E: readings.Add("suo"); break; // 缩/縮
    case 0x533A: case 0x5340: readings.Add("qu"); break; // 区/區
    case 0x5C4F: readings.Add("ping"); break; // 屏
    default: break;
    }
}

static PinyinReadings lookupPinyinReadings(const UChar32 cp)
{
    struct PinyinCache
    {
        std::mutex Mutex;
        std::unordered_map<UChar32, PinyinReadings> Entries;
        UTransliterator* Transliterator{ nullptr };
        bool Initialized{ false };

        ~PinyinCache()
        {
            if (Transliterator)
            {
                utrans_close(Transliterator);
                Transliterator = nullptr;
            }
        }

        void EnsureInitializedLocked() noexcept
        {
            if (Initialized)
            {
                return;
            }
            Initialized = true;
            static constexpr std::u16string_view transId{ u"Han-Latin; NFD" };
            UErrorCode status = U_ZERO_ERROR;
            Transliterator = utrans_openU(
                reinterpret_cast<const UChar*>(transId.data()),
                static_cast<int32_t>(transId.size()),
                UTRANS_FORWARD,
                nullptr,
                0,
                nullptr,
                &status);
            if (U_FAILURE(status))
            {
                Transliterator = nullptr;
            }
        }
    };

    static PinyinCache cache;
    std::scoped_lock lock{ cache.Mutex };
    if (const auto it = cache.Entries.find(cp); it != cache.Entries.end())
    {
        return it->second;
    }

    cache.EnsureInitializedLocked();
    PinyinReadings readings{};

    if (cache.Transliterator)
    {
        std::array<UChar, 32> buf{};
        int32_t len = 0;
        if (cp <= 0xFFFF)
        {
            buf[0] = static_cast<UChar>(cp);
            len = 1;
        }
        else
        {
            buf[0] = static_cast<UChar>(U16_LEAD(cp));
            buf[1] = static_cast<UChar>(U16_TRAIL(cp));
            len = 2;
        }

        int32_t limit = len;
        UErrorCode status = U_ZERO_ERROR;
        utrans_transUChars(cache.Transliterator, buf.data(), &len, static_cast<int32_t>(buf.size()), 0, &limit, &status);

        if (U_SUCCESS(status) && len > 0)
        {
            std::string plain;
            std::string vVariant;
            bool hasVVariant = false;
            plain.reserve(8);
            vVariant.reserve(8);

            for (int32_t i = 0; i < len; ++i)
            {
                const auto ch = static_cast<uint16_t>(buf[i]);
                // Combining diaeresis (U+0308) right after 'u' represents ü (lü/nü/lüe/nüe).
                if (ch == 0x0308 && !vVariant.empty() && vVariant.back() == 'u')
                {
                    vVariant.back() = 'v';
                    hasVVariant = true;
                    continue;
                }
                if (ch >= 0x0300 && ch <= 0x036F)
                {
                    continue;
                }
                const auto folded = u_foldCase(static_cast<UChar32>(ch), U_FOLD_CASE_DEFAULT);
                if (isAsciiLower(folded))
                {
                    const auto c = static_cast<char>(folded);
                    plain.push_back(c);
                    vVariant.push_back(c);
                }
            }

            if (!plain.empty())
            {
                readings.Add(plain);
                if (hasVVariant)
                {
                    readings.Add(vVariant);
                }
            }
        }
    }

    addPolyphoneReadings(cp, readings);
    cache.Entries.emplace(cp, readings);
    return readings;
}

static int32_t pinyinMatchTerm(const std::vector<UChar32>& text,
                               const std::vector<UChar32>& foldedText,
                               const std::vector<UChar32>& pattern,
                               std::vector<size_t>* pos)
{
    constexpr size_t MaxPatternLen = 64;
    constexpr size_t MaxTextLen = 2048;
    constexpr int32_t NegInf = -1'000'000;
    constexpr int32_t FullSyllableBonus = 2;

    const auto n = text.size();
    const auto m = pattern.size();
    if (n == 0 || m == 0 || m > MaxPatternLen || n > MaxTextLen || !termContainsAsciiLetter(pattern))
    {
        return 0;
    }

    const auto stride = m + 1;
    std::vector<int32_t> dp(n * stride, NegInf);
    std::vector<int32_t> parentPos(n * stride, -1);
    std::vector<uint8_t> parentJ(n * stride, 0);

    std::array<int32_t, MaxPatternLen + 1> bestGapScore{};
    std::array<int32_t, MaxPatternLen + 1> bestGapPos{};
    bestGapScore.fill(NegInf);
    bestGapPos.fill(-1);

    int32_t bestEndScore = 0;
    int32_t bestEndPos = -1;

    for (size_t i = 0; i < n; ++i)
    {
        if (i >= 2)
        {
            const auto prevGapRow = (i - 2) * stride;
            for (size_t j = 1; j < m; ++j)
            {
                if (bestGapScore[j] > NegInf)
                {
                    bestGapScore[j] += ScoreGapExtension;
                }
                if (dp[prevGapRow + j] > NegInf)
                {
                    const auto candidate = dp[prevGapRow + j] + ScoreGapStart;
                    if (candidate > bestGapScore[j])
                    {
                        bestGapScore[j] = candidate;
                        bestGapPos[j] = static_cast<int32_t>(i - 2);
                    }
                }
            }
        }

        const auto curCp = text[i];
        const auto curIsHan = isHanCodePoint(curCp);
        int32_t baseBonus = 0;
        if (i == 0)
        {
            baseBonus = BoundaryBonus;
        }
        else
        {
            const auto prevCp = text[i - 1];
            const auto prevClass = classOf(prevCp);
            if (prevClass == CharClass::NonWord)
            {
                baseBonus = BoundaryBonus;
            }
            else if (curIsHan)
            {
                baseBonus = isHanCodePoint(prevCp) ? (BoundaryBonus / 2) : BoundaryBonus;
            }
            else if (isHanCodePoint(prevCp))
            {
                baseBonus = BoundaryBonus;
            }
            else
            {
                baseBonus = calculateBonus(prevClass, classOf(curCp));
            }
        }

        const auto curRow = i * stride;
        const auto prevRow = i > 0 ? (i - 1) * stride : 0;

        const auto relax = [&](const size_t j, const size_t k, const int32_t extraBonus) {
            const auto nextJ = j + k;
            const auto stepBase = static_cast<int32_t>(ScoreMatch) * static_cast<int32_t>(k) + extraBonus;
            int32_t candidate = NegInf;
            int32_t fromPos = -1;

            if (j == 0)
            {
                candidate = stepBase + baseBonus * BonusFirstCharMultiplier;
                fromPos = -1;
            }
            else
            {
                const auto consecScore = (i > 0) ? dp[prevRow + j] : NegInf;
                if (consecScore > NegInf)
                {
                    const auto consecBonus = std::max<int32_t>(baseBonus, BonusConsecutive) +
                                             static_cast<int32_t>(BonusConsecutive) * static_cast<int32_t>(k - 1);
                    candidate = consecScore + stepBase + consecBonus;
                    fromPos = static_cast<int32_t>(i - 1);
                }
                if (bestGapScore[j] > NegInf)
                {
                    const auto gapCandidate = bestGapScore[j] + stepBase + baseBonus;
                    if (gapCandidate > candidate)
                    {
                        candidate = gapCandidate;
                        fromPos = bestGapPos[j];
                    }
                }
            }

            if (candidate > dp[curRow + nextJ])
            {
                dp[curRow + nextJ] = candidate;
                parentPos[curRow + nextJ] = fromPos;
                parentJ[curRow + nextJ] = static_cast<uint8_t>(j);
                if (nextJ == m && candidate > bestEndScore)
                {
                    bestEndScore = candidate;
                    bestEndPos = static_cast<int32_t>(i);
                }
            }
        };

        PinyinReadings readings{};
        if (curIsHan)
        {
            readings = lookupPinyinReadings(curCp);
        }

        for (size_t j = 0; j < m; ++j)
        {
            if (j > 0 && ((i == 0 || dp[prevRow + j] <= NegInf) && bestGapScore[j] <= NegInf))
            {
                continue;
            }

            if (curIsHan)
            {
                if (foldedText[i] == pattern[j])
                {
                    relax(j, 1, FullSyllableBonus);
                }

                if (readings.Count > 0 && isAsciiLower(pattern[j]))
                {
                    std::array<bool, 8> triedK{};
                    for (uint8_t rIdx = 0; rIdx < readings.Count; ++rIdx)
                    {
                        const auto syllable = readings.Items[rIdx].View();
                        if (syllable.empty() || static_cast<UChar32>(syllable[0]) != pattern[j])
                        {
                            continue;
                        }

                        const auto maxK = std::min(syllable.size(), m - j);
                        size_t matchedLen = 1;
                        while (matchedLen < maxK && static_cast<UChar32>(syllable[matchedLen]) == pattern[j + matchedLen])
                        {
                            ++matchedLen;
                        }

                        auto tryLen = [&](const size_t k, const bool isFull) {
                            if (k == 0 || k >= triedK.size())
                            {
                                return;
                            }
                            if (triedK[k] && !isFull)
                            {
                                return;
                            }
                            triedK[k] = true;
                            relax(j, k, isFull ? FullSyllableBonus : 0);
                        };

                        // Initial (1st letter)
                        tryLen(1, syllable.size() == 1);

                        // Digraph initial (zh / ch / sh)
                        if (matchedLen >= 2 && syllable.size() >= 2 && syllable[1] == 'h' &&
                            (syllable[0] == 'z' || syllable[0] == 'c' || syllable[0] == 's'))
                        {
                            tryLen(2, syllable.size() == 2);
                        }

                        // Full syllable
                        if (matchedLen == syllable.size())
                        {
                            tryLen(matchedLen, true);
                        }
                        // Partial prefix allowed on the final character of the query (mid-typing e.g. "mul" -> "目录")
                        else if (j + matchedLen == m)
                        {
                            tryLen(matchedLen, false);
                        }
                    }
                }
            }
            else if (foldedText[i] == pattern[j])
            {
                relax(j, 1, 0);
            }
        }
    }

    if (bestEndScore <= 0 || bestEndPos < 0)
    {
        return 0;
    }

    std::vector<size_t> traced;
    bool usedPinyin = false;
    auto curI = bestEndPos;
    auto curJ = m;
    while (curI >= 0 && curJ > 0)
    {
        const auto prevJ = static_cast<size_t>(parentJ[static_cast<size_t>(curI) * stride + curJ]);
        const auto prevI = parentPos[static_cast<size_t>(curI) * stride + curJ];
        if (isHanCodePoint(text[static_cast<size_t>(curI)]) &&
            (curJ - prevJ > 1 || foldedText[static_cast<size_t>(curI)] != pattern[prevJ]))
        {
            usedPinyin = true;
        }
        traced.push_back(static_cast<size_t>(curI));
        curI = prevI;
        curJ = prevJ;
    }

    if (!usedPinyin)
    {
        return 0;
    }

    if (pos)
    {
        pos->insert(pos->end(), traced.begin(), traced.end());
    }
    return bestEndScore;
}

static int32_t fzfFuzzyMatchV2(const std::vector<UChar32>& text, const std::vector<UChar32>& pattern, std::vector<size_t>* pos)
{
    if (pattern.size() == 0)
    {
        return 0;
    }

    auto foldedText = text;
    foldStringUtf32(foldedText);

    size_t firstIndexOf = asciiFuzzyIndex(foldedText, pattern);
    if (firstIndexOf == npos)
    {
        return 0;
    }

    auto initialScores = std::vector<int16_t>(text.size());
    auto consecutiveScores = std::vector<int16_t>(text.size());
    auto firstOccurrenceOfEachChar = std::vector<size_t>(pattern.size());
    auto bonusesSpan = std::vector<int16_t>(text.size());

    int16_t maxScore = 0;
    size_t maxScorePos = 0;
    size_t patternIndex = 0;
    size_t lastIndex = 0;
    UChar32 firstPatternChar = pattern[0];
    UChar32 currentPatternChar = pattern[0];
    int16_t previousInitialScore = 0;
    CharClass previousClass = CharClass::NonWord;
    bool inGap = false;

    std::span<const UChar32> lowerText(foldedText);
    auto lowerTextSlice = lowerText.subspan(firstIndexOf);
    auto initialScoresSlice = std::span(initialScores).subspan(firstIndexOf);
    auto consecutiveScoresSlice = std::span(consecutiveScores).subspan(firstIndexOf);
    auto bonusesSlice = std::span(bonusesSpan).subspan(firstIndexOf, text.size() - firstIndexOf);

    for (size_t i = 0; i < lowerTextSlice.size(); i++)
    {
        const auto currentChar = lowerTextSlice[i];
        const auto currentClass = classOf(text[i + firstIndexOf]);
        const auto bonus = calculateBonus(previousClass, currentClass);
        bonusesSlice[i] = bonus;
        previousClass = currentClass;

        //currentPatternChar was already folded in ParsePattern
        if (currentChar == currentPatternChar)
        {
            if (patternIndex < pattern.size())
            {
                firstOccurrenceOfEachChar[patternIndex] = firstIndexOf + i;
                patternIndex++;
                if (patternIndex < pattern.size())
                {
                    currentPatternChar = pattern[patternIndex];
                }
            }
            lastIndex = firstIndexOf + i;
        }
        if (currentChar == firstPatternChar)
        {
            int16_t score = ScoreMatch + bonus * BonusFirstCharMultiplier;
            initialScoresSlice[i] = score;
            consecutiveScoresSlice[i] = 1;
            if (pattern.size() == 1 && (score > maxScore))
            {
                maxScore = score;
                maxScorePos = firstIndexOf + i;
                if (bonus == BoundaryBonus)
                {
                    break;
                }
            }
            inGap = false;
        }
        else
        {
            initialScoresSlice[i] = std::max<int16_t>(previousInitialScore + (inGap ? ScoreGapExtension : ScoreGapStart), 0);
            consecutiveScoresSlice[i] = 0;
            inGap = true;
        }
        previousInitialScore = initialScoresSlice[i];
    }

    if (patternIndex != pattern.size())
    {
        return 0;
    }

    if (pattern.size() == 1)
    {
        if (pos)
        {
            pos->push_back(maxScorePos);
        }
        return maxScore;
    }

    const auto firstOccurrenceOfFirstChar = firstOccurrenceOfEachChar[0];
    const auto width = lastIndex - firstOccurrenceOfFirstChar + 1;
    const auto rows = pattern.size();
    auto consecutiveCharMatrixSize = width * pattern.size();

    std::vector<int16_t> scoreMatrix(width * rows);
    std::copy_n(initialScores.begin() + firstOccurrenceOfFirstChar, width, scoreMatrix.begin());
    std::span scoreSpan(scoreMatrix);

    std::vector<int16_t> consecutiveCharMatrix(width * rows);
    std::copy_n(consecutiveScores.begin() + firstOccurrenceOfFirstChar, width, consecutiveCharMatrix.begin());
    std::span consecutiveCharMatrixSpan(consecutiveCharMatrix);

    auto patternSliceStr = std::span(pattern).subspan(1);

    for (size_t off = 0; off < pattern.size() - 1; off++)
    {
        auto patternCharOffset = firstOccurrenceOfEachChar[off + 1];
        auto sliceLen = lastIndex - patternCharOffset + 1;
        currentPatternChar = patternSliceStr[off];
        patternIndex = off + 1;
        auto row = patternIndex * width;
        inGap = false;
        std::span<const UChar32> textSlice = lowerText.subspan(patternCharOffset, sliceLen);
        std::span bonusSlice(bonusesSpan.begin() + patternCharOffset, textSlice.size());
        std::span<int16_t> consecutiveCharMatrixSlice = consecutiveCharMatrixSpan.subspan(row + patternCharOffset - firstOccurrenceOfFirstChar, textSlice.size());
        std::span<int16_t> consecutiveCharMatrixDiagonalSlice = consecutiveCharMatrixSpan.subspan(row + patternCharOffset - firstOccurrenceOfFirstChar - 1 - width, textSlice.size());
        std::span<int16_t> scoreMatrixSlice = scoreSpan.subspan(row + patternCharOffset - firstOccurrenceOfFirstChar, textSlice.size());
        std::span<int16_t> scoreMatrixDiagonalSlice = scoreSpan.subspan(row + patternCharOffset - firstOccurrenceOfFirstChar - 1 - width, textSlice.size());
        std::span<int16_t> scoreMatrixLeftSlice = scoreSpan.subspan(row + patternCharOffset - firstOccurrenceOfFirstChar - 1, textSlice.size());

        if (!scoreMatrixLeftSlice.empty())
        {
            scoreMatrixLeftSlice[0] = 0;
        }

        for (size_t j = 0; j < textSlice.size(); j++)
        {
            const auto currentChar = textSlice[j];
            const auto column = patternCharOffset + j;
            const int16_t score = inGap ? scoreMatrixLeftSlice[j] + ScoreGapExtension : scoreMatrixLeftSlice[j] + ScoreGapStart;
            int16_t diagonalScore = 0;
            int16_t consecutive = 0;
            if (currentChar == currentPatternChar)
            {
                diagonalScore = scoreMatrixDiagonalSlice[j] + ScoreMatch;
                int16_t bonus = bonusSlice[j];
                consecutive = consecutiveCharMatrixDiagonalSlice[j] + 1;
                if (bonus == BoundaryBonus)
                {
                    consecutive = 1;
                }
                else if (consecutive > 1)
                {
                    bonus = std::max({ bonus, BonusConsecutive, (bonusesSpan[column - consecutive + 1]) });
                }
                if (diagonalScore + bonus < score)
                {
                    diagonalScore += bonusSlice[j];
                    consecutive = 0;
                }
                else
                {
                    diagonalScore += bonus;
                }
            }
            consecutiveCharMatrixSlice[j] = consecutive;
            inGap = (diagonalScore < score);
            int16_t cellScore = std::max(int16_t{ 0 }, std::max(diagonalScore, score));
            if (off + 2 == pattern.size() && cellScore > maxScore)
            {
                maxScore = cellScore;
                maxScorePos = column;
            }
            scoreMatrixSlice[j] = cellScore;
        }
    }

    size_t currentColIndex = maxScorePos;
    if (pos)
    {
        patternIndex = pattern.size() - 1;
        bool preferCurrentMatch = true;
        while (true)
        {
            const auto rowStartIndex = patternIndex * width;
            const auto colOffset = currentColIndex - firstOccurrenceOfFirstChar;
            const auto cellScore = scoreMatrix[rowStartIndex + colOffset];
            int32_t diagonalCellScore = 0;
            int32_t leftCellScore = 0;

            if (patternIndex > 0 && currentColIndex >= firstOccurrenceOfEachChar[patternIndex])
            {
                diagonalCellScore = scoreMatrix[rowStartIndex - width + colOffset - 1];
            }
            if (currentColIndex > firstOccurrenceOfEachChar[patternIndex])
            {
                leftCellScore = scoreMatrix[rowStartIndex + colOffset - 1];
            }

            if (cellScore > diagonalCellScore &&
                (cellScore > leftCellScore || (cellScore == leftCellScore && preferCurrentMatch)))
            {
                pos->push_back(currentColIndex);
                if (patternIndex == 0)
                {
                    break;
                }
                patternIndex--;
            }

            currentColIndex--;
            if (rowStartIndex + colOffset >= consecutiveCharMatrixSize)
            {
                break;
            }

            preferCurrentMatch = (consecutiveCharMatrix[rowStartIndex + colOffset] > 1) ||
                                 ((rowStartIndex + width + colOffset + 1 <
                                   consecutiveCharMatrixSize) &&
                                  (consecutiveCharMatrix[rowStartIndex + width + colOffset + 1] > 0));
        }
    }
    return maxScore;
}

Pattern fzf::matcher::ParsePattern(const std::wstring_view patternStr)
{
    Pattern patObj;
    size_t pos = 0;

    while (true)
    {
        const auto beg = patternStr.find_first_not_of(L' ', pos);
        if (beg == std::wstring_view::npos)
        {
            break; // No more non-space characters
        }

        const auto end = std::min(patternStr.size(), patternStr.find_first_of(L' ', beg));
        const auto word = patternStr.substr(beg, end - beg);
        auto codePoints = utf16ToUtf32(word);
        foldStringUtf32(codePoints);
        patObj.terms.push_back(std::move(codePoints));
        pos = end;
    }

    return patObj;
}

std::optional<MatchResult> fzf::matcher::Match(std::wstring_view text, const Pattern& pattern)
{
    if (pattern.terms.empty())
    {
        return MatchResult{};
    }

    const auto textCodePoints = utf16ToUtf32(text);
    const bool textHasHan = std::ranges::any_of(textCodePoints, isHanCodePoint);
    std::vector<UChar32> foldedText;
    if (textHasHan)
    {
        foldedText = textCodePoints;
        foldStringUtf32(foldedText);
    }

    int32_t totalScore = 0;
    std::vector<size_t> allUtf32Pos;

    for (const auto& term : pattern.terms)
    {
        std::vector<size_t> termPos;
        auto score = fzfFuzzyMatchV2(textCodePoints, term, &termPos);
        if (textHasHan)
        {
            std::vector<size_t> pinyinPos;
            const auto pinyinScore = pinyinMatchTerm(textCodePoints, foldedText, term, &pinyinPos);
            if (pinyinScore > score)
            {
                score = pinyinScore;
                termPos = std::move(pinyinPos);
            }
        }
        if (score <= 0)
        {
            return std::nullopt;
        }

        totalScore += score;
        allUtf32Pos.insert(allUtf32Pos.end(), termPos.begin(), termPos.end());
    }

    std::ranges::sort(allUtf32Pos);
    allUtf32Pos.erase(std::ranges::unique(allUtf32Pos).begin(), allUtf32Pos.end());

    std::vector<TextRun> runs;
    std::size_t nextCodePointPos = 0;
    size_t utf16Offset = 0;

    bool inRun = false;
    size_t runStart = 0;

    for (size_t cpIndex = 0; cpIndex < textCodePoints.size(); cpIndex++)
    {
        const auto cp = textCodePoints[cpIndex];
        const size_t cpWidth = U16_LENGTH(cp);

        const bool isMatch = (nextCodePointPos < allUtf32Pos.size() && allUtf32Pos[nextCodePointPos] == cpIndex);
        if (isMatch)
        {
            if (!inRun)
            {
                runStart = utf16Offset;
                inRun = true;
            }
            nextCodePointPos++;
        }
        else if (inRun)
        {
            runs.push_back({ runStart, utf16Offset - 1 });
            inRun = false;
        }

        utf16Offset += cpWidth;
    }

    if (inRun)
    {
        runs.push_back({ runStart, utf16Offset - 1 });
    }

    return MatchResult{ totalScore, std::move(runs) };
}
