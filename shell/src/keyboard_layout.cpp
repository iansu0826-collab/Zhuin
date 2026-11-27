#include "keyboard_layout.h"

namespace {

KeyDef VkKey(const wchar_t* pri, const wchar_t* sec, WORD vk, float units = 1.0f, KeyKind kind = KeyKind::Char,
             bool forceShift = false, bool forceCtrl = false, bool repeatable = false,
             std::vector<std::wstring> alts = {}) {
  KeyDef k;
  k.primary = pri;
  k.secondary = sec ? sec : L"";
  k.units = units;
  k.kind = kind;
  k.action = KeyAction::VirtualKey;
  k.vk = vk;
  k.forceShift = forceShift;
  k.forceCtrl = forceCtrl;
  k.repeatable = repeatable;
  k.alternates = std::move(alts);
  return k;
}

KeyDef UniKey(const wchar_t* pri, const wchar_t* sec, float units = 1.0f, KeyKind kind = KeyKind::Char,
              std::vector<std::wstring> alts = {}) {
  KeyDef k;
  k.primary = pri;
  k.secondary = sec ? sec : L"";
  k.units = units;
  k.kind = kind;
  k.action = KeyAction::UnicodeText;
  k.alternates = std::move(alts);
  return k;
}

KeyDef ActKey(const wchar_t* pri, const wchar_t* sec, KeyAction act, float units = 1.0f,
              KeyKind kind = KeyKind::Func) {
  KeyDef k;
  k.primary = pri;
  k.secondary = sec ? sec : L"";
  k.units = units;
  k.kind = kind;
  k.action = act;
  return k;
}

KeyRow ExpandedControlRow() {
  KeyRow r;
  // Total = 12.5u
  r.keys = {
      VkKey(L"Esc", L"", VK_ESCAPE, 1.05f, KeyKind::Func),
      VkKey(L"Tab", L"", VK_TAB, 1.05f, KeyKind::Func),
      VkKey(L"Home", L"", VK_HOME, 1.05f, KeyKind::Func),
      VkKey(L"End", L"", VK_END, 1.05f, KeyKind::Func),
      VkKey(L"PgUp", L"", VK_PRIOR, 1.05f, KeyKind::Func),
      VkKey(L"PgDn", L"", VK_NEXT, 1.05f, KeyKind::Func),
      VkKey(L"Del", L"", VK_DELETE, 1.05f, KeyKind::Func, false, false, true),
      VkKey(L"↑", L"", VK_UP, 1.03f, KeyKind::Func, false, false, true),
      VkKey(L"↓", L"", VK_DOWN, 1.03f, KeyKind::Func, false, false, true),
      VkKey(L"←", L"", VK_LEFT, 1.03f, KeyKind::Func, false, false, true),
      VkKey(L"→", L"", VK_RIGHT, 1.03f, KeyKind::Func, false, false, true),
      VkKey(L"=", L"+", VK_OEM_PLUS, 1.03f, KeyKind::Char, false, false, false, {L"+", L"＝", L"＋"}),
  };
  return r;
}

}  // namespace

KeyboardLayoutSpec BuildKeyboardLayout(bool chinese, bool shifted, bool symbols, bool expanded) {
  KeyboardLayoutSpec spec;
  spec.totalUnits = 12.5f;

  if (expanded) spec.rows.push_back(ExpandedControlRow());

  if (symbols) {
    // Symbol & Chinese punctuation layer (total 12.5u per row)
    spec.rows.push_back({{
        VkKey(L"1", L"!", '1', 1.0f, KeyKind::Char, false, false, false, {L"!", L"！", L"①"}),
        VkKey(L"2", L"@", '2', 1.0f, KeyKind::Char, false, false, false, {L"@", L"＠", L"②"}),
        VkKey(L"3", L"#", '3', 1.0f, KeyKind::Char, false, false, false, {L"#", L"＃", L"③"}),
        VkKey(L"4", L"$", '4', 1.0f, KeyKind::Char, false, false, false, {L"$", L"＄", L"NT$"}),
        VkKey(L"5", L"%", '5', 1.0f, KeyKind::Char, false, false, false, {L"%", L"％", L"‰"}),
        VkKey(L"6", L"^", '6', 1.0f, KeyKind::Char, false, false, false, {L"^", L"＾", L"⑥"}),
        VkKey(L"7", L"&", '7', 1.0f, KeyKind::Char, false, false, false, {L"&", L"＆", L"⑦"}),
        VkKey(L"8", L"*", '8', 1.0f, KeyKind::Char, false, false, false, {L"*", L"＊", L"×"}),
        VkKey(L"9", L"(", '9', 1.0f, KeyKind::Char, false, false, false, {L"(", L"（", L"⑨"}),
        VkKey(L"0", L")", '0', 1.0f, KeyKind::Char, false, false, false, {L")", L"）", L"⓪"}),
        VkKey(L"-", L"_", VK_OEM_MINUS, 1.0f, KeyKind::Char, false, false, false, {L"_", L"—", L"－"}),
        VkKey(L"⌫", L"", VK_BACK, 1.5f, KeyKind::Func, false, false, true),
    }});
    spec.rows.push_back({{
        UniKey(L"，", L",", 1.13f, KeyKind::Char, {L",", L"､", L"，"}),
        UniKey(L"。", L".", 1.13f, KeyKind::Char, {L".", L"．", L"•"}),
        UniKey(L"、", L"頓號", 1.13f, KeyKind::Char, {L"·", L"•", L"／"}),
        UniKey(L"；", L";", 1.13f, KeyKind::Char, {L";", L"；"}),
        UniKey(L"：", L":", 1.13f, KeyKind::Char, {L":", L"："}),
        UniKey(L"？", L"?", 1.13f, KeyKind::Char, {L"?", L"¿"}),
        UniKey(L"！", L"!", 1.13f, KeyKind::Char, {L"!", L"¡"}),
        UniKey(L"「", L"引號", 1.13f, KeyKind::Char, {L"『", L"“", L"‘"}),
        UniKey(L"」", L"引號", 1.13f, KeyKind::Char, {L"』", L"”", L"’"}),
        UniKey(L"（", L"(", 1.16f, KeyKind::Char, {L"(", L"【", L"《", L"〔"}),
        UniKey(L"）", L")", 1.17f, KeyKind::Char, {L")", L"】", L"》", L"〕"}),
    }});
    spec.rows.push_back({{
        UniKey(L"『", L"", 1.08f, KeyKind::Char, {L"「", L"“"}),
        UniKey(L"』", L"", 1.08f, KeyKind::Char, {L"」", L"”"}),
        UniKey(L"【", L"[", 1.08f, KeyKind::Char, {L"[", L"〔", L"［"}),
        UniKey(L"】", L"]", 1.08f, KeyKind::Char, {L"]", L"〕", L"］"}),
        UniKey(L"《", L"<", 1.08f, KeyKind::Char, {L"<", L"〈", L"＜"}),
        UniKey(L"》", L">", 1.08f, KeyKind::Char, {L">", L"〉", L"＞"}),
        UniKey(L"…", L"", 1.08f, KeyKind::Char, {L"⋯", L"⋮"}),
        UniKey(L"—", L"", 1.08f, KeyKind::Char, {L"－", L"–", L"_"}),
        UniKey(L"～", L"~", 1.08f, KeyKind::Char, {L"~", L"〜"}),
        UniKey(L"·", L"間隔", 1.08f, KeyKind::Char, {L"•", L"°", L"※"}),
        VkKey(L"⏎", L"Enter", VK_RETURN, 1.70f, KeyKind::Func),
    }});
    spec.rows.push_back({{
        UniKey(L"@", L"", 1.13f, KeyKind::Char, {L"＠"}),
        UniKey(L"#", L"", 1.13f, KeyKind::Char, {L"＃"}),
        UniKey(L"$", L"", 1.13f, KeyKind::Char, {L"NT$", L"US$", L"¥", L"€"}),
        UniKey(L"%", L"", 1.13f, KeyKind::Char, {L"％", L"‰"}),
        UniKey(L"&", L"", 1.13f, KeyKind::Char, {L"＆"}),
        UniKey(L"*", L"", 1.13f, KeyKind::Char, {L"×", L"÷", L"★"}),
        UniKey(L"+", L"", 1.13f, KeyKind::Char, {L"±", L"＋"}),
        UniKey(L"=", L"", 1.13f, KeyKind::Char, {L"≠", L"≈", L"＝"}),
        UniKey(L"/", L"\\", 1.13f, KeyKind::Char, {L"\\", L"／", L"|"}),
        UniKey(L"\"", L"'", 1.16f, KeyKind::Char, {L"'", L"“", L"”"}),
        UniKey(L"'", L"\"", 1.17f, KeyKind::Char, {L"\"", L"‘", L"’"}),
    }});
    spec.rows.push_back({{
        ActKey(L"返回", L"注音/英", KeyAction::ToggleSymbols, 1.7f, KeyKind::Mode),
        ActKey(chinese ? L"中" : L"英", L"切換", KeyAction::ToggleChinese, 1.3f, KeyKind::Mode),
        ActKey(L"符號表", L"更多", KeyAction::OpenSymMenu, 1.5f, KeyKind::Mode),
        VkKey(L"空白", L"", VK_SPACE, 5.5f, KeyKind::Char),
        VkKey(L"←", L"", VK_LEFT, 1.25f, KeyKind::Func, false, false, true),
        VkKey(L"→", L"", VK_RIGHT, 1.25f, KeyKind::Func, false, false, true),
    }});
    return spec;
  }

  if (chinese && !shifted) {
    // Standard Dachen Bopomofo layout (matches crates/zhuin-core/src/keyboard.rs)
    spec.rows.push_back({{
        VkKey(L"ㄅ", L"1", '1', 1.0f, KeyKind::Char, false, false, false, {L"1", L"!", L"！"}),
        VkKey(L"ㄉ", L"2", '2', 1.0f, KeyKind::Char, false, false, false, {L"2", L"@"}),
        VkKey(L"ˇ", L"3 三聲", '3', 1.0f, KeyKind::Tone, false, false, false, {L"3", L"#"}),
        VkKey(L"ˋ", L"4 四聲", '4', 1.0f, KeyKind::Tone, false, false, false, {L"4", L"$"}),
        VkKey(L"ㄓ", L"5", '5', 1.0f, KeyKind::Char, false, false, false, {L"5", L"%"}),
        VkKey(L"ˊ", L"6 二聲", '6', 1.0f, KeyKind::Tone, false, false, false, {L"6", L"^"}),
        VkKey(L"˙", L"7 輕聲", '7', 1.0f, KeyKind::Tone, false, false, false, {L"7", L"&"}),
        VkKey(L"ㄚ", L"8", '8', 1.0f, KeyKind::Char, false, false, false, {L"8", L"*"}),
        VkKey(L"ㄞ", L"9", '9', 1.0f, KeyKind::Char, false, false, false, {L"9", L"(", L"（"}),
        VkKey(L"ㄢ", L"0", '0', 1.0f, KeyKind::Char, false, false, false, {L"0", L")", L"）"}),
        VkKey(L"ㄦ", L"-", VK_OEM_MINUS, 1.0f, KeyKind::Char, false, false, false, {L"-", L"_", L"—"}),
        VkKey(L"⌫", L"", VK_BACK, 1.5f, KeyKind::Func, false, false, true),
    }});
    spec.rows.push_back({{
        VkKey(L"ㄆ", L"Q", 'Q', 1.15f, KeyKind::Char, false, false, false, {L"q", L"Q"}),
        VkKey(L"ㄊ", L"W", 'W', 1.15f, KeyKind::Char, false, false, false, {L"w", L"W"}),
        VkKey(L"ㄍ", L"E", 'E', 1.15f, KeyKind::Char, false, false, false, {L"e", L"E"}),
        VkKey(L"ㄐ", L"R", 'R', 1.15f, KeyKind::Char, false, false, false, {L"r", L"R"}),
        VkKey(L"ㄔ", L"T", 'T', 1.15f, KeyKind::Char, false, false, false, {L"t", L"T"}),
        VkKey(L"ㄗ", L"Y", 'Y', 1.15f, KeyKind::Char, false, false, false, {L"y", L"Y"}),
        VkKey(L"ㄧ", L"U", 'U', 1.15f, KeyKind::Char, false, false, false, {L"u", L"U"}),
        VkKey(L"ㄛ", L"I", 'I', 1.15f, KeyKind::Char, false, false, false, {L"i", L"I"}),
        VkKey(L"ㄟ", L"O", 'O', 1.15f, KeyKind::Char, false, false, false, {L"o", L"O"}),
        VkKey(L"ㄣ", L"P", 'P', 1.15f, KeyKind::Char, false, false, false, {L"p", L"P"}),
        VkKey(L"、", L"Ctrl+'", VK_OEM_7, 1.0f, KeyKind::Char, false, true, false, {L"'", L"\"", L"「", L"」"}),
    }});
    spec.rows.push_back({{
        VkKey(L"ㄇ", L"A", 'A', 1.08f, KeyKind::Char, false, false, false, {L"a", L"A"}),
        VkKey(L"ㄋ", L"S", 'S', 1.08f, KeyKind::Char, false, false, false, {L"s", L"S"}),
        VkKey(L"ㄎ", L"D", 'D', 1.08f, KeyKind::Char, false, false, false, {L"d", L"D"}),
        VkKey(L"ㄑ", L"F", 'F', 1.08f, KeyKind::Char, false, false, false, {L"f", L"F"}),
        VkKey(L"ㄕ", L"G", 'G', 1.08f, KeyKind::Char, false, false, false, {L"g", L"G"}),
        VkKey(L"ㄘ", L"H", 'H', 1.08f, KeyKind::Char, false, false, false, {L"h", L"H"}),
        VkKey(L"ㄨ", L"J", 'J', 1.08f, KeyKind::Char, false, false, false, {L"j", L"J"}),
        VkKey(L"ㄜ", L"K", 'K', 1.08f, KeyKind::Char, false, false, false, {L"k", L"K"}),
        VkKey(L"ㄠ", L"L", 'L', 1.08f, KeyKind::Char, false, false, false, {L"l", L"L"}),
        VkKey(L"ㄤ", L";", VK_OEM_1, 1.08f, KeyKind::Char, false, false, false, {L"；", L"：", L";", L":"}),
        VkKey(L"⏎", L"Enter", VK_RETURN, 1.70f, KeyKind::Func),
    }});
    spec.rows.push_back({{
        ActKey(L"⇧", L"Shift", KeyAction::Shift, 1.5f, KeyKind::Func),
        VkKey(L"ㄈ", L"Z", 'Z', 1.1f, KeyKind::Char, false, false, false, {L"z", L"Z"}),
        VkKey(L"ㄌ", L"X", 'X', 1.1f, KeyKind::Char, false, false, false, {L"x", L"X"}),
        VkKey(L"ㄏ", L"C", 'C', 1.1f, KeyKind::Char, false, false, false, {L"c", L"C"}),
        VkKey(L"ㄒ", L"V", 'V', 1.1f, KeyKind::Char, false, false, false, {L"v", L"V"}),
        VkKey(L"ㄖ", L"B", 'B', 1.1f, KeyKind::Char, false, false, false, {L"b", L"B"}),
        VkKey(L"ㄙ", L"N", 'N', 1.1f, KeyKind::Char, false, false, false, {L"n", L"N"}),
        VkKey(L"ㄩ", L"M", 'M', 1.1f, KeyKind::Char, false, false, false, {L"m", L"M"}),
        VkKey(L"ㄝ", L",", VK_OEM_COMMA, 1.1f, KeyKind::Char, false, false, false, {L"，", L",", L"《"}),
        VkKey(L"ㄡ", L".", VK_OEM_PERIOD, 1.1f, KeyKind::Char, false, false, false, {L"。", L".", L"》"}),
        VkKey(L"ㄥ", L"/", VK_OEM_2, 1.1f, KeyKind::Char, false, false, false, {L"？", L"?", L"/"}),
    }});
    spec.rows.push_back({{
        ActKey(L"標點", L"123", KeyAction::ToggleSymbols, 1.45f, KeyKind::Mode),
        ActKey(L"中", L"切換英文", KeyAction::ToggleChinese, 1.35f, KeyKind::Mode),
        VkKey(L"，", L"", VK_OEM_COMMA, 1.1f, KeyKind::Char, false, true, false, {L"、", L"；", L"："}),
        VkKey(L"ˉ", L"一聲 / 空白", VK_SPACE, 4.9f, KeyKind::Tone),
        VkKey(L"。", L"", VK_OEM_PERIOD, 1.1f, KeyKind::Char, false, true, false, {L"？", L"！", L"…"}),
        ActKey(L"符號表", L"`", KeyAction::OpenSymMenu, 1.3f, KeyKind::Mode),
        VkKey(L"↓", L"選字", VK_DOWN, 1.3f, KeyKind::Func, false, false, true),
    }});
    return spec;
  }

  // English QWERTY (or Chinese + Shift layer: uppercase / shifted symbols)
  auto letter = [&](const wchar_t* up, const wchar_t* low, WORD vk, float u) {
    return VkKey(shifted ? up : low, chinese ? L"英字" : L"", vk, u, KeyKind::Char, shifted);
  };
  spec.rows.push_back({{
      VkKey(shifted ? L"!" : L"1", shifted ? L"1" : L"!", '1', 1.0f, KeyKind::Char, shifted, false, false, {L"!", L"！"}),
      VkKey(shifted ? L"@" : L"2", shifted ? L"2" : L"@", '2', 1.0f, KeyKind::Char, shifted, false, false, {L"@"}),
      VkKey(shifted ? L"#" : L"3", shifted ? L"3" : L"#", '3', 1.0f, KeyKind::Char, shifted, false, false, {L"#"}),
      VkKey(shifted ? L"$" : L"4", shifted ? L"4" : L"$", '4', 1.0f, KeyKind::Char, shifted, false, false, {L"$"}),
      VkKey(shifted ? L"%" : L"5", shifted ? L"5" : L"%", '5', 1.0f, KeyKind::Char, shifted, false, false, {L"%"}),
      VkKey(shifted ? L"^" : L"6", shifted ? L"6" : L"^", '6', 1.0f, KeyKind::Char, shifted, false, false, {L"^"}),
      VkKey(shifted ? L"&" : L"7", shifted ? L"7" : L"&", '7', 1.0f, KeyKind::Char, shifted, false, false, {L"&"}),
      VkKey(shifted ? L"*" : L"8", shifted ? L"8" : L"*", '8', 1.0f, KeyKind::Char, shifted, false, false, {L"*"}),
      VkKey(shifted ? L"(" : L"9", shifted ? L"9" : L"(", '9', 1.0f, KeyKind::Char, shifted, false, false, {L"("}),
      VkKey(shifted ? L")" : L"0", shifted ? L"0" : L")", '0', 1.0f, KeyKind::Char, shifted, false, false, {L")"}),
      VkKey(shifted ? L"_" : L"-", shifted ? L"-" : L"_", VK_OEM_MINUS, 1.0f, KeyKind::Char, shifted, false, false, {L"_", L"-"}),
      VkKey(L"⌫", L"", VK_BACK, 1.5f, KeyKind::Func, false, false, true),
  }});
  spec.rows.push_back({{
      letter(L"Q", L"q", 'Q', 1.15f),
      letter(L"W", L"w", 'W', 1.15f),
      letter(L"E", L"e", 'E', 1.15f),
      letter(L"R", L"r", 'R', 1.15f),
      letter(L"T", L"t", 'T', 1.15f),
      letter(L"Y", L"y", 'Y', 1.15f),
      letter(L"U", L"u", 'U', 1.15f),
      letter(L"I", L"i", 'I', 1.15f),
      letter(L"O", L"o", 'O', 1.15f),
      letter(L"P", L"p", 'P', 1.15f),
      VkKey(shifted ? L"\"" : L"'", shifted ? L"'" : L"\"", VK_OEM_7, 1.0f, KeyKind::Char, shifted),
  }});
  spec.rows.push_back({{
      letter(L"A", L"a", 'A', 1.08f),
      letter(L"S", L"s", 'S', 1.08f),
      letter(L"D", L"d", 'D', 1.08f),
      letter(L"F", L"f", 'F', 1.08f),
      letter(L"G", L"g", 'G', 1.08f),
      letter(L"H", L"h", 'H', 1.08f),
      letter(L"J", L"j", 'J', 1.08f),
      letter(L"K", L"k", 'K', 1.08f),
      letter(L"L", L"l", 'L', 1.08f),
      VkKey(shifted ? L":" : L";", shifted ? L";" : L":", VK_OEM_1, 1.08f, KeyKind::Char, shifted),
      VkKey(L"⏎", L"Enter", VK_RETURN, 1.70f, KeyKind::Func),
  }});
  spec.rows.push_back({{
      ActKey(L"⇧", L"Shift", KeyAction::Shift, 1.5f, KeyKind::Func),
      letter(L"Z", L"z", 'Z', 1.1f),
      letter(L"X", L"x", 'X', 1.1f),
      letter(L"C", L"c", 'C', 1.1f),
      letter(L"V", L"v", 'V', 1.1f),
      letter(L"B", L"b", 'B', 1.1f),
      letter(L"N", L"n", 'N', 1.1f),
      letter(L"M", L"m", 'M', 1.1f),
      VkKey(shifted ? L"<" : L",", shifted ? L"," : L"<", VK_OEM_COMMA, 1.1f, KeyKind::Char, shifted),
      VkKey(shifted ? L">" : L".", shifted ? L"." : L">", VK_OEM_PERIOD, 1.1f, KeyKind::Char, shifted),
      VkKey(shifted ? L"?" : L"/", shifted ? L"/" : L"?", VK_OEM_2, 1.1f, KeyKind::Char, shifted),
  }});
  spec.rows.push_back({{
      ActKey(L"符號", L"123", KeyAction::ToggleSymbols, 1.45f, KeyKind::Mode),
      ActKey(chinese ? L"中" : L"英", chinese ? L"切換英文" : L"切換中文", KeyAction::ToggleChinese, 1.35f, KeyKind::Mode),
      VkKey(L",", L"", VK_OEM_COMMA, 1.1f, KeyKind::Char, false),
      VkKey(L"Space", L"", VK_SPACE, 4.9f, KeyKind::Char),
      VkKey(L".", L"", VK_OEM_PERIOD, 1.1f, KeyKind::Char, false),
      VkKey(L"←", L"", VK_LEFT, 1.3f, KeyKind::Func, false, false, true),
      VkKey(L"→", L"", VK_RIGHT, 1.3f, KeyKind::Func, false, false, true),
  }});
  return spec;
}
